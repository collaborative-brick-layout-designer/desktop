#include "LiveLayout.h"

#include "../core/OriginalFiles.h"
#include "ServerRefusal.h"

#include "MapView.h"
#include "MapViewInternal.h"

#include "core/LayerBrick.h"
#include "core/Map.h"
#include "core/ModuleEdit.h"

#include <QApplication>
#include <QDateTime>
#include <QEvent>
#include <QGraphicsItem>
#include <QGraphicsPolygonItem>
#include <QGraphicsRectItem>
#include <QGraphicsSimpleTextItem>
#include <QJsonObject>
#include <QMouseEvent>
#include <QPointer>
#include <QScrollBar>
#include <QSet>
#include <QTimer>

#include <QUndoStack>
#include <algorithm>

namespace bld::ui {

LiveLayout::LiveLayout(MapView& view, QObject* parent) : QObject(parent), view_(view) {
    connect(&session_, &sync::SyncSession::mapChanged, this, &LiveLayout::reload);
    connect(&session_, &sync::SyncSession::statusChanged, this,
            [this] { emit statusTextChanged(statusText()); });
    connect(&session_, &sync::SyncSession::offlineEditsReady, this, [this] {
        emit statusTextChanged(statusText());
        emit offlineEditsReady();
    });
    connect(&session_, &sync::SyncSession::offlineEditsSent, this, [this](int sent, int clashesLeft) {
        emit statusTextChanged(statusText());
        emit offlineEditsSent(sent, clashesLeft);
    });
    // Down to view only with edits the server didn't take: still live, as a
    // viewer (the map is the server's copy); the window offers to save them
    // as a new layout (session_.notTaken()), as the web does.
    connect(&session_, &sync::SyncSession::editsNotTaken, this, [this] {
        if (!active_ || !session_.notTaken()) return;
        emit editsNotTaken();
    });
    connect(&session_, &sync::SyncSession::opsRefused, this, [this] {
        emit statusTextChanged(statusText());
        emit opsRefused();
    });
    connect(&session_, &sync::SyncSession::opsLockedEdit, this, &LiveLayout::opsLockedEdit);
    connect(&session_, &sync::SyncSession::opsOffline, this, &LiveLayout::opsOffline);
    connect(&session_, &sync::SyncSession::ended, this, [this](int code, const QString& reason) {
        // Only the sign-in ended (it ran out, reached its longest, or was
        // signed out on the website): the layout stays open and live here.
        // Edits from now on are kept as offline edits (the connection is
        // down), and go to the server for review once its owner signs in
        // again, as after any time offline.
        if (sync::isSignInEnded(code, reason)) {
            if (!active_) return;
            signedOut_ = true;
            emit statusTextChanged(statusText());
            emit signInEnded();
            return;
        }
        close();
        emit ended(sync::liveCloseText(code, reason), sync::liveCloseDetail(code, reason));
    });
    connect(view_.undoStack(), &QUndoStack::indexChanged, this, [this](int) {
        onLocalStep();
        drawPeers();
    });
    // Presence: our cursor and selection out (at most every 50 ms, like the
    // web), everyone else's drawn on the map.
    presenceTimer_ = new QTimer(this);
    presenceTimer_->setSingleShot(true);
    presenceTimer_->setInterval(50);
    connect(presenceTimer_, &QTimer::timeout, this, &LiveLayout::publishPresence);
    connect(&view_, &MapView::selectionChanged, this, &LiveLayout::schedulePresence);
    connect(&view_, &MapView::editingModuleChanged, this, &LiveLayout::schedulePresence);
    connect(&session_, &sync::SyncSession::peersChanged, this, &LiveLayout::drawPeers);
    // A window open to change something on the map: others' changes wait for
    // it (and for what it did to be sent), as they do for a drag.
    // (Either may go first, so the view isn't told when this does.)
    view_.holdUpdates = [self = QPointer<LiveLayout>(this)](bool on) {
        if (!self) return;
        if (on) self->hold(self->mouseHold_, true);
        else QTimer::singleShot(0, self, [self] { self->hold(self->mouseHold_, self->view_.holdingUpdates()); });
    };
    // Others' selections of parts being dragged here follow the drag.
    connect(&view_, &MapView::liveDragMoved, this, &LiveLayout::drawPeers);
}

void LiveLayout::setUser(const QString& userId, const QString& displayName, const QString& layoutId) {
    user_ = { userId, displayName.isEmpty() ? QStringLiteral("Desktop") : displayName,
              sync::presence::colorFor(userId, layoutId) };
    layoutId_ = layoutId;
    session_.setOpsUser(userId);
    schedulePresence();
}

void LiveLayout::hold(bool mouse, bool window) {
    mouseHold_ = mouse;
    windowHold_ = window;
    if (active_) session_.holdRemoteChanges(mouse || window);
}

void LiveLayout::schedulePresence() {
    if (active_ && !presenceTimer_->isActive()) presenceTimer_->start();
}

void LiveLayout::publishPresence() {
    if (!active_) return;
    QStringList bricks;
    for (QGraphicsItem* it : view_.scene()->selectedItems())
        if (detail::isBrickItem(it)) bricks << it->data(detail::kBrickDataGuid).toString();
    session_.setPresence(
        sync::presence::state(user_, cursorStuds_, bricks, QDateTime::currentMSecsSinceEpoch(), view_.editingModule()));
}

void LiveLayout::drawPeers() {
    for (QGraphicsItem* it : std::as_const(peerItems_)) {
        view_.scene()->removeItem(it);
        delete it;
    }
    peerItems_.clear();
    drawnPeers_ = 0;
    // Who is editing which module, for the Edit module bar.
    QHash<QString, QStringList> editing;
    // Everyone else here: people's presence only (not an empty one from an app
    // still opening the layout), and not this person in another app or tab.
    std::vector<sync::presence::Peer> others;
    if (active_)
        for (const auto& state : session_.peers()) {
            auto peer = sync::presence::peerFrom(state);
            if (!peer.person || (!user_.id.isEmpty() && peer.userId == user_.id)) continue;
            if (!peer.editingModule.isEmpty()) editing[peer.editingModule] << peer.name;
            others.push_back(std::move(peer));
        }
    view_.setPeersEditing(editing);
    // Colors as every app works them out from the same people.
    QStringList ids{ user_.id };
    for (const auto& peer : others) ids << peer.userId;
    const QHash<QString, QString> colors = sync::presence::colorsFor(ids, layoutId_);
    // Who's here, for the status bar's list: one entry per person.
    QList<Person> people;
    QSet<QString> listed;
    for (const auto& peer : others) {
        const QString key = peer.userId.isEmpty() ? QStringLiteral("#") + peer.name : peer.userId;
        if (listed.contains(key)) continue;
        listed.insert(key);
        people.push_back({ peer.name, colors.value(peer.userId, peer.color) });
    }
    std::sort(people.begin(), people.end(),
              [](const Person& a, const Person& b) { return a.name.localeAwareCompare(b.name) < 0; });
    if (people != people_) {
        people_ = std::move(people);
        emit peopleChanged();
    }
    if (!active_ || !view_.currentMap() || others.empty()) return;
    // Bricks by id, for selection outlines: where a drag here has them now.
    // (Only when someone has parts picked: it walks every part.)
    QHash<QString, QRectF> bricks;
    const bool anyPicked = std::any_of(others.cbegin(), others.cend(), [](const sync::presence::Peer& peer) {
        return !peer.brickIds.isEmpty();
    });
    if (anyPicked)
        view_.withLivePose([&bricks](const core::Map& map) {
            for (const auto& layer : map.layers())
                if (layer->kind() == core::LayerKind::Brick)
                    for (const auto& b : static_cast<const core::LayerBrick&>(*layer).bricks)
                        bricks.insert(b.guid, b.displayArea);
        });
    const double px = detail::studToPx();
    const auto add = [this](QGraphicsItem* it) {
        it->setZValue(1e9);
        it->setData(detail::kPeerItemKey, true);
        it->setAcceptedMouseButtons(Qt::NoButton);
        view_.scene()->addItem(it);
        peerItems_ << it;
    };
    for (const auto& peer : others) {
        const QColor color(colors.value(peer.userId, peer.color));
        for (const auto& id : peer.brickIds) {
            const auto r = bricks.constFind(id);
            if (r == bricks.constEnd()) continue;
            auto* outline =
                new QGraphicsRectItem(QRectF(r->topLeft() * px, r->size() * px).adjusted(-2, -2, 2, 2));
            QPen pen(color, 2, Qt::DashLine);
            pen.setCosmetic(true);
            outline->setPen(pen);
            add(outline);
        }
        if (!peer.cursor) continue;
        const QPointF cursor = peer.cursor.value_or(QPointF());
        // The web's pointer arrow and name pill, the same size at any zoom.
        auto* arrow = new QGraphicsPolygonItem(
            QPolygonF({ { 0, 0 }, { 0, 16 }, { 4, 12 }, { 9, 22 }, { 11, 21 }, { 7, 11 }, { 12, 11 } }));
        arrow->setBrush(color);
        arrow->setPen(QPen(Qt::black, 0.5));
        arrow->setFlag(QGraphicsItem::ItemIgnoresTransformations);
        arrow->setPos(cursor * px);
        add(arrow);
        auto* name = new QGraphicsSimpleTextItem(sync::presence::label(peer.name), arrow);
        QFont f = name->font();
        f.setPixelSize(10);
        name->setFont(f);
        name->setBrush(QColor(sync::presence::textColorOn(color.name())));  // dark ink on a light color
        name->setPos(20, 4);
        auto* pill = new QGraphicsRectItem(QRectF(14, 2, name->boundingRect().width() + 12, 16), arrow);
        pill->setBrush(color);
        pill->setPen(Qt::NoPen);
        name->setParentItem(pill);
        name->setPos(20, 4);
        ++drawnPeers_;
    }
}

LiveLayout::~LiveLayout() {
    close();
}

void LiveLayout::open(const QUrl& socketUrl, const QString& token, bool readOnly, const QString& title,
                      const QString& cacheDir) {
    title_ = title;
    pictureScope_ = core::originals::pictureScopeOfLive(socketUrl.toString(QUrl::RemoveQuery | QUrl::RemoveUserInfo | QUrl::RemoveFragment));
    active_ = true;
    signedOut_ = false;
    reloadedOnce_ = false;
    view_.viewport()->installEventFilter(this);
    view_.viewport()->setMouseTracking(true);
    session_.setCacheDir(cacheDir);
    session_.open(socketUrl, token, readOnly);
    schedulePresence();
    emit statusTextChanged(statusText());
}

void LiveLayout::close() {
    if (!active_) return;
    presenceTimer_->stop();
    active_ = false;
    signedOut_ = false;
    drawPeers(); // clears them
    view_.viewport()->removeEventFilter(this);
    mouseHold_ = false;
    session_.holdRemoteChanges(false);
    session_.close();
    emit statusTextChanged(statusText());
}

namespace {
QSet<QString> partGuidsOf(const core::Map* map) {
    QSet<QString> out;
    if (!map) return out;
    for (const auto& L : map->layers())
        if (L && L->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) out.insert(b.guid);
    return out;
}
} // namespace

// Undo and redo pick the parts they bring back (BlueBrick), once the
// shared document's change has reloaded the map.
// A step someone else has changed since (they moved the part we moved) is
// dropped without changing anything: the Undo / Redo actions catch up, and
// the window says why nothing happened (nothingToUndo).
bool LiveLayout::undo() {
    if (!active_) return false;
    const bool had = session_.canUndo();
    partsBeforeStep_ = partGuidsOf(view_.currentMap());
    const bool done = session_.undo();
    if (!done) {
        partsBeforeStep_.reset();
        emit undoStateChanged();
        if (had) emit nothingToUndo(true);
    }
    return done;
}
bool LiveLayout::redo() {
    if (!active_) return false;
    const bool had = session_.canRedo();
    partsBeforeStep_ = partGuidsOf(view_.currentMap());
    const bool done = session_.redo();
    if (!done) {
        partsBeforeStep_.reset();
        emit undoStateChanged();
        if (had) emit nothingToUndo(false);
    }
    return done;
}

void LiveLayout::setReadOnly(bool readOnly) {
    if (!active_ || readOnly == session_.readOnly()) return;
    session_.setReadOnly(readOnly);
    emit statusTextChanged(statusText());
    emit undoStateChanged();
}

QString LiveLayout::statusText() const {
    if (!active_) return {};
    QString s;
    if (signedOut_) {
        s = session_.unsyncedEdits() > 0 ? tr("Signed out, %n edit(s) kept", nullptr, session_.unsyncedEdits())
                                         : tr("Signed out");
        return session_.readOnly() ? tr("%1, view only").arg(s) : s;
    }
    switch (session_.status()) {
    case sync::SyncClient::Status::Synced:
        // Clashing edits waiting for review: live for everything else.
        s = session_.unsyncedEdits() > 0
                ? tr("Connected, %n change(s) waiting for review", nullptr, session_.unsyncedEdits())
                : tr("Connected");
        break;
    case sync::SyncClient::Status::Offline:
        s = session_.unsyncedEdits() > 0
                ? tr("Offline, %n unsynced edit(s)", nullptr, session_.unsyncedEdits())
                : tr("Offline");
        break;
    default:
        s = !session_.loaded() ? tr("Connecting…")
            : session_.unsyncedEdits() > 0
                ? tr("Reconnecting… %n unsynced edit(s)", nullptr, session_.unsyncedEdits())
                : tr("Reconnecting…");
    }
    return session_.readOnly() ? tr("%1, view only").arg(s) : s;
}

void LiveLayout::reload() {
    if (!active_) return;
    // Starting again from the server's copy (access went down): nothing to show until it's in.
    if (!session_.loaded() && !session_.offlineEdits()) return;
    QString error;
    auto map = session_.editorMap(&error);
    if (!map) return;
    // The first copy fits the view; a newer one keeps the zoom, the scroll
    // and the pick, and draws again only what changed.
    // The module being edited, to say so when someone else's change took it away.
    const QString editing = view_.editingModule();
    QString editingName;
    if (!editing.isEmpty() && view_.currentMap())
        if (const core::Module* m = core::findModule(view_.currentMap()->sidecar.modules, editing)) editingName = m->name;
    // (Our own undo or redo can take it away too: that needs no telling.)
    const bool ownStep = partsBeforeStep_.has_value();
    reloading_ = true;
    // The document names the modules' files: where they are here goes on.
    if (view_.currentMap()) core::originals::rememberFrom(view_.currentMap()->sidecar, reloadedOnce_ ? pictureScope_ : QString());
    core::originals::takeIn(map->sidecar, pictureScope_);
    if (reloadedOnce_) view_.updateMap(std::move(map));
    else view_.loadMap(std::move(map));
    reloading_ = false;
    reloadedOnce_ = true;
    if (!editing.isEmpty() && !ownStep && view_.currentMap()
        && !core::findModule(view_.currentMap()->sidecar.modules, editing))
        emit editedModuleGone(editingName);

    // After an undo or redo, the parts it brought back are picked instead.
    if (partsBeforeStep_) {
        QSet<QString> back = partGuidsOf(view_.currentMap());
        back.subtract(*partsBeforeStep_);
        partsBeforeStep_.reset();
        if (!back.isEmpty()) view_.selectParts(back);
    }
    drawPeers();
    emit mapReloaded();
    emit undoStateChanged();
    emit statusTextChanged(statusText());
}

void LiveLayout::onLocalStep() {
    if (!active_ || reloading_ || clearing_) return;
    // Not in yet: the map is still the layout from before, and so is its undo.
    if (!shown()) return;
    auto* stack = view_.undoStack();
    if (stack->count() == 0) return;
    if (session_.readOnly() && !session_.opsCrew()) {
        // View only: put the shared layout back.
        QTimer::singleShot(0, this, [this] { reload(); });
        return;
    }
    if (const core::Map* m = view_.currentMap()) {
        session_.localEdit(*m);
        emit localEdited();
    }
    // Undo goes through the shared document from here, so the local
    // stack doesn't keep this step (its commands would outlive the map
    // the next reload replaces).
    QTimer::singleShot(0, this, [this] {
        // Ended meanwhile (the server closed): the step stays, so the copy
        // left open still counts as changed (clear() would mark it clean).
        if (!active_) return;
        clearing_ = true;
        view_.undoStack()->clear();
        clearing_ = false;
        emit undoStateChanged();
        emit statusTextChanged(statusText());
    });
}

bool LiveLayout::eventFilter(QObject* watched, QEvent* event) {
    if (!active_ || watched != view_.viewport()) return QObject::eventFilter(watched, event);
    // View only: the left button (select, drag, place) does nothing;
    // panning and zooming still work.
    const auto leftButton = [event] { return static_cast<QMouseEvent*>(event)->button() == Qt::LeftButton; };
    // A viewer in a running session's crew moves cars and flips switches (Live Ops design 4.3).
    const bool viewOnly = session_.readOnly() && !session_.opsCrew();
    if (event->type() == QEvent::MouseMove) {
        cursorStuds_ =
            view_.mapToScene(static_cast<QMouseEvent*>(event)->position().toPoint()) / detail::studToPx();
        schedulePresence();
    } else if (event->type() == QEvent::Leave) {
        cursorStuds_.reset();
        schedulePresence();
    }
    // A menu opened from the map (a right-click) took the release of the
    // press that opened it, so the hold never ended: others' changes stayed
    // off the map until the next click. The first thing the map hears once
    // the menu has closed ends it. (A new press starts its own hold.)
    if (afterMenu_ && event->type() != QEvent::ContextMenu && !QApplication::activePopupWidget()) {
        afterMenu_ = false;
        if (event->type() != QEvent::MouseButtonPress && event->type() != QEvent::MouseButtonDblClick)
            QTimer::singleShot(0, this, [this] { hold(false, windowHold_); });
    }
    switch (event->type()) {
    case QEvent::ContextMenu:
        afterMenu_ = true;
        break;
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        if (viewOnly && leftButton()) return true;
        hold(true, windowHold_);
        break;
    case QEvent::MouseButtonRelease:
        if (viewOnly && leftButton()) return true;
        // After MapView has finished the drag (and pushed its command).
        QTimer::singleShot(0, this, [this] { hold(false, windowHold_); });
        break;
    case QEvent::Drop:
    case QEvent::DragEnter:
    case QEvent::DragMove:
        if (session_.readOnly()) return true;
        break;
    default: break;
    }
    return QObject::eventFilter(watched, event);
}

} // namespace bld::ui
