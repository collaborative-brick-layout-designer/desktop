#include "ServerApi.h"
#include "ClubLogos.h"
#include "ServerRefusal.h"

#include <QCoreApplication>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QUrl>

#include <algorithm>

namespace bld::sync {

QByteArray userAgent() {
    const QString version = QCoreApplication::applicationVersion();
    return QStringLiteral("CollaborativeBrickLayoutDesigner/%1 (desktop)")
        .arg(version.isEmpty() ? QStringLiteral("dev") : version)
        .toUtf8();
}

QString addPermissionFor(AddKind kind) {
    switch (kind) {
    case AddKind::Module: return QStringLiteral("edit_modules");
    case AddKind::Part: return QStringLiteral("add_parts");
    case AddKind::Layout:
    case AddKind::Venue: break;
    }
    return QStringLiteral("start_layouts");
}

bool OrgEntry::canAddKind(AddKind kind) const {
    // Servers before club roles: one switch for everything.
    if (!permissions) return canAdd;
    if (kind == AddKind::Venue && permissions->contains(QLatin1String("manage_venues"))) return true;
    return permissions->contains(addPermissionFor(kind));
}

bool OrgEntry::managesMembers() const {
    if (isAdmin()) return true;
    if (!permissions) return managesThings();
    return permissions->contains(QLatin1String("invite"))
           || permissions->contains(QLatin1String("manage_members"));
}

OrgEntry OrgEntry::fromJson(const QJsonObject& o) {
    OrgEntry e{ o.value(QLatin1String("slug")).toString(), o.value(QLatin1String("name")).toString(),
                o.value(QLatin1String("myRole")).toString(), o.value(QLatin1String("canAdd")).toBool(true), {} };
    if (const QJsonValue p = o.value(QLatin1String("permissions")); p.isArray()) {
        QStringList list;
        for (const auto& v : p.toArray())
            if (v.isString()) list << v.toString();
        e.permissions = list;
    }
    if (const QJsonValue logo = o.value(QLatin1String("logoUrl")); !logo.isUndefined()) e.logoUrl = logo.toString();
    e.admin = o.value(QLatin1String("isAdmin")).toBool();
    return e;
}

QList<OrgEntry> clubsThatTake(const QList<OrgEntry>& orgs, AddKind kind) {
    QList<OrgEntry> out;
    for (const auto& o : orgs)
        if (o.canAddKind(kind)) out << o;
    return out;
}

QString leftOutNote(const QList<OrgEntry>& orgs, AddKind kind) {
    QStringList names;
    for (const auto& o : orgs)
        if (!o.canAddKind(kind)) names << o.name;
    if (names.isEmpty()) return {};
    // One whole sentence per kind: "modules" on its own can't be translated into a sentence.
    const bool one = names.size() == 1;
    const QString first = names.constFirst();
    const QString most = QStringList(names.mid(0, names.size() - 1)).join(QStringLiteral(", "));
    const QString last = names.constLast();
    QString sentence;
    switch (kind) {
    case AddKind::Module:
        sentence = one ? ServerApi::tr("%1 isn't listed: your roles there can't add modules.").arg(first)
                       : ServerApi::tr("%1 and %2 aren't listed: your roles there can't add modules.").arg(most, last);
        break;
    case AddKind::Part:
        sentence = one ? ServerApi::tr("%1 isn't listed: your roles there can't add parts.").arg(first)
                       : ServerApi::tr("%1 and %2 aren't listed: your roles there can't add parts.").arg(most, last);
        break;
    case AddKind::Venue:
        sentence = one ? ServerApi::tr("%1 isn't listed: your roles there can't add venues.").arg(first)
                       : ServerApi::tr("%1 and %2 aren't listed: your roles there can't add venues.").arg(most, last);
        break;
    case AddKind::Layout:
        sentence = one ? ServerApi::tr("%1 isn't listed: your roles there can't add layouts.").arg(first)
                       : ServerApi::tr("%1 and %2 aren't listed: your roles there can't add layouts.").arg(most, last);
        break;
    }
    return sentence + QLatin1Char(' ') + askForPermission(addPermissionFor(kind));
}


namespace {

bool isThisMachine(const QString& host) {
    if (host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0) return true;
    const QHostAddress a(host);
    return !a.isNull() && a.isLoopback();
}

QJsonObject jsonOf(QNetworkReply* r) { return QJsonDocument::fromJson(r->readAll()).object(); }

}  // namespace

ServerApi::ServerApi(QObject* parent) : QObject(parent) {
    // A server that takes the connection and never answers: "took too long", not waiting for good.
    net_.setTransferTimeout(kServerStallTimeoutMs);
    poll_.setSingleShot(true);
    // RFC 8628 §3.5: never poll before the interval is up, or the server says
    // slow_down and the wait grows. A coarse timer may fire early (up to 5%,
    // and on Windows up to a ~15.6 ms system tick); a precise one doesn't.
    poll_.setTimerType(Qt::PreciseTimer);
    connect(&poll_, &QTimer::timeout, this, &ServerApi::pollToken);
}

std::optional<QUrl> ServerApi::normalizeBase(const QString& input, QString* error) {
    QString text = input.trimmed();
    if (!text.contains(QLatin1String("://"))) text.prepend(QLatin1String("https://"));
    QUrl url(text, QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || url.host().isEmpty() || (scheme != QLatin1String("https") && scheme != QLatin1String("http"))) {
        if (error) *error = tr("Not a server address: %1").arg(input.trimmed());
        return std::nullopt;
    }
    if (scheme == QLatin1String("http") && !isThisMachine(url.host())) {
        if (error) *error = tr("Use https:// for a server on another machine (http:// only works for this computer).");
        return std::nullopt;
    }
    url.setPath(QString());
    url.setQuery(QString());
    url.setFragment(QString());
    return url;
}

QUrl ServerApi::webLink(const QString& text) {
    QUrl url(text.trimmed(), QUrl::StrictMode);
    const QString scheme = url.scheme().toLower();
    if (!url.isValid() || url.host().isEmpty()) return {};
    if (scheme == QLatin1String("https") || (scheme == QLatin1String("http") && isThisMachine(url.host()))) return url;
    return {};
}

QUrl ServerApi::layoutSocketUrl(const QString& layoutId) const {
    QUrl url = base_;
    url.setScheme(base_.scheme() == QLatin1String("https") ? QStringLiteral("wss") : QStringLiteral("ws"));
    url.setPath(QStringLiteral("/ws/layout/") + QString::fromLatin1(QUrl::toPercentEncoding(layoutId)));
    return url;
}

QNetworkReply* ServerApi::get(const QString& path) {
    QUrl url = base_;
    url.setPath(path);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    if (!token_.isEmpty()) req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    return net_.get(req);
}

QNetworkReply* ServerApi::post(const QString& path, const QJsonObject& body) {
    QUrl url = base_;
    url.setPath(path);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!token_.isEmpty()) req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    return net_.post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
}

QNetworkReply* ServerApi::put(const QString& path, const QJsonObject& body) {
    QUrl url = base_;
    url.setPath(path);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    req.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));
    if (!token_.isEmpty()) req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    return net_.put(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
}

QNetworkReply* ServerApi::del(const QString& path) {
    QUrl url = base_;
    url.setPath(path);
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    if (!token_.isEmpty()) req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    return net_.deleteResource(req);
}

void ServerApi::deleteAt(const QString& path, const QString& id) {
    QNetworkReply* r = del(path);
    connect(r, &QNetworkReply::finished, this, [this, r, id] {
        r->deleteLater();
        if (okJson(r, QStringLiteral("delete"))) emit deleted(id);
    });
}

void ServerApi::deleteLayout(const QString& id) {
    deleteAt(QStringLiteral("/api/layouts/") + QString::fromLatin1(QUrl::toPercentEncoding(id)), id);
}

void ServerApi::returnToAuthor(const QString& kindPath, const QString& id, bool give) {
    QNetworkReply* r = post(QStringLiteral("/api/%1/%2/%3")
                                .arg(kindPath, QString::fromLatin1(QUrl::toPercentEncoding(id)),
                                     give ? QStringLiteral("give-back") : QStringLiteral("take-back")),
                            QJsonObject());
    connect(r, &QNetworkReply::finished, this, [this, r, id] {
        r->deleteLater();
        if (okJson(r, QStringLiteral("return"))) emit returned(id);
    });
}

void ServerApi::fetchPreferences() {
    QNetworkReply* r = get(QStringLiteral("/api/me/preferences"));
    connect(r, &QNetworkReply::finished, this, [this, r] { onPreferencesReply(r, false); });
}

void ServerApi::savePreferences(const QJsonObject& prefs) {
    QNetworkReply* r = put(QStringLiteral("/api/me/preferences"), QJsonObject{ { QStringLiteral("prefs"), prefs } });
    connect(r, &QNetworkReply::finished, this, [this, r] { onPreferencesReply(r, true); });
}

void ServerApi::onPreferencesReply(QNetworkReply* r, bool saved) {
    r->deleteLater();
    const auto o = okJson(r, QStringLiteral("preferences"));
    if (!o) return;
    const QJsonObject prefs = o->value(QLatin1String("prefs")).toObject();
    // null until the account saves anything.
    const QDateTime at = QDateTime::fromString(o->value(QLatin1String("updatedAt")).toString(), Qt::ISODateWithMs);
    if (saved) emit preferencesSaved(prefs, at);
    else emit preferencesReady(prefs, at);
}

void ServerApi::fetchVersion() {
    QNetworkReply* r = get(QStringLiteral("/api/version"));
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (r->error() != QNetworkReply::NoError && status == 0) {
            emit requestFailed(QStringLiteral("version"), networkFailureText(r), false);
            return;
        }
        if (status != 200) {
            const ServerRefusal refusal = readRefusal(status, r->readAll(), networkFailureText(r));
            QString text = failureText(refusal);
            // An answer, but not one of ours: most often a wrong address (another website).
            ServerRefusal plain;
            plain.status = status;
            // A proxy's page for an app that is down: "isn't answering, try again in a minute".
            if (isServerDown(refusal))
                text = networkFailureText(QNetworkReply::ConnectionRefusedError, base_.host());
            else if (!isFirewallBlock(refusal) && text == failureText(plain))
                text = notOurServerText(base_.host(), status);
            emit requestFailed(QStringLiteral("version"), text, needsSignIn(refusal));
            return;
        }
        const QJsonObject o = jsonOf(r);
        ServerInfo info;
        info.version = o.value(QLatin1String("version")).toString();
        info.schemaVersion = o.value(QLatin1String("schemaVersion")).toInt();
        for (const auto& p : o.value(QLatin1String("protocols")).toArray()) info.protocols << p.toString();
        const QJsonObject desktop = o.value(QLatin1String("desktop")).toObject();
        info.desktopMinimum = desktop.value(QLatin1String("minimum")).toString();
        info.desktopRecommended = desktop.value(QLatin1String("recommended")).toString();
        info.downloadUrl = webLink(desktop.value(QLatin1String("downloadUrl")).toString()).toString();
        info.docMinReadable = o.value(QLatin1String("doc")).toObject().value(QLatin1String("minReadable")).toInt();
        if (o.value(QLatin1String("features")).isArray()) {
            QStringList features;
            for (const auto& f : o.value(QLatin1String("features")).toArray()) features << f.toString();
            info.features = features;
        }
        emit versionReady(info);
    });
}

namespace {
QDateTime timeOf(const QJsonValue& v) {
    if (v.isDouble()) return QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(v.toDouble()));
    return QDateTime::fromString(v.toString(), Qt::ISODateWithMs);
}
}  // namespace

LayoutEntry ServerApi::layoutEntryFromJson(const QJsonObject& l) {
    LayoutEntry e;
    e.id = l.value(QLatin1String("id")).toString();
    e.title = l.value(QLatin1String("title")).toString();
    e.ownerOrgName = l.value(QLatin1String("ownerOrgName")).toString();
    e.ownerOrgSlug = l.value(QLatin1String("ownerOrgSlug")).toString();
    // Newer servers tag every item with its owner, a club shared with you included.
    const QJsonObject owner = l.value(QLatin1String("owner")).toObject();
    if (owner.value(QLatin1String("kind")).toString() == QLatin1String("org")) {
        e.ownerOrgName = owner.value(QLatin1String("name")).toString(e.ownerOrgName);
        e.ownerOrgSlug = owner.value(QLatin1String("slug")).toString(e.ownerOrgSlug);
    }
    e.role = l.value(QLatin1String("role")).toString();
    e.credit = creditFromJson(l);
    e.updatedAt = timeOf(l.value(QLatin1String("updatedAt")));
    e.sharedUpdates = l.value(QLatin1String("sharedUpdates")).toInt(0);
    return e;
}

VenueEntry ServerApi::venueEntryFromJson(const QJsonObject& e) {
    VenueEntry v;
    v.id = e.value(QLatin1String("id")).toString();
    v.name = e.value(QLatin1String("name")).toString();
    v.ownerOrgId = e.value(QLatin1String("ownerOrgId")).toString();
    v.ownerOrgName = e.value(QLatin1String("ownerOrgName")).toString();
    v.ownerOrgSlug = e.value(QLatin1String("ownerOrgSlug")).toString();
    v.credit = creditFromJson(e);
    // Servers before it let anyone who could see a venue try to delete it.
    v.canManage = e.value(QLatin1String("canManage")).toBool(true);
    if (e.contains(QLatin1String("createdAt"))) v.createdAt = timeOf(e.value(QLatin1String("createdAt")));
    v.widthStuds = e.value(QLatin1String("widthStuds")).toInt();
    v.heightStuds = e.value(QLatin1String("heightStuds")).toInt();
    return v;
}

void ServerApi::fetchLayouts() {
    QNetworkReply* r = get(QStringLiteral("/api/layouts"));
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        const auto o = okJson(r, QStringLiteral("layouts"));
        if (!o) return;
        QList<LayoutEntry> out;
        for (const auto& v : o->value(QLatin1String("layouts")).toArray()) out << layoutEntryFromJson(v.toObject());
        emit layoutsReady(out);
    });
}

std::optional<QJsonObject> ServerApi::okJson(QNetworkReply* r, const QString& what) {
    const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    if (status != 200) {
        // 403 is a token without the scope this needs (or one revoked since),
        // unless it is a usage limit or a read-only account.
        // A 403 with no JSON body is the site's firewall, not the server.
        const ServerRefusal refusal = readRefusal(status, r->readAll(), networkFailureText(r));
        emit requestFailed(what, failureText(refusal), needsSignIn(refusal));
        return std::nullopt;
    }
    return jsonOf(r);
}

void ServerApi::fetchCurrentUser() {
    QNetworkReply* r = get(QStringLiteral("/api/tokens/current"));
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        const auto o = okJson(r, QStringLiteral("user"));
        if (!o) return;
        const QJsonObject t = o->value(QLatin1String("token")).toObject();
        lifetime_ = {};
        lifetime_.idleSeconds = static_cast<qint64>(t.value(QLatin1String("idleSeconds")).toDouble());
        if (t.value(QLatin1String("longestAt")).isDouble())
            lifetime_.longestAt = QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(t.value(QLatin1String("longestAt")).toDouble()));
        const QJsonObject u = o->value(QLatin1String("user")).toObject();
        emit currentUserReady(u.value(QLatin1String("id")).toString(),
                              u.value(QLatin1String("displayName")).toString());
    });
}

QDateTime TokenLifetime::endsBy(const QDateTime& now) const {
    QDateTime end = idleSeconds > 0 ? now.addSecs(idleSeconds) : QDateTime();
    if (longestAt.isValid() && (!end.isValid() || longestAt < end)) end = longestAt;
    return end;
}

void ServerApi::endSignIn() {
    QUrl url = base_;
    url.setPath(QStringLiteral("/api/tokens/current"));
    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, userAgent());
    if (!token_.isEmpty()) req.setRawHeader("Authorization", "Bearer " + token_.toUtf8());
    // Signing out never waits long for a server that doesn't answer.
    req.setTransferTimeout(8000);
    QNetworkReply* r = net_.deleteResource(req);
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        // 401: the server no longer knows the token, so there is nothing left
        // to end. Anything else leaves it valid: no answer at all (NotEnded),
        // or an answer that isn't a yes (Refused): a firewall, a busy server,
        // one from before this route (403 token_not_allowed), or an older one
        // that turns away an account on hold (403) or this version (426).
        if (status == 200 || status == 401) emit signInEnded(SignInEnd::Ended);
        else emit signInEnded(status > 0 ? SignInEnd::Refused : SignInEnd::NotEnded);
    });
}

void ServerApi::fetchLayoutRole(const QString& layoutId) {
    QNetworkReply* r = get(QStringLiteral("/api/layouts/") + QString::fromLatin1(QUrl::toPercentEncoding(layoutId)));
    connect(r, &QNetworkReply::finished, this, [this, r, layoutId] {
        r->deleteLater();
        if (r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt() == 404) {
            emit layoutRoleReady(layoutId, QString());
            return;
        }
        const auto o = okJson(r, QStringLiteral("layoutRole"));
        if (!o) return;
        emit layoutRoleReady(layoutId, o->value(QLatin1String("role")).toString());
    });
}

void ServerApi::fetchCollaborators(const QString& layoutId) {
    QNetworkReply* r = get(QStringLiteral("/api/layouts/%1/collaborators").arg(layoutId));
    connect(r, &QNetworkReply::finished, this, [this, r, layoutId] {
        r->deleteLater();
        const auto o = okJson(r, QStringLiteral("collaborators"));
        if (!o) return;
        QList<QPair<QString, QString>> people;
        for (const auto& v : o->value(QLatin1String("collaborators")).toArray()) {
            const QJsonObject c = v.toObject();
            const QString id = c.value(QLatin1String("userId")).toString();
            if (id.isEmpty()) continue;
            const QString name = c.value(QLatin1String("displayName")).toString();
            people.append({ id, name.isEmpty() ? c.value(QLatin1String("email")).toString() : name });
        }
        addClubMembers(layoutId, people);
    });
}

void ServerApi::addClubMembers(const QString& layoutId, const QList<QPair<QString, QString>>& people) {
    // Whose layout it is, then the club's address, then its members. Someone
    // from outside the club can't list them: they have the rest.
    const auto json = [](QNetworkReply* r) {
        r->deleteLater();
        return r->error() == QNetworkReply::NoError ? QJsonDocument::fromJson(r->readAll()).object() : QJsonObject();
    };
    QNetworkReply* r = get(QStringLiteral("/api/layouts/") + QString::fromLatin1(QUrl::toPercentEncoding(layoutId)));
    connect(r, &QNetworkReply::finished, this, [this, r, json, layoutId, people] {
        const QString club = json(r).value(QLatin1String("layout")).toObject().value(QLatin1String("ownerOrgId")).toString();
        if (club.isEmpty()) {
            emit collaboratorsReady(layoutId, people);
            return;
        }
        QNetworkReply* orgs = get(QStringLiteral("/api/orgs"));
        connect(orgs, &QNetworkReply::finished, this, [this, orgs, json, layoutId, people, club] {
            QString slug;
            for (const auto& v : json(orgs).value(QLatin1String("orgs")).toArray())
                if (v.toObject().value(QLatin1String("id")).toString() == club) slug = v.toObject().value(QLatin1String("slug")).toString();
            if (slug.isEmpty()) {
                emit collaboratorsReady(layoutId, people);
                return;
            }
            QNetworkReply* members = get(QStringLiteral("/api/orgs/%1/members").arg(QString::fromLatin1(QUrl::toPercentEncoding(slug))));
            connect(members, &QNetworkReply::finished, this, [this, members, json, layoutId, people] {
                QList<QPair<QString, QString>> all = people;
                for (const auto& v : json(members).value(QLatin1String("members")).toArray()) {
                    const QJsonObject m = v.toObject();
                    const QString id = m.value(QLatin1String("userId")).toString();
                    if (id.isEmpty() || std::any_of(all.cbegin(), all.cend(), [&](const auto& p) { return p.first == id; })) continue;
                    all.append({ id, m.value(QLatin1String("displayName")).toString() });
                }
                std::sort(all.begin(), all.end(), [](const auto& a, const auto& b) { return a.second.localeAwareCompare(b.second) < 0; });
                emit collaboratorsReady(layoutId, all);
            });
        });
    });
}

void ServerApi::fetchOrgs() {
    QNetworkReply* r = get(QStringLiteral("/api/orgs"));
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        const auto o = okJson(r, QStringLiteral("orgs"));
        if (!o) return;
        QList<OrgEntry> out;
        for (const auto& v : o->value(QLatin1String("orgs")).toArray()) {
            out << OrgEntry::fromJson(v.toObject());
        }
        // Their logos, for every window that shows clubs.
        ClubLogos::shared().update(base_, token_, out);
        emit orgsReady(out);
    });
}

void ServerApi::publishLayout(const QString& title, const QByteArray& bbm, const QByteArray& sidecarJson,
                              const QString& orgSlug) {
    QJsonObject body{ { QStringLiteral("title"), title }, { QStringLiteral("bbm"), QString::fromUtf8(bbm) } };
    if (!sidecarJson.isEmpty()) body.insert(QStringLiteral("sidecar"), QString::fromUtf8(sidecarJson));
    if (!orgSlug.isEmpty()) body.insert(QStringLiteral("orgSlug"), orgSlug);
    QNetworkReply* r = post(QStringLiteral("/api/layouts"), body);
    connect(r, &QNetworkReply::finished, this, [this, r, title] {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = r->readAll();
        const QJsonObject o = QJsonDocument::fromJson(raw).object();
        if (status != 201 && status != 200) {
            // A usage limit (or a read-only account) comes with a sentence to
            // show, and is not a reason to sign in again; an empty 403 is the
            // site's firewall.
            const ServerRefusal refusal = readRefusal(status, raw, networkFailureText(r));
            emit requestFailed(QStringLiteral("publish"), describe(refusal), needsSignIn(refusal));
            return;
        }
        emit published(o.value(QLatin1String("id")).toString(),
                       o.value(QLatin1String("title")).toString(title));
    });
}

void ServerApi::startSignIn(const QString& clientName) {
    cancelSignIn();
    // Signing in again: a dead token must not ride along (the device routes refuse tokens).
    token_.clear();
    QNetworkReply* r = post(QStringLiteral("/api/auth/device/code"),
                            QJsonObject{ { QStringLiteral("client_name"), clientName } });
    connect(r, &QNetworkReply::finished, this, [this, r] {
        r->deleteLater();
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject o = jsonOf(r);
        if (status != 200 || o.value(QLatin1String("device_code")).toString().isEmpty()) {
            emit signInFailed(status == 0 ? networkFailureText(r) : tr("The server answered %1").arg(status));
            return;
        }
        deviceCode_ = o.value(QLatin1String("device_code")).toString();
        intervalSeconds_ = std::max(1, o.value(QLatin1String("interval")).toInt(5));
        DeviceCode code;
        code.userCode = o.value(QLatin1String("user_code")).toString();
        code.verificationUri = webLink(o.value(QLatin1String("verification_uri")).toString());
        code.verificationUriComplete = webLink(o.value(QLatin1String("verification_uri_complete")).toString());
        code.expiresInSeconds = o.value(QLatin1String("expires_in")).toInt();
        signInDeadline_ = QDateTime::currentDateTimeUtc().addMSecs(static_cast<qint64>(code.expiresInSeconds * msPerSecond_));
        emit signInCode(code);
        poll_.start(static_cast<int>(intervalSeconds_ * msPerSecond_));
    });
}

void ServerApi::cancelSignIn() {
    poll_.stop();
    deviceCode_.clear();
}

void ServerApi::pollToken() {
    if (deviceCode_.isEmpty()) return;
    if (QDateTime::currentDateTimeUtc() > signInDeadline_) {
        deviceCode_.clear();
        emit signInFailed(QStringLiteral("expired_token"));
        return;
    }
    const QString device = deviceCode_;
    QNetworkReply* r = post(QStringLiteral("/api/auth/device/token"),
                            QJsonObject{ { QStringLiteral("device_code"), device },
                                         { QStringLiteral("grant_type"), QStringLiteral("urn:ietf:params:oauth:grant-type:device_code") } });
    connect(r, &QNetworkReply::finished, this, [this, r, device] {
        r->deleteLater();
        if (device != deviceCode_) return;  // cancelled meanwhile
        const int status = r->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QJsonObject o = jsonOf(r);
        const QString token = o.value(QLatin1String("access_token")).toString();
        if (status == 200 && !token.isEmpty()) {
            deviceCode_.clear();
            emit signedIn(token);
            return;
        }
        const QString err = o.value(QLatin1String("error")).toString();
        if (err == QLatin1String("authorization_pending") || err == QLatin1String("slow_down") || status == 0) {
            // RFC 8628 §3.5: slow_down adds 5 seconds; network blips retry too.
            if (err == QLatin1String("slow_down"))
                intervalSeconds_ = std::max(intervalSeconds_ + 5, o.value(QLatin1String("interval")).toInt(0));
            poll_.start(static_cast<int>(intervalSeconds_ * msPerSecond_));
            return;
        }
        deviceCode_.clear();
        emit signInFailed(err.isEmpty() ? tr("The server answered %1").arg(status) : err);
    });
}

}  // namespace bld::sync
