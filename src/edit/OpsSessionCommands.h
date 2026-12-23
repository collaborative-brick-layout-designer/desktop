#pragma once

// Operating sessions in the editor (Live Ops design 2.5, 4; the web's
// apps/web/src/editor/sessions.ts): the sessions and the log read from the
// layout, what you may move and flip in the running one (track::opsReach,
// the same rules the server holds everyone to), and the edits: make a
// session, its crew, start, pause, end and the next one, a job sent out and
// done, and the log. Each edit is an OpsChange (OpsCommands.h), with the
// cars put back as a CutChange when a session ends that way. Deleting a past
// session is no edit to undo: it changes the layout at once.

#include "../core/Map.h"
#include "../track/Cuts.h"
#include "../track/OpsSession.h"
#include "OpsCommands.h"

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <optional>
#include <vector>

namespace bld::edit {

// Who works locally, with no server: the person at the computer hosts
// (Live Ops design 4.3, offline desktop sessions).
inline const QString kLocalUser = QStringLiteral("desktop");

std::vector<track::OpsSession> sessionsOf(const core::Map& map); // newest started first
std::vector<track::LogEntry> logOf(const core::Map& map);        // oldest first
std::vector<std::pair<track::Job, QString>> jobsWithStatus(const core::Map& map);
// The places as a role's reach covers them: a module's places, its parts; the
// layout's, its spots' track and the track joined to it (track::reachPlaces).
std::vector<track::ReachPlace> reachPlaces(const core::Map& map);

struct SessionState {
    std::vector<track::OpsSession> sessions;
    std::optional<track::OpsSession> running; // the session that runs
    std::optional<track::OpsSession> current; // the one that runs, else the newest not ended
    std::vector<track::OpsSession> past;      // ended, newest first
    // Of those sessions (not an entry left behind by one that is gone).
    std::vector<track::LogEntry> log;
    track::OpsReach reach; // what you may move and flip now
    bool locked = false;   // a session runs: the sheets are locked
};
SessionState sessionState(const core::Map& map, const QString& userId, const QString& layoutId, bool owner);

// A log entry, by `by` (none when `by` is empty).
std::optional<QJsonObject> logEntry(const QString& session, const QString& by, const QString& kind,
                                    const QString& what, const QJsonValue& from, const QJsonValue& to,
                                    const QString& note, double now);
void addLog(OpsChange& change, const std::optional<QJsonObject>& entry);

// Whether the log has no room for another session, and what to do about it
// (English, as SessionStep::why): only a past session's part of it can go,
// and not while one is paused.
bool logIsFull(const SessionState& s);
QString logFullText(const QString& status);
// The number for the next session's name ("Session 3 — Nov 22"): one more
// than there are, and than any has, as deleted ones leave gaps.
int nextSessionNumber(const core::Map& map);
// Whether past sessions can be deleted now: none runs or is paused.
bool mayDeleteSessions(const core::Sidecar& s);
// Delete a session that has ended, with its log, and what is left in the log
// of sessions that are gone already. False, and nothing changed: one runs or
// is paused, or this one isn't over. (One that is gone already is fine.)
bool deleteSession(core::Map& map, const QString& id);

// A session to set up, named `name` ("Session 3 — Nov 22"); the crew and
// clock copied from `copyFrom` (the next session). `id` empty: a new one.
OpsChange newSession(const core::Map& map, const QString& name, double now,
                     const track::OpsSession* copyFrom = nullptr, const QString& id = {});
// Change a session's fields (name, crew, clockFast, clockStart).
OpsChange setSession(const core::Map& map, const QString& id, const QJsonObject& fields);
QJsonArray crewJson(const std::vector<track::CrewMember>& crew);
track::CrewMember crewMember(const QString& userId, const QString& name, const QString& role);

struct SessionStep {
    OpsChange ops;
    track::CutChange cars; // every car put back (End, put back)
    QString why;           // not done: why, in the words people see (English; ui/OpsText.h translates)
};
// Start a session, or carry on a paused one: you are its host.
SessionStep startSession(const core::Map& map, const QString& id, const QString& userId,
                         const QString& layoutId, double now);
OpsChange pauseSession(const core::Map& map, const QString& id, const QString& userId, double now);
SessionStep endSession(const core::Map& map, const QString& id, const QString& userId, bool carsBack,
                       double now);
// Whether a change starts, pauses, carries on or ends a session.
bool turnsSession(const core::Map& map, const OpsChange& change);
// Send a job out, or mark it done (or waiting again); logged for `session` when given.
OpsChange setJobStatus(const core::Map& map, const QString& job, const QString& status,
                       const QString& session, const QString& userId, double now);

// The running session's context for a move or a flip: its log, and you.
struct OpsActor {
    track::OpsReach reach;
    QString session;
    QString userId;
};
// Why a cut move is outside a reach ('' when it isn't): a car you may not take, or a place you may not put
// it.
QString outOfReach(const track::OpsReach& reach, const track::CutChange& change,
                   const std::vector<core::Train>& before);
// The log entries of a move: who moved which cut, from where to where.
OpsChange moveLog(const OpsActor& who, const track::CutChange& change, const std::vector<core::Train>& before,
                  double now);
// The log entry of a switch flip (`was`, `to`: the setting, none when the default).
OpsChange switchLog(const OpsActor& who, const QString& key, std::optional<int> was, std::optional<int> to,
                    double now);

} // namespace bld::edit
