#pragma once

// One open live layout (sync phase P4): the shared document, its
// connection, and the rules the editor follows while connected.
//
// - The editor reloads its map from currentMap() on mapChanged: after the
//   first sync, when someone else edits, and after undo / redo.
// - After each of its own edits the editor calls localEdit(map); only the
//   difference is sent.
// - Edits made while not in step with the server are offline edits: kept
//   apart from the shared document, with the copy they started from, and
//   never merged silently. Back in step, offlineEditsReady() asks the
//   editor to resolve them (the compare window), and resolveOffline() puts
//   the result in as an ordinary edit.
// - With a cache folder, the shared layout and any offline edits are kept
//   on disk: the layout opens without a connection, and offline edits
//   survive a crash.
// - Remote changes wait while held (mid-drag) and arrive on release: until
//   then they aren't in the document either (SyncClient::holdIncoming), so
//   the edit the drag ends with can't take them back.
// - Undo / redo revert only this desktop's own edits.
// - A read-only session (view-only access) never sends edits.
// - Access that changes while open (setReadOnly): up to editor, edits flow
//   from then on; down to view only, the server keeps the connection but
//   drops our edits, so the document starts again from the server's copy.
//   Anything of ours the server lacks then (edits it dropped, offline
//   edits) is kept for saving: editsNotTaken(). Offline edits stay on disk
//   until then, so closing first doesn't lose them.

#include "Awareness.h"
#include "LayoutMerge.h"
#include "SyncClient.h"
#include "SyncDoc.h"
#include "WebModel.h"

#include "saveload/OpsStep.h"

#include <QObject>
#include <QString>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QTimer;

namespace bld::core { class Map; struct SettledBack; }

namespace bld::sync {

class SyncSession : public QObject {
    Q_OBJECT
public:
    explicit SyncSession(QObject* parent = nullptr);
    ~SyncSession() override;

    void open(const QUrl& socketUrl, const QString& token, bool readOnly);
    // Where this layout is kept on disk (call before open); empty for none.
    void setCacheDir(const QString& dir) { cacheDir_ = dir; }
    // Whether the server's web app reads module part keys (it lists the
    // feature sync::kMemberKeysFeature): only then are they written
    // (SyncDoc::setMemberKeys). Call before open.
    void setMemberKeys(bool on) { doc_.setMemberKeys(on); }
    // Whether the server's web app knows shared, read-only modules (its
    // feature sync::kSharedModulesFeature): only then is a layout stamped
    // shape 4 for one (SyncDoc::setSharedModules). Call before open.
    void setSharedModules(bool on) { doc_.setSharedModules(on); }
    // Whether the server keeps a shared module's unchanged parts in its
    // updates (its feature sync::kSharedKeepIdsFeature): only then does the
    // desktop keep them in its own update made offline (noteKeptIds).
    void setKeepIds(bool on) { keepIds_ = on; }
    bool keepIds() const { return keepIds_; }
    // The editor put a shared module's new version in while offline,
    // keeping its unchanged parts: when the offline edits go to the server,
    // the layout is stamped shape 5 first (SyncDoc::stampKeepIds).
    void noteKeptIds();
    // Finishing an undo or redo for shared modules (edit/SharedSettle.h
    // finishShared, which needs the parts library the app has): given the
    // layout before the step, it changes the layout after it, and says what
    // it took away. Sent with the step, as one change.
    using StepFinisher = std::function<bool(const core::Map& before, core::Map& after, core::SettledBack* removed)>;
    void setStepFinisher(StepFinisher finish) { finish_ = std::move(finish); }
    void close();

    SyncClient::Status status() const { return client_.status(); }
    bool readOnly() const { return readOnly_; }
    // Our access changed while open (see above).
    void setReadOnly(bool readOnly);
    // What the editor showed when access went down to view only, if the
    // server turned out to lack some of it (editsNotTaken); else nullopt.
    const std::optional<merge::Snapshot>& notTaken() const { return notTaken_; }
    // Because an operating session runs, rather than for view-only access.
    bool notTakenForSession() const { return notTakenForSession_; }
    // Saved elsewhere, or let go of.
    void forgetNotTaken() { notTaken_.reset(); }
    // The first sync has delivered the layout.
    bool loaded() const { return loaded_; }
    // Offline edits waiting to be resolved.
    int unsyncedEdits() const { return offline_ ? offline_->count : 0; }

    struct OfflineEdits {
        merge::Snapshot base;  // the shared layout when the first offline edit was made
        merge::Snapshot mine;  // the editor's layout after the last one
        int count = 0;         // edits made offline; once back in step, the ones that clash
        bool keptIds = false;  // a shared module's update among them kept its unchanged parts
    };
    const std::optional<OfflineEdits>& offlineEdits() const { return offline_; }
    // Ends the offline edits: `result` (a merge, or mine to replace the
    // server's) goes in as an ordinary edit; nullptr throws them away.
    void resolveOffline(const core::Map* result);
    // Back in step with offline edits waiting: the ones that don't clash
    // with what others changed are sent by themselves, others' changes come
    // into what the editor shows, and only the clashes stay for review.
    // Returns how many were sent. offlineEditsSent is emitted only for the
    // first step after a reconnect: an ordinary edit made while a clash
    // still waits goes out the same way, and isn't an "offline change".
    int reconcileOffline();

    // The shared layout as a desktop map; nullptr (and *error) when the
    // document can't be read.
    std::unique_ptr<core::Map> currentMap(QString* error = nullptr) const;
    // What the editor shows: the offline edits while there are any, else
    // the shared layout.
    std::unique_ptr<core::Map> editorMap(QString* error = nullptr) const;

    // The editor's layout after one of its own edits.
    void localEdit(const core::Map& map);

    bool undo();
    bool redo();
    // While a session runs only what was done in it can be undone (Live Ops
    // design 4.3): the cars, switch or job go back, logged as another move,
    // and the log is never undone. Steps from before it wait until it is
    // paused or over. Starting, pausing and ending a session aren't steps.
    bool canUndo() const;
    bool canRedo() const;
    // Who the log says took a move back (our user id).
    void setOpsUser(const QString& userId) { opsUser_ = userId; }

    // Operating sessions (Live Ops design 4.3; the server's ws/opsGuard.ts).
    // While one runs in the shared layout, an edit sends only what it
    // changed in the ops records (SyncDoc::writeOps): car moves, switch
    // flips, the session, its jobs and the log, never the sheets. A viewer
    // who is in the running session's crew (setOpsCrew) may send those too.
    bool sessionRuns() const;
    // Delete a session that has ended, with its log, for everyone: no undo
    // step, and those around it stay. Not while out of step with the server,
    // nor while a session runs or is paused, nor one that isn't over; one
    // that is gone already is Done.
    enum class SessionDelete { Done, NotConnected, NotNow };
    SessionDelete deletePastSession(const QString& id);
    void setOpsCrew(bool crew) { opsCrew_ = crew; }
    bool opsCrew() const { return opsCrew_; }

    void holdRemoteChanges(bool hold);

    // Presence: our state in the web editor's shape (user, cursor,
    // selection, tool, lastActivityMs), sent to everyone else; nullopt says
    // we left. Sent again whenever the connection comes back.
    void setPresence(const std::optional<QJsonObject>& state);
    // Everyone else's presence, by client id.
    const QHash<quint32, QJsonObject>& peers() const { return peers_.states(); }
    quint32 clientId() const { return clientId_; }

    // For tests: retry delays of the connection.
    SyncClient& client() { return client_; }

signals:
    void statusChanged(bld::sync::SyncClient::Status status);
    void mapChanged();
    void peersChanged();
    // Back in step with the server, with offline edits to resolve.
    void offlineEditsReady();
    // Back after being away: offline edits that didn't clash went to the
    // server by themselves; `clashesLeft` of them still wait for review.
    void offlineEditsSent(int sent, int clashesLeft);
    // The server didn't take an edit the running session doesn't allow
    // (1008 "ops_refused"): the layout is loaded again from the server's
    // copy, nothing of ours kept (it was only cars and switches).
    void opsRefused();
    // An edit made while a session runs that changed more than cars,
    // switches and the session: only those went; the rest is put back.
    void opsLockedEdit();
    // A car move or switch flip made while not connected, in a running
    // session: not sent (the session's crew work live), put back.
    void opsOffline();
    // The server ended the session for good (access revoked, layout gone),
    // or the layout is in a form this version can't read (kUnreadableDocCode).
    void ended(int code, const QString& reason);
    // Access went down to view only and the server's copy lacks some of our
    // edits, or a session runs that doesn't allow the ones made offline
    // (notTakenForSession): they're in notTaken(), for saving.
    void editsNotTaken();

private:
    void remoteArrived();
    // After an undo or redo: finish it for shared modules (finish_), and put
    // back what finishing its undo took (redo). `sv`: the state before it.
    void finishStep(const core::Map* before, bool redo, const QByteArray& sv);
    // The update that stamps shape 5 when offline edits kept parts (noteKeptIds).
    void stampOfflineKeep();
    void saveDoc();
    void saveOffline();
    void loadCache();

    void sendPresence();
    void dropStalePeers();
    // Back in step after starting again read only: whether the server kept everything of ours.
    void checkNothingDropped();
    // Back in step with offline edits while a session runs: it takes none of
    // them, so they are kept for saving (editsNotTaken).
    void holdOfflineBack();

    // Starting again from the server's copy after an ops refusal.
    void reloadFromServer();
    // A new client id for the document and our presence (open, reload).
    void newClientId();

    bool keepIds_ = false;
    bool opsCrew_ = false;
    StepFinisher finish_;
    quint32 clientId_;
    quint32 presenceClock_ = 0;
    std::optional<QJsonObject> presence_;
    QTimer* renew_ = nullptr;
    awareness::Peers peers_;
    SyncDoc doc_;
    // The shared layout as a map, converting only what changed (currentMap).
    mutable MapReader reader_;
    mutable int wholeReadsSeen_ = -1;
    SyncClient client_;
    bool readOnly_ = false;
    bool loaded_ = false;
    bool held_ = false;
    bool pending_ = false;
    std::optional<OfflineEdits> offline_;
    // Just reconnected with offline edits: the next reconcileOffline says what it sent.
    bool announceSent_ = false;
    QUrl socketUrl_;
    QString token_;
    // Started again read only: what we showed and held, until the server's copy is in.
    struct Before {
        merge::Snapshot shown;
        QByteArray state;
        bool offline = false;
    };
    std::optional<Before> before_;
    std::optional<merge::Snapshot> notTaken_;
    bool notTakenForSession_ = false;
    // The steps made in sessions, and in setting one up (its crew, name and
    // clock), beside the document's own: `depth` is how many of those there
    // were, so that both undo in the order they were made.
    struct OpsPast {
        saveload::OpsStep step;
        bool setup = false;  // only the session's record: gone once it runs
        int depth = 0;
    };
    std::vector<OpsPast> opsUndo_, opsRedo_;
    // A session runs: the steps from before it, which wait.
    std::size_t opsUndoWaiting_ = 0, opsRedoWaiting_ = 0;
    bool ranBefore_ = false;
    bool followedSessions_ = false;  // the last edit's layout had sessions
    int deadRedo_ = 0;  // the document's redo steps that a later change made in a session ended
    QString opsUser_;
    void forgetSteps();
    // A session started or stopped running (ours or anyone's).
    void followSession();
    // An edit to the records alone, by the session's own rules.
    void sendOps(const core::Map& before, const core::Map& map, bool step, bool setup);
    bool opsUndoNext() const;
    bool opsRedoNext() const;
    bool stepOps(bool redo);
    QString cacheDir_;
    QTimer* saveDocTimer_ = nullptr;
};

}  // namespace bld::sync
