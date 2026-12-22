#pragma once

// What one step changed in the records an operating session is about: where
// cars stand, switches, jobs and waybills (Live Ops design 2.5, 4). While a
// session runs, an undo puts these back and is logged as another move: the
// log itself is never undone (edit/, for a layout on this computer, and
// sync/SyncSession, for a live one). And the session in a copy of a layout,
// paused. The web's editor/sessions.ts (logUndone) and the server's
// history/pauseSessions.ts do the same.

#include "../core/Sidecar.h"

#include <QJsonObject>
#include <QMap>
#include <QString>

#include <optional>
#include <utility>
#include <vector>

namespace bld::saveload {

struct OpsStep {
    struct Record {
        QString list;  // trains, rollingStock, opsJobs, waybills, opsSessions
        QString id;
        std::optional<QJsonObject> before, after;  // none: it wasn't there, or is gone
    };
    std::vector<Record> records;
    QMap<QString, std::pair<std::optional<int>, std::optional<int>>> switches;  // key -> before, after
    bool isEmpty() const { return records.empty() && switches.isEmpty(); }
};

// What changed between two states of a layout. The log is left out; the
// sessions' own records come with `sessions`. `now` (ms) is when a cut that
// an undo leaves without cars was emptied.
OpsStep opsStepOf(const core::Sidecar& before, const core::Sidecar& after, bool sessions, double now);

// Take the step back, or (`forward`) make it again. False, and nothing
// changed, when any of it isn't as the step left it: someone else changed
// that since.
bool applyOpsStep(core::Sidecar& in, const OpsStep& step, bool forward);

// The log entries of what an undo or redo put back, by `user`: every cut
// with cars that stands elsewhere or holds others than in `was`, and every
// switch and job set otherwise. Added to `now`'s log.
void logPutBack(const core::Sidecar& was, core::Sidecar& now, const QString& session, const QString& user, double at);

// The session that runs, by its id; empty: none.
QString runningSession(const core::Sidecar& s);

// Pause every running session, its clock stopped at the last thing its log
// says: in a copy of a layout, whose host may be someone else and which
// would stay locked. Returns how many.
int pauseSessions(core::Sidecar& s);

}  // namespace bld::saveload
