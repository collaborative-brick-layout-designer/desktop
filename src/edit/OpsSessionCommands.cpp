#include "OpsSessionCommands.h"

#include "../core/Ids.h"
#include "../core/LayerBrick.h"
#include "../saveload/SidecarIO.h"

#include <QJsonArray>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace bld::edit {

namespace {

const QString kSessions = QStringLiteral("opsSessions");
const QString kLog = QStringLiteral("opsLog");

std::optional<QJsonObject> sessionRecord(const core::Map& map, const QString& id) {
    for (const auto& v : map.sidecar.opsSessions)
        if (v.toObject().value(QLatin1String("id")).toString() == id) return v.toObject();
    return std::nullopt;
}

void putSession(OpsChange& c, const core::Map& map, const QString& id, const QJsonObject& fields) {
    for (auto& had : c.records)
        if (had.list == kSessions && had.id == id && had.after.has_value()) {
            QJsonObject& after = *had.after;
            for (auto it = fields.begin(); it != fields.end(); ++it) after.insert(it.key(), it.value());
            return;
        }
    const auto found = sessionRecord(map, id);
    if (!found) return;
    QJsonObject r = *found;
    for (auto it = fields.begin(); it != fields.end(); ++it) r.insert(it.key(), it.value());
    c.records.push_back({ false, id, std::optional<QJsonObject>(r), kSessions });
}

QJsonArray trainRecords(const std::vector<core::Train>& trains) {
    QJsonArray out;
    for (const auto& t : trains) out.append(saveload::trainToJson(t));
    return out;
}

QJsonArray carRecords(const std::vector<core::RollingStock>& stock) {
    QJsonArray out;
    for (const auto& s : stock) out.append(saveload::rollingStockToJson(s));
    return out;
}

QJsonValue positionOf(const core::Train& t) {
    const QJsonValue p = saveload::trainToJson(t).value(QLatin1String("position"));
    return p.isUndefined() ? QJsonValue(QJsonValue::Null) : p;
}

} // namespace

std::vector<track::OpsSession> sessionsOf(const core::Map& map) {
    std::vector<track::OpsSession> out;
    for (const auto& v : map.sidecar.opsSessions) out.push_back(track::asSession(v.toObject()));
    std::sort(out.begin(), out.end(), [](const auto& a, const auto& b) {
        return a.startedAt != b.startedAt ? a.startedAt > b.startedAt : a.id < b.id;
    });
    return out;
}

std::vector<track::LogEntry> logOf(const core::Map& map) {
    std::vector<track::LogEntry> out;
    for (const auto& v : map.sidecar.opsLog) out.push_back(track::asLogEntry(v.toObject()));
    std::sort(out.begin(), out.end(),
              [](const auto& a, const auto& b) { return a.at != b.at ? a.at < b.at : a.id < b.id; });
    return out;
}

std::vector<std::pair<track::Job, QString>> jobsWithStatus(const core::Map& map) {
    std::vector<std::pair<track::Job, QString>> out;
    for (const auto& v : map.sidecar.opsJobs)
        out.emplace_back(track::asJob(v.toObject()), track::jobStatus(v.toObject()));
    return out;
}

std::vector<track::ReachPlace> reachPlaces(const core::Map& map) {
    std::vector<track::ModuleReach> modules;
    for (const auto& m : map.sidecar.modules) {
        if (m.places.isEmpty()) continue;
        QStringList members(m.memberIds.begin(), m.memberIds.end());
        members.sort();
        modules.push_back({ members, m.places });
    }
    std::vector<track::LinkedPart> parts;
    // (No place on loose track: no part's links are needed.)
    if (!map.sidecar.layoutPlaces.isEmpty())
        for (const auto& layer : map.layers()) {
            if (!layer || layer->kind() != core::LayerKind::Brick) continue;
            for (const core::Brick& b : static_cast<const core::LayerBrick&>(*layer).bricks) {
                track::LinkedPart p;
                p.id = b.guid;
                p.connexions.reserve(static_cast<qsizetype>(b.connections.size()));
                for (const auto& c : b.connections) p.connexions.emplace_back(c.guid, c.linkedToId);
                parts.push_back(std::move(p));
            }
        }
    return track::reachPlaces(modules, map.sidecar.layoutPlaces, parts);
}

SessionState sessionState(const core::Map& map, const QString& userId, const QString& layoutId, bool owner) {
    SessionState s;
    s.sessions = sessionsOf(map);
    const auto running = track::runningSessions(s.sessions);
    if (!running.empty()) s.running = running.front();
    s.locked = !running.empty();
    if (s.running) s.current = s.running;
    else
        for (const auto& x : s.sessions)
            if (x.status != QLatin1String("ended")) {
                s.current = x;
                break;
            }
    for (const auto& x : s.sessions)
        if (x.status == QLatin1String("ended")) s.past.push_back(x);
    s.log = logOf(map);
    QSet<QString> known;
    for (const auto& x : s.sessions) known.insert(x.id);
    std::erase_if(s.log, [&](const track::LogEntry& e) { return !known.contains(e.session); });
    s.reach = track::opsReach(s.sessions, jobsWithStatus(map), {}, userId, layoutId, owner);
    // Only a role that reaches some places needs what they cover (every part's links are read for it).
    if (!s.reach.all && !s.reach.role.isEmpty())
        s.reach = track::opsReach(s.sessions, jobsWithStatus(map), reachPlaces(map), userId, layoutId, owner);
    return s;
}

bool logIsFull(const SessionState& s) {
    return static_cast<qsizetype>(s.log.size()) >= track::kMaxLogEntries;
}

QString logFullText(const QString& status) {
    return status == QLatin1String("paused")
               ? QStringLiteral("The session log is full. End this session first. Then you can delete a past session, "
                                "under Past sessions, to make room.")
               : QStringLiteral("The session log is full. Delete a past session, under Past sessions, to make room "
                                "for the next one.");
}

int nextSessionNumber(const core::Map& map) {
    static const QRegularExpression numbered(QStringLiteral("^\\D+(\\d{1,3}) — "));
    int n = static_cast<int>(map.sidecar.opsSessions.size());
    for (const auto& v : map.sidecar.opsSessions)
        if (const auto m = numbered.match(v.toObject().value(QLatin1String("name")).toString()); m.hasMatch())
            n = std::max(n, m.captured(1).toInt());
    return n + 1;
}

bool mayDeleteSessions(const core::Sidecar& s) {
    return std::none_of(s.opsSessions.begin(), s.opsSessions.end(), [](const QJsonValue& v) {
        const QString status = v.toObject().value(QLatin1String("status")).toString();
        return status == QLatin1String("running") || status == QLatin1String("paused");
    });
}

bool deleteSession(core::Map& map, const QString& id) {
    if (!mayDeleteSessions(map.sidecar)) return false;
    QJsonArray sessions, log;
    QSet<QString> stay;
    for (const auto& v : std::as_const(map.sidecar.opsSessions)) {
        const QJsonObject o = v.toObject();
        const QString sid = o.value(QLatin1String("id")).toString();
        if (sid == id) {
            if (o.value(QLatin1String("status")).toString() != QLatin1String("ended")) return false;
            continue;
        }
        stay.insert(sid);
        sessions.append(v);
    }
    // (The whole log once: it may hold 20,000 entries.)
    for (const auto& v : std::as_const(map.sidecar.opsLog))
        if (stay.contains(v.toObject().value(QLatin1String("session")).toString())) log.append(v);
    map.sidecar.opsSessions = sessions;
    map.sidecar.opsLog = log;
    return true;
}

std::optional<QJsonObject> logEntry(const QString& session, const QString& by, const QString& kind,
                                    const QString& what, const QJsonValue& from, const QJsonValue& to,
                                    const QString& note, double now) {
    if (by.isEmpty()) return std::nullopt;
    const auto orNull = [](const QJsonValue& v) {
        return v.isUndefined() ? QJsonValue(QJsonValue::Null) : v;
    };
    return QJsonObject{ { QStringLiteral("id"), QStringLiteral("log-") + core::newBbmId() },
                        { QStringLiteral("session"), session },
                        { QStringLiteral("at"), now },
                        { QStringLiteral("by"), by },
                        { QStringLiteral("kind"), kind },
                        { QStringLiteral("what"), what.left(256) },
                        { QStringLiteral("from"), orNull(from) },
                        { QStringLiteral("to"), orNull(to) },
                        { QStringLiteral("note"), note.left(200) } };
}

void addLog(OpsChange& change, const std::optional<QJsonObject>& entry) {
    if (entry) change.records.push_back({ false, entry->value(QLatin1String("id")).toString(), entry, kLog });
}

QJsonArray crewJson(const std::vector<track::CrewMember>& crew) {
    QJsonArray out;
    for (const auto& c : crew)
        out.append(QJsonObject{ { QStringLiteral("userId"), c.userId },
                                { QStringLiteral("name"), c.name },
                                { QStringLiteral("role"), c.role },
                                { QStringLiteral("places"), QJsonArray::fromStringList(c.places) },
                                { QStringLiteral("job"), c.job } });
    return out;
}

track::CrewMember crewMember(const QString& userId, const QString& name, const QString& role) {
    return { userId, name, role, {}, {} };
}

OpsChange newSession(const core::Map& map, const QString& name, double now, const track::OpsSession* copyFrom,
                     const QString& id) {
    Q_UNUSED(map);
    OpsChange c;
    const QString sid = id.isEmpty() ? QStringLiteral("os-") + core::newBbmId() : id;
    const QJsonObject r{ { QStringLiteral("id"), sid },
                         { QStringLiteral("name"), name.left(80) },
                         { QStringLiteral("status"), QStringLiteral("setup") },
                         { QStringLiteral("seed"), std::floor(std::fmod(now / 1000.0, 100000.0)) },
                         { QStringLiteral("layout"), QString() },
                         { QStringLiteral("host"), QString() },
                         { QStringLiteral("crew"), copyFrom ? crewJson(copyFrom->crew) : QJsonArray() },
                         { QStringLiteral("clockFast"), copyFrom ? copyFrom->clockFast : 0 },
                         { QStringLiteral("clockStart"), copyFrom ? copyFrom->clockStart : QString() },
                         { QStringLiteral("startedAt"), 0 },
                         { QStringLiteral("endedAt"), 0 },
                         { QStringLiteral("start"), QJsonValue(QJsonValue::Null) } };
    c.records.push_back({ false, sid, r, kSessions });
    return c;
}

OpsChange setSession(const core::Map& map, const QString& id, const QJsonObject& fields) {
    OpsChange c;
    putSession(c, map, id, fields);
    return c;
}

SessionStep startSession(const core::Map& map, const QString& id, const QString& userId,
                         const QString& layoutId, double now) {
    SessionStep step;
    const auto all = sessionsOf(map);
    const auto it = std::find_if(all.begin(), all.end(), [&](const auto& s) { return s.id == id; });
    if (it == all.end() || it->status == QLatin1String("ended") || it->status == QLatin1String("running"))
        return step;
    if (!track::runningSessions(all).empty()) {
        step.why = QStringLiteral("A session is running already.");
        return step;
    }
    // (Entries of sessions that are gone don't count: they go with the next one deleted.)
    QSet<QString> known;
    for (const auto& s : all) known.insert(s.id);
    if (std::count_if(map.sidecar.opsLog.begin(), map.sidecar.opsLog.end(), [&](const QJsonValue& v) {
            return known.contains(v.toObject().value(QLatin1String("session")).toString());
        }) >= track::kMaxLogEntries) {
        step.why = logFullText(it->status);
        return step;
    }
    QJsonObject fields{ { QStringLiteral("status"), QStringLiteral("running") },
                        { QStringLiteral("host"), userId },
                        { QStringLiteral("layout"), layoutId } };
    if (it->status == QLatin1String("setup")) {
        fields.insert(QStringLiteral("startedAt"), now);
        const track::SessionStart start =
            track::sessionStart(trainRecords(map.sidecar.trains), carRecords(map.sidecar.rollingStock));
        fields.insert(QStringLiteral("start"), QJsonObject{ { QStringLiteral("trains"), start.trains },
                                                            { QStringLiteral("cars"), start.cars } });
        // A new session's jobs all wait to be sent out: the board has no way
        // back from Done, so one the last session finished was stuck there.
        for (const auto& [job, status] : jobsWithStatus(map))
            if (status != QLatin1String("waiting")) {
                const OpsChange again = changedJob(map, job.id, { { QStringLiteral("status"), QStringLiteral("waiting") } });
                step.ops.records.insert(step.ops.records.end(), again.records.begin(), again.records.end());
            }
    }
    putSession(step.ops, map, id, fields);
    // (Carrying on is logged; the start is the session's startedAt.)
    if (it->status == QLatin1String("paused"))
        addLog(step.ops, logEntry(id, userId, QStringLiteral("status"), id, QStringLiteral("paused"),
                                  QStringLiteral("running"), {}, now));
    return step;
}

OpsChange pauseSession(const core::Map& map, const QString& id, const QString& userId, double now) {
    OpsChange c;
    addLog(c, logEntry(id, userId, QStringLiteral("status"), id, QStringLiteral("running"),
                       QStringLiteral("paused"), {}, now));
    putSession(c, map, id, { { QStringLiteral("status"), QStringLiteral("paused") } });
    return c;
}

SessionStep endSession(const core::Map& map, const QString& id, const QString& userId, bool carsBack,
                       double now) {
    SessionStep step;
    const auto r = sessionRecord(map, id);
    if (!r) return step;
    const track::OpsSession s = track::asSession(*r);
    if (carsBack && s.start) {
        const track::PutBack back =
            track::putBack(*s.start, trainRecords(map.sidecar.trains), carRecords(map.sidecar.rollingStock));
        for (const auto& v : back.trains) {
            const QJsonObject b = v.toObject();
            const QString tid = b.value(QLatin1String("id")).toString();
            for (const auto& t : map.sidecar.trains) {
                if (t.id != tid) continue;
                QJsonObject o = saveload::trainToJson(t);
                const QJsonValue pos = b.value(QLatin1String("position"));
                if (pos.isNull() || pos.isUndefined()) o.remove(QStringLiteral("position"));
                else o.insert(QStringLiteral("position"), pos);
                o.insert(QStringLiteral("units"), b.value(QLatin1String("units")));
                if (auto back2 = saveload::trainFromJson(o)) step.cars.trains.push_back(*back2);
            }
        }
        step.cars.emptied = back.emptied;
        for (auto it = back.cars.begin(); it != back.cars.end(); ++it)
            step.cars.cars.insert(it.key(), it.value().toString());
    }
    if (s.status == QLatin1String("running") || s.status == QLatin1String("paused"))
        addLog(step.ops, logEntry(id, userId, QStringLiteral("status"), id, s.status, QStringLiteral("ended"),
                                  carsBack ? QStringLiteral("Every car put back") : QString(), now));
    putSession(step.ops, map, id,
               { { QStringLiteral("status"), QStringLiteral("ended") }, { QStringLiteral("endedAt"), now } });
    return step;
}

bool turnsSession(const core::Map& map, const OpsChange& change) {
    const QLatin1String status("status");
    return std::any_of(change.records.begin(), change.records.end(), [&](const OpsChange::Record& r) {
        if (r.list != kSessions || !r.after) return false;
        const auto was = sessionRecord(map, r.id);
        return was && was->value(status) != r.after->value(status);
    });
}

OpsChange setJobStatus(const core::Map& map, const QString& job, const QString& status,
                       const QString& session, const QString& userId, double now) {
    OpsChange c = changedJob(map, job, { { QStringLiteral("status"), status } });
    if (!session.isEmpty())
        addLog(c, logEntry(session, userId, QStringLiteral("job"), job, QJsonValue(QJsonValue::Null), status,
                           {}, now));
    return c;
}

QString outOfReach(const track::OpsReach& reach, const track::CutChange& change,
                   const std::vector<core::Train>& before) {
    if (reach.all) return {};
    const auto had = [&](const QString& id) -> const core::Train* {
        for (const auto& t : before)
            if (t.id == id) return &t;
        return nullptr;
    };
    for (const auto& t : change.trains) {
        if (const core::Train* was = had(t.id); was && !track::mayMove(reach, t.id, positionOf(*was)))
            return reach.why.isEmpty()
                       ? QStringLiteral("That car is outside your role’s reach in this session.")
                       : reach.why;
        if (t.position && !track::mayPut(reach, t.id, positionOf(t)))
            return QStringLiteral("You can’t take cars there in this session: that track is another role’s.");
    }
    for (const auto& id : change.emptied)
        if (const core::Train* was = had(id); was && !track::mayMove(reach, id, positionOf(*was)))
            return QStringLiteral("That car is outside your role’s reach in this session.");
    return {};
}

OpsChange moveLog(const OpsActor& who, const track::CutChange& change, const std::vector<core::Train>& before,
                  double now) {
    OpsChange c;
    for (const auto& t : change.trains) {
        QJsonValue from(QJsonValue::Null);
        for (const auto& b : before)
            if (b.id == t.id) from = positionOf(b);
        addLog(c,
               logEntry(who.session, who.userId, QStringLiteral("move"), t.id, from, positionOf(t), {}, now));
    }
    return c;
}

OpsChange switchLog(const OpsActor& who, const QString& key, std::optional<int> was, std::optional<int> to,
                    double now) {
    OpsChange c;
    addLog(c, logEntry(who.session, who.userId, QStringLiteral("switch"), key,
                       was ? QJsonValue(*was) : QJsonValue(QJsonValue::Null),
                       to ? QJsonValue(*to) : QJsonValue(QJsonValue::Null), {}, now));
    return c;
}

} // namespace bld::edit
