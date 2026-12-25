#include "HdPacks.h"

#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtEndian>

#include <algorithm>

namespace bld::parts::hd {

namespace {
constexpr qint64 kMaxPackJson = 4 * 1024 * 1024;
constexpr int kMaxText = 300;

bool matches(const char* pattern, const QString& text) {
    return QRegularExpression(QRegularExpression::anchoredPattern(QString::fromLatin1(pattern))).match(text).hasMatch();
}

QString text(const QJsonObject& o, const char* key) { return o.value(QLatin1String(key)).toString().trimmed().left(kMaxText); }
}  // namespace

bool isPackId(const QString& id) { return matches("hd-[a-z0-9][a-z0-9-]{0,60}", id); }

bool isPictureName(const QString& name) {
    if (name.isEmpty() || name.size() > 120) return false;
    if (name.startsWith(QLatin1Char('.')) || name.startsWith(QLatin1Char(' ')) || name.endsWith(QLatin1Char('.'))
        || name.endsWith(QLatin1Char(' ')))
        return false;
    return std::all_of(name.cbegin(), name.cend(), [](QChar c) {
        return c.unicode() >= 0x20 && c.unicode() < 0x7f && !QLatin1String("/\\:*?\"<>|").contains(c);
    });
}

bool isVersion(const QString& version) { return matches("[0-9]{1,5}([.][0-9]{1,5}){1,3}", version); }

std::optional<HdPack> parse(const QByteArray& json) {
    const QJsonDocument doc = QJsonDocument::fromJson(json);
    if (!doc.isObject()) return std::nullopt;
    const QJsonObject o = doc.object();
    if (o.value(QLatin1String("format")).toInt() != 1 || text(o, "kind") != QLatin1String("hd-pictures")) return std::nullopt;
    HdPack p;
    p.id = text(o, "id");
    p.name = text(o, "name");
    p.parent = text(o, "parent");
    p.version = text(o, "version");
    p.minDesktop = text(o.value(QLatin1String("minAppVersion")).toObject(), "desktop");
    if (!isPackId(p.id) || p.name.isEmpty() || !isPictureName(p.parent) || !isVersion(p.version)
        || (!p.minDesktop.isEmpty() && !isVersion(p.minDesktop)))
        return std::nullopt;
    for (const QJsonValue& v : o.value(QLatin1String("credits")).toArray()) {
        const QJsonObject c = v.toObject();
        HdCredit credit{ text(c, "author"), text(c, "license"), text(c, "source"), text(c, "changes") };
        if (credit.author.isEmpty() || credit.license.isEmpty()) return std::nullopt;
        if (!matches("https?://[^\\s\"<>]+", credit.source)) credit.source.clear();
        p.credits << credit;
    }
    const QJsonObject pictures = o.value(QLatin1String("pictures")).toObject();
    if (pictures.isEmpty() || pictures.size() > kMaxPictures) return std::nullopt;
    for (auto it = pictures.begin(); it != pictures.end(); ++it) {
        const QJsonObject entry = it.value().toObject();
        HdPicture picture{ text(entry, "of").toLatin1(), {}, it.key() };
        for (const QJsonValue& n : entry.value(QLatin1String("credits")).toArray()) {
            const int i = n.toInt(-1);
            if (i < 0 || i >= p.credits.size()) return std::nullopt;
            picture.credits << i;
        }
        // Without a credit it can't be shown the way its license asks.
        if (picture.credits.isEmpty() || !isPictureName(it.key())
            || !matches("[0-9a-f]{64}", QString::fromLatin1(picture.of)) || p.pictures.contains(it.key().toLower()))
            return std::nullopt;
        p.pictures.insert(it.key().toLower(), picture);
    }
    return p;
}

QSize pngSize(const QByteArray& head) {
    if (head.size() < 24 || !head.startsWith("\x89PNG\r\n\x1a\n") || head.mid(12, 4) != "IHDR") return {};
    const auto w = qFromBigEndian<quint32>(head.constData() + 16), h = qFromBigEndian<quint32>(head.constData() + 20);
    if (w == 0 || h == 0 || w > quint32(kMaxSide) || h > quint32(kMaxSide)) return {};
    return QSize(int(w), int(h));
}

bool sizeAllowed(QSize size) {
    return size.isValid() && !size.isEmpty() && size.width() <= kMaxSide && size.height() <= kMaxSide
           && qint64(size.width()) * size.height() <= kMaxPixels;
}

QList<HdPack> installed(const QString& root) {
    QList<HdPack> out;
    if (root.isEmpty()) return out;
    for (const QFileInfo& d : QDir(root).entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
        if (!isPackId(d.fileName())) continue;
        QFile f(d.absoluteFilePath() + QStringLiteral("/pack.json"));
        if (!f.open(QIODevice::ReadOnly) || f.size() > kMaxPackJson) continue;
        auto pack = parse(f.readAll());
        if (!pack || pack->id != d.fileName()) continue;
        pack->dir = d.absoluteFilePath();
        out << *pack;
    }
    return out;
}

}  // namespace bld::parts::hd
