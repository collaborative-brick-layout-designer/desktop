// Parts-library management: manage paths, rescan, load/save user-added paths,
// and the related reload-all menu action. Split out of MainWindow.cpp so
// the main window's ctor / dock wiring is readable.

#include "MainWindow.h"

#include "ConfirmDialog.h"
#include "HdPackStore.h"
#include "LibraryPathsDialog.h"
#include "MapView.h"
#include "PartUsagePanel.h"
#include "PartsBrowser.h"

#include "../core/OriginalFiles.h"
#include "../import/PartsZip.h"
#include "../parts/PartsLibrary.h"

#include <QFileInfo>

#include <algorithm>

#include <QCoreApplication>
#include <QDir>
#include <QHash>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>

namespace bld::ui {

void MainWindow::onManageLibraries() {
    QStringList current;
    const QString vendored = defaultVendoredPartsRoot();
    if (!vendored.isEmpty() && QDir(vendored).exists()) current << vendored;
    current += loadUserLibraryPaths();

    LibraryPathsDialog dlg(current, this);
    if (dlg.exec() != QDialog::Accepted) return;

    QStringList newPaths = dlg.paths();
    if (!hdPacksMayGo(newPaths)) return;
    // Persist user additions only — filter the vendored path so it isn't
    // duplicated on next launch.
    QStringList userOnly;
    for (const QString& p : newPaths) {
        if (p != vendored) userOnly << p;
    }
    saveUserLibraryPaths(userOnly);
    rescanLibrary(newPaths);
    partsBrowser_->rebuild();
    // Parts the layout was missing show now, and ones from a folder taken out don't.
    mapView_->reloadPictures();
    statusBar()->showMessage(
        tr("Reloaded parts: %1 parts in %n folder(s)", nullptr, static_cast<int>(newPaths.size()))
            .arg(parts_.partCount()), 4000);
}

void MainWindow::rescanLibrary(const QStringList& paths) {
    parts_.clear();
    // Exactly these folders, in this order: a folder taken out of Parts
    // Folders… is gone at once, not at the next start. Your imported parts
    // stay, wherever they were saved.
    QStringList all = startupFolders_;
    for (const QString& p : paths)
        if (!all.contains(p)) all << p;
    const auto covered = [&all](const QString& dir) {
        const QString d = QDir::cleanPath(dir);
        for (const QString& p : std::as_const(all)) {
            const QString c = QDir::cleanPath(p);
            if (d == c || d.startsWith(c + QLatin1Char('/'))) return true;
        }
        return false;
    };
    if (const QString imports = importedPartsRoot();
        !imports.isEmpty() && QDir(imports).exists() && !covered(imports))
        all << imports;
    for (const QString& dir : std::as_const(importedPartFolders_))
        if (QDir(dir).exists() && !covered(dir)) all << dir;
    parts_.setSearchPaths(all);
    parts_.scan();
    takeInPartOriginals();
    parts_.setHdPacks(HdPackStore().shown(), partsWithOwnPictures());
    // Constructor calls this before the docks exist.
    if (partUsagePanel_) partUsagePanel_->clearIconCache();
    // A set may have changed: its placed copies say so.
    if (mapView_) mapView_->refreshSetUpdates();
}

QStringList MainWindow::partsWithOwnPictures() const {
    // Your own parts, and those people uploaded to a server.
    QStringList roots{ importedPartsRoot() };
    roots += importedPartFolders_;
    const QDir servers(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/server-parts"));
    for (const QString& server : servers.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        roots << servers.filePath(server + QStringLiteral("/custom"));
    roots << QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/layout-parts");
    return roots;
}

void MainWindow::showHdPictures() {
    parts_.setHdPacks(HdPackStore().shown(), partsWithOwnPictures());
    partUsagePanel_->clearIconCache();
    partUsagePanel_->refresh();
    partsBrowser_->rebuild();
    mapView_->hdPicturesChanged();
}

bool MainWindow::hdPacksMayGo(const QStringList& folders) {
    // An HD pack goes with its parts: those of a folder taken out now.
    HdPackStore store;
    const auto packages = parts_.packages();
    const auto stays = [&](const QString& dir) {
        for (const QString& f : folders + startupFolders_)
            if ((QDir::cleanPath(dir) + QLatin1Char('/')).startsWith(QDir::cleanPath(f) + QLatin1Char('/'))) return true;
        return false;
    };
    QStringList ids, names, parents;
    for (const parts::HdPack& p : store.installed()) {
        const QStringList dirs = packages.value(p.parent.toLower());
        if (dirs.isEmpty() || std::any_of(dirs.cbegin(), dirs.cend(), stays)) continue;
        ids << p.id;
        names << p.name;
        parents << p.parent;
    }
    if (ids.isEmpty()) return true;
    ConfirmOptions ask;
    ask.title = tr("Remove HD pictures too?");
    ask.removes = tr("Without this folder you don't have these parts any more: %1. Their HD pictures (%2) are removed too.")
                      .arg(parents.join(QStringLiteral(", ")), names.join(QStringLiteral(", ")));
    ask.keeps = tr("The folder itself stays on your computer.");
    ask.undo = tr("Cancel keeps everything as it was.");
    ask.confirmLabel = tr("Remove");
    if (!ConfirmDialog::ask(this, ask)) return false;
    for (const QString& id : std::as_const(ids)) store.remove(id);
    return true;
}

void MainWindow::takeInPartOriginals() {
    if (core::originals::partsAreIn()) return;
    // Once: part files written before now have their model's path. Those that
    // came with a layout keep its name only.
    const QString cameAlong =
        QDir::cleanPath(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/layout-parts"))
        + QLatin1Char('/');
    QStringList others;  // keys and their files, in turn
    for (const QString& key : parts_.keys()) {
        const auto meta = parts_.metadata(key);
        if (!meta || !meta->importSource || !core::originals::isPath(meta->importSource->path)) continue;
        if (QDir::cleanPath(meta->xmlFilePath).startsWith(cameAlong, Qt::CaseInsensitive)) {
            others << key << meta->xmlFilePath;
            continue;
        }
        const auto& src = *meta->importSource;
        core::originals::remember(core::originals::partKey(QFileInfo(meta->xmlFilePath).completeBaseName(), src.path, src.modified),
                                  src.path);
    }
    core::originals::setPartsAreIn();
    for (qsizetype i = 0; i + 1 < others.size(); i += 2) {
        parts_.forget(others[i]);
        parts_.scanFile(others[i + 1]);
    }
}

bool MainWindow::isCustomSetFile(const QString& xmlPath) const {
    const QString path = QDir::cleanPath(QFileInfo(xmlPath).absoluteFilePath());
    if (!path.endsWith(QLatin1String(".set.xml"), Qt::CaseInsensitive)) return false;
    // A server's custom parts: server-parts/<server>/custom/ (its libraries are libs/).
    const QString serverParts = QDir::cleanPath(
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/server-parts"));
    if (path.startsWith(serverParts + QLatin1Char('/'), Qt::CaseInsensitive))
        return path.contains(QLatin1String("/custom/"), Qt::CaseInsensitive);
    for (const QString& root : ownPartsRoots())
        if (path.startsWith(root + QLatin1Char('/'), Qt::CaseInsensitive)) return true;
    return false;
}

QStringList MainWindow::loadUserLibraryPaths() const {
    QSettings s;
    s.beginGroup(LibraryPathsDialog::kSettingsGroup);
    const QStringList v = s.value(LibraryPathsDialog::kSettingsKey).toStringList();
    s.endGroup();
    return v;
}

void MainWindow::saveUserLibraryPaths(const QStringList& paths) {
    QSettings s;
    s.beginGroup(LibraryPathsDialog::kSettingsGroup);
    s.setValue(LibraryPathsDialog::kSettingsKey, paths);
    s.endGroup();
}

QString MainWindow::defaultVendoredPartsRoot() const {
    const QString exeDir = QCoreApplication::applicationDirPath();
    // Probes in preference order:
    //   macOS .app bundle: Contents/MacOS/ → ../Resources/parts/BlueBrickParts/parts
    //     (../Resources/BlueBrickParts/parts in bundles before 1.1)
    //   AppImage: usr/bin/ → ../share/brick-layout-designer/parts/BlueBrickParts/parts
    //   Linux tar.gz / Windows zip: <exeDir>/parts/BlueBrickParts/parts
    //   Flat zip variant: <exeDir>/BlueBrickParts/parts
    //   Build-tree fallback (macOS cmake --build): ../../../../parts/BlueBrickParts/parts
    for (const QString& rel : {
             QStringLiteral("/../Resources/parts/BlueBrickParts/parts"),
             QStringLiteral("/../Resources/BlueBrickParts/parts"),
             QStringLiteral("/../share/brick-layout-designer/parts/BlueBrickParts/parts"),
             QStringLiteral("/parts/BlueBrickParts/parts"),
             QStringLiteral("/BlueBrickParts/parts"),
             QStringLiteral("/../../../parts/BlueBrickParts/parts") }) {
        if (QDir(exeDir + rel).exists()) return QDir(exeDir + rel).absolutePath();
    }
    return {};
}

QString MainWindow::registerImportedPart(const QString& xmlAbsPath) {
    if (xmlAbsPath.isEmpty()) return {};

    // Make sure the parent directory is on the search-path list so future
    // full rescans (Reload Library, Manage Libraries) keep finding this
    // part. addSearchPath is a no-op when the path is already present.
    parts_.addSearchPath(QFileInfo(xmlAbsPath).absolutePath());
    if (!importedPartFolders_.contains(QFileInfo(xmlAbsPath).absolutePath()))
        importedPartFolders_ << QFileInfo(xmlAbsPath).absolutePath();

    // A re-import that replaced an existing part: drop the stale entry
    // and cached sprite, and redraw copies already on the map.
    QString stem = QFileInfo(xmlAbsPath).completeBaseName();
    if (stem.endsWith(QLatin1String(".set"), Qt::CaseInsensitive)) stem.chop(4);  // a set's key
    const bool replaced = parts_.metadata(stem).has_value();
    if (replaced) parts_.forget(stem);

    const QString libKey = parts_.scanFile(xmlAbsPath);
    if (libKey.isEmpty()) return {};
    partsBrowser_->addOne(libKey);
    if (replaced) mapView_->rebuildScene();
    return libKey;
}

QString MainWindow::importedPartsRoot() const {
    const QString configured = QSettings().value(QStringLiteral("modules/libraryPath")).toString();
    const QString base = configured.isEmpty()
        ? QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        : configured;
    if (base.isEmpty()) return {};
    return base + QStringLiteral("/imports");
}

bool MainWindow::addPartsFromZip(const QString& zipPath, QString* error) {
    const QString root = importedPartsRoot();
    if (root.isEmpty()) {
        if (error) *error = tr("There is no folder on this computer to keep your own parts in.");
        return false;
    }
    const import::PartsZipResult added = import::addPartsFromZip(zipPath, root);
    if (!added.ok) {
        if (error) *error = added.error;
        return false;
    }
    onReloadLibrary();
    // Show what came in: the set that places the whole design, else a part.
    QString first;
    for (const QString& key : added.partKeys) {
        const auto meta = parts_.metadata(key);
        if (!meta) continue;
        if (first.isEmpty()) first = key;
        if (meta->kind == parts::PartKind::Group) {
            first = key;
            break;
        }
    }
    if (!first.isEmpty()) showPartInBrowser(first);
    QString message = tr("Added %n part(s) from %1, in the Parts panel under “%2”.", nullptr,
                         static_cast<int>(added.partKeys.size()))
                          .arg(QFileInfo(zipPath).fileName(), added.folders.join(QStringLiteral("”, “")));
    // Its sets' pieces are only placed inside them (Show hidden parts lists them).
    if (!added.onlyInSets.isEmpty())
        message += QLatin1Char(' ')
                   + tr("%n part(s) only used inside its sets are hidden; tick Show hidden parts to see them.",
                        nullptr, static_cast<int>(added.onlyInSets.size()));
    statusBar()->showMessage(message, 10000);
    return true;
}

QStringList MainWindow::ownPartsRoots() const {
    const QString vendored = QDir::cleanPath(defaultVendoredPartsRoot());
    const QString appData = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    const QString serverParts = QDir::cleanPath(appData + QStringLiteral("/server-parts"));
    // Where Get More Parts… installs the Download Center's packs: a library, not yours.
    const QString packs = QDir::cleanPath(appData + QStringLiteral("/parts"));
    QStringList roots;
    if (const QString imports = importedPartsRoot(); !imports.isEmpty()) roots << QDir::cleanPath(imports);
    for (const QString& p : loadUserLibraryPaths()) {
        const QString path = QDir::cleanPath(p);
        if (path.isEmpty() || roots.contains(path) || path == vendored) continue;
        if (path == serverParts || path.startsWith(serverParts + QLatin1Char('/'))) continue;
        if (path == packs || path.startsWith(packs + QLatin1Char('/'))) continue;
        roots << path;
    }
    return roots;
}

namespace {
// A part inside a library pack (BlueBrick's: <pack>/config/About.txt), such
// as one from the Download Center put in a folder of your own: not yours.
bool inLibraryPackDir(const QString& dir, const QString& root) {
    for (QDir d(dir);; ) {
        if (QFileInfo::exists(d.filePath(QStringLiteral("config/About.txt")))) return true;
        if (QDir::cleanPath(d.absolutePath()) == root || !d.cdUp()) return false;
    }
}
}  // namespace

bool MainWindow::inLibraryPack(const QString& xmlPath, const QString& root) {
    return inLibraryPackDir(QFileInfo(xmlPath).absolutePath(), QDir::cleanPath(root));
}

QList<sync::LocalPart> MainWindow::scanOwnParts() const {
    QList<sync::LocalPart> parts;
    QSet<QString> seen;
    const QString imports = QDir::cleanPath(importedPartsRoot());
    for (const QString& root : ownPartsRoots()) {
        if (!QDir(root).exists()) continue;
        // Parts you added (a Brick Track Designer zip carries config/About.txt)
        // are yours whatever is beside them; a pack in a folder you listed is not.
        const bool yours = root == imports;
        // The first folder with a part number wins, as in the parts library.
        for (const sync::LocalPart& p : sync::PartsUpload::scanFolder(root))
            if (!seen.contains(p.key.toUpper()) && (yours || !inLibraryPack(p.xmlPath, root))) {
                seen.insert(p.key.toUpper());
                parts << p;
            }
    }
    return parts;
}

QStringList MainWindow::allLibraryPaths() const {
    QStringList allPaths;
    const QString vendored = defaultVendoredPartsRoot();
    if (!vendored.isEmpty() && QDir(vendored).exists()) allPaths << vendored;
    for (const QString& p : loadUserLibraryPaths()) {
        if (!allPaths.contains(p) && QDir(p).exists()) allPaths << p;
    }
    const QString imports = importedPartsRoot();
    if (!imports.isEmpty() && QDir(imports).exists() && !allPaths.contains(imports)) {
        allPaths << imports;
    }
    return allPaths;
}

void MainWindow::onReloadLibrary() {
    QStringList allPaths;
    const QString vendored = defaultVendoredPartsRoot();
    if (!vendored.isEmpty() && QDir(vendored).exists()) allPaths << vendored;
    for (const QString& p : loadUserLibraryPaths()) {
        if (!allPaths.contains(p) && QDir(p).exists()) allPaths << p;
    }
    const QString imports = importedPartsRoot();
    if (!imports.isEmpty() && QDir(imports).exists() && !allPaths.contains(imports)) {
        allPaths << imports;
    }
    rescanLibrary(allPaths);
    partsBrowser_->rebuild();
    // The library's pictures were dropped: read the layout's again, with the loading card.
    mapView_->reloadPictures();
    statusBar()->showMessage(
        tr("Reloaded parts: %1 parts in %n folder(s)", nullptr, static_cast<int>(allPaths.size()))
            .arg(parts_.partCount()), 4000);
}

}  // namespace bld::ui
