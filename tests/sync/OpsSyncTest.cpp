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

#include <QJsonObject>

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
