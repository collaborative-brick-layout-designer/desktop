// Operating sessions as edits (Live Ops design 4; edit/OpsSessionCommands.h):
// a session made, started, paused and ended, every car put back, jobs sent
// out, and the log each step writes. The web's sessions.test.tsx checks the same.

#include "edit/OpsSessionCommands.h"
#include "core/LayerBrick.h"
#include "core/Map.h"
#include "edit/CutCommands.h"
#include "edit/OpsCommands.h"
#include "saveload/SidecarIO.h"

#include <gtest/gtest.h>

#include <memory>

using namespace bld;

namespace {

core::Train cut(const char* id, const char* car, const char* brick, double s) {
    core::Train t;
    t.id = QLatin1String(id);
    t.cut = true;
    t.units = { { QLatin1String(car), false } };
    core::TrainPosition p;
    p.brick = QLatin1String(brick);
    p.to = 1;
    p.s = s;
    t.position = p;
    return t;
}

core::Map layout() {
    core::Map m;
    for (const char* id : { "c1", "c2" }) {
        core::RollingStock s;
        s.id = QLatin1String(id);
        s.opsCut = QStringLiteral("cut-") + QLatin1String(id);
        m.sidecar.rollingStock.push_back(s);
    }
    m.sidecar.trains = { cut("cut-c1", "c1", "141", 8), cut("cut-c2", "c2", "322", 8) };
    m.sidecar.opsJobs = QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("j1") },
                                                 { QStringLiteral("name"), QStringLiteral("Mill Turn") } } };
    return m;
}

void apply(core::Map& m, const edit::OpsChange& c) {
    edit::OpsCommand(m, c, QString()).redo();
}

QString onlySession(const core::Map& m) {
    return m.sidecar.opsSessions.at(0).toObject().value(QLatin1String("id")).toString();
}

} // namespace

TEST(OpsSessionCommands, MakeStartPauseCarryOnAndEndWithTheLog) {
    core::Map m = layout();
    apply(m, edit::newSession(m, QStringLiteral("Session 1 — Nov 30"), 1000));
    ASSERT_EQ(m.sidecar.opsSessions.size(), 1);
    const QString id = onlySession(m);
    EXPECT_TRUE(id.startsWith(QStringLiteral("os-")));
    auto st = edit::sessionState(m, QStringLiteral("u1"), QStringLiteral("L1"), false);
    ASSERT_TRUE(st.current);
    EXPECT_EQ(st.current->status, QStringLiteral("setup"));
    EXPECT_FALSE(st.locked);

    // Started: you host it, the cars' places are kept, nothing is logged yet.
    const auto start = edit::startSession(m, id, QStringLiteral("u1"), QStringLiteral("L1"), 2000);
    ASSERT_TRUE(start.why.isEmpty());
    apply(m, start.ops);
    st = edit::sessionState(m, QStringLiteral("u1"), QStringLiteral("L1"), false);
    ASSERT_TRUE(st.running);
    EXPECT_TRUE(st.locked);
    EXPECT_EQ(st.running->host, QStringLiteral("u1"));
    EXPECT_EQ(st.reach.role, QStringLiteral("host"));
    ASSERT_TRUE(st.running->start);
    EXPECT_EQ(st.running->start->cars.value(QStringLiteral("c1")).toString(), QStringLiteral("cut-c1"));
    EXPECT_TRUE(m.sidecar.opsLog.isEmpty());
    // A second start says why not.
    apply(m, edit::newSession(m, QStringLiteral("Two"), 2100));
    QString second;
    for (const auto& v : m.sidecar.opsSessions)
        if (v.toObject().value(QLatin1String("name")).toString() == QLatin1String("Two"))
            second = v.toObject().value(QLatin1String("id")).toString();
    EXPECT_EQ(edit::startSession(m, second, QStringLiteral("u1"), QStringLiteral("L1"), 2200).why,
              QStringLiteral("A session is running already."));

    // A job sent out, logged.
    apply(m,
          edit::setJobStatus(m, QStringLiteral("j1"), QStringLiteral("out"), id, QStringLiteral("u1"), 2500));
    EXPECT_EQ(track::jobStatus(m.sidecar.opsJobs.at(0).toObject()), QStringLiteral("out"));
    ASSERT_EQ(m.sidecar.opsLog.size(), 1);
    EXPECT_EQ(m.sidecar.opsLog.at(0).toObject().value(QLatin1String("kind")).toString(),
              QStringLiteral("job"));
    EXPECT_EQ(m.sidecar.opsLog.at(0).toObject().value(QLatin1String("by")).toString(), QStringLiteral("u1"));

    // Paused and carried on: each logged; the start stays the first one's.
    apply(m, edit::pauseSession(m, id, QStringLiteral("u1"), 3000));
    EXPECT_FALSE(edit::sessionState(m, QStringLiteral("u1"), QStringLiteral("L1"), false).locked);
    apply(m, edit::startSession(m, id, QStringLiteral("u1"), QStringLiteral("L1"), 4000).ops);
    EXPECT_EQ(edit::sessionState(m, QStringLiteral("u1"), QStringLiteral("L1"), false).running->startedAt,
              2000);
    EXPECT_EQ(m.sidecar.opsLog.size(), 3);

    // A car moved, then the session ended putting every car back.
    core::Map& moved = m;
    track::CutChange c;
    c.trains = { cut("cut-c1", "c1", "322", 30) };
    edit::CutCommand(moved, c, QString()).redo();
    const auto end = edit::endSession(moved, id, QStringLiteral("u1"), true, 5000);
    ASSERT_FALSE(end.cars.isEmpty());
    edit::CutCommand(moved, end.cars, QString()).redo();
    apply(moved, end.ops);
    for (const auto& t : moved.sidecar.trains) {
        if (t.id != QLatin1String("cut-c1")) continue;
        ASSERT_TRUE(t.position.has_value());
        EXPECT_EQ(t.position->brick, QStringLiteral("141"));
    }
    st = edit::sessionState(moved, QStringLiteral("u1"), QStringLiteral("L1"), false);
    EXPECT_FALSE(st.running);
    ASSERT_EQ(st.past.size(), 1u);
    EXPECT_EQ(st.past.front().status, QStringLiteral("ended"));
    EXPECT_EQ(st.log.back().note, QStringLiteral("Every car put back"));
    // The next session keeps its crew and clock.
    EXPECT_EQ(edit::newSession(moved, QStringLiteral("Next"), 6000, &st.past.front()).records.size(), 1u);
}

TEST(OpsSessionCommands, ACrewMovesOnlyWhatTheirJobReachesAndEachMoveIsLogged) {
    core::Map m = layout();
    m.sidecar.opsJobs = QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("j1") },
                                                 { QStringLiteral("name"), QStringLiteral("Turn") },
                                                 { QStringLiteral("train"), QStringLiteral("cut-c1") },
                                                 { QStringLiteral("status"), QStringLiteral("out") } } };
    apply(m, edit::newSession(m, QStringLiteral("S"), 1000, nullptr, QStringLiteral("os-1")));
    track::CrewMember crew =
        edit::crewMember(QStringLiteral("u2"), QStringLiteral("Bea"), QStringLiteral("crew"));
    crew.job = QStringLiteral("j1");
    apply(m, edit::setSession(m, QStringLiteral("os-1"),
                              { { QStringLiteral("crew"), edit::crewJson({ crew }) } }));
    apply(
        m,
        edit::startSession(m, QStringLiteral("os-1"), QStringLiteral("u1"), QStringLiteral("L1"), 2000).ops);
    // Out since the last session: waiting again when a new one starts.
    EXPECT_EQ(edit::jobsWithStatus(m).front().second, QStringLiteral("waiting"));
    EXPECT_TRUE(edit::sessionState(m, QStringLiteral("u2"), QStringLiteral("L1"), false).reach.trains.isEmpty());
    apply(m, edit::setJobStatus(m, QStringLiteral("j1"), QStringLiteral("out"), QStringLiteral("os-1"), QStringLiteral("u1"), 2500));

    const auto st = edit::sessionState(m, QStringLiteral("u2"), QStringLiteral("L1"), false);
    EXPECT_EQ(st.reach.role, QStringLiteral("crew"));
    EXPECT_TRUE(st.reach.trains.contains(QStringLiteral("cut-c1")));
    // Their train: fine; another job's cut: why not.
    track::CutChange mine;
    mine.trains = { cut("cut-c1", "c1", "141", 20) };
    EXPECT_TRUE(edit::outOfReach(st.reach, mine, m.sidecar.trains).isEmpty());
    track::CutChange theirs;
    theirs.trains = { cut("cut-c2", "c2", "322", 20) };
    EXPECT_EQ(edit::outOfReach(st.reach, theirs, m.sidecar.trains),
              QStringLiteral("That car is outside your role’s reach in this session."));
    // Their train put down on another job's track: not there.
    track::CutChange there;
    core::Train away = cut("cut-c1", "c1", "322", 20);
    there.trains = { away };
    EXPECT_TRUE(edit::outOfReach(st.reach, there, m.sidecar.trains).isEmpty()); // (their train goes anywhere)
    // A switch outside their reach isn't theirs either.
    EXPECT_FALSE(track::mayFlip(st.reach, QStringLiteral("999/0")));

    const auto log = edit::moveLog({ st.reach, QStringLiteral("os-1"), QStringLiteral("u2") }, mine,
                                   m.sidecar.trains, 3000);
    ASSERT_EQ(log.records.size(), 1u);
    const QJsonObject e = *log.records.front().after;
    EXPECT_EQ(log.records.front().list, QStringLiteral("opsLog"));
    EXPECT_EQ(e.value(QLatin1String("by")).toString(), QStringLiteral("u2"));
    EXPECT_EQ(e.value(QLatin1String("what")).toString(), QStringLiteral("cut-c1"));
    EXPECT_EQ(e.value(QLatin1String("from")).toObject().value(QLatin1String("s")).toDouble(), 8);
    EXPECT_EQ(e.value(QLatin1String("to")).toObject().value(QLatin1String("s")).toDouble(), 20);
    // Nobody: nothing logged (a log entry is always someone's).
    EXPECT_TRUE(edit::moveLog({ st.reach, QStringLiteral("os-1"), QString() }, mine, m.sidecar.trains, 3000)
                    .isEmpty());
}

TEST(OpsSessionCommands, SessionsAndTheLogRoundTripTheSidecar) {
    core::Map m = layout();
    apply(m, edit::newSession(m, QStringLiteral("S"), 1000, nullptr, QStringLiteral("os-1")));
    apply(
        m,
        edit::startSession(m, QStringLiteral("os-1"), QStringLiteral("u1"), QStringLiteral("L1"), 2000).ops);
    apply(m, edit::pauseSession(m, QStringLiteral("os-1"), QStringLiteral("u1"), 3000));
    const QJsonObject json = saveload::sidecarToJson(m.sidecar);
    EXPECT_EQ(json.value(QLatin1String("opsSessions")).toArray().size(), 1);
    EXPECT_EQ(json.value(QLatin1String("opsLog")).toArray().size(), 1);
    core::Sidecar back;
    saveload::sidecarFromJson(json, back);
    EXPECT_EQ(back.opsSessions, m.sidecar.opsSessions);
    EXPECT_EQ(back.opsLog, m.sidecar.opsLog);
    EXPECT_TRUE(back.extras.isEmpty());
}

TEST(OpsSessionCommands, AYardOnLooseTrackCoversTheTrackJoinedToItsSpot) {
    core::Map m;
    auto layer = std::make_unique<core::LayerBrick>();
    // y1 - y2 - y3 - SW (three connections) - m1, by the parts' own links.
    const auto part = [&layer](const char* id, const std::vector<const char*>& to) {
        core::Brick b;
        b.guid = QLatin1String(id);
        for (size_t i = 0; i < to.size(); ++i)
            b.connections.push_back({ QStringLiteral("%1.%2").arg(b.guid).arg(i), QLatin1String(to[i]) });
        layer->bricks.push_back(b);
    };
    part("y1", { "", "y2.0" });
    part("y2", { "y1.1", "y3.0" });
    part("y3", { "y2.1", "SW.0" });
    part("SW", { "y3.1", "m1.0", "" });
    part("m1", { "SW.1", "" });
    m.layers().push_back(std::move(layer));
    m.sidecar.layoutPlaces = QJsonArray{ QJsonObject{
        { QStringLiteral("id"), QStringLiteral("yard") },
        { QStringLiteral("spots"),
          QJsonArray{ QJsonObject{ { QStringLiteral("track"),
                                     QJsonObject{ { QStringLiteral("brick"), QStringLiteral("y1") } } } } } } } };
    track::CrewMember yan =
        edit::crewMember(QStringLiteral("yan"), QStringLiteral("Yan"), QStringLiteral("yardmaster"));
    yan.places = QStringList{ QStringLiteral("yard") };
    apply(m, edit::newSession(m, QStringLiteral("S"), 1000, nullptr, QStringLiteral("os-1")));
    apply(m, edit::setSession(m, QStringLiteral("os-1"),
                              { { QStringLiteral("crew"), edit::crewJson({ yan }) } }));
    apply(m, edit::startSession(m, QStringLiteral("os-1"), QStringLiteral("u1"), QStringLiteral("L1"), 2000).ops);

    const auto reach = edit::sessionState(m, QStringLiteral("yan"), QStringLiteral("L1"), false).reach;
    EXPECT_EQ(reach.bricks, (QSet<QString>{ QStringLiteral("y1"), QStringLiteral("y2"), QStringLiteral("y3"),
                                            QStringLiteral("SW") }));
    EXPECT_TRUE(track::mayFlip(reach, QStringLiteral("SW/0")));
    EXPECT_FALSE(track::mayFlip(reach, QStringLiteral("m1/0")));
    EXPECT_TRUE(edit::sessionState(m, QStringLiteral("u1"), QStringLiteral("L1"), false).reach.all);
}

namespace {

QJsonObject pastSession(const QString& id, const QString& name) {
    return { { QStringLiteral("id"), id }, { QStringLiteral("name"), name }, { QStringLiteral("status"), QStringLiteral("ended") } };
}

void logMoves(core::Map& m, const QString& session, int n) {
    for (int i = 0; i < n; ++i)
        m.sidecar.opsLog.append(QJsonObject{ { QStringLiteral("id"), QStringLiteral("log-%1-%2").arg(session).arg(i) },
                                             { QStringLiteral("session"), session },
                                             { QStringLiteral("kind"), QStringLiteral("move") } });
}

} // namespace

// A past session goes with all of its log, and so does what was left of one
// that is gone already; the cars and jobs stay.
TEST(OpsSessionCommands, APastSessionIsDeletedWithItsLog) {
    core::Map m = layout();
    m.sidecar.opsSessions = QJsonArray{ pastSession(QStringLiteral("s1"), QStringLiteral("Session 1 — Nov 1")),
                              pastSession(QStringLiteral("s2"), QStringLiteral("Session 2 — Nov 8")) };
    logMoves(m, QStringLiteral("s1"), 3);
    logMoves(m, QStringLiteral("s2"), 2);
    logMoves(m, QStringLiteral("long-gone"), 1);
    // (Not shown, nor counted.)
    EXPECT_EQ(edit::sessionState(m, edit::kLocalUser, {}, true).log.size(), 5u);
    const auto trains = m.sidecar.trains.size();
    EXPECT_TRUE(edit::deleteSession(m, QStringLiteral("s1")));
    EXPECT_EQ(onlySession(m), QStringLiteral("s2"));
    EXPECT_EQ(m.sidecar.opsSessions.size(), 1);
    ASSERT_EQ(m.sidecar.opsLog.size(), 2);
    for (const auto& e : m.sidecar.opsLog)
        EXPECT_EQ(e.toObject().value(QLatin1String("session")).toString(), QStringLiteral("s2"));
    EXPECT_EQ(m.sidecar.trains.size(), trains);
    EXPECT_EQ(m.sidecar.opsJobs.size(), 1);
    // The next one has a number of its own, though one is gone.
    EXPECT_EQ(edit::nextSessionNumber(m), 3);
    // Gone already: fine.
    EXPECT_TRUE(edit::deleteSession(m, QStringLiteral("s1")));
    EXPECT_EQ(m.sidecar.opsLog.size(), 2);
}

TEST(OpsSessionCommands, NoSessionIsDeletedWhileOneRunsOrIsPausedNorOneThatIsntOver) {
    core::Map m = layout();
    m.sidecar.opsSessions = QJsonArray{ pastSession(QStringLiteral("s1"), QStringLiteral("Session 1")) };
    logMoves(m, QStringLiteral("s1"), 1);
    apply(m, edit::newSession(m, QStringLiteral("Session 2"), 1000, nullptr, QStringLiteral("s2")));
    EXPECT_FALSE(edit::deleteSession(m, QStringLiteral("s2")));
    apply(m, edit::startSession(m, QStringLiteral("s2"), edit::kLocalUser, {}, 2000).ops);
    EXPECT_FALSE(edit::deleteSession(m, QStringLiteral("s1")));
    EXPECT_FALSE(edit::deleteSession(m, QStringLiteral("s2")));
    apply(m, edit::pauseSession(m, QStringLiteral("s2"), edit::kLocalUser, 3000));
    EXPECT_FALSE(edit::deleteSession(m, QStringLiteral("s1")));
    EXPECT_FALSE(edit::deleteSession(m, QStringLiteral("s2")));
    EXPECT_EQ(m.sidecar.opsSessions.size(), 2);
    EXPECT_EQ(m.sidecar.opsLog.size(), 2);
}

TEST(OpsSessionCommands, AFullLogSaysWhatToDoAndDeletingAPastSessionMakesRoom) {
    core::Map m = layout();
    m.sidecar.opsSessions = QJsonArray{ pastSession(QStringLiteral("s1"), QStringLiteral("Session 1")),
                              pastSession(QStringLiteral("s2"), QStringLiteral("Session 2")) };
    logMoves(m, QStringLiteral("s1"), 12000);
    logMoves(m, QStringLiteral("s2"), 8000);
    apply(m, edit::newSession(m, QStringLiteral("Session 3"), 1000, nullptr, QStringLiteral("s3")));
    EXPECT_TRUE(edit::logIsFull(edit::sessionState(m, edit::kLocalUser, {}, true)));
    const auto full = edit::startSession(m, QStringLiteral("s3"), edit::kLocalUser, {}, 2000);
    EXPECT_TRUE(full.ops.isEmpty());
    EXPECT_TRUE(full.why.contains(QStringLiteral("Delete a past session, under Past sessions")));
    EXPECT_TRUE(edit::deleteSession(m, QStringLiteral("s1")));
    const auto step = edit::startSession(m, QStringLiteral("s3"), edit::kLocalUser, {}, 3000);
    EXPECT_TRUE(step.why.isEmpty());
    EXPECT_FALSE(step.ops.isEmpty());
}
