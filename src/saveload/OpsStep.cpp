#include "OpsStep.h"

#include "SidecarIO.h"

#include "../core/Ids.h"

#include <QJsonArray>
#include <QStringList>

#include <algorithm>

namespace bld::saveload {

namespace {

using Records = QMap<QString, QJsonObject>;

Records ofArray(const QJsonArray& list) {
    Records out;
    for (const auto& v : list) {
        const QJsonObject o = v.toObject();
        if (const QString id = o.value(QLatin1String("id")).toString(); !id.isEmpty()) out.insert(id, o);
    }
    return out;
}

Records recordsOf(const core::Sidecar& s, const QString& list) {
    if (list == QLatin1String("opsJobs")) return ofArray(s.opsJobs);
    if (list == QLatin1String("waybills")) return ofArray(s.waybills);
    if (list == QLatin1String("opsSessions")) return ofArray(s.opsSessions);
    Records out;
    if (list == QLatin1String("trains"))
        for (const auto& t : s.trains) out.insert(t.id, trainToJson(t));
    else
        for (const auto& r : s.rollingStock) out.insert(r.id, rollingStockToJson(r));
    return out;
}

// One record as it is to be (none: gone), its list kept in id order.
void put(QJsonArray& list, const QString& id, const std::optional<QJsonObject>& to) {
    qsizetype i = 0;
    while (i < list.size() && list.at(i).toObject().value(QLatin1String("id")).toString() < id) ++i;
    const bool there = i < list.size() && list.at(i).toObject().value(QLatin1String("id")).toString() == id;
    if (there && to) list.replace(i, *to);
    else if (there) list.removeAt(i);
    else if (to) list.insert(i, *to);
}

template <class T, class Read>
void put(std::vector<T>& list, const QString& id, const std::optional<QJsonObject>& to, Read read) {
    const auto at = std::find_if(list.begin(), list.end(), [&](const T& x) { return x.id == id; });
    if (!to) {
        if (at != list.end()) list.erase(at);
        return;
    }
    const auto made = read(*to);
    if (!made) return;
    if (at != list.end()) *at = *made;
    else list.insert(std::find_if(list.begin(), list.end(), [&](const T& x) { return id < x.id; }), *made);
}

void putIn(core::Sidecar& s, const QString& list, const QString& id, const std::optional<QJsonObject>& to) {
    if (list == QLatin1String("opsJobs")) put(s.opsJobs, id, to);
    else if (list == QLatin1String("waybills")) put(s.waybills, id, to);
    else if (list == QLatin1String("opsSessions")) put(s.opsSessions, id, to);
    else if (list == QLatin1String("trains")) put(s.trains, id, to, [](const QJsonObject& o) { return trainFromJson(o); });
    else put(s.rollingStock, id, to, [](const QJsonObject& o) { return rollingStockFromJson(o); });
}

QJsonObject entry(const QString& session, double at, const QString& by, const QString& kind, const QString& what,
                  const QJsonValue& from, const QJsonValue& to) {
    const auto orNull = [](const QJsonValue& v) { return v.isUndefined() ? QJsonValue(QJsonValue::Null) : v; };
    return { { QStringLiteral("id"), QStringLiteral("log-") + core::newBbmId() },
             { QStringLiteral("session"), session },
             { QStringLiteral("at"), at },
             { QStringLiteral("by"), by },
             { QStringLiteral("kind"), kind },
             { QStringLiteral("what"), what.left(256) },
             { QStringLiteral("from"), orNull(from) },
             { QStringLiteral("to"), orNull(to) },
             { QStringLiteral("note"), QString() } };
}

void addEntry(core::Sidecar& s, const QJsonObject& e) { put(s.opsLog, e.value(QLatin1String("id")).toString(), e); }

QJsonArray unitsOf(const QJsonObject& train) { return train.value(QLatin1String("units")).toArray(); }

QString statusOf(const QJsonObject& job) {
    const QString s = job.value(QLatin1String("status")).toString();
    return s == QLatin1String("out") || s == QLatin1String("done") ? s : QStringLiteral("waiting");
}

}  // namespace

OpsStep opsStepOf(const core::Sidecar& before, const core::Sidecar& after, bool sessions, double now) {
    OpsStep step;
    QStringList lists{ QStringLiteral("trains"), QStringLiteral("rollingStock"), QStringLiteral("opsJobs"), QStringLiteral("waybills") };
    if (sessions) lists << QStringLiteral("opsSessions");
    for (const QString& list : std::as_const(lists)) {
        const Records was = recordsOf(before, list);
        const Records is = recordsOf(after, list);
        const bool trains = list == QLatin1String("trains");
        for (auto it = is.begin(); it != is.end(); ++it) {
            const auto had = was.constFind(it.key());
            if (had != was.constEnd()) {
                if (*had != it.value()) step.records.push_back({ list, it.key(), *had, it.value() });
                continue;
            }
            std::optional<QJsonObject> none;
            // A new cut: before, it is there with no cars (only an emptied one is ever taken away).
            if (trains && it.value().value(QLatin1String("cut")).toBool()) {
                none = it.value();
                none->insert(QStringLiteral("units"), QJsonArray());
                none->insert(QStringLiteral("emptiedAt"), now);
            }
            step.records.push_back({ list, it.key(), none, it.value() });
        }
        for (auto it = was.begin(); it != was.end(); ++it)
            // (An old empty cut tidied away meanwhile isn't part of the step.)
            if (!is.contains(it.key()) && !(trains && unitsOf(it.value()).isEmpty()))
                step.records.push_back({ list, it.key(), it.value(), std::nullopt });
    }
    const auto at = [](const QMap<QString, int>& m, const QString& key) {
        const auto it = m.constFind(key);
        return it == m.constEnd() ? std::nullopt : std::optional<int>(*it);
    };
    for (const QString& key : (before.switchStates.keys() + after.switchStates.keys())) {
        const auto b = at(before.switchStates, key), a = at(after.switchStates, key);
        if (a != b) step.switches.insert(key, { b, a });
    }
    return step;
}

bool applyOpsStep(core::Sidecar& in, const OpsStep& step, bool forward) {
    core::Sidecar next = in;
    for (const auto& r : step.records) {
        const auto& from = forward ? r.before : r.after;
        const auto& to = forward ? r.after : r.before;
        const Records now = recordsOf(next, r.list);
        const auto cur = now.constFind(r.id);
        if ((cur != now.constEnd()) != from.has_value()) return false;
        if (!from || !to) {
            // (Taken away only as the step left it.)
            if (from && *cur != *from) return false;
            putIn(next, r.list, r.id, to);
            continue;
        }
        const QJsonObject& had = *from;
        const QJsonObject& want = *to;
        QJsonObject o = *cur;
        QStringList keys = had.keys() + want.keys();
        keys.removeDuplicates();
        for (const QString& k : std::as_const(keys)) {
            if (had.value(k) == want.value(k)) continue;
            if (o.value(k) != had.value(k)) return false;
            if (want.contains(k)) o.insert(k, want.value(k));
            else o.remove(k);
        }
        putIn(next, r.list, r.id, o);
    }
    for (auto it = step.switches.begin(); it != step.switches.end(); ++it) {
        const auto& from = forward ? it.value().first : it.value().second;
        const auto& to = forward ? it.value().second : it.value().first;
        const auto cur = next.switchStates.constFind(it.key());
        if ((cur == next.switchStates.constEnd() ? std::nullopt : std::optional<int>(*cur)) != from) return false;
        if (to) next.switchStates.insert(it.key(), *to);
        else next.switchStates.remove(it.key());
    }
    in = std::move(next);
    return true;
}

void logPutBack(const core::Sidecar& was, core::Sidecar& now, const QString& session, const QString& user, double at) {
    if (session.isEmpty() || user.isEmpty()) return;
    std::vector<QJsonObject> add;
    const QString trains = QStringLiteral("trains"), jobs = QStringLiteral("opsJobs");
    const QString position = QStringLiteral("position"), units = QStringLiteral("units");
    const Records before = recordsOf(was, trains), after = recordsOf(now, trains);
    for (auto it = after.begin(); it != after.end(); ++it) {
        if (unitsOf(it.value()).isEmpty()) continue;
        // (A cut that had no cars is one that wasn't there.)
        const QJsonObject b = unitsOf(before.value(it.key())).isEmpty() ? QJsonObject() : before.value(it.key());
        if (b.value(position) != it.value().value(position) || b.value(units) != it.value().value(units))
            add.push_back(entry(session, at, user, QStringLiteral("move"), it.key(), b.value(position), it.value().value(position)));
    }
    const auto setting = [](const QMap<QString, int>& m, const QString& key) {
        return m.contains(key) ? QJsonValue(m.value(key)) : QJsonValue(QJsonValue::Null);
    };
    QStringList keys = was.switchStates.keys() + now.switchStates.keys();
    keys.removeDuplicates();
    for (const QString& key : std::as_const(keys))
        if (setting(was.switchStates, key) != setting(now.switchStates, key))
            add.push_back(entry(session, at, user, QStringLiteral("switch"), key, setting(was.switchStates, key), setting(now.switchStates, key)));
    const Records jobsBefore = recordsOf(was, jobs), jobsAfter = recordsOf(now, jobs);
    for (auto it = jobsAfter.begin(); it != jobsAfter.end(); ++it)
        if (statusOf(jobsBefore.value(it.key())) != statusOf(it.value()))
            add.push_back(entry(session, at, user, QStringLiteral("job"), it.key(), QJsonValue::Null, statusOf(it.value())));
    for (const auto& e : add) addEntry(now, e);
}

QString runningSession(const core::Sidecar& s) {
    for (const auto& v : s.opsSessions) {
        const QJsonObject o = v.toObject();
        if (o.value(QLatin1String("status")).toString() == QLatin1String("running")) return o.value(QLatin1String("id")).toString();
    }
    return {};
}

int pauseSessions(core::Sidecar& s) {
    int paused = 0;
    for (qsizetype i = 0; i < s.opsSessions.size(); ++i) {
        QJsonObject o = s.opsSessions.at(i).toObject();
        if (o.value(QLatin1String("status")).toString() != QLatin1String("running")) continue;
        const QString id = o.value(QLatin1String("id")).toString();
        const QString host = o.value(QLatin1String("host")).toString();
        double at = o.value(QLatin1String("startedAt")).toDouble();
        for (const auto& e : std::as_const(s.opsLog)) {
            const QJsonObject l = e.toObject();
            if (l.value(QLatin1String("session")).toString() == id) at = std::max(at, l.value(QLatin1String("at")).toDouble());
        }
        if (!host.isEmpty())
            addEntry(s, entry(id, at, host, QStringLiteral("status"), id, QStringLiteral("running"), QStringLiteral("paused")));
        o.insert(QStringLiteral("status"), QStringLiteral("paused"));
        s.opsSessions.replace(i, o);
        ++paused;
    }
    return paused;
}

}  // namespace bld::saveload
