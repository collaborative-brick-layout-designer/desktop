// SyncClient against an in-process server speaking the collaborative
// server's y-websocket protocol with its own SyncDoc (sync phase P3c):
// first sync, local and remote edits, offline edits delivered on
// reconnect, and sessions the server ends for good.

#include "Compat.h"
#include "FakeSyncServer.h"
#include "ServerApi.h"
#include "ServerRefusal.h"
#include "SyncClient.h"

#include <gtest/gtest.h>

#include <QElapsedTimer>
#include <QFile>
#include <QTcpServer>
#include <QTcpSocket>

using namespace bld;
using namespace bld::synctest;
using namespace std::chrono_literals;

TEST(SyncClient, SyncsBothWaysOverTheServerProtocol) {
    FakeServer server;
    sync::SyncDoc local;
    sync::SyncClient client(local);
    int remoteChanges = 0;
    QObject::connect(&client, &sync::SyncClient::remoteChange, [&] { ++remoteChanges; });
    client.open(server.url(), QStringLiteral("bld_pat_test"));

    // First sync: an empty desktop doc receives the whole layout.
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    EXPECT_EQ(local.toJson(), server.doc.toJson());
    EXPECT_GT(remoteChanges, 0);
    ASSERT_EQ(server.authHeaders.size(), 1u);
    EXPECT_EQ(server.authHeaders[0], QStringLiteral("Bearer bld_pat_test"));
    EXPECT_EQ(server.userAgents[0].toUtf8(), sync::userAgent());

    // A desktop edit reaches the server.
    auto map = sync::mapFromDocJson(local.toJson());
    firstBrick(*map).displayArea.translate(24, 0);
    client.sendLocal(local.writeMap(*map));
    ASSERT_TRUE(waitFor([&] { return firstBrickArea(server.doc) == firstBrick(*map).displayArea; }));

    // Someone else's edit reaches the desktop.
    const int before = remoteChanges;
    server.remoteEdit([](core::Map& m) { firstBrick(m).orientation = 45.0f; });
    ASSERT_TRUE(waitFor([&] { return remoteChanges > before; }));
    EXPECT_EQ(firstBrick(*sync::mapFromDocJson(local.toJson())).orientation, 45.0f);
}

TEST(SyncClient, EditsMadeWhileOfflineArriveOnReconnect) {
    FakeServer server;
    sync::SyncDoc local;
    sync::SyncClient client(local);
    client.setReconnectDelays(50ms, 200ms);
    client.open(server.url(), {});
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));

    server.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
    ASSERT_TRUE(waitFor([&] { return client.status() != sync::SyncClient::Status::Synced; }));
    // Edited while the connection is down: nothing can be sent now.
    auto map = sync::mapFromDocJson(local.toJson());
    firstBrick(*map).displayArea.translate(0, 40);
    client.sendLocal(local.writeMap(*map));
    // The retry reconnects, and the handshake delivers the offline edit.
    ASSERT_TRUE(waitFor([&] { return firstBrickArea(server.doc) == firstBrick(*map).displayArea; }));
    // The server may get our answer before we get its: Synced follows shortly.
    EXPECT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    EXPECT_EQ(server.authHeaders.size(), 2u);
}

TEST(SyncClient, StopsWhenTheServerEndsTheSession) {
    // As ints: 4404 is outside CloseCode's named values (UBSan flags a load of it).
    for (const int code : { static_cast<int>(QWebSocketProtocol::CloseCodePolicyViolated), 4404 }) {
        FakeServer server;
        sync::SyncDoc local;
        sync::SyncClient client(local);
        client.setReconnectDelays(20ms, 20ms);
        int finalCode = 0;
        QObject::connect(&client, &sync::SyncClient::closedForGood, [&](int c, const QString&) { finalCode = c; });
        client.open(server.url(), {});
        ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
        server.dropAll(code, QStringLiteral("access_revoked"));
        ASSERT_TRUE(waitFor([&] { return finalCode != 0; }));
        EXPECT_EQ(finalCode, code);
        EXPECT_EQ(client.status(), sync::SyncClient::Status::Offline);
        // No retry follows.
        waitFor([] { return false; }, 200);
        EXPECT_EQ(server.authHeaders.size(), 1u);
    }
}

// The server's limit on people in one layout: stop (retrying is refused
// again) and say why; other 4429s (too many tabs) still retry.
TEST(SyncClient, StopsAtTheLiveEditorLimit) {
    FakeServer server;
    sync::SyncDoc local;
    sync::SyncClient client(local);
    client.setReconnectDelays(20ms, 20ms);
    int finalCode = 0;
    QString finalReason;
    QObject::connect(&client, &sync::SyncClient::closedForGood, [&](int c, const QString& r) {
        finalCode = c;
        finalReason = r;
    });
    client.open(server.url(), {});
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    server.dropAll(4429, QStringLiteral("limit_reached"));
    ASSERT_TRUE(waitFor([&] { return finalCode != 0; }));
    EXPECT_EQ(finalCode, 4429);
    EXPECT_EQ(finalReason, QStringLiteral("limit_reached"));
    waitFor([] { return false; }, 200);
    EXPECT_EQ(server.authHeaders.size(), 1u);
}

namespace {
// 4 billion clients in 8 bytes (y-crdt issue 675): refused by UpdateGuard.
const QByteArray kUnreadable("\xff\xff\xff\xff\x0f\x00\x00\x00", 8);
}  // namespace

// An update that can't be read changes nothing; the client asks once for
// the whole layout again, and carries on.
TEST(SyncClient, AnUnreadableUpdateAsksForTheWholeLayoutAgain) {
    FakeServer server;
    sync::SyncDoc local;
    sync::SyncClient client(local);
    int closed = 0;
    QObject::connect(&client, &sync::SyncClient::closedForGood, [&] { ++closed; });
    client.open(server.url(), {});
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    const QJsonObject before = local.toJson();
    const size_t step1s = server.step1s.size();

    server.sendRaw(protocol::encode(Kind::Update, kUnreadable));
    ASSERT_TRUE(waitFor([&] { return server.step1s.size() > step1s; }));
    EXPECT_EQ(server.step1s.back(), QByteArray(1, '\0'));  // "send me everything"
    waitFor([] { return false; }, 100);
    EXPECT_EQ(local.toJson(), before);
    EXPECT_EQ(client.status(), sync::SyncClient::Status::Synced);
    EXPECT_EQ(closed, 0);

    // Still live: the next change arrives, and a later bad one asks again.
    server.remoteEdit([](core::Map& m) { firstBrick(m).orientation = 30.0f; });
    ASSERT_TRUE(waitFor([&] { return firstBrick(*sync::mapFromDocJson(local.toJson())).orientation == 30.0f; }));
    server.sendRaw(protocol::encode(Kind::Update, kUnreadable));
    ASSERT_TRUE(waitFor([&] { return server.step1s.size() > step1s + 1; }));
    EXPECT_EQ(closed, 0);
}

// When the whole layout can't be read either, the session ends and says why.
TEST(SyncClient, EndsTheSessionWhenTheResyncCantBeReadEither) {
    FakeServer server;
    sync::SyncDoc local;
    sync::SyncClient client(local);
    client.setReconnectDelays(20ms, 20ms);
    int finalCode = 0;
    QString finalReason;
    QObject::connect(&client, &sync::SyncClient::closedForGood, [&](int c, const QString& r) {
        finalCode = c;
        finalReason = r;
    });
    client.open(server.url(), {});
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    const QJsonObject before = local.toJson();

    server.step2Override = kUnreadable;
    server.sendRaw(protocol::encode(Kind::Update, kUnreadable));
    ASSERT_TRUE(waitFor([&] { return finalCode != 0; }));
    EXPECT_EQ(finalCode, sync::kUnreadableUpdateCode);
    EXPECT_EQ(finalReason, QStringLiteral("unreadable_update"));
    EXPECT_TRUE(sync::isKnownLiveClose(finalCode, finalReason));
    EXPECT_EQ(client.status(), sync::SyncClient::Status::Offline);
    EXPECT_EQ(local.toJson(), before);
    // No retry follows.
    waitFor([] { return false; }, 200);
    EXPECT_EQ(server.authHeaders.size(), 1u);
}

// Bytes yrs can't take (a clock past UpdateGuard's kMaxClock) in each
// message from the server: an update is dropped and the layout asked for
// again, a state vector is answered with everything, and a resync that
// holds them ends the session with the reason, the layout as it was.
TEST(SyncClient, RejectsMalformedDocumentsWithoutCrashing) {
    const auto fixture = [](const char* name) {
        QFile f(QStringLiteral(BLD_SOURCE_DIR "/fixtures/fuzz-regressions/") + QLatin1String(name));
        return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
    };
    const QByteArray update = fixture("ydoc-clock-past-the-limit.bin");
    const QByteArray resync = fixture("ydoc-clock-past-the-limit-after-a-gap.bin");
    ASSERT_FALSE(update.isEmpty());
    ASSERT_FALSE(resync.isEmpty());

    FakeServer server;
    sync::SyncDoc local;
    sync::SyncClient client(local);
    client.setReconnectDelays(20ms, 20ms);
    int finalCode = 0;
    QString finalReason;
    QObject::connect(&client, &sync::SyncClient::closedForGood, [&](int c, const QString& r) {
        finalCode = c;
        finalReason = r;
    });
    client.open(server.url(), {});
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    const QJsonObject before = local.toJson();

    const size_t step1s = server.step1s.size();
    server.sendRaw(protocol::encode(Kind::Update, update));
    ASSERT_TRUE(waitFor([&] { return server.step1s.size() > step1s; }));
    EXPECT_EQ(server.step1s.back(), QByteArray(1, '\0'));
    waitFor([] { return false; }, 100);
    EXPECT_EQ(local.toJson(), before);
    EXPECT_EQ(client.status(), sync::SyncClient::Status::Synced);

    // Sync step 1 with a clock past the limit: answered, still live.
    QByteArray sv("\x01\x07", 2);
    sv += QByteArray("\x80\x80\x80\x80\x08", 5); // 2^31
    server.sendRaw(protocol::encode(Kind::SyncStep1, sv));
    server.remoteEdit([](core::Map& m) { firstBrick(m).orientation = 30.0f; });
    ASSERT_TRUE(
        waitFor([&] { return firstBrick(*sync::mapFromDocJson(local.toJson())).orientation == 30.0f; }));
    EXPECT_EQ(finalCode, 0);
    const QJsonObject edited = local.toJson();

    server.step2Override = resync;
    server.sendRaw(protocol::encode(Kind::Update, update));
    ASSERT_TRUE(waitFor([&] { return finalCode != 0; }));
    EXPECT_EQ(finalCode, sync::kUnreadableUpdateCode);
    EXPECT_EQ(finalReason, QStringLiteral("unreadable_update"));
    EXPECT_TRUE(sync::isKnownLiveClose(finalCode, finalReason));
    EXPECT_EQ(local.toJson(), edited);
}

// A message over the size limit: Qt drops it unread and closes; the
// reconnect is the resync, and when its answer is over the limit too the
// session ends.
TEST(SyncClient, AMessageOverTheSizeLimitReconnectsThenEnds) {
    FakeServer server;
    sync::SyncDoc local;
    sync::SyncClient client(local);
    client.setReconnectDelays(20ms, 20ms);
    client.setMaxMessageSize(1024 * 1024);
    int finalCode = 0;
    QObject::connect(&client, &sync::SyncClient::closedForGood, [&](int c, const QString&) { finalCode = c; });
    client.open(server.url(), {});
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    const QByteArray huge = protocol::encode(Kind::Update, QByteArray(2 * 1024 * 1024, '\0'));

    server.sendRaw(huge);
    ASSERT_TRUE(waitFor([&] { return server.authHeaders.size() == 2 && client.status() == sync::SyncClient::Status::Synced; }));
    EXPECT_EQ(finalCode, 0);

    server.step2Override = QByteArray(2 * 1024 * 1024, '\0');
    server.sendRaw(huge);
    ASSERT_TRUE(waitFor([&] { return finalCode != 0; }));
    EXPECT_EQ(finalCode, sync::kUnreadableUpdateCode);
    EXPECT_EQ(server.authHeaders.size(), 3u);
}

namespace {
// A TCP link to `target` that can go dead: bytes stop flowing both ways and
// nothing closes, as when Wi-Fi drops or a laptop sleeps.
class DeadableLink : public QObject {
public:
    explicit DeadableLink(quint16 target) : target_(target) {
        server_.listen(QHostAddress::LocalHost, 0);
        connect(&server_, &QTcpServer::newConnection, this, [this] {
            QTcpSocket* in = server_.nextPendingConnection();
            auto* out = new QTcpSocket(in);
            out->connectToHost(QHostAddress::LocalHost, target_);
            connect(in, &QTcpSocket::readyRead, this, [this, in, out] {
                const QByteArray b = in->readAll();
                if (!dead) out->write(b);
            });
            connect(out, &QTcpSocket::readyRead, this, [this, in, out] {
                const QByteArray b = out->readAll();
                if (!dead) in->write(b);
                if (dieAfterUpgrade && b.contains("101")) dead = true;
            });
            connect(in, &QTcpSocket::disconnected, out, &QTcpSocket::disconnectFromHost);
            connect(out, &QTcpSocket::disconnected, in, &QTcpSocket::disconnectFromHost);
        });
    }
    QUrl url() const {
        return QUrl(QStringLiteral("ws://127.0.0.1:%1/ws/layout/L1").arg(server_.serverPort()));
    }
    bool dead = false;
    // Goes dead right after the server's answer to the upgrade.
    bool dieAfterUpgrade = false;

private:
    QTcpServer server_;
    quint16 target_;
};
} // namespace

// Full review area 4, Bug 13: a dead network used to leave the desktop
// saying "Connected" for as long as it lasted.
TEST(SyncClient, ADeadNetworkIsNoticedAndTheEditsArriveWhenItsBack) {
    FakeServer server;
    DeadableLink link(server.url().port());
    sync::SyncDoc local;
    sync::SyncClient client(local);
    client.setReconnectDelays(50ms, 100ms);
    // (A second for an answer: server and client share this thread, and a slow
    // machine can hold both up for longer than a few tenths.)
    client.setKeepAlive(100ms, 1000ms, 5min);
    client.open(link.url(), {});
    ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
    // Pings are answered: it stays connected.
    QElapsedTimer t;
    t.start();
    waitFor([&] { return t.elapsed() > 1500; }, 2000);
    EXPECT_EQ(client.status(), sync::SyncClient::Status::Synced);
    EXPECT_EQ(server.authHeaders.size(), 1u);

    link.dead = true;
    ASSERT_TRUE(waitFor([&] { return client.status() != sync::SyncClient::Status::Synced; }, 10000));
    // Edited meanwhile: an offline edit.
    auto map = sync::mapFromDocJson(local.toJson());
    firstBrick(*map).displayArea.translate(0, 40);
    client.sendLocal(local.writeMap(*map));

    link.dead = false;
    ASSERT_TRUE(waitFor([&] { return firstBrickArea(server.doc) == firstBrick(*map).displayArea; }));
    EXPECT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Synced; }));
}

// While the first copy of a big layout is still arriving (the answer to a
// ping waits behind it), a late answer doesn't start it over; past the
// first copy's longer wait it does.
TEST(SyncClient, TheFirstCopyMayTakeLongerThanAPing) {
    for (const bool longWait : { true, false }) {
        FakeServer server;
        DeadableLink link(server.url().port());
        link.dieAfterUpgrade = true;
        sync::SyncDoc local;
        sync::SyncClient client(local);
        client.setReconnectDelays(50ms, 100ms);
        client.setKeepAlive(100ms, 200ms, longWait ? 5min : 400ms);
        client.open(link.url(), {});
        ASSERT_TRUE(waitFor([&] { return client.status() == sync::SyncClient::Status::Syncing; }));
        int startedOver = 0;
        QObject::connect(&client, &sync::SyncClient::statusChanged, [&](sync::SyncClient::Status st) {
            if (st == sync::SyncClient::Status::Connecting) ++startedOver;
        });
        QElapsedTimer t;
        t.start();
        waitFor([&] { return t.elapsed() > 1200; }, 1500);
        if (longWait) {
            EXPECT_EQ(startedOver, 0);
            EXPECT_EQ(client.status(), sync::SyncClient::Status::Syncing);
        } else {
            EXPECT_GE(startedOver, 1);
        }
    }
}
