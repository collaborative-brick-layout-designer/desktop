#include "SyncSession.h"

#include "core/SettledBack.h"

#include "Compat.h"

#include <QJsonObject>

#include "WebModel.h"

#include "core/Map.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QSet>
#include <QRandomGenerator>
#include <QTimer>

#include <algorithm>
#include <utility>

namespace bld::sync {

namespace {
constexpr char kDocCache[] = "layout.ydoc";

QMap<QString, QJsonObject> sessionsById(const core::Map& map) {
    QMap<QString, QJsonObject> out;
    for (const auto& v : map.sidecar.opsSessions) {
        const QJsonObject o = v.toObject();
        out.insert(o.value(QLatin1String("id")).toString(), o);
    }
    return out;
}

// Whether a session was started, paused, carried on or ended.
bool sessionTurned(const core::Map& before, const core::Map& after) {
    const auto was = sessionsById(before), is = sessionsById(after);
    const QLatin1String status("status");
    return std::any_of(is.keyBegin(), is.keyEnd(), [&](const QString& id) {
        return was.contains(id) && was.value(id).value(status) != is.value(id).value(status);
    });
}

}  // namespace

SyncSession::SyncSession(QObject* parent)
    : QObject(parent), clientId_(QRandomGenerator::global()->bounded(2u, 0x7fffffffu)), peers_(clientId_),
      client_(doc_) {
    connect(&client_, &SyncClient::statusChanged, this, [this](SyncClient::Status s) {
        if (s == SyncClient::Status::Synced) {
            if (before_) checkNothingDropped();
            // Back after being away: what goes out now is said ("Your 2
            // offline changes were sent"). An ordinary edit made later,
            // while a clash still waits, goes out without a word.
            announceSent_ = offline_.has_value();
            if (offline_) QTimer::singleShot(0, this, [this] {
                    if (!offline_ || client_.status() != SyncClient::Status::Synced) return;
                    // What doesn't clash goes by itself; the clashes are asked about.
                    reconcileOffline();
                    if (offline_) emit offlineEditsReady();
                });
            // Two clocks on: the server marks our old connection's presence
            // gone one clock later, and a tie keeps it gone.
            if (presence_) {
                ++presenceClock_;
                sendPresence();
            }
        }
        // Disconnected: the server sends everyone's presence again on reconnect.
        if ((s == SyncClient::Status::Offline || s == SyncClient::Status::Connecting)
            && !peers_.states().isEmpty()) {
            peers_.clear();
            emit peersChanged();
        }
        emit statusChanged(s);
    });
    // y-protocols: say again we're here every 15 s (others drop a presence
    // not renewed for 30 s), and drop others' we haven't heard from in 30 s.
    renew_ = new QTimer(this);
    renew_->setInterval(15000);
    connect(renew_, &QTimer::timeout, this, [this] {
        if (presence_ && client_.status() == SyncClient::Status::Synced) sendPresence();
        dropStalePeers();
    });
    renew_->start();
    // The shared layout goes to disk at most once a second.
    saveDocTimer_ = new QTimer(this);
    saveDocTimer_->setSingleShot(true);
    saveDocTimer_->setInterval(1000);
    connect(saveDocTimer_, &QTimer::timeout, this, &SyncSession::saveDoc);
    connect(&client_, &SyncClient::awarenessReceived, this, [this](const QByteArray& update) {
        // y-protocols: told that we left (the server tidying up an old
        // connection of ours), say again that we're here, with a newer clock.
        if (const auto entries = awareness::decode(update); entries && presence_)
            for (const auto& e : *entries)
                if (e.clientId == clientId_ && !e.state && e.clock >= presenceClock_) {
                    presenceClock_ = e.clock;
                    sendPresence();
                }
        if (peers_.apply(update)) emit peersChanged();
    });
    connect(&client_, &SyncClient::remoteChange, this, &SyncSession::remoteArrived);
    connect(&client_, &SyncClient::closedForGood, this, [this](int code, const QString& reason) {
        // A change the running session doesn't allow (the server's
        // ws/opsGuard.ts): load the layout again and say why, rather than
        // ending it (only cars and switches were ours to send then).
        if (code == 1008 && reason == QLatin1String("ops_refused")) {
            // (After the client has finished closing.)
            QTimer::singleShot(0, this, [this] {
                reloadFromServer();
                emit opsRefused();
            });
            return;
        }
        emit ended(code, reason);
    });
}

void SyncSession::newClientId() {
    clientId_ = QRandomGenerator::global()->bounded(2u, 0x7fffffffu);
    peers_.setOwnId(clientId_);
    doc_.reset(clientId_);
}

void SyncSession::reloadFromServer() {
    offline_.reset();
    saveOffline();
    saveDocTimer_->stop();
    if (!cacheDir_.isEmpty()) QFile::remove(QDir(cacheDir_).filePath(QString::fromLatin1(kDocCache)));
    client_.close();
    newClientId();
    loaded_ = false;
    forgetSteps();
    pending_ = false;
    held_ = false;
    client_.holdIncoming(false);
    peers_.clear();
    emit peersChanged();
    client_.open(socketUrl_, token_);
}

bool SyncSession::sessionRuns() const {
    const QJsonObject all =
        doc_.toJson().value(QLatin1String("meta")).toObject().value(QLatin1String("opsSessions")).toObject();
    for (auto it = all.begin(); it != all.end(); ++it)
        if (it.value().toObject().value(QLatin1String("status")).toString() == QLatin1String("running"))
            return true;
    return false;
}

SyncSession::~SyncSession() = default;

void SyncSession::open(const QUrl& socketUrl, const QString& token, bool readOnly) {
    readOnly_ = readOnly;
    socketUrl_ = socketUrl;
    token_ = token;
    before_.reset();
    notTaken_.reset();
    // Nothing of the layout open before: kept, it would merge into this one
    // and go to its server. Our presence goes out under the client id the
    // document writes with (a viewer crew's edits are theirs by it).
    newClientId();
    loaded_ = false;
    pending_ = false;
    // A hold left over from the layout before (closed with the mouse down)
    // would keep this one's first copy waiting.
    held_ = false;
    client_.holdIncoming(false);
    offline_.reset();
    peers_.clear();
    forgetSteps();
    loadCache();
    followSession();
    client_.open(socketUrl, token);
}

void SyncSession::setReadOnly(bool readOnly) {
    if (readOnly == readOnly_) return;
    readOnly_ = readOnly;
    // Up to editor: the server takes our edits from now on.
    if (!readOnly) return;
    // Down to view only. The server dropped our edits since the change, so
    // the document we hold may have some it lacks: start again from its
    // copy (not from the cache, which has them too), and keep what we
    // showed until we know.
    if (loaded_ || offline_) {
        if (const auto shown = editorMap()) before_ = Before{ merge::snapshotOf(*shown), doc_.encodeState(), offline_.has_value() };
    }
    // Offline edits leave the session but stay on disk until the window
    // has them (checkNothingDropped): closed before that, the layout opens
    // with them again.
    offline_.reset();
    saveDocTimer_->stop();
    if (!cacheDir_.isEmpty()) QFile::remove(QDir(cacheDir_).filePath(QString::fromLatin1(kDocCache)));
    client_.close();
    newClientId();
    loaded_ = false;
    forgetSteps();
    pending_ = false;
    client_.open(socketUrl_, token_);
}

void SyncSession::checkNothingDropped() {
    if (!before_) return;
    const Before before = std::move(*before_);
    before_.reset();
    // Ours put on top of the server's copy: anything that changes is something it lacks.
    SyncDoc mine;
    mine.applyUpdate(doc_.encodeState());
    const QJsonObject server = mine.toJson();
    mine.applyUpdate(before.state);
    if (!before.offline && mine.toJson() == server) return;
    notTaken_ = before.shown;
    notTakenForSession_ = false;
    // The window keeps them from here, as an unsaved copy.
    if (before.offline && !offline_) saveOffline();
    QTimer::singleShot(0, this, [this] {
        if (notTaken_) emit editsNotTaken();
    });
}

void SyncSession::holdOfflineBack() {
    if (!offline_) return;
    announceSent_ = false;
    notTaken_ = offline_->mine;
    notTakenForSession_ = true;
    offline_.reset();
    // The window keeps them from here, as an unsaved copy.
    saveOffline();
    QTimer::singleShot(0, this, [this] {
        emit mapChanged();
        if (notTaken_) emit editsNotTaken();
    });
}

void SyncSession::close() {
    if (presence_) setPresence(std::nullopt);
    if (saveDocTimer_->isActive()) {
        saveDocTimer_->stop();
        saveDoc();
    }
    client_.close();
}

namespace {

bool writeAll(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QSaveFile f(path);
    return f.open(QIODevice::WriteOnly) && f.write(data) == data.size() && f.commit();
}

}  // namespace

void SyncSession::loadCache() {
    if (cacheDir_.isEmpty()) return;
    // doc.bin was written by versions that kept the layout open before in
    // the document, so it may hold two layouts merged: not read again.
    QFile::remove(QDir(cacheDir_).filePath(QStringLiteral("doc.bin")));
    QFile doc(QDir(cacheDir_).filePath(QString::fromLatin1(kDocCache)));
    // A layout seen before opens from here while the connection comes up.
    if (doc.open(QIODevice::ReadOnly) && doc_.applyUpdate(doc.readAll())) loaded_ = true;
    QFile offline(QDir(cacheDir_).filePath(QStringLiteral("offline.json")));
    if (offline.open(QIODevice::ReadOnly)) {
        const QJsonObject o = QJsonDocument::fromJson(offline.readAll()).object();
        if (o.contains(QLatin1String("mine")))
            offline_ = OfflineEdits{ merge::snapshotFromJson(o.value(QLatin1String("base")).toObject()),
                                     merge::snapshotFromJson(o.value(QLatin1String("mine")).toObject()),
                                     o.value(QLatin1String("count")).toInt(1),
                                     o.value(QLatin1String("keptIds")).toBool() };
    }
    if (loaded_ || offline_) QTimer::singleShot(0, this, [this] { emit mapChanged(); });
}

void SyncSession::saveDoc() {
    if (!cacheDir_.isEmpty() && loaded_) writeAll(QDir(cacheDir_).filePath(QString::fromLatin1(kDocCache)), doc_.encodeState());
}

void SyncSession::saveOffline() {
    if (cacheDir_.isEmpty()) return;
    const QString path = QDir(cacheDir_).filePath(QStringLiteral("offline.json"));
    if (!offline_) {
        QFile::remove(path);
        return;
    }
    writeAll(path, QJsonDocument(QJsonObject{ { QStringLiteral("base"), merge::toJson(offline_->base) },
                                              { QStringLiteral("mine"), merge::toJson(offline_->mine) },
                                              { QStringLiteral("count"), offline_->count },
                                              { QStringLiteral("keptIds"), offline_->keptIds } })
                       .toJson(QJsonDocument::Compact));
}

void SyncSession::setPresence(const std::optional<QJsonObject>& state) {
    presence_ = state;
    sendPresence();
}

void SyncSession::dropStalePeers() {
    if (peers_.dropOlderThan(QDateTime::currentMSecsSinceEpoch() - 30000)) emit peersChanged();
}

void SyncSession::sendPresence() {
    ++presenceClock_;
    client_.sendAwareness(awareness::encode({ { clientId_, presenceClock_, presence_ } }));
}

std::unique_ptr<core::Map> SyncSession::currentMap(QString* error) const {
    // Only what changed since the last call is converted: on 5,000 parts,
    // converting the whole layout took most of what a remote edit cost.
    const QJsonObject json = doc_.toJson();
    // Read whole again (its kept copy couldn't follow a change, SyncDoc.h):
    // none of it is shared with what was read before, and comparing it
    // entry by entry would cost more than converting it.
    if (SyncDoc::wholeReads() != wholeReadsSeen_) {
        wholeReadsSeen_ = SyncDoc::wholeReads();
        reader_.clear();
    }
    return reader_.read(json, error);
}

std::unique_ptr<core::Map> SyncSession::editorMap(QString* error) const {
    return offline_ ? merge::mapOf(offline_->mine, error) : currentMap(error);
}

void SyncSession::localEdit(const core::Map& map) {
    if (!loaded_) return;
    if (readOnly_ && !opsCrew_) return;
    // A session runs (or we're a viewer in its crew): only what the edit
    // changed in cars, switches, the session and the log goes, a record or
    // a field at a time, and what else it changed is put back.
    if (readOnly_ || sessionRuns()) {
        if (offline_ || client_.status() != SyncClient::Status::Synced) {
            QTimer::singleShot(0, this, [this] {
                emit opsOffline();
                emit mapChanged();
            });
            return;
        }
        const auto before = currentMap();
        if (!before) return;
        sendOps(*before, map, !sessionTurned(*before, map), false);
        // Anything else the edit changed: put back, and said.
        const auto now = currentMap();
        if (now && !merge::sameLockedPart(merge::lockedPart(*now), merge::lockedPart(map))) {
            QTimer::singleShot(0, this, [this] {
                emit opsLockedEdit();
                emit mapChanged();
            });
        }
        return;
    }
    // Out of step with the server (or with offline edits still to
    // resolve): an offline edit, kept apart from the shared document.
    if (offline_ || client_.status() != SyncClient::Status::Synced) {
        const auto current = currentMap();
        if (!offline_) {
            if (!current) return;
            offline_ = OfflineEdits{ merge::snapshotOf(*current), {}, 0 };
        }
        offline_->mine = merge::snapshotOf(map);
        ++offline_->count;
        saveOffline();
        // Connected, with clashes waiting: this edit goes by itself if it
        // doesn't clash too (after the undo step that brought it settles).
        if (client_.status() == SyncClient::Status::Synced)
            QTimer::singleShot(0, this, [this] { reconcileOffline(); });
        return;
    }
    // Starting a session (or carrying on, or ending one that is paused) is
    // no undo step; setting one up is, until it runs.
    if (!map.sidecar.opsSessions.isEmpty() || followedSessions_) {
        const auto before = currentMap();
        followedSessions_ = !map.sidecar.opsSessions.isEmpty();
        if (before && sessionsById(*before) != sessionsById(map)
            && merge::sameLockedPart(merge::lockedPart(*before), merge::lockedPart(map))) {
            const bool turned = sessionTurned(*before, map);
            sendOps(*before, map, !turned, !turned);
            return;
        }
    }
    const QByteArray update = doc_.writeMap(map);
    if (update.isEmpty()) return;
    opsRedo_.clear();
    deadRedo_ = 0;
    client_.sendLocal(update);
    saveDocTimer_->start();
}

void SyncSession::sendOps(const core::Map& before, const core::Map& map, bool step, bool setup) {
    const QByteArray update = doc_.writeOps(before, map);
    if (!update.isEmpty()) {
        client_.sendLocal(update);
        saveDocTimer_->start();
        if (const auto now = step ? currentMap() : nullptr) {
            saveload::OpsStep made = saveload::opsStepOf(before.sidecar, now->sidecar, setup,
                                                         static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
            if (!made.isEmpty()) {
                opsUndo_.push_back({ std::move(made), setup, doc_.undoLength() });
                // (What was undone before it can't be redone, as after any edit.)
                opsRedo_.clear();
                opsRedoWaiting_ = 0;
                deadRedo_ = doc_.redoLength();
            }
        }
    }
    followSession();
}

SyncSession::SessionDelete SyncSession::deletePastSession(const QString& id) {
    if (!loaded_ || readOnly_) return SessionDelete::NotNow;
    if (offline_ || client_.status() != SyncClient::Status::Synced) return SessionDelete::NotConnected;
    const auto map = currentMap();
    if (!map) return SessionDelete::NotNow;
    const auto sessions = sessionsById(*map);
    const auto is = [](const QJsonObject& s, const char* status) {
        return s.value(QLatin1String("status")).toString() == QLatin1String(status);
    };
    if (std::any_of(sessions.begin(), sessions.end(), [&](const QJsonObject& s) { return is(s, "running") || is(s, "paused"); })
        || (sessions.contains(id) && !is(sessions.value(id), "ended")))
        return SessionDelete::NotNow;
    const QByteArray update = doc_.deleteSession(id);
    if (!update.isEmpty()) {
        client_.sendLocal(update);
        saveDocTimer_->start();
        emit mapChanged();
    }
    return SessionDelete::Done;
}

void SyncSession::forgetSteps() {
    opsUndo_.clear();
    opsRedo_.clear();
    opsUndoWaiting_ = opsRedoWaiting_ = 0;
    ranBefore_ = false;
    deadRedo_ = 0;
}

void SyncSession::followSession() {
    const bool runs = sessionRuns();
    if (runs == ranBefore_) return;
    ranBefore_ = runs;
    if (runs) {
        // (An undo never takes away a session that has run.)
        std::erase_if(opsUndo_, [](const OpsPast& p) { return p.setup; });
        std::erase_if(opsRedo_, [](const OpsPast& p) { return p.setup; });
    }
    opsUndoWaiting_ = runs ? opsUndo_.size() : 0;
    opsRedoWaiting_ = runs ? opsRedo_.size() : 0;
}

bool SyncSession::opsUndoNext() const {
    return opsUndo_.size() > opsUndoWaiting_ && opsUndo_.back().depth >= doc_.undoLength();
}

bool SyncSession::opsRedoNext() const {
    return opsRedo_.size() > opsRedoWaiting_ && opsRedo_.back().depth <= doc_.undoLength();
}

bool SyncSession::canUndo() const {
    if (offline_) return false;
    if (sessionRuns()) return (!readOnly_ || opsCrew_) && client_.status() == SyncClient::Status::Synced && opsUndoNext();
    return !readOnly_ && (opsUndoNext() || doc_.canUndo());
}

bool SyncSession::canRedo() const {
    if (offline_) return false;
    if (sessionRuns()) return (!readOnly_ || opsCrew_) && client_.status() == SyncClient::Status::Synced && opsRedoNext();
    return !readOnly_ && (opsRedoNext() || doc_.redoLength() > deadRedo_);
}

bool SyncSession::stepOps(bool redo) {
    auto& from = redo ? opsRedo_ : opsUndo_;
    OpsPast past = std::move(from.back());
    from.pop_back();
    const auto before = currentMap(), after = currentMap();
    if (!before || !after || !saveload::applyOpsStep(after->sidecar, past.step, redo)) return false;
    // In the session: logged as any move is.
    saveload::logPutBack(before->sidecar, after->sidecar, saveload::runningSession(before->sidecar), opsUser_,
                         static_cast<double>(QDateTime::currentMSecsSinceEpoch()));
    sendOps(*before, *after, false, false);
    (redo ? opsUndo_ : opsRedo_).push_back(std::move(past));
    emit mapChanged();
    return true;
}

int SyncSession::reconcileOffline() {
    if (!offline_ || readOnly_ || held_ || client_.status() != SyncClient::Status::Synced) return 0;
    if (sessionRuns()) {
        holdOfflineBack();
        return 0;
    }
    const auto server = currentMap();
    if (!server) return 0;
    // Only the first step after a reconnect says what it sent.
    const bool announce = std::exchange(announceSent_, false);
    const merge::Snapshot serverNow = merge::snapshotOf(*server);
    const QList<merge::ItemChange> changes = merge::compareLayouts(offline_->base, offline_->mine, serverNow);
    int clashes = 0, mineOnly = 0;
    QHash<QString, merge::Choice> send, keep;
    QSet<QString> clashKeys;
    for (const auto& c : changes) {
        if (c.status == merge::Status::Conflict) {
            ++clashes;
            clashKeys.insert(c.key);
            send.insert(c.key, merge::Choice::Server);
            keep.insert(c.key, merge::Choice::Mine);
        } else if (c.status == merge::Status::Mine) {
            ++mineOnly;
            send.insert(c.key, merge::Choice::Mine);
            keep.insert(c.key, merge::Choice::Mine);
        } else {
            send.insert(c.key, merge::Choice::Server);
            keep.insert(c.key, merge::Choice::Server);
        }
    }
    // 1. The shared layout plus my changes nothing clashes with: sent as an ordinary edit.
    int sent = 0;
    if (mineOnly > 0) {
        QString error;
        const bool serverUnchanged = std::none_of(changes.cbegin(), changes.cend(), [](const merge::ItemChange& c) {
            return c.server != merge::Side::Unchanged;
        });
        // Nothing changed on the server: mine goes as it is (the order of
        // what was added included); else the server's with mine on top.
        const auto toSend = serverUnchanged ? merge::mapOf(offline_->mine, &error)
                                            : merge::mergeLayouts(offline_->mine, serverNow, changes, send, &error);
        if (!toSend) return 0;  // (the compare window lets the person choose)
        // (An update that kept a shared module's parts: the layout is shape 5 before it goes in.)
        stampOfflineKeep();
        const QByteArray update = doc_.writeMap(*toSend);
        if (!update.isEmpty()) {
            client_.sendLocal(update);
            saveDocTimer_->start();
        }
        sent = mineOnly;
    }
    if (clashes == 0) {
        offline_.reset();
        saveOffline();
        emit mapChanged();
        if (sent > 0 && announce) emit offlineEditsSent(sent, 0);
        return sent;
    }
    // 2. Only the clashes stay: the shared layout as it is now (others'
    // changes and what was just sent), with my version of each clash on
    // top. The base moves up to the shared layout too, except on the
    // clashes, which keep the base's version so they still read as clashes
    // (and an edit made now to something others changed earlier isn't one).
    const auto now = currentMap();
    if (!now) return sent;
    const merge::Snapshot nowSnap = merge::snapshotOf(*now);
    QString error;
    const auto kept = merge::mergeLayouts(offline_->mine, nowSnap, changes, keep, &error);
    const QList<merge::ItemChange> baseChanges = merge::compareLayouts(nowSnap, offline_->base, nowSnap);
    QHash<QString, merge::Choice> baseChoices;
    for (const auto& c : baseChanges)
        baseChoices.insert(c.key, clashKeys.contains(c.key) ? merge::Choice::Mine : merge::Choice::Server);
    const auto newBase = merge::mergeLayouts(offline_->base, nowSnap, baseChanges, baseChoices, &error);
    if (!kept || !newBase) return sent;
    offline_->base = merge::snapshotOf(*newBase);
    offline_->mine = merge::snapshotOf(*kept);
    offline_->count = clashes;
    saveOffline();
    emit mapChanged();
    if (sent > 0 && announce) emit offlineEditsSent(sent, clashes);
    return sent;
}

void SyncSession::resolveOffline(const core::Map* result) {
    if (!offline_) return;
    if (result && sessionRuns()) {
        holdOfflineBack();
        return;
    }
    if (result) stampOfflineKeep();
    offline_.reset();
    saveOffline();
    if (result) localEdit(*result);
    emit mapChanged();
}

bool SyncSession::undo() {
    if (!canUndo()) return false;
    if (opsUndoNext()) return stepOps(false);
    const QByteArray sv = doc_.stateVector();
    const auto before = finish_ ? currentMap() : nullptr;
    if (doc_.undo().isEmpty()) return false;
    finishStep(before.get(), false, sv);
    emit mapChanged();
    return true;
}

bool SyncSession::redo() {
    if (!canRedo()) return false;
    if (opsRedoNext()) return stepOps(true);
    const QByteArray sv = doc_.stateVector();
    const auto before = finish_ ? currentMap() : nullptr;
    if (doc_.redo().isEmpty()) return false;
    finishStep(before.get(), true, sv);
    emit mapChanged();
    return true;
}

void SyncSession::finishStep(const core::Map* before, bool redo, const QByteArray& sv) {
    // The step and its finish go to the server as one change, so the shared
    // module is never seen pulled apart (the server would put it back).
    if (before && finish_) {
        if (auto after = currentMap()) {
            bool changed = false;
            if (redo) {
                const core::SettledBack back = doc_.takeSettled();
                if (!back.empty()) {
                    core::putBack(*after, back);
                    changed = true;
                }
            }
            core::SettledBack removed;
            if (finish_(*before, *after, &removed)) changed = true;
            if (changed) {
                doc_.writeMap(*after, false);
                if (!redo && !removed.empty()) doc_.attachSettled(removed);
            }
        }
    }
    client_.sendLocal(doc_.diffSince(sv));
}

void SyncSession::noteKeptIds() {
    if (!offline_) return;
    offline_->keptIds = true;
    saveOffline();
}

void SyncSession::stampOfflineKeep() {
    if (!offline_ || !offline_->keptIds) return;
    const QByteArray stamp = doc_.stampKeepIds();
    if (!stamp.isEmpty()) client_.sendLocal(stamp);
}

void SyncSession::holdRemoteChanges(bool hold) {
    held_ = hold;
    // What came in meanwhile goes into the document now (remoteArrived).
    client_.holdIncoming(hold);
    if (!held_ && pending_) {
        pending_ = false;
        if (offline_) reconcileOffline();
        else emit mapChanged();
    }
}

void SyncSession::remoteArrived() {
    // A document written by a version that this one can't read (newer, or
    // much older): stop rather than sync changes we don't understand.
    const QJsonValue schema =
        doc_.toJson().value(QLatin1String("meta")).toObject().value(QLatin1String("schemaVersion"));
    if (schema.isDouble() && !canReadDoc(schema.toInt())) {
        client_.close();
        emit ended(kUnreadableDocCode, QStringLiteral("unreadable_doc"));
        return;
    }
    loaded_ = true;
    followSession();
    saveDocTimer_->start();
    if (held_) {
        pending_ = true;
        return;
    }
    // Offline edits waiting: others' changes still come into what the editor
    // shows, and mine that don't clash go out (once back in step; the
    // reconnect's own step does it when it completes).
    if (offline_) {
        if (client_.status() == SyncClient::Status::Synced) reconcileOffline();
        return;
    }
    emit mapChanged();
}

}  // namespace bld::sync
