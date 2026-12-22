// ServerApi (sync phase P4) against a small scripted HTTP server: address
// rules, the version check, device sign-in with its polling rules
// (authorization_pending, slow_down, access_denied, expiry), and the
// layout list with the token in the Authorization header.

#include "LibraryApi.h"
#include "ServerApi.h"
#include "ServerRefusal.h"
#include "FakeHttp.h"
#include "saveload/VenueIO.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QHostAddress>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimeZone>

#include <deque>
#include <optional>
#include <functional>

using namespace bld::sync;
using bld::synctest::FakeHttp;

namespace {

bool waitFor(const std::function<bool()>& done, int ms = 5000) {
    QElapsedTimer t;
    t.start();
    while (!done()) {
        if (t.elapsed() > ms) return false;
        QCoreApplication::processEvents(QEventLoop::AllEvents, 10);
    }
    return true;
}

}  // namespace

TEST(ServerApi, AddressesNeedHttpsExceptOnThisMachine) {
    QString err;
    EXPECT_EQ(ServerApi::normalizeBase(QStringLiteral("layouts.example.org"), &err), QUrl(QStringLiteral("https://layouts.example.org")));
    EXPECT_EQ(ServerApi::normalizeBase(QStringLiteral(" https://x.org:8443/editor/1?a=b "), &err), QUrl(QStringLiteral("https://x.org:8443")));
    EXPECT_TRUE(ServerApi::normalizeBase(QStringLiteral("http://localhost:3000"), &err));
    EXPECT_TRUE(ServerApi::normalizeBase(QStringLiteral("http://127.0.0.1:3000"), &err));
    EXPECT_TRUE(ServerApi::normalizeBase(QStringLiteral("http://[::1]:3000"), &err));
    EXPECT_FALSE(ServerApi::normalizeBase(QStringLiteral("http://x.org"), &err));
    EXPECT_TRUE(err.contains(QStringLiteral("https://")));
    EXPECT_FALSE(ServerApi::normalizeBase(QStringLiteral("ftp://x.org"), &err));
    EXPECT_FALSE(ServerApi::normalizeBase(QString(), &err));

    ServerApi api;
    api.setBase(QUrl(QStringLiteral("https://x.org:8443")));
    EXPECT_EQ(api.layoutSocketUrl(QStringLiteral("abc-1")), QUrl(QStringLiteral("wss://x.org:8443/ws/layout/abc-1")));
    api.setBase(QUrl(QStringLiteral("http://localhost:3000")));
    EXPECT_EQ(api.layoutSocketUrl(QStringLiteral("abc-1")), QUrl(QStringLiteral("ws://localhost:3000/ws/layout/abc-1")));
}

// Links the server sends are opened in the browser only when they are web
// pages: https, or http on this machine, as for server addresses.
TEST(ServerApi, OnlyWebLinksFromTheServerAreKept) {
    EXPECT_EQ(ServerApi::webLink(QStringLiteral("https://x.org/device?c=1")), QUrl(QStringLiteral("https://x.org/device?c=1")));
    EXPECT_EQ(ServerApi::webLink(QStringLiteral("HTTPS://x.org/get")), QUrl(QStringLiteral("https://x.org/get")));
    EXPECT_TRUE(ServerApi::webLink(QStringLiteral("http://localhost:3000/device")).isValid());
    EXPECT_TRUE(ServerApi::webLink(QStringLiteral("http://127.0.0.1:3000/device")).isValid());
    for (const char* bad : { "http://x.org/device", "file:///etc/passwd", "file://server/share/x.exe", "smb://x.org/share",
                             "javascript:alert(1)", "ms-settings:", "x-custom://open", "/relative/path", "https://", "",
                             "data:text/html,hi" })
        EXPECT_FALSE(ServerApi::webLink(QString::fromUtf8(bad)).isValid()) << bad;

    // Where the server's answers carry links, the others are dropped.
    EXPECT_TRUE(readRefusal(426, R"({"error":"update_required","downloadUrl":"file:///x"})").downloadUrl.isEmpty());
    EXPECT_EQ(readRefusal(426, R"({"error":"update_required","downloadUrl":"https://x.org/get"})").downloadUrl,
              QStringLiteral("https://x.org/get"));
}

TEST(ServerApi, ChecksTheServerSpeaksOurProtocolAndSchema) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    std::optional<ServerInfo> info;
    QObject::connect(&api, &ServerApi::versionReady, [&](const ServerInfo& i) { info = i; });
    http.reply("/api/version", 200, { { QStringLiteral("version"), QStringLiteral("1.4.0") }, { QStringLiteral("schemaVersion"), 1 },
                                      { QStringLiteral("protocols"), QJsonArray{ QStringLiteral("y-websocket/1") } } });
    api.fetchVersion();
    ASSERT_TRUE(waitFor([&] { return info.has_value(); }));
    EXPECT_EQ(info->version, QStringLiteral("1.4.0"));
    EXPECT_TRUE(info->compatible());
    // A newer document schema, or no shared protocol: not compatible.
    const auto server = [](int schemaVersion, const QString& protocol) {
        ServerInfo s;
        s.schemaVersion = schemaVersion;
        s.protocols = { protocol };
        return s;
    };
    EXPECT_FALSE(server(kDocSchemaVersion + 1, QStringLiteral("y-websocket/1")).compatible());
    EXPECT_FALSE(server(1, QStringLiteral("y-websocket/2")).compatible());
}

TEST(ServerApi, ReadsTheDesktopVersionsAndFeaturesAServerWorksWith) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    std::optional<ServerInfo> info;
    QObject::connect(&api, &ServerApi::versionReady, [&](const ServerInfo& i) { info = i; });
    http.reply("/api/version", 200,
               { { QStringLiteral("version"), QStringLiteral("nightly-abc") },
                 { QStringLiteral("schemaVersion"), 1 },
                 { QStringLiteral("protocols"), QJsonArray{ QStringLiteral("y-websocket/1") } },
                 { QStringLiteral("desktop"),
                   QJsonObject{ { QStringLiteral("minimum"), QStringLiteral("1.2.0") },
                                { QStringLiteral("recommended"), QStringLiteral("1.3.0") },
                                { QStringLiteral("downloadUrl"), QStringLiteral("https://example.org/get") } } },
                 { QStringLiteral("doc"), QJsonObject{ { QStringLiteral("schemaVersion"), 1 }, { QStringLiteral("minReadable"), 1 } } },
                 { QStringLiteral("features"), QJsonArray{ QStringLiteral("liveSync"), QStringLiteral("venues") } } });
    api.fetchVersion();
    ASSERT_TRUE(waitFor([&] { return info.has_value(); }));
    EXPECT_EQ(info->desktopMinimum, QStringLiteral("1.2.0"));
    EXPECT_EQ(info->desktopRecommended, QStringLiteral("1.3.0"));
    EXPECT_EQ(info->downloadUrl, QStringLiteral("https://example.org/get"));
    EXPECT_EQ(info->standing(QStringLiteral("1.1.0")), Standing::UpdateRequired);
    EXPECT_EQ(info->standing(QStringLiteral("1.2.0")), Standing::UpdateSuggested);
    EXPECT_EQ(info->standing(QStringLiteral("1.3.0")), Standing::Ok);
    EXPECT_TRUE(info->has(QStringLiteral("venues")));
    EXPECT_FALSE(info->has(QStringLiteral("preferences")));
    EXPECT_TRUE(info->missing().contains(QStringLiteral("preferences")));
    EXPECT_FALSE(info->missing().contains(QStringLiteral("venues")));
    // No "limits" listed: this server doesn't refuse with limit_reached.
    EXPECT_FALSE(info->hasLimits());
    ServerInfo limited = *info;
    limited.features->append(QStringLiteral("limits"));
    EXPECT_TRUE(limited.hasLimits());
    EXPECT_FALSE(ServerInfo{}.hasLimits());
    // A server that reads only newer documents than this build writes.
    ServerInfo strict = *info;
    strict.docMinReadable = kDocSchemaVersion + 1;
    EXPECT_FALSE(strict.compatible());
    // A server from before these checks: nothing asked, everything assumed there.
    ServerInfo old;
    old.schemaVersion = 1;
    old.protocols = { QStringLiteral("y-websocket/1") };
    EXPECT_EQ(old.standing(QStringLiteral("0.1.0")), Standing::Ok);
    EXPECT_TRUE(old.has(QStringLiteral("venues")));
    EXPECT_TRUE(old.compatible());
}

TEST(ServerApi, DeviceSignInPollsUntilApproved) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setPollIntervalScale(5);  // 1 "second" = 5 ms
    std::optional<DeviceCode> code;
    QString token;
    QObject::connect(&api, &ServerApi::signInCode, [&](const DeviceCode& c) { code = c; });
    QObject::connect(&api, &ServerApi::signedIn, [&](const QString& t) { token = t; });
    http.reply("/api/auth/device/code", 200, {
        { QStringLiteral("device_code"), QStringLiteral("dev-123") }, { QStringLiteral("user_code"), QStringLiteral("BCDF-GHJK") },
        { QStringLiteral("verification_uri"), QStringLiteral("https://x.org/device") },
        { QStringLiteral("verification_uri_complete"), QStringLiteral("https://x.org/device?user_code=BCDF-GHJK") },
        { QStringLiteral("expires_in"), 600 }, { QStringLiteral("interval"), 1 } });
    http.reply("/api/auth/device/token", 400, { { QStringLiteral("error"), QStringLiteral("authorization_pending") } });
    http.reply("/api/auth/device/token", 400, { { QStringLiteral("error"), QStringLiteral("slow_down") } });
    http.reply("/api/auth/device/token", 400, { { QStringLiteral("error"), QStringLiteral("slow_down") }, { QStringLiteral("interval"), 20 } });
    http.reply("/api/auth/device/token", 200, { { QStringLiteral("access_token"), QStringLiteral("bld_pat_abc") }, { QStringLiteral("token_type"), QStringLiteral("Bearer") } });

    api.startSignIn(QStringLiteral("Brick Layout Designer (test)"));
    ASSERT_TRUE(waitFor([&] { return !token.isEmpty(); }));
    EXPECT_EQ(token, QStringLiteral("bld_pat_abc"));
    ASSERT_TRUE(code);
    EXPECT_EQ(code->userCode, QStringLiteral("BCDF-GHJK"));
    EXPECT_EQ(code->verificationUriComplete, QUrl(QStringLiteral("https://x.org/device?user_code=BCDF-GHJK")));
    // The code request names the app; each poll sends the device code with the RFC grant type.
    const QJsonObject first = QJsonDocument::fromJson(http.requests.front().body).object();
    EXPECT_EQ(first.value(QLatin1String("client_name")).toString(), QStringLiteral("Brick Layout Designer (test)"));
    int polls = 0;
    std::vector<qint64> at;
    for (const auto& r : http.requests) {
        if (r.path != "/api/auth/device/token") continue;
        ++polls;
        at.push_back(r.atMs);
        const QJsonObject b = QJsonDocument::fromJson(r.body).object();
        EXPECT_EQ(b.value(QLatin1String("device_code")).toString(), QStringLiteral("dev-123"));
        EXPECT_EQ(b.value(QLatin1String("grant_type")).toString(), QStringLiteral("urn:ietf:params:oauth:grant-type:device_code"));
    }
    EXPECT_EQ(polls, 4);
    // slow_down adds 5 s to the wait (1 + 5 = 6 "seconds" = 30 ms here), or
    // takes the server's interval when that is longer (20 = 100 ms; adding 5
    // again would be 55 ms). The poll timer is precise, so it never fires
    // early; a few ms of slack cover clock rounding.
    ASSERT_EQ(at.size(), 4u);
    EXPECT_GE(at[2] - at[1], 25);
    EXPECT_GE(at[3] - at[2], 95);
}

TEST(ServerApi, DeviceSignInStopsWhenDeniedOrExpired) {
    for (const bool denied : { true, false }) {
        FakeHttp http;
        ServerApi api;
        api.setBase(http.base());
        api.setPollIntervalScale(5);
        QString failure;
        QObject::connect(&api, &ServerApi::signInFailed, [&](const QString& r) { failure = r; });
        http.reply("/api/auth/device/code", 200, { { QStringLiteral("device_code"), QStringLiteral("d") }, { QStringLiteral("user_code"), QStringLiteral("U") },
                                                   { QStringLiteral("expires_in"), denied ? 600 : 3 }, { QStringLiteral("interval"), 1 } });
        http.reply("/api/auth/device/token", 400, { { QStringLiteral("error"), denied ? QStringLiteral("access_denied") : QStringLiteral("authorization_pending") } });
        api.startSignIn(QStringLiteral("app"));
        ASSERT_TRUE(waitFor([&] { return !failure.isEmpty(); }));
        EXPECT_EQ(failure, denied ? QStringLiteral("access_denied") : QStringLiteral("expired_token"));
    }
}

TEST(ServerApi, ListsLayoutsWithTheTokenAndReportsAnExpiredOne) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_abc"));
    QList<LayoutEntry> layouts;
    bool got = false;
    QObject::connect(&api, &ServerApi::layoutsReady, [&](const QList<LayoutEntry>& l) { layouts = l; got = true; });
    http.reply("/api/layouts", 200, { { QStringLiteral("layouts"), QJsonArray{
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("L1") }, { QStringLiteral("title"), QStringLiteral("Show 2026") },
                     { QStringLiteral("ownerOrgName"), QStringLiteral("Club") }, { QStringLiteral("role"), QStringLiteral("editor") },
                     { QStringLiteral("updatedAt"), QStringLiteral("2026-09-29T10:00:00.000Z") } } } } });
    api.fetchLayouts();
    ASSERT_TRUE(waitFor([&] { return got; }));
    ASSERT_EQ(layouts.size(), 1);
    EXPECT_EQ(layouts[0].title, QStringLiteral("Show 2026"));
    EXPECT_EQ(layouts[0].ownerOrgName, QStringLiteral("Club"));
    EXPECT_EQ(layouts[0].role, QStringLiteral("editor"));
    EXPECT_EQ(layouts[0].updatedAt, QDateTime(QDate(2026, 9, 29), QTime(10, 0), QTimeZone::UTC));
    EXPECT_EQ(http.requests.back().authorization, QByteArray("Bearer bld_pat_abc"));

    bool unauthorized = false;
    QObject::connect(&api, &ServerApi::requestFailed, [&](const QString&, const QString&, bool u) { unauthorized = u; got = true; });
    got = false;
    FakeHttp other;  // a server that no longer accepts the token
    other.reply("/api/layouts", 401, { { QStringLiteral("error"), QStringLiteral("invalid_token") } });
    api.setBase(other.base());
    api.fetchLayouts();
    ASSERT_TRUE(waitFor([&] { return got; }));
    EXPECT_TRUE(unauthorized);
}

TEST(LibraryApi, PullsVenuesWithTheirSizesAsFilesTheVenueLibraryReads) {
    FakeHttp http;
    LibraryApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_abc"));
    QList<VenueEntry> venues;
    QString gotName;
    QByteArray file;
    std::optional<ServerRefusal> refused;

    http.reply("/api/venues", 200, { { QStringLiteral("venues"), QJsonArray{
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("v1") }, { QStringLiteral("name"), QStringLiteral("Grand Lobby") },
                     { QStringLiteral("ownerOrgId"), QStringLiteral("org1") }, { QStringLiteral("canManage"), false },
                     { QStringLiteral("createdAt"), 1790000000000.0 }, { QStringLiteral("widthStuds"), 1250 },
                     { QStringLiteral("heightStuds"), 625 } },
        // A server before sizes and rights.
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("v2") }, { QStringLiteral("name"), QStringLiteral("Garage") },
                     { QStringLiteral("ownerOrgId"), QJsonValue::Null } } } } });
    api.venues([&](const QList<VenueEntry>& v) { venues = v; }, {});
    ASSERT_TRUE(waitFor([&] { return venues.size() == 2; }));
    EXPECT_EQ(venues[0].name, QStringLiteral("Grand Lobby"));
    EXPECT_EQ(venues[0].ownerOrgId, QStringLiteral("org1"));
    EXPECT_FALSE(venues[0].canManage);
    EXPECT_EQ(venues[0].widthStuds, 1250);
    EXPECT_EQ(venues[0].heightStuds, 625);
    EXPECT_EQ(venues[0].createdAt.toMSecsSinceEpoch(), 1790000000000);
    EXPECT_TRUE(venues[1].ownerOrgId.isEmpty());
    EXPECT_TRUE(venues[1].canManage);
    EXPECT_EQ(venues[1].widthStuds, 0);
    EXPECT_FALSE(venues[1].createdAt.isValid());
    EXPECT_EQ(http.requests.back().authorization, QByteArray("Bearer bld_pat_abc"));

    // The web stores the venue without the file's schema tag.
    const QJsonObject data{
        { QStringLiteral("name"), QStringLiteral("Grand Lobby") }, { QStringLiteral("enabled"), true },
        { QStringLiteral("minWalkwayStuds"), 30 },
        { QStringLiteral("bounds"), QJsonObject{ { QStringLiteral("x"), 0 }, { QStringLiteral("y"), 0 }, { QStringLiteral("w"), 0 }, { QStringLiteral("h"), 0 } } },
        { QStringLiteral("edges"), QJsonArray{ QJsonObject{
            { QStringLiteral("kind"), 2 }, { QStringLiteral("doorWidthStuds"), 0 }, { QStringLiteral("label"), QStringLiteral("to the Lobby") },
            { QStringLiteral("poly"), QJsonArray{ QJsonObject{ { QStringLiteral("x"), 0 }, { QStringLiteral("y"), 0 } },
                                                  QJsonObject{ { QStringLiteral("x"), 100 }, { QStringLiteral("y"), 0 } } } } } } },
        { QStringLiteral("obstacles"), QJsonArray{ QJsonObject{
            { QStringLiteral("label"), QStringLiteral("stairs") },
            { QStringLiteral("poly"), QJsonArray{ QJsonObject{ { QStringLiteral("x"), 1 }, { QStringLiteral("y"), 1 } },
                                                  QJsonObject{ { QStringLiteral("x"), 2 }, { QStringLiteral("y"), 2 } } } } } } } };
    http.reply("/api/venues/v1", 200, { { QStringLiteral("id"), QStringLiteral("v1") }, { QStringLiteral("name"), QStringLiteral("Grand Lobby") },
                                        { QStringLiteral("data"), data } });
    api.venueFile(QStringLiteral("v1"), [&](const QString& name, const QByteArray& f) {
        gotName = name;
        file = f;
    }, {});
    ASSERT_TRUE(waitFor([&] { return !file.isEmpty(); }));
    EXPECT_EQ(gotName, QStringLiteral("Grand Lobby"));
    EXPECT_EQ(QJsonDocument::fromJson(file).object().value(QLatin1String("schema")).toString(), QStringLiteral("bld-venue/1"));
    QTemporaryDir dir;
    const QString path = QDir(dir.path()).filePath(QStringLiteral("Grand Lobby.bld-venue"));
    {
        QFile f(path);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(file);
    }
    const auto v = bld::saveload::readVenueFile(path);
    ASSERT_TRUE(v);
    EXPECT_EQ(v->name, QStringLiteral("Grand Lobby"));
    EXPECT_DOUBLE_EQ(v->minWalkwayStuds, 30.0);
    ASSERT_EQ(v->edges.size(), 1);
    EXPECT_EQ(v->edges[0].kind, bld::core::EdgeKind::Open);
    EXPECT_EQ(v->edges[0].polyline.size(), 2);
    ASSERT_EQ(v->obstacles.size(), 1);
    EXPECT_EQ(v->obstacles[0].label, QStringLiteral("stairs"));

    // A token without venues:read gets 403, and says why.
    http.reply("/api/venues/v2", 403, { { QStringLiteral("error"), QStringLiteral("insufficient_scope") } });
    api.venueFile(QStringLiteral("v2"), {}, [&](const ServerRefusal& r) { refused = r; });
    ASSERT_TRUE(waitFor([&] { return refused.has_value(); }));
    EXPECT_EQ(refused->status, 403);
    EXPECT_EQ(refused->code, QStringLiteral("insufficient_scope"));
}

TEST(ServerApi, AsksWhoTheTokenBelongsTo) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_abc"));
    QString id, name;
    QObject::connect(&api, &ServerApi::currentUserReady, [&](const QString& i, const QString& n) {
        id = i;
        name = n;
    });
    http.reply("/api/tokens/current", 200,
               { { QStringLiteral("user"),
                   QJsonObject{ { QStringLiteral("id"), QStringLiteral("u1") },
                                { QStringLiteral("displayName"), QStringLiteral("Aaron") } } } });
    api.fetchCurrentUser();
    ASSERT_TRUE(waitFor([&] { return !id.isEmpty(); }));
    EXPECT_EQ(name, QStringLiteral("Aaron"));
    EXPECT_EQ(http.requests.back().authorization, QByteArray("Bearer bld_pat_abc"));
}

// GET /api/tokens/current also says how long the sign-in lasts.
TEST(ServerApi, HearsHowLongTheSignInLasts) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_abc"));
    bool got = false;
    QObject::connect(&api, &ServerApi::currentUserReady, [&] { got = true; });
    const QDateTime longest = QDateTime::fromMSecsSinceEpoch(1900000000000LL);
    http.reply("/api/tokens/current", 200,
               { { QStringLiteral("user"), QJsonObject{ { QStringLiteral("id"), QStringLiteral("u1") } } },
                 { QStringLiteral("token"),
                   QJsonObject{ { QStringLiteral("idleSeconds"), 7776000 },
                                { QStringLiteral("longestAt"), 1900000000000.0 } } } });
    api.fetchCurrentUser();
    ASSERT_TRUE(waitFor([&] { return got; }));
    EXPECT_EQ(api.tokenLifetime().idleSeconds, 7776000);
    EXPECT_EQ(api.tokenLifetime().longestAt, longest);

    // Unused from now it ends after the idle time, and never after its longest.
    const QDateTime early = longest.addDays(-200);
    EXPECT_EQ(api.tokenLifetime().endsBy(early), early.addSecs(7776000));
    EXPECT_EQ(api.tokenLifetime().endsBy(longest.addDays(-3)), longest);
    // A server that doesn't say (before 2.0.x), or a sign-in with no longest.
    EXPECT_FALSE(TokenLifetime{}.endsBy(early).isValid());
    EXPECT_EQ((TokenLifetime{ 60, {} }).endsBy(early), early.addSecs(60));
    EXPECT_EQ((TokenLifetime{ 0, longest }).endsBy(early), longest);
}

// Sign Out: DELETE /api/tokens/current with the token itself.
TEST(ServerApi, EndsItsOwnSignInOnTheServer) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_abc"));
    std::optional<SignInEnd> how;
    QObject::connect(&api, &ServerApi::signInEnded, [&](SignInEnd h) { how = h; });
    const auto ask = [&] {
        how.reset();
        api.endSignIn();
        return waitFor([&] { return how.has_value(); });
    };

    http.replyTo("DELETE", "/api/tokens/current", 200, { { QStringLiteral("ok"), true } });
    ASSERT_TRUE(ask());
    EXPECT_EQ(*how, SignInEnd::Ended);
    EXPECT_EQ(http.requests.back().method, QByteArray("DELETE"));
    EXPECT_EQ(http.requests.back().path, QByteArray("/api/tokens/current"));
    EXPECT_EQ(http.requests.back().authorization, QByteArray("Bearer bld_pat_abc"));

    // Already over on the server (run out, or ended on the website): nothing left to end.
    http.clear("DELETE /api/tokens/current");
    http.replyTo("DELETE", "/api/tokens/current", 401, { { QStringLiteral("error"), QStringLiteral("invalid_token") } });
    ASSERT_TRUE(ask());
    EXPECT_EQ(*how, SignInEnd::Ended);

    // A server from before the route, an older one turning away an account on
    // hold or this version, a busy one, a firewall: the sign-in is still valid
    // there, and the server did answer.
    for (const auto& [status, error] :
         { std::pair{ 403, "token_not_allowed" }, std::pair{ 403, "account_restricted" },
           std::pair{ 403, "account_pending_deletion" }, std::pair{ 426, "update_required" },
           std::pair{ 429, "rate_limited" }, std::pair{ 500, "internal" } }) {
        http.clear("DELETE /api/tokens/current");
        http.replyTo("DELETE", "/api/tokens/current", status, { { QStringLiteral("error"), QLatin1String(error) } });
        ASSERT_TRUE(ask());
        EXPECT_EQ(*how, SignInEnd::Refused) << status;
    }

    // No server at all.
    QTcpServer gone;
    gone.listen(QHostAddress::LocalHost, 0);
    api.setBase(QUrl(QStringLiteral("http://127.0.0.1:%1").arg(gone.serverPort())));
    gone.close();
    ASSERT_TRUE(ask());
    EXPECT_EQ(*how, SignInEnd::NotEnded);
}

TEST(ServerApi, NamesTheAppInEveryRequest) {
    EXPECT_TRUE(userAgent().startsWith("CollaborativeBrickLayoutDesigner/"));
    EXPECT_TRUE(userAgent().endsWith(" (desktop)"));
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_x"));
    http.reply("/api/orgs", 200, { { QStringLiteral("orgs"), QJsonArray{} } });
    bool done = false;
    QObject::connect(&api, &ServerApi::orgsReady, [&] { done = true; });
    api.fetchOrgs();
    ASSERT_TRUE(waitFor([&] { return done; }));
    // A POST too.
    http.reply("/api/layouts", 200, { { QStringLiteral("id"), QStringLiteral("L9") }, { QStringLiteral("title"), QStringLiteral("T") } });
    bool published = false;
    QObject::connect(&api, &ServerApi::published, [&] { published = true; });
    api.publishLayout(QStringLiteral("T"), QByteArray("<Map/>"), {}, {});
    ASSERT_TRUE(waitFor([&] { return published; }));
    ASSERT_EQ(http.requests.size(), 2u);
    for (const auto& r : http.requests) EXPECT_EQ(r.userAgent, userAgent());
}

// Publish refused by a usage limit: the server's sentence, and no sign-in
// prompt (that is only for a token that can't publish).
TEST(ServerApi, PublishShowsTheServersLimitMessage) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_x"));
    const QString msg = QStringLiteral("Your club has used its 10 GB. Ask the site admin for more room.");
    http.reply("/api/layouts", 403,
               { { QStringLiteral("error"), QStringLiteral("limit_reached") },
                 { QStringLiteral("limit"), QStringLiteral("storagePerClub") },
                 { QStringLiteral("message"), msg } });
    http.reply("/api/layouts", 403, { { QStringLiteral("error"), QStringLiteral("insufficient_scope") } });
    QString what, message;
    bool unauthorized = true;
    int fails = 0;
    QObject::connect(&api, &ServerApi::requestFailed, [&](const QString& w, const QString& m, bool u) {
        what = w;
        message = m;
        unauthorized = u;
        ++fails;
    });
    api.publishLayout(QStringLiteral("T"), QByteArray("<Map/>"), {}, QStringLiteral("club"));
    ASSERT_TRUE(waitFor([&] { return fails == 1; }));
    EXPECT_EQ(what, QStringLiteral("publish"));
    EXPECT_EQ(message, msg);
    EXPECT_FALSE(unauthorized);
    // A token without the scope still asks to sign in again.
    api.publishLayout(QStringLiteral("T"), QByteArray("<Map/>"), {}, {});
    ASSERT_TRUE(waitFor([&] { return fails == 2; }));
    EXPECT_TRUE(unauthorized);
    EXPECT_TRUE(message.startsWith(QStringLiteral("This sign-in can't do that."))) << message.toStdString();
}

// A 403 from a club's roles (or your role on the layout) is a no, not a
// sign-in problem: it says which permission to ask for, and never asks to
// sign in again. Only a 401 does, or a token without the scope.
TEST(ServerApi, PublishRefusedByAClubsRolesSaysWhichPermissionAndNotSignIn) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_x"));
    http.reply("/api/layouts", 403,
               { { QStringLiteral("error"), QStringLiteral("only_club_admins_can_add") },
                 { QStringLiteral("permission"), QStringLiteral("start_layouts") } });
    http.reply("/api/layouts", 403, { { QStringLiteral("error"), QStringLiteral("forbidden") } });
    http.reply("/api/layouts", 401, { { QStringLiteral("error"), QStringLiteral("invalid_token") } });
    QString message;
    bool unauthorized = true;
    int fails = 0;
    QObject::connect(&api, &ServerApi::requestFailed, [&](const QString&, const QString& m, bool u) {
        message = m;
        unauthorized = u;
        ++fails;
    });
    api.publishLayout(QStringLiteral("T"), QByteArray("<Map/>"), {}, QStringLiteral("club"));
    ASSERT_TRUE(waitFor([&] { return fails == 1; }));
    EXPECT_FALSE(unauthorized);
    EXPECT_EQ(message, QStringLiteral("Your roles in this club can't add that. Ask a club admin for the Start new club "
                                      "layouts permission."));
    api.publishLayout(QStringLiteral("T"), QByteArray("<Map/>"), {}, QStringLiteral("club"));
    ASSERT_TRUE(waitFor([&] { return fails == 2; }));
    EXPECT_FALSE(unauthorized);
    EXPECT_EQ(message, QStringLiteral("You don't have permission to do that. Ask its owner, or a club admin, for access."));
    api.publishLayout(QStringLiteral("T"), QByteArray("<Map/>"), {}, QStringLiteral("club"));
    ASSERT_TRUE(waitFor([&] { return fails == 3; }));
    EXPECT_TRUE(unauthorized);
}

TEST(ServerRefusal, NamesTheMissingClubPermissionInPlainWords) {
    EXPECT_EQ(permissionLabel(QStringLiteral("edit_modules")), QStringLiteral("Add or edit modules"));
    EXPECT_EQ(permissionLabel(QStringLiteral("add_parts")), QStringLiteral("Add parts"));
    EXPECT_EQ(permissionLabel(QStringLiteral("manage_venues")), QStringLiteral("Manage venues"));
    EXPECT_EQ(permissionLabel(QStringLiteral("something_new")), QStringLiteral("something_new"));
    const auto parts = readRefusal(403, R"({"error":"only_club_admins_can_add","permission":"add_parts"})");
    EXPECT_EQ(parts.permission, QStringLiteral("add_parts"));
    EXPECT_FALSE(needsSignIn(parts));
    EXPECT_EQ(describe(parts),
              QStringLiteral("Your roles in this club can't add that. Ask a club admin for the Add parts permission."));
    // Parts sync and upload show failureText: the same sentence, not "The server answered 403".
    EXPECT_EQ(failureText(parts), describe(parts));
    const auto invite = readRefusal(403, R"({"error":"forbidden","permission":"invite"})");
    EXPECT_EQ(describe(invite),
              QStringLiteral("Your roles in this club don't allow that. Ask a club admin for the Invite people permission."));
    EXPECT_FALSE(needsSignIn(readRefusal(403, R"({"error":"forbidden"})")));
    EXPECT_FALSE(needsSignIn(readRefusal(403, R"({"error":"token_not_allowed"})")));
    EXPECT_TRUE(needsSignIn(readRefusal(401, R"({"error":"invalid_token"})")));
    EXPECT_TRUE(needsSignIn(readRefusal(401, "")));
}

// Which clubs take which kind of thing: their permissions, or canAdd on a
// server from before club roles.
TEST(OrgEntry, EachKindNeedsItsOwnPermission) {
    const auto club = [](const QStringList& permissions) {
        return OrgEntry::fromJson(QJsonObject{ { QStringLiteral("slug"), QStringLiteral("c") },
                                               { QStringLiteral("name"), QStringLiteral("Club") },
                                               { QStringLiteral("canAdd"), false },
                                               { QStringLiteral("permissions"), QJsonArray::fromStringList(permissions) } });
    };
    const OrgEntry crew = club({ QStringLiteral("view_items"), QStringLiteral("edit_modules") });
    EXPECT_TRUE(crew.canAddKind(AddKind::Module));
    EXPECT_FALSE(crew.canAddKind(AddKind::Part));
    EXPECT_FALSE(crew.canAddKind(AddKind::Layout));
    EXPECT_FALSE(crew.canAddKind(AddKind::Venue));
    EXPECT_TRUE(club({ QStringLiteral("add_parts") }).canAddKind(AddKind::Part));
    // Venues: Manage venues, or Start new club layouts.
    EXPECT_TRUE(club({ QStringLiteral("manage_venues") }).canAddKind(AddKind::Venue));
    EXPECT_TRUE(club({ QStringLiteral("start_layouts") }).canAddKind(AddKind::Venue));
    EXPECT_TRUE(club({ QStringLiteral("start_layouts") }).canAddKind(AddKind::Layout));
    // Older servers: canAdd for everything.
    OrgEntry old{ QStringLiteral("o"), QStringLiteral("Old"), QStringLiteral("member") };
    EXPECT_TRUE(old.canAddKind(AddKind::Part));
    old.canAdd = false;
    EXPECT_FALSE(old.canAddKind(AddKind::Module));

    OrgEntry a = club({ QStringLiteral("add_parts") });
    a.name = QStringLiteral("Ash");
    OrgEntry b = club({});
    b.name = QStringLiteral("Birch");
    OrgEntry c = club({ QStringLiteral("edit_modules") });
    c.name = QStringLiteral("Cedar");
    EXPECT_EQ(clubsThatTake({ a, b, c }, AddKind::Module).size(), 1);
    EXPECT_EQ(leftOutNote({ a, b, c }, AddKind::Module),
              QStringLiteral("Ash and Birch aren't listed: your roles there can't add modules. Ask a club admin for the "
                             "Add or edit modules permission."));
    EXPECT_EQ(leftOutNote({ a, b, c }, AddKind::Venue),
              QStringLiteral("Ash, Birch and Cedar aren't listed: your roles there can't add venues. Ask a club admin "
                             "for the Start new club layouts permission."));
    EXPECT_TRUE(leftOutNote({ c }, AddKind::Module).isEmpty());
}

TEST(ServerRefusal, ReadsLimitsReadOnlyAndRateLimits) {
    const auto lim = readRefusal(403, R"({"error":"limit_reached","limit":"layoutsPerUser","message":"You have 500 layouts, the most allowed."})");
    EXPECT_TRUE(isLimitRefusal(lim));
    EXPECT_FALSE(needsSignIn(lim));
    EXPECT_EQ(lim.limit, QStringLiteral("layoutsPerUser"));
    EXPECT_EQ(describe(lim), QStringLiteral("You have 500 layouts, the most allowed."));

    const auto sus = readRefusal(403, R"({"error":"suspended"})");
    EXPECT_EQ(describe(sus), QStringLiteral("This account is read-only for now. Ask the site admin why."));
    EXPECT_FALSE(needsSignIn(sus));
    EXPECT_EQ(describe(readRefusal(429, R"({"error":"rate_limited"})")),
              QStringLiteral("Too many requests at once. Please wait a minute and try again."));

    EXPECT_TRUE(needsSignIn(readRefusal(401, R"({"error":"invalid_token"})")));
    // A 403 the app never saw (empty or non-JSON body) is the site's firewall:
    // say so, and don't ask to sign in again.
    for (const QByteArray& body : { QByteArray(), QByteArray("<html>Request blocked</html>") }) {
        const auto waf = readRefusal(403, body);
        EXPECT_TRUE(isFirewallBlock(waf));
        EXPECT_FALSE(needsSignIn(waf));
        EXPECT_TRUE(describe(waf).startsWith(QStringLiteral("The site's firewall blocked this request.")));
        EXPECT_EQ(failureText(waf), describe(waf));
    }
    EXPECT_FALSE(isFirewallBlock(readRefusal(403, R"({"error":"forbidden"})")));
    EXPECT_FALSE(isFirewallBlock(readRefusal(500, "")));
    EXPECT_TRUE(needsSignIn(readRefusal(403, R"({"error":"insufficient_scope"})")));
    EXPECT_EQ(describe(readRefusal(500, "")), QStringLiteral("The server answered 500"));
    EXPECT_EQ(describe(readRefusal(0, "", QStringLiteral("Connection refused"))), QStringLiteral("Connection refused"));

    EXPECT_TRUE(isKnownLiveClose(4429, QStringLiteral("limit_reached")));
    EXPECT_TRUE(liveCloseText(4429, QStringLiteral("limit_reached")).startsWith(QStringLiteral("Too many people have this layout open")));
    EXPECT_FALSE(isKnownLiveClose(4429, QStringLiteral("too_many_connections")));
}

// An account being deleted, or on hold for a privacy request: the server's
// own sentence, and never "sign in again".
TEST(ServerRefusal, ExplainsAnAccountBeingDeletedOrOnHold) {
    const auto del = readRefusal(
        403, R"({"error":"account_pending_deletion","deletionDueAt":1900000000000,"message":"This account is being deleted on Sat, 17 Mar 2030. To keep it, sign in on the website before then."})");
    EXPECT_TRUE(isAccountState(del));
    EXPECT_FALSE(needsSignIn(del));
    EXPECT_FALSE(isLimitRefusal(del));
    EXPECT_TRUE(describe(del).startsWith(QStringLiteral("This account is being deleted on")));
    EXPECT_EQ(failureText(del), describe(del));

    const auto held = readRefusal(403, R"({"error":"account_restricted"})");
    EXPECT_TRUE(isAccountState(held));
    EXPECT_FALSE(needsSignIn(held));
    EXPECT_TRUE(describe(held).startsWith(QStringLiteral("Your account is on hold (read only)")));
    EXPECT_EQ(failureText(held), describe(held));
    // Without the server's words, still plain words.
    EXPECT_TRUE(describe(readRefusal(403, R"({"error":"account_pending_deletion"})")).contains(QStringLiteral("sign in on the website")));
    EXPECT_FALSE(isAccountState(readRefusal(403, R"({"error":"forbidden"})")));
    // A live layout closed because of it says why.
    EXPECT_TRUE(liveCloseText(1008, QStringLiteral("account_pending_deletion")).contains(QStringLiteral("being deleted")));
    EXPECT_TRUE(liveCloseText(1008, QStringLiteral("account_restricted")).contains(QStringLiteral("on hold")));
}

// Why the server ended a live layout, in plain words, never its code.
TEST(ServerRefusal, SaysWhyALiveLayoutEndedInPlainWords) {
    for (const char* reason : { "token_revoked", "session_revoked", "unauthorized" })
        EXPECT_TRUE(liveCloseText(1008, QLatin1String(reason)).contains(QStringLiteral("Sign in again"))) << reason;
    // These end only the sign-in: the live layout stays open (LiveLayout, MainWindowLiveTest).
    for (const char* reason : { "token_revoked", "session_revoked", "unauthorized" })
        EXPECT_TRUE(isSignInEnded(1008, QLatin1String(reason))) << reason;
    EXPECT_FALSE(isSignInEnded(4404, QStringLiteral("token_revoked")));
    EXPECT_FALSE(isSignInEnded(1008, QStringLiteral("layout_merge_refused")));
    EXPECT_FALSE(isSignInEnded(1008, QStringLiteral("account_restricted")));
    for (const char* reason : { "access_revoked", "not_found" })
        EXPECT_TRUE(liveCloseText(4404, QLatin1String(reason)).startsWith(QStringLiteral("You can't open this layout any more")))
            << reason;
    EXPECT_EQ(liveCloseText(4404, QStringLiteral("layout_deleted")),
              QStringLiteral("This layout was deleted on the server. Your copy stays open here, unsaved. To keep it, save it "
                             "(File > Save As)."));
    // Not a reason this server gives with that code: the general sentence, and the code as details.
    EXPECT_FALSE(isKnownLiveClose(4404, QStringLiteral("token_revoked")));
    EXPECT_EQ(liveCloseText(4404, QStringLiteral("token_revoked")),
              QStringLiteral("The server closed this live layout. Your copy stays open here, unsaved. To keep it, save it "
                             "(File > Save As)."));
    EXPECT_EQ(liveCloseDetail(4404, QStringLiteral("token_revoked")), QStringLiteral("The server's close code: 4404 (token_revoked)"));
    EXPECT_EQ(liveCloseDetail(4404, QString()), QStringLiteral("The server's close code: 4404"));
    EXPECT_TRUE(liveCloseDetail(4404, QStringLiteral("layout_deleted")).isEmpty());
}

// The server's merge guard refused an update: say what happened, and that
// the copy here is kept and can be saved.
TEST(ServerRefusal, ExplainsARefusedMergeAndThatTheCopyIsKept) {
    const QString text = liveCloseText(1008, QStringLiteral("layout_merge_refused"));
    ASSERT_FALSE(text.isEmpty());
    // The whole message of the box, not a piece dropped into another sentence.
    EXPECT_TRUE(text.at(0).isUpper()) << text.toStdString();
    EXPECT_TRUE(text.endsWith(QLatin1Char('.'))) << text.toStdString();
    // It says what to do with the copy itself, once.
    EXPECT_EQ(text.count(QStringLiteral("unsaved")), 1) << text.toStdString();
    EXPECT_TRUE(text.contains(QStringLiteral("another layout's parts"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QStringLiteral("Nothing is lost"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QStringLiteral("File > Save As"))) << text.toStdString();
    // Only for 1008.
    EXPECT_FALSE(isKnownLiveClose(4404, QStringLiteral("layout_merge_refused")));
}

// Every HTTP caller shows the account's state instead of asking to sign in again.
TEST(ServerApi, ShowsTheAccountStateInsteadOfSignIn) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_x"));
    http.reply("/api/orgs", 403,
               { { QStringLiteral("error"), QStringLiteral("account_pending_deletion") },
                 { QStringLiteral("message"), QStringLiteral("This account is being deleted on Sat, 17 Mar 2030.") } });
    QString message;
    bool unauthorized = true;
    QObject::connect(&api, &ServerApi::requestFailed, [&](const QString&, const QString& m, bool u) {
        message = m;
        unauthorized = u;
    });
    api.fetchOrgs();
    ASSERT_TRUE(waitFor([&] { return !message.isEmpty(); }));
    EXPECT_EQ(message, QStringLiteral("This account is being deleted on Sat, 17 Mar 2030."));
    EXPECT_FALSE(unauthorized);
}

// Club roles: managers look after the club's things like admins, but only
// admins change its settings.
TEST(ServerApi, ReadsEachClubRoleAndWhatItMayDo) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_x"));
    const auto org = [](const char* slug, const char* role) {
        return QJsonObject{ { QStringLiteral("slug"), QLatin1String(slug) },
                            { QStringLiteral("name"), QLatin1String(slug) },
                            { QStringLiteral("myRole"), QLatin1String(role) } };
    };
    http.reply("/api/orgs", 200,
               { { QStringLiteral("orgs"), QJsonArray{ org("a", "admin"), org("m", "manager"), org("u", "member") } } });
    QList<OrgEntry> got;
    QObject::connect(&api, &ServerApi::orgsReady, [&](const QList<OrgEntry>& orgs) { got = orgs; });
    api.fetchOrgs();
    ASSERT_TRUE(waitFor([&] { return got.size() == 3; }));
    EXPECT_EQ(got[1].role, QStringLiteral("manager"));
    EXPECT_TRUE(got[0].managesThings());
    EXPECT_TRUE(got[0].isAdmin());
    EXPECT_TRUE(got[1].managesThings());
    EXPECT_FALSE(got[1].isAdmin());
    EXPECT_FALSE(got[2].managesThings());
    EXPECT_FALSE(got[2].isAdmin());
}

// Every HTTP caller shows the firewall message for an empty 403.
TEST(ServerApi, SaysTheFirewallBlockedAnEmpty403) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    api.setToken(QStringLiteral("bld_pat_x"));
    http.replyRaw("/api/orgs", 403, QByteArray(), "text/html");
    http.replyRaw("/api/layouts", 403, QByteArray(), "text/html");
    http.replyRaw("/api/version", 403, QByteArray("blocked"), "text/plain");
    QStringList messages;
    bool anySignIn = false;
    QObject::connect(&api, &ServerApi::requestFailed, [&](const QString&, const QString& m, bool u) {
        messages << m;
        anySignIn = anySignIn || u;
    });
    api.fetchOrgs();
    api.publishLayout(QStringLiteral("T"), QByteArray("<Map/>"), {}, {});
    api.fetchVersion();
    ASSERT_TRUE(waitFor([&] { return messages.size() == 3; }));
    for (const QString& m : messages) EXPECT_TRUE(m.startsWith(QStringLiteral("The site's firewall blocked"))) << m.toStdString();
    EXPECT_FALSE(anySignIn);
}

// ---- a server that can't be reached, in plain words --------------------
//
// Qt's own words ("Host x not found", "SSL handshake failed: The certificate
// is self-signed, and untrusted", "Connection refused") reached people as
// they were. Each case now says what happened and what to do.

TEST(ServerRefusal, SaysWhyAServerCantBeReachedAndWhatToDo) {
    const QString host = QStringLiteral("layouts.example.org");
    const auto text = [&](QNetworkReply::NetworkError e) { return networkFailureText(e, host); };
    EXPECT_EQ(text(QNetworkReply::ConnectionRefusedError),
              QStringLiteral("layouts.example.org isn't answering. The server may be down or restarting: try again in "
                             "a minute. If it keeps happening, check the address with whoever runs the server."));
    EXPECT_EQ(text(QNetworkReply::HostNotFoundError),
              QStringLiteral("Couldn't find a server at layouts.example.org. Check the address for typing mistakes, "
                             "and that this computer is online."));
    EXPECT_TRUE(text(QNetworkReply::SslHandshakeFailedError).startsWith(QStringLiteral("layouts.example.org's security certificate isn't valid")));
    EXPECT_TRUE(text(QNetworkReply::SslHandshakeFailedError).contains(QStringLiteral("http://")));
    // The stall timeout ends a request as "canceled": it is said as taking too long.
    for (auto e : { QNetworkReply::TimeoutError, QNetworkReply::OperationCanceledError })
        EXPECT_EQ(text(e), QStringLiteral("layouts.example.org took too long to answer. Check this computer's internet "
                                          "connection, then try again."));
    EXPECT_TRUE(text(QNetworkReply::RemoteHostClosedError).startsWith(QStringLiteral("The connection to layouts.example.org dropped.")));
    EXPECT_TRUE(text(QNetworkReply::ProxyNotFoundError).contains(QStringLiteral("proxy")));
    EXPECT_TRUE(text(QNetworkReply::UnknownNetworkError).startsWith(QStringLiteral("Couldn't reach layouts.example.org.")));
    // No host known: still a sentence.
    EXPECT_TRUE(networkFailureText(QNetworkReply::HostNotFoundError, QString()).contains(QStringLiteral("the server")));
    EXPECT_TRUE(networkFailureText(QNetworkReply::ConnectionRefusedError, QString()).startsWith(QStringLiteral("The server isn't answering.")));
    // A request that never got an answer is said the same way everywhere.
    ServerRefusal none = readRefusal(0, {}, text(QNetworkReply::ConnectionRefusedError));
    EXPECT_EQ(failureText(none), text(QNetworkReply::ConnectionRefusedError));
}

TEST(ServerApi, ADownServerOrAWrongAddressIsSaidPlainly) {
    // A port nothing listens on: the server is down.
    QTcpServer probe;
    ASSERT_TRUE(probe.listen(QHostAddress::LocalHost));
    const quint16 port = probe.serverPort();
    probe.close();
    ServerApi api;
    api.setBase(QUrl(QStringLiteral("http://127.0.0.1:%1").arg(port)));
    QStringList messages;
    QObject::connect(&api, &ServerApi::requestFailed, [&](const QString&, const QString& m, bool) { messages << m; });
    api.fetchVersion();
    api.fetchOrgs();
    ASSERT_TRUE(waitFor([&] { return messages.size() == 2; }));
    for (const QString& m : messages) {
        EXPECT_TRUE(m.startsWith(QStringLiteral("127.0.0.1 isn't answering."))) << m.toStdString();
        EXPECT_FALSE(m.contains(QStringLiteral("refused"), Qt::CaseInsensitive)) << m.toStdString();
    }

    // Something answered, but not this app (another website at that address).
    FakeHttp other;
    other.replyRaw("/api/version", 404, QByteArray("<html>Not found</html>"), "text/html");
    ServerApi wrong;
    wrong.setBase(other.base());
    QString said;
    QObject::connect(&wrong, &ServerApi::requestFailed, [&](const QString&, const QString& m, bool) { said = m; });
    wrong.fetchVersion();
    ASSERT_TRUE(waitFor([&] { return !said.isEmpty(); }));
    EXPECT_EQ(said, QStringLiteral("%1 answered, but it isn't a Collaborative Brick Layout Designer server (it said 404). "
                                   "Check the address.")
                        .arg(other.base().host()));
}

// Who can be crew in an operating session: the people the layout is shared
// with and, for a club's layout, the club's members.
TEST(ServerApi, AClubLayoutsPeopleAreItsMembersToo) {
    FakeHttp http;
    ServerApi api;
    api.setBase(http.base());
    QList<QPair<QString, QString>> people;
    int ready = 0;
    QObject::connect(&api, &ServerApi::collaboratorsReady, [&](const QString&, const QList<QPair<QString, QString>>& p) {
        people = p;
        ++ready;
    });
    const auto person = [](const char* id, const char* name) {
        return QJsonObject{ { QStringLiteral("userId"), QLatin1String(id) }, { QStringLiteral("displayName"), QLatin1String(name) } };
    };
    http.reply("/api/layouts/L1/collaborators", 200, { { QStringLiteral("collaborators"), QJsonArray{ person("vic", "Vic") } } });
    http.reply("/api/layouts/L1", 200, { { QStringLiteral("layout"), QJsonObject{ { QStringLiteral("ownerOrgId"), QStringLiteral("o1") } } } });
    http.reply("/api/orgs", 200, { { QStringLiteral("orgs"), QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("o1") }, { QStringLiteral("slug"), QStringLiteral("train-club") } } } } });
    http.reply("/api/orgs/train-club/members", 200, { { QStringLiteral("members"), QJsonArray{ person("vic", "Vic"), person("mel", "Mel") } } });
    api.fetchCollaborators(QStringLiteral("L1"));
    ASSERT_TRUE(waitFor([&] { return ready == 1; }));
    ASSERT_EQ(people.size(), 2);
    EXPECT_EQ(people[0].first, QStringLiteral("mel"));
    EXPECT_EQ(people[1].first, QStringLiteral("vic"));

    // Someone's own layout, or a club you aren't in: those it is shared with.
    http.reply("/api/layouts/L2/collaborators", 200, { { QStringLiteral("collaborators"), QJsonArray{ person("vic", "Vic") } } });
    http.reply("/api/layouts/L2", 200, { { QStringLiteral("layout"), QJsonObject{ { QStringLiteral("ownerOrgId"), QStringLiteral("o2") } } } });
    http.reply("/api/orgs", 200, { { QStringLiteral("orgs"), QJsonArray() } });
    api.fetchCollaborators(QStringLiteral("L2"));
    ASSERT_TRUE(waitFor([&] { return ready == 2; }));
    EXPECT_EQ(people.size(), 1);
}
