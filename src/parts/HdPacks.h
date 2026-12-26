#pragma once

// HD packs: sharper pictures for the parts of one package of a parts
// library ("Train HD" for Train/). A pack holds pictures and credits only,
// so it never changes a part's size, its connections or anything saved
// (format: scripts/hd-parts/README.md, "HD packs").

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QSize>
#include <QString>

#include <optional>

namespace bld::parts {

// Who made what a picture was drawn from. The licenses (CC BY) ask to show this.
struct HdCredit {
    QString author;
    QString license;
    QString source;   // a web address, or empty
    QString changes;  // what we changed, or empty
};

struct HdPicture {
    QByteArray of;      // SHA-256 (hex) of the part's own picture it was drawn from
    QList<int> credits; // indexes into HdPack::credits
    QString name;       // the part's file name without its ending, as the pack spells it
};

struct HdPack {
    QString id;       // "hd-train"
    QString name;     // "Train HD"
    QString parent;   // "Train": the package whose parts it has pictures for
    QString version;
    QString minDesktop;  // the oldest app that can use it, or empty
    QList<HdCredit> credits;
    QHash<QString, HdPicture> pictures;  // by name, lower case
    QString dir;      // where it is installed
};

namespace hd {

inline constexpr int kScale = 4;              // a picture is this many times its part's own
inline constexpr int kMaxSide = 16384;        // pixels
inline constexpr qint64 kMaxPixels = 40'000'000;
inline constexpr qint64 kMaxPictureBytes = qint64(8) * 1024 * 1024;
inline constexpr int kMaxPictures = 4000;

// "hd-" and lower-case letters, digits and dashes: also the pack's folder.
bool isPackId(const QString& id);
// A picture's name that is a plain file name on every computer.
bool isPictureName(const QString& name);
// "1.0" to "1.2.3.4".
bool isVersion(const QString& version);

// pack.json, checked; nothing when it isn't one this app can read.
std::optional<HdPack> parse(const QByteArray& json);

// The size a PNG's header gives, or an invalid one.
QSize pngSize(const QByteArray& head);
// Whether a picture of `size` pixels may be opened at all.
bool sizeAllowed(QSize size);

// The packs installed in `root` (<root>/<id>/pack.json), by id.
QList<HdPack> installed(const QString& root);

}  // namespace hd

}  // namespace bld::parts
