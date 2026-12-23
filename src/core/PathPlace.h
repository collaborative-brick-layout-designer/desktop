#pragma once

#include <QImage>
#include <QString>

#include <functional>
#include <optional>

class QByteArray;

// Paths that come with a layout, a module or a part: a background picture, a
// module's file, an imported part's model. Those on this computer (a mapped
// drive too) are used as they are. One on another computer is opened only
// when you chose a file on that share here, in one of the app's own file
// windows; until then the disk isn't asked about it, not even whether the
// file is there.
namespace bld::core::paths {

// Where a path points when that isn't this computer.
struct Elsewhere {
    QString name;   // the computer, as written ("NAS"), else the path itself
    QString share;  // "nas/pictures"; empty when no choice opens it (a URL, a device)
};
// Reads the text only. nullopt: on this computer. The same on every system.
std::optional<Elsewhere> elsewhere(const QString& path);

// Whether `path` may be opened: on this computer, or on a share chosen here.
bool mayOpen(const QString& path);
// You chose `path` (a file or a folder) here: its share may be opened from
// now on, also after a restart. Nothing for a path on this computer.
void rememberChosen(const QString& path);

// Only a file's name, or nothing: where the file is isn't known here
// (OriginalFiles.h), so there is nothing to open.
bool isNameOnly(const QString& path);

// QFileInfo::exists() for a path mayOpen() allows, else false.
bool exists(const QString& path);
// "plan.png" of any path, and the folder it is in. The text only.
QString fileNameOf(const QString& path);
QString folderOf(const QString& path);

// A picture Qt can decode, whatever its ending says: a regular file, within
// kMaxPictureBytes and kMaxPictureSide. SVG isn't one: it is text that can
// name further files. `bytes`, when given, gets the file as it is.
constexpr qint64 kMaxPictureBytes = qint64(256) << 20;
constexpr int kMaxPictureSide = 32768;
std::optional<QImage> readPicture(const QString& path, QByteArray* bytes = nullptr);

// Tests: called with each path just before the disk is asked about it.
std::function<void(const QString&)>& openProbe();

}  // namespace bld::core::paths
