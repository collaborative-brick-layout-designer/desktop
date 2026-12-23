#pragma once

#include <QDateTime>
#include <QString>
#include <QStringList>

// The original files a layout's modules, parts and background picture were
// made from. A layout, a part file and a server hold such a file's name
// ("yard.bbm"); where it is, only this computer knows: kept in the app's own
// data (AppData/original-files.json), found again by what it belongs to.
//
//   a module    its id and the file's name: the same in a copied or renamed
//               layout, another one for the same file in another layout
//   a part      its number, the model's name and the model's time
//   a picture   the layout (pictureScope*) and the picture's name
//
// A full path that comes with a file is used when it is known here already
// (takeIn); otherwise its name is, and the file can be chosen again.
namespace bld::core { struct Sidecar; }

namespace bld::core::originals {

// The name of a file by its path, whichever system the path is from. A web
// address stays as it is (a module's page on a server).
QString nameOf(const QString& path);
// Whether `file` says where the file is, not only its name.
bool isPath(const QString& file);

QString moduleKey(const QString& moduleId, const QString& file);
QString partKey(const QString& partNumber, const QString& file, const QDateTime& modified);
QString pictureKey(const QString& scope, const QString& file);
// The layout a picture belongs to: a file by its map's SHA-256 (as its
// labels and modules name it, so copies and new names find it), a live one
// by its address.
QString pictureScopeOfMap(const QByteArray& sha256Hex);
QString pictureScopeOfLive(const QString& address);

// `path` is where `key`'s file is. Nothing for a name or a web address.
void remember(const QString& key, const QString& path);
// Where it is, or empty.
QString find(const QString& key);
// Whether some module, part or picture here has this very path.
bool knows(const QString& path);

// A layout just read holds names (saveload::sidecarFromJson): puts in where
// the files are, for those known here. A path the layout itself had is used
// when it is known here, is one of `also`, or lies in the Module library
// folder; it is remembered then.
void takeIn(Sidecar& sidecar, const QString& pictureScope, const QStringList& also = {});
// Remembers where the files of a layout in the app are.
void rememberFrom(const Sidecar& sidecar, const QString& pictureScope);

// Part files written before these names were have a path. The first start
// takes in the ones of the parts here (setPartsAreIn).
bool partsAreIn();
void setPartsAreIn();

// How many are kept, the ones used last (a picture has one for each save).
constexpr int kMaxKept = 4000;
constexpr int kMaxPictures = 500;

}  // namespace bld::core::originals
