#pragma once

// Three-way compare and merge for reconnecting after offline edits (sync
// phase P4b, DESKTOP-LIVE-SYNC.md "Offline edits and reconnecting"): the
// copy the desktop went offline with (base), its offline edits (mine) and
// the server's layout now. Items and their keys are the server's compare
// (web apps/server/src/sync/compare.ts), so both report the same changes:
//
//   map                        header: author, LUG, event, date, comment, background
//   layer:<id>                 a layer's own properties (not its items)
//   brick:<layer>:<id>         bricks, compared without their connection links
//   group:<layer>:<id>
//   text:<layer>:<id|#index>   text cells
//   area:<layer>:<x>,<y>       area cells
//   ruler:<layer>:<hash>       rulers, keyed by content
//   label:<id> module:<id> view:<id> venue background   sidecar data
//
// A module both sides changed is merged where it can be: the parts I added
// or took out go on top of the server's list, and so does a field only one
// side changed. It is a clash only when both changed the same field (its
// name, say) to different values.
//
// and two the server's compare doesn't report (the desktop's own, so nothing
// made offline is dropped):
//
//   set:<group id>             a placed custom set's record
//   budget:<part number>       one part's budget limit

#include <QHash>
#include <QJsonObject>
#include <QJsonValue>
#include <QList>
#include <QString>

#include <functional>
#include <memory>

namespace bld::core { class Map; struct SharedPlacement; }

namespace bld::sync::merge {

// A layout as the shared document holds it: the doc JSON (docJsonFromMap)
// and the sidecar JSON (sidecarToJson).
struct Snapshot {
    QJsonObject doc;
    QJsonObject sidecar;
};
Snapshot snapshotOf(const core::Map& map);
// What a running operating session locks (the sheets, modules, labels and
// the rest): the snapshot without trains, cars, switch settings, sessions,
// jobs, waybills and the log (SyncDoc::writeOps writes those).
Snapshot lockedPart(const core::Map& map);
inline bool sameLockedPart(const Snapshot& a, const Snapshot& b) {
    return a.doc == b.doc && a.sidecar == b.sidecar;
}
// The desktop map a snapshot holds; nullptr (and *error) if it can't be read.
std::unique_ptr<core::Map> mapOf(const Snapshot& snapshot, QString* error = nullptr);
// A snapshot as one JSON object ({doc, sidecar}) and back, for keeping on disk.
QJsonObject toJson(const Snapshot& snapshot);
Snapshot snapshotFromJson(const QJsonObject& o);

enum class Side { Unchanged, Added, Edited, Deleted };
// Mine / Server: only that side changed. Same: both made the same change.
enum class Status { Mine, Server, Same, Conflict };
// What to keep of a change: my side, the server's, or both (an item both
// sides have, mine added again as a copy).
enum class Choice { Mine, Server, Both };

struct ItemChange {
    QString key;
    QString kind;     // map, layer, brick, group, text, area, ruler, label, module, view, set, budget, venue, background
    QString layerId;  // for layer items
    QString layerName;  // that layer's name, from mine, else the server's, else base
    Status status = Status::Mine;
    Side mine = Side::Unchanged;
    Side server = Side::Unchanged;
    // Undefined where that side has no such item.
    QJsonValue base{ QJsonValue::Undefined }, mineValue{ QJsonValue::Undefined }, serverValue{ QJsonValue::Undefined };

    // Set when the item to take isn't one of mine as it is (a shared
    // module's part the server put in, moved the way I moved the module
    // offline): the whole item, taken in its place.
    QJsonValue mineWhole{ QJsonValue::Undefined };
    // Choices this change allows: Both only where both sides have the item
    // and it can be copied (bricks, text cells, labels, modules, views).
    bool allowsBoth() const;
    // What a merge does without being told: my change unless it clashes.
    Choice defaultChoice() const { return status == Status::Mine ? Choice::Mine : Choice::Server; }
};

// Every item that differs from the base on either side, sorted by key.
QList<ItemChange> compareLayouts(const Snapshot& base, const Snapshot& mine, const Snapshot& server);

// The server's layout with my side of the changes put in: each change's
// choice from `choices` (by key), or its default. The result is a desktop
// map, to be written to the shared document as an ordinary edit; nullptr
// (and *error) if it can't be read back.
std::unique_ptr<core::Map> mergeLayouts(const Snapshot& mine, const Snapshot& server,
                                        const QList<ItemChange>& changes, const QHash<QString, Choice>& choices,
                                        QString* error = nullptr);

// Shared (read-only) modules (docs/shared-modules.md, "Updates"): a shared
// module the server put another version into while I was offline is the
// server's. Its parts are the server's version, never a clash with what I
// did to the old ones; and my offline move of it is put back on top through
// its placement: the new parts move the way I moved the module. compareLayouts
// does this by itself.
//
// Moving a part from one placement to another needs its picture's geometry
// (a part with a hull turns about its sprite's middle, and its box changes
// size), which this library doesn't have: the app gives the mover
// (ui/MainWindow, from the parts library). Without one, a part moves by its
// box: exact for a move, and for a turn of parts without a hull by a quarter.
using SharedMover =
    std::function<QJsonObject(const QJsonObject& brick, const core::SharedPlacement& from, const core::SharedPlacement& to)>;
void setSharedMover(SharedMover mover);

// One line saying what a change is, for the compare window.
QString describe(const ItemChange& change);

}  // namespace bld::sync::merge
