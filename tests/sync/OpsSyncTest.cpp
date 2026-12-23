// Operating sessions over the live connection (Live Ops design 4.3; the
// server's ws/opsGuard.ts): while a session runs only the ops records go,
// a record or a field at a time, never the sheets; a log entry someone else
// wrote is never taken away; a viewer in the crew sends with the client id
// its presence holds; and the server's 1008 "ops_refused" loads the layout
// again instead of ending it.

#include "FakeSyncServer.h"
#include "SyncSession.h"
#include "UpdateGuard.h"

#include "edit/OpsCommands.h"
#include "edit/OpsSessionCommands.h"

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QWebSocketProtocol>

#include <functional>

using namespace bld;
using namespace bld::synctest;
using Status = sync::SyncClient::Status;

namespace {

void runSession(FakeServer& server) {
    server.remoteEdit([](core::Map& m) {
        m.sidecar.switchStates.insert(QStringLiteral("9/0"), 1);
        m.sidecar.opsSessions.append(QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-1") },
                                                  { QStringLiteral("name"), QStringLiteral("Session 1") },
                                                  { QStringLiteral("status"), QStringLiteral("running") },
                                                  { QStringLiteral("host"), QStringLiteral("u1") },
                                                  { QStringLiteral("layout"), QStringLiteral("L1") },
                                                  { QStringLiteral("crew"), QJsonArray() } });
    });
}

QJsonObject metaOf(const sync::SyncDoc& d) {
    return d.toJson().value(QLatin1String("meta")).toObject();
}

} // namespace

TEST(OpsSync, WhileASessionRunsOnlyCarsSwitchesAndTheLogGo) {
    FakeServer server;
    runSession(server);
    sync::SyncSession session;
    int locked = 0;
    QObject::connect(&session, &sync::SyncSession::opsLockedEdit, [&] { ++locked; });
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced && session.sessionRuns(); }));
    EXPECT_FALSE(session.canUndo());
    const QRectF area = firstBrickArea(server.doc);

    // A flip, its log entry, and a part moved (which the lock puts back).
    auto map = session.currentMap();
    map->sidecar.switchStates.insert(QStringLiteral("9/0"), 2);
    edit::OpsChange log;
    edit::addLog(log, edit::logEntry(QStringLiteral("os-1"), QStringLiteral("u1"), QStringLiteral("switch"),
                                     QStringLiteral("9/0"), 1, 2, {}, 1000));
    edit::OpsCommand(*map, log, QString()).redo();
    firstBrick(*map).displayArea.translate(8, 0);
    const int sent = server.updatesReceived;
    session.localEdit(*map);
    ASSERT_TRUE(
        waitFor([&] { return metaOf(server.doc).value(QLatin1String("opsLog")).toObject().size() == 1; }));
    EXPECT_EQ(metaOf(server.doc)
                  .value(QLatin1String("switchStates"))
                  .toObject()
                  .value(QLatin1String("9/0"))
                  .toInt(),
              2);
    EXPECT_EQ(firstBrickArea(server.doc), area); // the sheets are locked
    ASSERT_TRUE(waitFor([&] { return locked == 1; }));
    EXPECT_EQ(firstBrick(*session.currentMap()).displayArea, area);
    EXPECT_EQ(server.updatesReceived, sent + 1);

    // Only the field that changed: the entry, never written again.
    const QByteArray sv = server.doc.stateVector();
    auto again = session.currentMap();
    again->sidecar.switchStates.insert(QStringLiteral("9/0"), 1);
    session.localEdit(*again);
    ASSERT_TRUE(waitFor([&] {
        return metaOf(server.doc)
                   .value(QLatin1String("switchStates"))
                   .toObject()
                   .value(QLatin1String("9/0"))
                   .toInt()
               == 1;
    }));
    sync::SyncDoc probe;
    probe.applyUpdate(server.doc.diffSince(sv));
    const QJsonObject wrote = metaOf(probe);
    EXPECT_FALSE(wrote.contains(QLatin1String("opsLog")));
}

TEST(OpsSync, ALogEntrySomeoneElseWroteIsNeverTakenAway) {
    FakeServer server;
    runSession(server);
    sync::SyncSession session;
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced && session.sessionRuns(); }));
    auto stale = session.currentMap(); // before their entry arrives
    server.remoteEdit([](core::Map& m) {
        edit::OpsChange log;
        edit::addLog(log, edit::logEntry(QStringLiteral("os-1"), QStringLiteral("u2"), QStringLiteral("move"),
                                         QStringLiteral("cut"), {}, {}, {}, 1000));
        edit::OpsCommand(m, log, QString()).redo();
    });
    ASSERT_TRUE(waitFor([&] { return session.currentMap()->sidecar.opsLog.size() == 1; }));
    // Our change from the older copy: theirs stays, on the server and here.
    stale->sidecar.switchStates.insert(QStringLiteral("9/0"), 2);
    session.localEdit(*stale);
    ASSERT_TRUE(waitFor([&] {
        return metaOf(server.doc)
                   .value(QLatin1String("switchStates"))
                   .toObject()
                   .value(QLatin1String("9/0"))
                   .toInt()
               == 2;
    }));
    EXPECT_EQ(metaOf(server.doc).value(QLatin1String("opsLog")).toObject().size(), 1);

    // The whole-layout writer (no session running) keeps it too.
    sync::SyncDoc doc;
    doc.applyUpdate(server.doc.encodeState());
    auto older = sync::mapFromDocJson(doc.toJson());
    older->sidecar.opsLog = QJsonArray();
    doc.writeMap(*older);
    EXPECT_EQ(metaOf(doc).value(QLatin1String("opsLog")).toObject().size(), 1);
}

TEST(OpsSync, AViewerInTheCrewSendsUnderItsPresenceAndOthersDont) {
    FakeServer server;
    runSession(server);
    sync::SyncSession viewer;
    viewer.open(server.url(), {}, true);
    viewer.setPresence(QJsonObject{
        { QStringLiteral("user"), QJsonObject{ { QStringLiteral("name"), QStringLiteral("Bea") } } } });
    ASSERT_TRUE(waitFor([&] { return viewer.status() == Status::Synced && viewer.sessionRuns(); }));
    ASSERT_TRUE(waitFor([&] { return server.presence.contains(viewer.clientId()); }));

    // Not in the crew: nothing goes.
    auto map = viewer.currentMap();
    map->sidecar.switchStates.insert(QStringLiteral("9/0"), 2);
    const int before = server.updatesReceived;
    viewer.localEdit(*map);
    waitFor([] { return false; }, 200);
    EXPECT_EQ(server.updatesReceived, before);

    // In it: the flip goes, written by the client id its presence holds.
    viewer.setOpsCrew(true);
    const QByteArray sv = server.doc.stateVector();
    viewer.localEdit(*map);
    ASSERT_TRUE(waitFor([&] {
        return metaOf(server.doc)
                   .value(QLatin1String("switchStates"))
                   .toObject()
                   .value(QLatin1String("9/0"))
                   .toInt()
               == 2;
    }));
    QHash<quint64, quint64> was, now;
    ASSERT_TRUE(sync::guard::checkStateVector(sv, &was).isEmpty());
    ASSERT_TRUE(sync::guard::checkStateVector(server.doc.stateVector(), &now).isEmpty());
    EXPECT_FALSE(was.contains(viewer.clientId()));
    EXPECT_TRUE(now.contains(viewer.clientId()));
    for (auto it = now.begin(); it != now.end(); ++it)
        if (it.key() != viewer.clientId()) { EXPECT_EQ(was.value(it.key()), it.value()); }
}

TEST(OpsSync, AnOpsRefusalLoadsTheLayoutAgainInsteadOfEndingIt) {
    FakeServer server;
    runSession(server);
    sync::SyncSession session;
    session.client().setReconnectDelays(std::chrono::milliseconds(50), std::chrono::milliseconds(200));
    int refused = 0, ended = 0;
    QObject::connect(&session, &sync::SyncSession::opsRefused, [&] { ++refused; });
    QObject::connect(&session, &sync::SyncSession::ended, [&] { ++ended; });
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced; }));
    const quint32 was = session.clientId();
    const std::size_t connections = server.authHeaders.size();
    server.dropAll(1008, QStringLiteral("ops_refused"));
    ASSERT_TRUE(waitFor([&] { return refused == 1; }));
    ASSERT_TRUE(waitFor(
        [&] { return session.status() == Status::Synced && server.authHeaders.size() > connections; }));
    EXPECT_EQ(ended, 0);
    EXPECT_NE(session.clientId(), was); // a client id the server hasn't seen
    EXPECT_TRUE(session.sessionRuns());
}

// Undo while a session runs (the web's sessions.test.tsx): what was done in
// it goes back, logged as another move, and nothing leaves the log. Steps
// from before it wait until it is over, and the session is never undone.
TEST(OpsSync, UndoInASessionPutsItBackAndLogsIt) {
    FakeServer server;
    sync::SyncSession session;
    session.setOpsUser(QStringLiteral("u1"));
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced; }));
    const QRectF area = firstBrickArea(server.doc);
    const auto edit = [&](const std::function<void(core::Map&)>& f) {
        auto map = session.currentMap();
        f(*map);
        session.localEdit(*map);
    };
    const auto apply = [](core::Map& m, const edit::OpsChange& c) { edit::OpsCommand(m, c, QString()).redo(); };
    // A part moved, a session set up and started.
    edit([](core::Map& m) { firstBrick(m).displayArea.translate(8, 0); });
    const QRectF moved = firstBrick(*session.currentMap()).displayArea;
    edit([&](core::Map& m) { apply(m, edit::newSession(m, QStringLiteral("Session 1"), 1000, nullptr, QStringLiteral("os-1"))); });
    EXPECT_TRUE(session.canUndo());
    edit([&](core::Map& m) { apply(m, edit::startSession(m, QStringLiteral("os-1"), QStringLiteral("u1"), QStringLiteral("L1"), 2000).ops); });
    ASSERT_TRUE(session.sessionRuns());
    EXPECT_FALSE(session.canUndo());
    EXPECT_FALSE(session.undo());

    // A switch flipped, and its entry.
    edit([&](core::Map& m) {
        m.sidecar.switchStates.insert(QStringLiteral("9/0"), 1);
        edit::OpsChange log;
        edit::addLog(log, edit::logEntry(QStringLiteral("os-1"), QStringLiteral("u1"), QStringLiteral("switch"), QStringLiteral("9/0"),
                                         QJsonValue(QJsonValue::Null), 1, {}, 3000));
        apply(m, log);
    });
    ASSERT_TRUE(session.canUndo());
    const QJsonArray logged = session.currentMap()->sidecar.opsLog;
    ASSERT_EQ(logged.size(), 1);
    ASSERT_TRUE(session.undo());
    {
        const auto now = session.currentMap();
        EXPECT_TRUE(now->sidecar.switchStates.isEmpty());
        ASSERT_EQ(now->sidecar.opsLog.size(), 2);
        EXPECT_TRUE(now->sidecar.opsLog.contains(logged.at(0)));
    }
    EXPECT_FALSE(session.canUndo());
    ASSERT_TRUE(session.canRedo());
    ASSERT_TRUE(session.redo());
    EXPECT_EQ(session.currentMap()->sidecar.switchStates.value(QStringLiteral("9/0")), 1);
    EXPECT_EQ(session.currentMap()->sidecar.opsLog.size(), 3);
    ASSERT_TRUE(waitFor([&] { return metaOf(server.doc).value(QLatin1String("opsLog")).toObject().size() == 3; }));

    // Over: the flip, then the part; never the session.
    edit([&](core::Map& m) { apply(m, edit::endSession(m, QStringLiteral("os-1"), QStringLiteral("u1"), false, 9000).ops); });
    ASSERT_FALSE(session.sessionRuns());
    ASSERT_TRUE(session.undo());
    EXPECT_TRUE(session.currentMap()->sidecar.switchStates.isEmpty());
    EXPECT_EQ(firstBrick(*session.currentMap()).displayArea, moved);
    ASSERT_TRUE(session.undo());
    EXPECT_EQ(firstBrick(*session.currentMap()).displayArea, area);
    EXPECT_FALSE(session.canUndo());
    ASSERT_EQ(session.currentMap()->sidecar.opsSessions.size(), 1);
    EXPECT_EQ(session.currentMap()->sidecar.opsSessions.at(0).toObject().value(QStringLiteral("status")).toString(), QStringLiteral("ended"));
    EXPECT_EQ(session.currentMap()->sidecar.opsLog.size(), 4);
    // And forward again, in the same order.
    ASSERT_TRUE(session.redo());
    EXPECT_EQ(firstBrick(*session.currentMap()).displayArea, moved);
    ASSERT_TRUE(session.redo());
    EXPECT_EQ(session.currentMap()->sidecar.switchStates.value(QStringLiteral("9/0")), 1);
    EXPECT_FALSE(session.canRedo());
}

// Someone else set the switch since: there is nothing to put back.
TEST(OpsSync, UndoInASessionLeavesWhatSomeoneElseChangedSince) {
    FakeServer server;
    runSession(server);
    sync::SyncSession session;
    session.setOpsUser(QStringLiteral("u1"));
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced && session.sessionRuns(); }));
    auto map = session.currentMap();
    map->sidecar.switchStates.insert(QStringLiteral("9/0"), 2);
    session.localEdit(*map);
    ASSERT_TRUE(session.canUndo());
    ASSERT_TRUE(waitFor([&] { return sync::mapFromDocJson(server.doc.toJson())->sidecar.switchStates.value(QStringLiteral("9/0")) == 2; }));
    server.remoteEdit([](core::Map& m) { m.sidecar.switchStates.insert(QStringLiteral("9/0"), 3); });
    ASSERT_TRUE(waitFor([&] { return session.currentMap()->sidecar.switchStates.value(QStringLiteral("9/0")) == 3; }));
    EXPECT_FALSE(session.undo());
    EXPECT_EQ(session.currentMap()->sidecar.switchStates.value(QStringLiteral("9/0")), 3);
    EXPECT_FALSE(session.canUndo());
}

// Changes made offline to a layout where a session was started meanwhile:
// none is sent (the server would refuse them, and they would be lost); they
// are kept for saving, and it is known that the session is why.
TEST(OpsSync, OfflineChangesAreKeptWhenASessionRunsNow) {
    FakeServer server;
    sync::SyncSession session;
    session.client().setReconnectDelays(std::chrono::milliseconds(50), std::chrono::milliseconds(200));
    int notTaken = 0;
    QObject::connect(&session, &sync::SyncSession::editsNotTaken, [&] { ++notTaken; });
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced; }));
    const QRectF area = firstBrickArea(server.doc);
    server.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
    ASSERT_TRUE(waitFor([&] { return session.status() != Status::Synced; }));
    auto map = session.currentMap();
    firstBrick(*map).displayArea.translate(0, 8);
    const QRectF mine = firstBrick(*map).displayArea;
    session.localEdit(*map);
    ASSERT_TRUE(session.offlineEdits());
    runSession(server);
    ASSERT_TRUE(waitFor([&] { return notTaken == 1; }));
    EXPECT_TRUE(session.sessionRuns());
    EXPECT_FALSE(session.offlineEdits());
    EXPECT_TRUE(session.notTakenForSession());
    ASSERT_TRUE(session.notTaken());
    EXPECT_EQ(firstBrick(*sync::merge::mapOf(*session.notTaken())).displayArea, mine);
    EXPECT_EQ(firstBrickArea(server.doc), area);
    EXPECT_EQ(firstBrick(*session.editorMap()).displayArea, area);
}

namespace {

// Two past sessions, `n` moves logged in the first, one in the second, and
// one left of a session that is gone.
void pastSessions(FakeServer& server, int n) {
    server.remoteEdit([n](core::Map& m) {
        for (const char* id : { "os-1", "os-2" })
            m.sidecar.opsSessions.append(QJsonObject{ { QStringLiteral("id"), QLatin1String(id) },
                                                      { QStringLiteral("name"), QLatin1String(id) },
                                                      { QStringLiteral("status"), QStringLiteral("ended") } });
        const auto entry = [&m](const QString& id, const QString& of) {
            m.sidecar.opsLog.append(QJsonObject{ { QStringLiteral("id"), id },
                                                 { QStringLiteral("session"), of },
                                                 { QStringLiteral("at"), 1 },
                                                 { QStringLiteral("by"), QStringLiteral("u1") },
                                                 { QStringLiteral("kind"), QStringLiteral("move") },
                                                 { QStringLiteral("what"), QStringLiteral("cut") } });
        };
        for (int i = 0; i < n; ++i) entry(QStringLiteral("log-a%1").arg(i), QStringLiteral("os-1"));
        entry(QStringLiteral("log-b"), QStringLiteral("os-2"));
        entry(QStringLiteral("log-c"), QStringLiteral("long-gone"));
    });
}

QStringList keysOf(const sync::SyncDoc& d, const char* list) {
    return metaOf(d).value(QLatin1String(list)).toObject().keys();
}

} // namespace

// A past session deleted: it and its log go for everyone, in one message
// that stays small however long the log, and it is no undo step.
TEST(OpsSync, APastSessionIsDeletedWithItsLogForEveryone) {
    FakeServer server;
    pastSessions(server, 20000);
    sync::SyncSession session, other;
    session.open(server.url(), {}, false);
    other.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced && other.status() == Status::Synced; }, 60000));
    // Something done before it, to undo after.
    auto map = session.currentMap();
    map->sidecar.switchStates.insert(QStringLiteral("9/0"), 2);
    session.localEdit(*map);
    ASSERT_TRUE(session.canUndo());
    ASSERT_TRUE(waitFor([&] { return metaOf(server.doc).value(QLatin1String("switchStates")).toObject().value(QLatin1String("9/0")).toInt() == 2; }, 60000));
    const int sent = server.updatesReceived;
    int changed = 0;
    QObject::connect(&session, &sync::SyncSession::mapChanged, [&] { ++changed; });
    const QByteArray sv = server.doc.stateVector();
    EXPECT_EQ(session.deletePastSession(QStringLiteral("os-1")), sync::SyncSession::SessionDelete::Done);
    EXPECT_EQ(changed, 1);
    EXPECT_EQ(session.currentMap()->sidecar.opsLog.size(), 1);
    ASSERT_TRUE(waitFor([&] { return keysOf(server.doc, "opsSessions") == QStringList{ QStringLiteral("os-2") }; }, 60000));
    EXPECT_EQ(server.updatesReceived, sent + 1);
    EXPECT_EQ(keysOf(server.doc, "opsLog"), QStringList{ QStringLiteral("log-b") });
    EXPECT_LT(server.doc.diffSince(sv).size(), 64 * 1024);
    ASSERT_TRUE(waitFor([&] { return other.currentMap()->sidecar.opsSessions.size() == 1; }, 60000));
    // The other one deletes it too: gone already, nothing sent.
    EXPECT_EQ(other.deletePastSession(QStringLiteral("os-1")), sync::SyncSession::SessionDelete::Done);
    EXPECT_EQ(server.updatesReceived, sent + 1);
    // Undo takes back what was done before, not the deletion.
    EXPECT_TRUE(session.undo());
    EXPECT_FALSE(session.currentMap()->sidecar.switchStates.contains(QStringLiteral("9/0")));
    while (session.canUndo() && session.undo()) {}
    EXPECT_EQ(keysOf(server.doc, "opsSessions"), QStringList{ QStringLiteral("os-2") });
    EXPECT_EQ(session.currentMap()->sidecar.opsSessions.size(), 1);
}

TEST(OpsSync, NoSessionIsDeletedWhileOneRunsOrOutOfStep) {
    FakeServer server;
    pastSessions(server, 1);
    sync::SyncSession session;
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced; }));
    server.remoteEdit([](core::Map& m) {
        m.sidecar.opsSessions.append(QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-3") },
                                                  { QStringLiteral("status"), QStringLiteral("paused") } });
    });
    ASSERT_TRUE(waitFor([&] { return session.currentMap()->sidecar.opsSessions.size() == 3; }));
    EXPECT_EQ(session.deletePastSession(QStringLiteral("os-1")), sync::SyncSession::SessionDelete::NotNow);
    EXPECT_EQ(session.deletePastSession(QStringLiteral("os-3")), sync::SyncSession::SessionDelete::NotNow);
    server.dropAll(1012);
    ASSERT_TRUE(waitFor([&] { return session.status() != Status::Synced; }));
    EXPECT_EQ(session.deletePastSession(QStringLiteral("os-1")), sync::SyncSession::SessionDelete::NotConnected);
    EXPECT_EQ(keysOf(server.doc, "opsSessions").size(), 3);
}

// Someone deletes a past session while this computer is offline with a copy
// that still has it: it is gone here too, and what was changed offline goes in.
TEST(OpsSync, ASessionDeletedWhileOfflineIsGoneHereToo) {
    FakeServer server;
    pastSessions(server, 3);
    sync::SyncSession session;
    session.open(server.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced; }));
    server.dropAll(1012);
    ASSERT_TRUE(waitFor([&] { return session.status() != Status::Synced; }));
    auto map = session.currentMap();
    map->sidecar.switchStates.insert(QStringLiteral("9/0"), 2);
    session.localEdit(*map);
    server.doc.deleteSession(QStringLiteral("os-1"));
    ASSERT_TRUE(waitFor([&] { return session.status() == Status::Synced && !session.offlineEdits(); }, 30000));
    ASSERT_TRUE(waitFor([&] { return metaOf(server.doc).value(QLatin1String("switchStates")).toObject().value(QLatin1String("9/0")).toInt() == 2; }));
    EXPECT_EQ(keysOf(server.doc, "opsSessions"), QStringList{ QStringLiteral("os-2") });
    EXPECT_EQ(keysOf(server.doc, "opsLog"), QStringList{ QStringLiteral("log-b") });
    EXPECT_EQ(session.currentMap()->sidecar.opsSessions.size(), 1);
}
