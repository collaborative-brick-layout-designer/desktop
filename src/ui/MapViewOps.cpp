// An operating session on the map (Live Ops design 4.3, 4.4; the web's
// EditorPage.tsx OpsSessionBanner and CarDragLayer.tsx): while one runs the
// track and sheets are locked for everyone, the banner over the map says
// who you are in it, and the cars and switches your role reaches still move
// (MapViewCars.cpp, MapViewSwitches.cpp), each written to the session's log.

#include "MapView.h"

#include "OpsText.h"
#include "help/HelpButton.h"

#include "../core/Map.h"
#include "../edit/OpsCommands.h"
#include "../saveload/OpsStep.h"

#include <QDateTime>

#include <QFrame>
#include <QGraphicsScene>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QUndoStack>

#include <algorithm>

namespace bld::ui {

bool MapView::opsReachesAny() const {
    return opsLock_
           && (opsLock_->reach.all || !opsLock_->reach.bricks.isEmpty() || !opsLock_->reach.trains.isEmpty());
}

QString MapView::opsWhy(const QString& english) const {
    return OpsText::why(english);
}

void MapView::setOpsLock(const std::optional<OpsLock>& lock) {
    if (lock == opsLock_) return;
    const bool was = opsLock_.has_value();
    opsLock_ = lock;
    if (lock.has_value() != was) {
        if (lock) {
            // Nothing is picked or moved, and no tool but picking is on.
            cancelCarDrag();
            if (drawingRoute()) cancelRouteDraft();
            cancelTrainPlacing();
            cancelPlacePick();
            tool_ = Tool::Select;
            if (scene()) scene()->clearSelection();
        }
        setInteractive(!lock && !runMode_);
    }
    if (lock && !opsBar_) {
        auto* bar = new QFrame(viewport());
        bar->setObjectName(QStringLiteral("OpsSessionBar"));
        bar->setFrameShape(QFrame::StyledPanel);
        bar->setAutoFillBackground(true);
        opsBar_ = bar;
        auto* row = new QHBoxLayout(bar);
        row->setContentsMargins(12, 6, 8, 6);
        opsBarText_ = new QLabel(bar);
        opsBarText_->setObjectName(QStringLiteral("OpsSessionBarText"));
        row->addWidget(help::withHelp(opsBarText_, QStringLiteral("ops.roles"), bar));
        auto* open = new QPushButton(tr("Session"), bar);
        open->setObjectName(QStringLiteral("OpsSessionBarOpen"));
        open->setDefault(true);
        connect(open, &QPushButton::clicked, this, &MapView::opsSessionRequested);
        row->addWidget(open);
    }
    if (opsBarText_ && lock)
        opsBarText_->setText(
            tr("<b>%1.</b> The track is locked while it runs.").arg(lock->banner.toHtmlEscaped()));
    if (opsBar_) opsBar_->setVisible(lock.has_value());
    placeOpsBar();
}

bool MapView::canUndoStep() const {
    for (int i = undoStack_->index() - 1; i >= undoFloor_.value_or(0); --i)
        if (!undoStack_->command(i)->isObsolete()) return true;
    return false;
}

bool MapView::canRedoStep() const {
    for (int i = undoStack_->index(); i < (undoFloor_ ? redoTop_ : undoStack_->count()); ++i)
        if (!undoStack_->command(i)->isObsolete()) return true;
    return false;
}

void MapView::undoStep() { stepUndo(false); }
void MapView::redoStep() { stepUndo(true); }

void MapView::stepUndo(bool redo) {
    if (!map_) return;
    const QString session = undoFloor_ ? saveload::runningSession(map_->sidecar) : QString();
    const core::Sidecar was = session.isEmpty() ? core::Sidecar() : map_->sidecar;
    // (A step that only set up a session that has run is dropped: the next one is undone.)
    for (bool done = false; !done && (redo ? canRedoStep() : canUndoStep());) {
        done = !undoStack_->command(undoStack_->index() - (redo ? 0 : 1))->isObsolete();
        if (redo) undoStack_->redo();
        else undoStack_->undo();
    }
    if (session.isEmpty() || !map_) return;
    // What went back is logged too, so the log still says where every car went.
    saveload::logPutBack(was, map_->sidecar, session, opsLock_ ? opsLock_->userId : QString(),
                         static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
    undoStack_->resetClean();  // (the log is longer than when it was saved)
}

void MapView::holdUndo(bool on) {
    if (!on) {
        undoFloor_.reset();
        return;
    }
    const int index = undoStack_->index();
    if (!undoFloor_) {
        undoFloor_ = index;
        redoTop_ = index;
    }
    redoTop_ = std::min(std::max(redoTop_, index), undoStack_->count());
}

void MapView::endSessionSetupSteps() {
    for (int i = 0; i < undoStack_->count(); ++i)
        if (const auto* step = dynamic_cast<const edit::OpsCommand*>(undoStack_->command(i)); step && step->setsUpSession())
            // (The stack hands its steps out const; this only marks one as nothing to undo.)
            const_cast<edit::OpsCommand*>(step)->setObsolete(true);
}

void MapView::placeOpsBar() {
    if (!opsBar_ || !opsLock_) return;
    const QRect vp = viewport()->rect();
    int top = 10;
    if (runBar_ && runBar_->isVisible()) top = runBar_->geometry().bottom() + 6;
    opsBar_->adjustSize();
    opsBar_->move(vp.center().x() - opsBar_->width() / 2, top);
    opsBar_->raise();
}

} // namespace bld::ui
