#pragma once

// A live shared layout document (yrs), as the desktop holds it while
// connected to a collaborative server. Remote updates are applied with
// applyUpdate; local edits go in with writeMap, which turns the desktop's
// layout into the smallest change to the document, matched by item id,
// and returns it as the update to send. Sync phase P3b.

#include <QByteArray>
#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <memory>

namespace bld::core { class Map; struct SettledBack; }

namespace bld::sync {

class SyncDoc {
public:
    SyncDoc();
    // For tests only: a doc with this client id (the next one after a
    // reset), so a copy of it makes the same writes.
    explicit SyncDoc(quint64 clientId);
    ~SyncDoc();
    SyncDoc(const SyncDoc&) = delete;
    SyncDoc& operator=(const SyncDoc&) = delete;

    // Apply a Yjs v1 update (the server's state, or a peer's change). One
    // that fails UpdateGuard's checks is refused before yrs reads it.
    bool applyUpdate(const QByteArray& update, QString* error = nullptr);
    // Forget everything: an empty document, as when made. Before a
    // different layout is read into it, so the two don't merge.
    void reset();

    // The whole document as a v1 update, and its state vector.
    QByteArray encodeState() const;
    QByteArray stateVector() const;
    // What a peer with state vector `sv` is missing, as a v1 update (sync
    // step 2). An unreadable state vector gets the whole document.
    QByteArray diffSince(const QByteArray& sv) const;

    // Root types as JSON (see DocJson.h). A copy is kept between calls and
    // changed by what each transaction changed (yrs deep observers), so on a
    // big layout this costs nothing; only when the copy can't follow a
    // change is the whole document read again.
    QJsonObject toJson() const;
    // The whole document read again from yrs, past the kept copy: what
    // toJson must equal (tests).
    QJsonObject readWhole() const;
    // For tests: false reads the whole document on every toJson instead,
    // as before the kept copy.
    void setKeepJson(bool keep);
    // How many times toJson has read the whole document (the perf tests
    // count it).
    static int wholeReads();

    // Make the document hold `map`, changing only what differs: header
    // fields, the layer order, whole layers added or removed, and within a
    // layer the bricks, groups and text cells by id (fields updated in
    // place, items inserted or deleted). Areas and rulers, stored as plain
    // lists, are replaced when they differ. Keys the desktop doesn't know
    // are left alone. Returns the change as a v1 update, empty when the
    // document already matched.
    // `step` false: not an undo step of its own (finishing an undo for a
    // shared module, a merge's stamp): undo never takes it back by itself.
    QByteArray writeMap(const core::Map& map, bool step = true);
    // Only what one step changed in the ops records (Live Ops design 4.3):
    // trains and cuts, cars, switch settings, sessions, jobs and waybills,
    // a record or a field at a time, and the log's new entries; nothing else
    // of `after` (the sheets, modules...) is written. `before` is the
    // layout the step started from, as currentMap() reads it. What a session
    // that runs allows (the server's ws/opsGuard.ts): never an undo step.
    QByteArray writeOps(const core::Map& before, const core::Map& after);
    // Delete a session that has ended, with its log and what is left in the
    // log of sessions that are gone already, in one update; never an undo
    // step. Empty: nothing was there to delete.
    QByteArray deleteSession(const QString& id);
    // The client id this desktop writes with (presence goes out under it too,
    // so the server knows a viewer crew's edits are theirs).
    quint32 clientId() const;
    // Empty again, writing as `clientId` from now on.
    void reset(quint32 clientId);
    // Whether writeMap may write a module's part changes one key each
    // (ModuleMembers.h, doc shape 3). On by default; off for a server whose
    // web app doesn't read the keys (SidecarItems.h kMemberKeysFeature): a
    // module's list is then written whole, as before, unless the layout
    // already has part keys.
    void setMemberKeys(bool on);
    // Whether writeMap stamps the doc shape 4 when the layout holds a
    // shared, read-only module (core/SharedModule.h). On by default; off for
    // a server whose web app doesn't know the lock (it lacks the feature
    // kSharedModulesFeature): builds there would be shut out of the layout.
    void setSharedModules(bool on);
    // Set one meta field (as another writer would, e.g. a newer app stamping
    // meta.schemaVersion); not an undoable step. Returns the update to send.
    QByteArray setMeta(const QString& key, const QJsonValue& value);

    // Undo / redo this desktop's own writeMap changes only: other people's
    // edits (applied with applyUpdate) are never undone, and undoing a
    // change keeps what others did since. Each writeMap is one step. The
    // result is the update to send, empty when there was nothing to undo.
    QByteArray undo();
    QByteArray redo();
    bool canUndo() const;
    bool canRedo() const;
    // How many steps there are each way.
    int undoLength() const;
    int redoLength() const;
    // What finishing the undo just made took away (edit/SharedSettle.h),
    // kept with its step so that redoing it puts them back: attachSettled
    // right after undo(), takeSettled right after redo().
    void attachSettled(const core::SettledBack& back);
    core::SettledBack takeSettled();
    // Mark the doc as having had a shared-module update that kept parts,
    // and stamp it shape 5 (the web's stampKeepIds); not an undo step.
    // Returns the update to send, empty when it was so already.
    QByteArray stampKeepIds();

    // How much array work writeMap has done so far (the perf tests count
    // it): entries read by index, each of which walks the array from its
    // start, insert calls, and entries compared field by field with the
    // layout (parts nobody changed since the last write aren't).
    struct ArrayWork {
        int readsByIndex = 0;
        int inserts = 0;
        int entriesCompared = 0;
    };
    static ArrayWork arrayWork();

private:
    void init();
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace bld::sync
