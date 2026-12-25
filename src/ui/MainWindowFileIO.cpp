// File I/O + autosave + recent files + export part list.
// Split out of MainWindow.cpp so the main window's core lifecycle and
// dock wiring stay readable. Every definition here is a member of the
// class declared in MainWindow.h — we're just spreading the out-of-line
// bodies across translation units.

#include "MainWindow.h"

#include "FileBackups.h"
#include "ActiveSheet.h"
#include "StatusMessages.h"
#include "UpdateCheck.h"
#include "../core/OriginalFiles.h"
#include "../core/PathPlace.h"
#include "../core/Version.h"
#include "../edit/Sets.h"
#include "help/HelpButton.h"
#include "help/SourceLinks.h"
#include "BudgetSession.h"

#include "../edit/EditCommands.h"
#include "../edit/OpsSessionCommands.h"
#include "../edit/PartList.h"
#include "../edit/VenueCommands.h"
#include "../import/LayoutFile.h"
#include "../import/mapformats/FourDBrixMap.h"
#include "../import/mapformats/LDrawMap.h"
#include "../import/mapformats/TrackDesignerMap.h"
#include "NoticeArea.h"

#include "LayerPanel.h"
#include "LiveLayout.h"
#include "MapView.h"
#include "ModulesPanel.h"
#include "PartDifferencesDialog.h"
#include "PartsBrowser.h"
#include "RecoverDialog.h"
#include "SavePath.h"
#include "EarlierSavesDialog.h"
#include "ServerList.h"

#include "../core/ColorSpec.h"
#include "../core/Ids.h"
#include "../core/LayerBrick.h"
#include "../core/LayerGrid.h"
#include "../core/Map.h"
#include "../parts/PartsLibrary.h"
#include "../saveload/BbmReader.h"
#include "../saveload/BbmWriter.h"
#include "../saveload/OpsStep.h"
#include "../saveload/SidecarIO.h"

#include <QAction>
#include <QByteArray>
#include <QCheckBox>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QBuffer>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHash>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSaveFile>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTime>
#include <QTimer>
#include <QUndoStack>

namespace bld::ui {

namespace {
constexpr const char* kLastFileKey   = "recent/lastFile";
constexpr const char* kRecentListKey = "recent/list";
// Recent file → the server it came from (manifest source), for the menu.
constexpr const char* kRecentServersKey = "recent/servers";
constexpr int         kRecentMax     = 12;

// The undo-stack-triggered autosave waits this long after an edit, so a
// burst of edits is one write and no edit waits longer than this.
constexpr int kAutosaveDelayMs = 5000;
}  // namespace

// ---------- Title -----------------------------------------------------------

void MainWindow::updateTitle() {
    QString name = currentFilePath_.isEmpty() ? tr("[untitled]") : QFileInfo(currentFilePath_).fileName();
    bool dirty = !mapView_->undoStack()->isClean();
    // Live: the server keeps it saved.
    if (live_ && live_->active()) {
        name = tr("%1 — Live on %2").arg(live_->title(), liveServerName());
        dirty = false;
    } else if (!editingModule_.id.isEmpty()) {
        // The server by its name in Your servers, as for a live layout.
        const sync::ServerList servers = sync::ServerList::load();
        const sync::ServerEntry* e = servers.find(editingModule_.server);
        name = tr("%1 — Module on %2").arg(editingModule_.title, e ? e->label() : editingModule_.server.host());
    }
    setWindowTitle(tr("%1%2 — Collaborative Brick Layout Designer")
                       .arg(name, dirty ? QStringLiteral(" *") : QString()));
    // The status bar says it too, in words (the editor tour points at it).
    if (saveStatus_) {
        const bool live = live_ && live_->active();
        QString text, tip;
        if (live) {
            text = tr("Changes are shared as you make them");
            tip = tr("This layout is on a server: everyone's changes are saved there and appear live.");
        } else if (dirty) {
            text = tr("● Not saved");
            tip = tr("You have changes that aren't saved yet. File › Save (Ctrl+S) saves them.");
        } else if (!currentFilePath_.isEmpty()) {
            text = tr("✓ Saved");
            tip = tr("Every change is saved in %1.").arg(QFileInfo(currentFilePath_).fileName());
        } else {
            text = tr("Not saved yet");
            tip = tr("A new layout: File › Save (Ctrl+S) saves it on this computer.");
        }
        saveStatus_->setText(text);
        saveStatus_->setToolTip(tip);
        saveStatus_->setAccessibleName(text);
        saveStatus_->setProperty("dirty", dirty);
    }
}

// ---------- Open / Save / New ----------------------------------------------

namespace {

// Map formats besides .bbm that BlueBrick also opens and saves.
bool isLDrawMap(const QString& path) {
    const QString suffix = QFileInfo(path).suffix().toLower();
    return suffix == QLatin1String("ldr") || suffix == QLatin1String("mpd");
}
bool isTrackDesignerMap(const QString& path) {
    return QFileInfo(path).suffix().compare(QLatin1String("tdl"), Qt::CaseInsensitive) == 0;
}
bool isFourDBrixMap(const QString& path) {
    return QFileInfo(path).suffix().compare(QLatin1String("ncp"), Qt::CaseInsensitive) == 0;
}
bool isOtherMapFormat(const QString& path) {
    return isLDrawMap(path) || isTrackDesignerMap(path) || isFourDBrixMap(path);
}

const char* kOpenFilter = QT_TRANSLATE_NOOP("bld::ui::MainWindow",
    "All supported maps (*.bld-layout *.bbm *.ldr *.mpd *.tdl *.ncp);;Collaborative Brick Layout Designer layout (*.bld-layout);;"
    "BlueBrick map (*.bbm);;"
    "LDraw (*.ldr);;LDraw multi-part (*.mpd);;TrackDesigner (*.tdl);;4DBrix nControl (*.ncp);;All files (*)");
const char* kSaveFilter = QT_TRANSLATE_NOOP("bld::ui::MainWindow",
    "Collaborative Brick Layout Designer layout (*.bld-layout);;BlueBrick map (*.bbm);;LDraw (*.ldr);;LDraw multi-part (*.mpd);;TrackDesigner (*.tdl);;"
    "4DBrix nControl (*.ncp)");

// Where background images inside .bld-layout files are unpacked to.
QString layoutAssetDir() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/layout-assets");
}

// Open on a sheet that takes parts, by the rule both apps share. The
// file's own choice is kept for saving, so opening never changes a file.
void openOnAPartsSheet(core::Map& map) {
    if (const int start = startingSheet(map); start >= 0 && start != map.selectedLayerIndex) {
        const int saved = map.selectedLayerIndex;
        const auto& layers = map.layers();
        const core::Layer* l =
            saved >= 0 && saved < static_cast<int>(layers.size()) ? layers[saved].get() : nullptr;
        map.fileSelection = core::Map::FileSelection{ saved, l, l ? l->guid : QString() };
        map.selectedLayerIndex = start;
    }
}

}  // namespace

bool MainWindow::openFile(const QString& path) {
    if (!maybeSave()) return false;
    // Another layout replaces this one, once it is read: a file that can't
    // be opened leaves the open layout as it is, live and where it came from.
    const auto leaveThisLayout = [this] {
        forgetFileSource();
        if (live_ && live_->active()) {
            live_->close();
            updateLiveUi();
        }
    };
    mapView_->showOpening(tr("Reading the layout file."));
    if (isOtherMapFormat(path)) {
        auto ldraw = isTrackDesignerMap(path) ? import::readTrackDesignerMap(path, parts_)
                   : isFourDBrixMap(path)     ? import::readFourDBrixMap(path, parts_)
                                              : import::readLDrawMap(path, parts_);
        if (!ldraw.ok()) {
            mapView_->hideOpening();
            QMessageBox::warning(this, tr("Open failed"),
                                 tr("%1 couldn't be opened.\n\n%2").arg(fileNameOf(path), ldraw.error));
            return false;
        }
        leaveThisLayout();
        const int layerCount = static_cast<int>(ldraw.map->layers().size());
        clearActiveView();
        mapView_->loadMap(std::move(ldraw.map));
        layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
        modulesPanel_->setMap(mapView_->currentMap());
        currentFilePath_ = path;
        // Each file asks again before Save writes it in its own format.
        saveFormatChosen_ = false;
        keepCopiesBeforeSaving_ = ldraw.partlyRead ? QStringList{ path } : QStringList();
        mapView_->undoStack()->setClean();
        cleanUndoIndex_ = 0;
        updateTitle();
        showFileMessage(statusBar(), tr("Opened %1 — %2 sheets").arg(fileNameOf(path)).arg(layerCount), path);
        showOpenWarnings(path, ldraw.warnings);
        QSettings().setValue(QString::fromLatin1(kLastFileKey), path);
        pushRecentFile(path);
        return true;
    }
    if (import::isLayoutFile(path)) {
        auto layout = import::readLayoutFile(path, layoutAssetDir());
        if (!layout.ok()) {
            mapView_->hideOpening();
            QMessageBox::warning(this, tr("Open failed"),
                                 tr("%1 couldn't be opened.\n\n%2").arg(fileNameOf(path), layout.error));
            return false;
        }
        leaveThisLayout();
        takeInOriginals(layout.map->sidecar, layout.mapSha256, path);
        // Before the map, so its bricks find their parts.
        auto taken = takeInLayoutParts(layout.partFiles);
        QList<QPair<QString, QString>> renames;
        if (!taken.differing.isEmpty())
            taken.notes << resolvePartDifferences(taken.differing, layout.partFiles, &renames);
        showLoadedMap(std::move(layout.map), path, layout.warnings + taken.notes,
                      layout.partlyRead ? QStringList{ path } : QStringList());
        // Keep both: the layout's bricks switch to the copy kept beside
        // yours as an undo step, so the layout says it changed (and saving
        // keeps the new number) instead of opening looking saved.
        if (!renames.isEmpty() && mapView_->currentMap()) {
            auto* stack = mapView_->undoStack();
            stack->beginMacro(tr("Keep both copies of the layout's parts"));
            for (const auto& [from, to] : std::as_const(renames))
                stack->push(new edit::RenamePartCommand(*mapView_->currentMap(), from, to));
            stack->endMacro();
            updateTitle();
        }
        keptManifest_ = layout.manifest;
        fileSource_ = layout.source;
        if (fileSource_) offerLayoutSource(*fileSource_);
        return true;
    }
    auto result = saveload::readBbm(path);
    if (!result.ok()) {
        mapView_->hideOpening();
        QMessageBox::warning(this, tr("Open failed"),
                             tr("%1 couldn't be opened.\n\n%2").arg(fileNameOf(path), result.error));
        return false;
    }
    leaveThisLayout();
    QStringList warnings;
    if (!result.error.isEmpty()) warnings << result.error;
    // A sheet left out would be lost by saving over the file: it's copied first.
    QStringList keepCopies;
    if (result.skippedSheets > 0) keepCopies << path;

    // The sidecar beside it (labels, modules, the venue): optional. Its hash
    // of the .bbm says whether another program changed the map since.
    const QString sidecarPath = saveload::sidecarPathFor(path);
    if (QFile::exists(sidecarPath)) {
        QFile bf(path);
        QByteArray bbmBytes;
        if (bf.open(QIODevice::ReadOnly)) bbmBytes = bf.readAll();
        auto sres = saveload::readSidecar(sidecarPath, bbmBytes, result.map->sidecar);
        saveload::renameSidecarIds(result.map->sidecar, result.renamedIds);
        if (!sres.ok) {
            // Never deleted: the first save keeps it as a .bak.
            keepCopies << sidecarPath;
            warnings << tr("The labels, modules and venue saved beside it (%1) couldn't be read (%2).")
                            .arg(fileNameOf(sidecarPath), sres.error);
        } else {
            if (sres.hashMismatch)
                warnings << tr(
                    "The map was changed in another program since its labels, modules and venue were "
                    "saved, so some of them may not line up any more.");
            if (sres.newerVersion) warnings << saveload::newerSidecarWarning();
        }
    }

    takeInOriginals(result.map->sidecar, result.map->sidecar.bbmContentHashSha256, path);
    showLoadedMap(std::move(result.map), path, warnings, keepCopies);
    return true;
}

void MainWindow::takeInOriginals(core::Sidecar& sidecar, const QByteArray& mapSha256, const QString& file) {
    // A file from before names were kept has paths. They are this computer's
    // when the app's own earlier saves of that file have them too.
    QStringList also;
    if (!sidecar.pathsRead.isEmpty() && !file.isEmpty()) {
        const QList<SavedCopy> copies = FileBackups::copiesOf(file);
        for (qsizetype i = 0; i < std::min<qsizetype>(copies.size(), 10); ++i) {
            core::Sidecar was;
            if (import::isLayoutFile(copies[i].path)) import::readLayoutSidecar(copies[i].path, was);
            else if (!copies[i].sidecar.isEmpty()) saveload::readSidecar(copies[i].sidecar, {}, was);
            also << was.pathsRead.values();
        }
    }
    core::originals::takeIn(sidecar, core::originals::pictureScopeOfMap(mapSha256), also);
}

void MainWindow::rememberOriginals(const core::Map& map, bool picture) {
    // The picture goes by the map it is under (only worked out when there is one).
    QString scope;
    if (picture && core::originals::isPath(map.sidecar.backgroundImagePath)) {
        QBuffer bbm;
        bbm.open(QIODevice::WriteOnly);
        if (saveload::writeBbm(map, bbm).ok) scope = core::originals::pictureScopeOfMap(saveload::sha256Hex(bbm.data()));
    }
    core::originals::rememberFrom(map.sidecar, scope);
}

QStringList MainWindow::keepCopiesBefore(const QString& path) {
    // Copies of what the save is about to write over (or remove), when the
    // file was opened with something left out. Each is copied once.
    QStringList kept;
    const QStringList at{ path, saveload::sidecarPathFor(path) };
    for (const QString& file : at) {
        if (!keepCopiesBeforeSaving_.contains(file)) continue;
        if (!QFileInfo::exists(file)) {
            keepCopiesBeforeSaving_.removeAll(file);
            continue;
        }
        QString copy = file + QStringLiteral(".bak");
        for (int n = 2; QFileInfo::exists(copy); ++n) copy = file + QStringLiteral(".%1.bak").arg(n);
        if (QFile::copy(file, copy)) {
            kept << copy;
            keepCopiesBeforeSaving_.removeAll(file);
        }
    }
    return kept;
}

void MainWindow::showOpenWarnings(const QString& path, const QStringList& warnings) {
    const QString id = QStringLiteral("open-warnings");
    if (warnings.isEmpty()) {
        notices_->hideNotice(id);
        return;
    }
    QStringList lines;
    for (const QString& w : warnings) lines << QStringLiteral("• ") + w;
    if (!keepCopiesBeforeSaving_.isEmpty())
        lines << QString()
              << tr("Nothing is lost: when you save over it, a copy of the file as it was is kept "
                    "first, ending in .bak.");
    notices_->showNotice(id, tr("%1 opened with problems").arg(fileNameOf(path)),
                         lines.join(QLatin1Char('\n')), { NoticeAction{ tr("OK"), {} } });
    notices_->addHelp(id, QStringLiteral("file.openProblems"));
}

void MainWindow::showLoadedMap(std::unique_ptr<core::Map> map, const QString& path,
                               const QStringList& warnings, const QStringList& keepCopies) {
    const int layerCount = static_cast<int>(map->layers().size());
    const int nbItems = map->nbItems;
    openOnAPartsSheet(*map);
    // A file of a layout on a server, saved while a session ran there: a
    // copy, so the session is paused in it.
    if (const auto running = track::runningSessions(edit::sessionsOf(*map)); !running.empty() && !running.front().layout.isEmpty())
        saveload::pauseSessions(map->sidecar);
    clearActiveView();
    mapView_->loadMap(std::move(map));
    layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    modulesPanel_->setMap(mapView_->currentMap());
    currentFilePath_ = path;
    saveFormatChosen_ = false;
    keepCopiesBeforeSaving_ = keepCopies;
    mapView_->undoStack()->setClean();
    cleanUndoIndex_ = 0;
    updateTitle();
    showFileMessage(statusBar(),
                    tr("Opened %1 — %2 sheets, %3 items").arg(fileNameOf(path)).arg(layerCount).arg(nbItems),
                    path);
    showOpenWarnings(path, warnings);
    QSettings().setValue(QString::fromLatin1(kLastFileKey), path);
    pushRecentFile(path);
    makeSetsOfSetModules();
}

void MainWindow::makeSetsOfSetModules() {
    // Older builds wrapped a placed set (flex track, a train set...) in a
    // module, or left a flex track's two halves loose. A module that is
    // still exactly that set, and halves still joined at their hinge,
    // become a real set again, BlueBrick's group, as one undo step.
    auto* map = mapView_->currentMap();
    if (!map) return;
    auto sets = edit::findSetModules(*map, parts_);
    const int fromModules = static_cast<int>(sets.size());
    QSet<QString> taken;
    for (const auto& s : sets)
        for (auto it = s.parentOf.constBegin(); it != s.parentOf.constEnd(); ++it) taken.insert(it.key());
    for (auto& s : edit::findLooseSets(*map, parts_, taken)) sets.push_back(std::move(s));
    if (sets.empty()) return;
    const int loose = static_cast<int>(sets.size()) - fromModules;
    mapView_->undoStack()->push(edit::makeSetsCommand(*map, sets));
    modulesPanel_->setMap(map);
    QList<NoticeAction> actions;
    // On a live layout, undo goes through the shared document.
    actions << NoticeAction{ tr("Undo"), [this] {
                                if (live_ && live_->active()) live_->undo();
                                else mapView_->undoStep();
                            } };
    actions << NoticeAction{ tr("OK"), {} };
    QStringList what;
    if (fromModules > 0)
        what << tr("%n set(s) such as flex track were kept as modules by an older version.", nullptr,
                   fromModules);
    if (loose > 0) what << tr("%n flex track piece(s) had come apart into loose halves.", nullptr, loose);
    notices_->showNotice(
        QStringLiteral("sets-from-modules"), tr("Sets are sets again"),
        tr("%1 They are now sets: each one selects, moves and counts as one part, as in BlueBrick. "
           "Undo puts them back as they were.")
            .arg(what.join(QLatin1Char(' '))),
        actions);
}

void MainWindow::onOpen() {
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Open map"), {}, tr(kOpenFilter));
    core::paths::rememberChosen(path);
    if (!path.isEmpty()) openFile(path);
}

bool MainWindow::writeMapTo(const QString& path) {
    auto* map = mapView_->currentMap();
    if (!map) return false;
    const bool live = live_ && live_->active();
    // The same layout in another format beside it isn't a copy (chooseSaveFormat).
    const bool copy = live || (savingAs_ && !currentFilePath_.isEmpty() && QFileInfo(path) != QFileInfo(currentFilePath_));
    if (!copy || saveload::runningSession(map->sidecar).isEmpty()) return writeMapFile(path);
    // A session runs in the layout this is a copy of: paused in the copy. A
    // live layout stays as it is here; saved under a new name, the copy is
    // what is open.
    const QJsonArray sessions = map->sidecar.opsSessions, log = map->sidecar.opsLog;
    saveload::pauseSessions(map->sidecar);
    const bool saved = writeMapFile(path);
    // (Not saved whole, the copy can still be what is open: its labels,
    // modules and venue couldn't be written, but the .bbm was.)
    if (live || QFileInfo(currentFilePath_) != QFileInfo(path)) {
        map->sidecar.opsSessions = sessions;
        map->sidecar.opsLog = log;
    }
    refreshOps();
    return saved;
}

bool MainWindow::writeMapFile(const QString& path) {
    auto* map = mapView_->currentMap();
    if (!map) return false;
    // A file opened with something left out is copied before it's written over.
    const QStringList kept = keepCopiesBefore(path);
    const QString sidecarPath = saveload::sidecarPathFor(path);
    if (keepCopiesBeforeSaving_.contains(path) || keepCopiesBeforeSaving_.contains(sidecarPath)) {
        QMessageBox::warning(this, tr("Save failed"),
                             tr("A copy of %1 couldn't be kept before saving over it, so nothing was saved. "
                                "Use File › Save As… to save under a new name.")
                                 .arg(fileNameOf(path)));
        return false;
    }
    // The file as it was goes to its earlier saves first (FileBackups.h); a
    // copy that can't be made doesn't stop the save, and is said.
    QString backupError;
    const bool backedUp = FileBackups::keepBeforeSaving(path, &backupError);
    const auto saidKept = [this, kept, backedUp, backupError, path] {
        if (!backedUp) {
            notices_->showNotice(QStringLiteral("earlier-save"), tr("An earlier save couldn't be kept"),
                                 tr("%1 was saved, but the file as it was before couldn't be kept in "
                                    "File › Earlier Saves…: %2")
                                     .arg(fileNameOf(path), backupError),
                                 { NoticeAction{ tr("OK"), {} } });
            notices_->addHelp(QStringLiteral("earlier-save"), QStringLiteral("file.earlierSaves"));
        }
        if (kept.isEmpty()) return;
        QStringList names;
        for (const QString& k : kept) names << fileNameOf(k);
        notices_->showNotice(QStringLiteral("kept-copies"), tr("A copy was kept"),
                             tr("What couldn't be read is kept as it was in %1, beside the file.")
                                 .arg(names.join(QStringLiteral(", "))),
                             { NoticeAction{ tr("OK"), {} } });
        notices_->addHelp(QStringLiteral("kept-copies"), QStringLiteral("file.openProblems"));
    };
    if (isOtherMapFormat(path)) {
        QString err;
        const bool written = isTrackDesignerMap(path) ? import::writeTrackDesignerMap(*map, path, parts_, &err)
                           : isFourDBrixMap(path)     ? import::writeFourDBrixMap(*map, path, parts_, &err)
                                                      : import::writeLDrawMap(*map, path, parts_, &err);
        if (!written) {
            QMessageBox::warning(this, tr("Save failed"), err);
            return false;
        }
        currentFilePath_ = path;
        mapView_->undoStack()->setClean();
        updateTitle();
        showFileMessage(statusBar(), tr("Saved %1").arg(fileNameOf(path)), path, 3000);
        QSettings().setValue(QString::fromLatin1(kLastFileKey), path);
        pushRecentFile(path);
        autosave_.removeFile();
        saidKept();
        return true;
    }
    if (import::isLayoutFile(path)) {
        QString err;
        QStringList warnings;
        QString picture;
        if (!import::writeLayoutFile(*map, path, &err, &warnings, partsToEmbed(), manifestExtras(), &picture)) {
            QMessageBox::warning(this, tr("Save failed"), err);
            return false;
        }
        rememberOriginals(*map, picture.isEmpty());
        if (!warnings.isEmpty())
            QMessageBox::warning(this, tr("Saved with a problem"), warnings.join(QStringLiteral("\n")));
        currentFilePath_ = path;
        mapView_->undoStack()->setClean();
        updateTitle();
        // Which picture went along, by name and folder. One the layout brought
        // itself has no name of its own.
        const bool own = QDir::cleanPath(picture).startsWith(QDir::cleanPath(layoutAssetDir()) + QLatin1Char('/'));
        if (picture.isEmpty() || own)
            showFileMessage(statusBar(), tr("Saved %1").arg(fileNameOf(path)), path, 3000);
        else
            showFileMessage(statusBar(),
                            tr("Saved %1 with its background picture %2 (from %3)")
                                .arg(fileNameOf(path), core::paths::fileNameOf(picture), core::paths::folderOf(picture)),
                            path, 8000);
        QSettings().setValue(QString::fromLatin1(kLastFileKey), path);
        pushRecentFile(path);
        autosave_.removeFile();
        saidKept();
        return true;
    }
    auto res = saveload::writeBbm(*map, path);
    if (!res.ok) {
        QMessageBox::warning(this, tr("Save failed"), res.error);
        return false;
    }

    // Sidecar: always write when the map carries fork-only metadata; clean up
    // any stale sidecar if the map no longer has any (one that couldn't be
    // read was copied above).
    bool all = true;
    if (!map->sidecar.isEmpty()) {
        QFile bf(path);
        QString err;
        all = bf.open(QIODevice::ReadOnly);
        if (!all) err = bf.errorString();
        else all = saveload::writeSidecar(sidecarPath, bf.readAll(), map->sidecar, &err);
        if (all) rememberOriginals(*map, true);
        if (!all)
            QMessageBox::warning(
                this, tr("Saved with a problem"),
                tr("%1 was saved, but its labels, modules and venue (%2) couldn't be:\n%3")
                    .arg(fileNameOf(path), fileNameOf(sidecarPath), err));
    } else if (QFile::exists(sidecarPath)) {
        QFile::remove(sidecarPath);
    }

    if (!all) {
        // Half of it is only in the app still: not saved, so closing asks,
        // and the autosave goes on keeping it.
        currentFilePath_ = path;
        mapView_->undoStack()->resetClean();
        updateTitle();
        performAutosaveThrottled();
        saidKept();
        return false;
    }

    currentFilePath_ = path;
    mapView_->undoStack()->setClean();
    updateTitle();
    showFileMessage(statusBar(), tr("Saved %1").arg(fileNameOf(path)), path, 3000);
    QSettings().setValue(QString::fromLatin1(kLastFileKey), path);
    pushRecentFile(path);
    // Manual save supersedes this layout's autosave.
    autosave_.removeFile();
    saidKept();
    return true;
}

QMap<QString, QByteArray> MainWindow::partsToEmbed() const {
    const auto* map = mapView_->currentMap();
    return map ? import::layoutPartFiles(*map, parts_, defaultVendoredPartsRoot()) : QMap<QString, QByteArray>();
}

QString MainWindow::layoutPartsFolder() {
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/layout-parts");
    // The folder joins the library paths once, so its parts stay after a restart.
    QStringList paths = loadUserLibraryPaths();
    if (!paths.contains(dir)) {
        paths << dir;
        saveUserLibraryPaths(paths);
    }
    return dir;
}

MainWindow::LayoutPartsTaken MainWindow::takeInLayoutParts(const QMap<QString, QByteArray>& files) {
    if (files.isEmpty()) return {};
    const QString dir =
        QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/layout-parts");
    const auto installed = import::installLayoutParts(files, dir, parts_);
    if (!installed.newParts.isEmpty()) {
        layoutPartsFolder();
        for (const auto& xml : installed.newParts) registerImportedPart(xml);
    }
    LayoutPartsTaken taken;
    taken.differing = installed.differing;
    if (!installed.newParts.isEmpty())
        taken.notes << tr("%n part(s) from the layout added to your parts", nullptr,
                          static_cast<int>(installed.newParts.size()));
    if (!installed.failed.isEmpty())
        taken.notes << tr("could not save %1").arg(installed.failed.join(QStringLiteral(", ")));
    return taken;
}

QString MainWindow::matchingKeptCopy(const QString& key, const QMap<QString, QByteArray>& theirs) const {
    // Their files by type (xml, gif, …) against each <number>-N<.color> copy.
    QMap<QString, QByteArray> want;
    for (auto it = theirs.constBegin(); it != theirs.constEnd(); ++it)
        want.insert(QFileInfo(it.key()).suffix().toLower(), it.value());
    const int dot = key.lastIndexOf(QLatin1Char('.'));
    const bool hasColor = dot > 0 && dot < key.size() - 1;
    const QString number = hasColor ? key.left(dot) : key;
    const QString color = hasColor ? key.mid(dot) : QString();
    for (int n = 2; n < 1000; ++n) {
        const QString candidate = number + QLatin1Char('-') + QString::number(n) + color;
        if (!parts_.metadata(candidate)) break;
        QMap<QString, QByteArray> have;
        const auto files = import::libraryFilesOfPart(parts_, candidate);
        for (auto it = files.constBegin(); it != files.constEnd(); ++it)
            have.insert(QFileInfo(it.key()).suffix().toLower(), it.value());
        if (have == want) return candidate;
    }
    return {};
}

QStringList MainWindow::resolvePartDifferences(const QStringList& keys,
                                               const QMap<QString, QByteArray>& files,
                                               QList<QPair<QString, QString>>* renames) {
    QList<PartDifferencesDialog::Row> rows;
    for (const auto& key : keys)
        rows.append({ key, import::libraryFilesOfPart(parts_, key), import::filesOfPart(files, key) });
    PartDifferencesDialog dialog(rows, this);
    if (dialog.exec() != QDialog::Accepted)
        return { tr("your own %1 kept, which differ from the layout's").arg(keys.join(QStringLiteral(", "))) };

    const auto choices = dialog.choices();
    const QString stamp = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)
        + QStringLiteral("/replaced-parts/") + QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
    QString backupDir = stamp;
    for (int n = 2; QFileInfo::exists(backupDir); ++n) backupDir = stamp + QLatin1Char('-') + QString::number(n);
    QStringList kept, replaced, added, failed;
    for (const auto& key : keys) {
        const auto choice = choices.value(key, PartDifferencesDialog::Choice::KeepMine);
        const auto theirs = import::filesOfPart(files, key);
        if (choice == PartDifferencesDialog::Choice::UseLayouts) {
            const auto meta = parts_.metadata(key);
            QString error;
            if (!meta || !import::replaceLocalPart(meta->xmlFilePath, theirs, backupDir, &error)) {
                failed << key;
                continue;
            }
            registerImportedPart(meta->xmlFilePath);
            replaced << key;
        } else if (choice == PartDifferencesDialog::Choice::KeepBoth) {
            QString stem;
            for (auto it = theirs.constBegin(); it != theirs.constEnd(); ++it)
                if (it.key().endsWith(QLatin1String(".xml"), Qt::CaseInsensitive)) stem = QFileInfo(it.key()).completeBaseName();
            const bool set = stem.endsWith(QLatin1String(".set"), Qt::CaseInsensitive);
            // A copy kept the last time this layout was opened: the same
            // again, so it's used instead of adding another -N copy each time.
            const QString reuse = matchingKeptCopy(key, theirs);
            QString newKey = reuse;
            if (newKey.isEmpty()) {
                newKey = import::unusedPartKey(key, parts_);
                const QString xml =
                    stem.isEmpty()
                        ? QString()
                        : import::installPartAs(theirs, stem,
                                                newKey + (set ? QStringLiteral(".set") : QString()),
                                                layoutPartsFolder());
                if (xml.isEmpty() || registerImportedPart(xml).isEmpty()) {
                    failed << key;
                    continue;
                }
            }
            if (renames) renames->append({ key, newKey });
            added << tr("%1 as %2").arg(key, newKey);
        } else {
            kept << key;
        }
    }
    QStringList notes;
    if (!replaced.isEmpty())
        notes << tr("the layout's %1 replaced yours (backed up in %2)").arg(replaced.join(QStringLiteral(", ")), backupDir);
    if (!added.isEmpty()) notes << tr("the layout's %1 added").arg(added.join(QStringLiteral(", ")));
    if (!kept.isEmpty()) notes << tr("your own %1 kept").arg(kept.join(QStringLiteral(", ")));
    if (!failed.isEmpty()) notes << tr("could not take the layout's %1").arg(failed.join(QStringLiteral(", ")));
    return notes;
}

bool MainWindow::onSave() {
    if (!mapView_->currentMap()) return false;
    // A server module open for changing: Save makes a new version of it.
    if (!editingModule_.id.isEmpty()) return saveEditedModule();
    if (currentFilePath_.isEmpty()) return onSaveAs();
    if (!import::isLayoutFile(currentFilePath_) && !saveFormatChosen_) return chooseSaveFormat();
    return writeMapTo(currentFilePath_);
}

bool MainWindow::chooseSaveFormat() {
    const QFileInfo info(currentFilePath_);
    const QString native = info.dir().filePath(info.completeBaseName() + QStringLiteral(".bld-layout"));
    QMessageBox box(
        QMessageBox::Question, tr("Save layout"),
        tr("%1 is a %2 file.\n\n"
           "Save it as a Collaborative Brick Layout Designer layout (%3) to keep everything in one file: "
           "labels, modules, the venue and the background image included.\n\n"
           "Keep it as %2 if you still open it in another program; File › Export as BlueBrick Map (.bbm)… "
           "can make a .bbm copy at any time.")
            .arg(info.fileName(), info.suffix().toLower().prepend(QLatin1Char('.')),
                 QFileInfo(native).fileName()),
        QMessageBox::Cancel, this);
    QPushButton* switchBtn = box.addButton(tr("Save as .bld-layout"), QMessageBox::AcceptRole);
    QPushButton* keepBtn = box.addButton(tr("Keep %1").arg(info.suffix().toLower().prepend(QLatin1Char('.'))),
                                  QMessageBox::DestructiveRole);
    box.setDefaultButton(switchBtn);
    help::addToMessageBox(&box, QStringLiteral("download.formats"));
    box.exec();
    if (box.clickedButton() == keepBtn) {
        saveFormatChosen_ = true;
        return writeMapTo(currentFilePath_);
    }
    if (box.clickedButton() != switchBtn) return false;
    if (QFile::exists(native)
        && QMessageBox::question(this, tr("Save layout"), tr("%1 already exists. Replace it?").arg(native))
               != QMessageBox::Yes)
        return false;
    return writeMapTo(native);
}

void MainWindow::onExportBbm() {
    auto* map = mapView_->currentMap();
    if (!map) return;
    const QFileInfo info(currentFilePath_);
    const QString suggested = currentFilePath_.isEmpty()
        ? QStringLiteral("layout.bbm")
        : info.dir().filePath(info.completeBaseName() + QStringLiteral(".bbm"));
    QString path = QFileDialog::getSaveFileName(this, tr("Export BlueBrick map"), suggested,
                                                tr("BlueBrick map (*.bbm)"));
    if (path.isEmpty()) return;
    path = withEnding(this, path, QStringLiteral(".bbm"));
    if (path.isEmpty()) return;
    // BlueBrick has no labels, modules, venues or background images.
    QStringList lost;
    if (!map->sidecar.anchoredLabels.empty()) lost << tr("anchored labels");
    if (!map->sidecar.modules.empty()) lost << tr("modules");
    if (map->sidecar.venue) lost << tr("the venue");
    if (!map->sidecar.backgroundImagePath.isEmpty()) lost << tr("the background image");
    if (!map->sidecar.views.empty()) lost << tr("saved views");
    if (!map->sidecar.sets.empty()) lost << tr("which version each set came from");
    if (!map->sidecar.switchStates.isEmpty()) lost << tr("switch settings");
    if (!map->sidecar.routes.empty()) lost << tr("routes");
    if (!map->sidecar.trains.empty()) lost << tr("trains");
    if (!map->sidecar.rollingStock.empty()) lost << tr("rolling stock");
    if (!map->sidecar.layoutPlaces.isEmpty()
        || std::any_of(map->sidecar.modules.begin(), map->sidecar.modules.end(), [](const core::Module& m) { return !m.places.isEmpty(); }))
        lost << tr("places");
    if (!map->sidecar.waybills.isEmpty()) lost << tr("waybills");
    if (!map->sidecar.opsJobs.isEmpty()) lost << tr("jobs");
    if (!map->sidecar.opsSessions.isEmpty()) lost << tr("operating sessions");
    if (map->sidecar.trainScale) lost << tr("the train scale");
    if (!lost.isEmpty()) {
        QMessageBox box(QMessageBox::Question, tr("Export BlueBrick map"),
                        tr("BlueBrick can't hold %1, so the .bbm leaves them out. "
                           "Your layout keeps them.\n\nExport anyway?").arg(lost.join(QStringLiteral(", "))),
                        QMessageBox::Yes | QMessageBox::No, this);
        help::addToMessageBox(&box, QStringLiteral("download.bbm"));
        if (box.exec() != QMessageBox::Yes) return;
    }
    const auto res = saveload::writeBbm(*map, path);
    if (!res.ok) {
        QMessageBox::warning(this, tr("Export failed"), res.error);
        return;
    }
    showFileMessage(statusBar(), tr("Exported %1").arg(fileNameOf(path)), path, 4000);
}

bool MainWindow::onSaveAs() {
    if (!mapView_->currentMap()) return false;
    QString selectedFilter;
    // Offer the native format first, even for a file opened as something else.
    const QFileInfo current(currentFilePath_);
    const QString suggested = currentFilePath_.isEmpty()
        ? QString()
        : current.dir().filePath(current.completeBaseName() + QStringLiteral(".bld-layout"));
    QString path = QFileDialog::getSaveFileName(
        this, tr("Save map"), suggested, tr(kSaveFilter), &selectedFilter);
    if (path.isEmpty()) return false;
    core::paths::rememberChosen(path);
    path = withEnding(this, path,
                      selectedFilter.contains(QStringLiteral("*.mpd"))   ? QStringLiteral(".mpd")
                      : selectedFilter.contains(QStringLiteral("*.ldr")) ? QStringLiteral(".ldr")
                      : selectedFilter.contains(QStringLiteral("*.tdl")) ? QStringLiteral(".tdl")
                      : selectedFilter.contains(QStringLiteral("*.ncp")) ? QStringLiteral(".ncp")
                      : selectedFilter.contains(QStringLiteral("*.bbm")) ? QStringLiteral(".bbm")
                                                                         : QStringLiteral(".bld-layout"),
                      { QStringLiteral(".bld-layout"), QStringLiteral(".bbm"), QStringLiteral(".ldr"),
                        QStringLiteral(".mpd"), QStringLiteral(".tdl"), QStringLiteral(".ncp") });
    if (path.isEmpty()) return false;
    // As in BlueBrick: other formats can't hold everything a .bbm does.
    const QString warnKey = QStringLiteral("general/warnNonBbmSave");
    if (!path.endsWith(QStringLiteral(".bbm"), Qt::CaseInsensitive) && !import::isLayoutFile(path)
        && QSettings().value(warnKey, true).toBool()) {
        QMessageBox box(QMessageBox::Question, tr("Save as %1").arg(QFileInfo(path).suffix().toUpper()),
            tr("This format can't store everything in the map: text, area and grid sheets, "
               "module / label / venue data and parts the format has no equivalent for are lost, "
               "and sheet names may change. Keep a .bbm copy if you need them.\n\nSave anyway?"),
            QMessageBox::Yes | QMessageBox::No, this);
        auto* dontAsk = new QCheckBox(tr("Don't show this again"), &box);
        box.setCheckBox(dontAsk);
        const int answer = box.exec();
        if (dontAsk->isChecked()) QSettings().setValue(warnKey, false);
        if (answer != QMessageBox::Yes) return false;
    }
    saveFormatChosen_ = true;  // picked here
    savingAs_ = true;
    const bool saved = writeMapTo(path);
    savingAs_ = false;
    return saved;
}

bool MainWindow::maybeSave() {
    // Saved or discarded, the layout's autosave isn't needed any more (only
    // this window's own goes), and the next layout gets one of its own.
    if (!mapView_->currentMap() || mapView_->undoStack()->isClean()) {
        autosave_.release();
        return true;
    }
    const auto btn = QMessageBox::question(
        this, tr("Unsaved changes"),
        tr("The current layout has unsaved changes. Save before continuing?"),
        QMessageBox::Save | QMessageBox::Discard | QMessageBox::Cancel);
    if (btn == QMessageBox::Save) {
        if (!onSave()) return false;
        autosave_.release();
        return true;
    }
    if (btn == QMessageBox::Discard) {
        autosave_.release();
        return true;
    }
    return false;
}

void MainWindow::closeEvent(QCloseEvent* e) {
    if (!maybeSave()) { e->ignore(); return; }
    // Persist window geometry + dock layout for the next launch.
    QSettings s;
    s.beginGroup(QStringLiteral("ui"));
    s.setValue(QStringLiteral("geometry"), saveGeometry());
    s.setValue(QStringLiteral("state"),    saveState());
    s.endGroup();
    e->accept();
}

void MainWindow::ensureDocument() {
    if (mapView_->currentMap()) return;
    onNew();
}

void MainWindow::onNew() {
    newDocument();
}

bool MainWindow::newDocument() {
    if (!maybeSave()) return false;
    forgetFileSource();
    // Another layout replaces the live one: leave the server session.
    if (live_ && live_->active()) {
        live_->close();
        updateLiveUi();
    }

    // If the user configured a "new map template" file in Preferences
    // (general/newMapTemplate), load that as the starting point — vanilla
    // BlueBrick's StartNewFileUsingDefaultTemplate parity.
    const QString templatePath =
        QSettings().value(QStringLiteral("general/newMapTemplate")).toString();
    if (!templatePath.isEmpty() && QFile::exists(templatePath)) {
        auto res = saveload::readBbm(templatePath);
        if (res.ok() && res.map) {
            clearActiveView();
            mapView_->loadMap(std::move(res.map));
            layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
            modulesPanel_->setMap(mapView_->currentMap());
            currentFilePath_.clear();
            mapView_->undoStack()->clear();
            mapView_->undoStack()->setClean();
            updateTitle();
            statusBar()->showMessage(tr("New layout from template %1").arg(templatePath), 3000);
            return true;
        }
    }

    auto blank = std::make_unique<core::Map>();
    // BlueBrick's StartNewFile defaults: cornflower-blue background + a
    // Grid layer at the bottom + a Bricks layer on top. Grid first so
    // it renders behind the bricks; bricks are the active layer so
    // drop-onto-map works immediately. Use fromKnown so the saved .bbm
    // preserves the "CornflowerBlue" name vanilla recognises.
    blank->backgroundColor = core::ColorSpec::fromKnown(
        QColor(100, 149, 237), QStringLiteral("CornflowerBlue"));
    auto grid = std::make_unique<core::LayerGrid>();
    grid->guid = core::newBbmId();
    grid->name = tr("Grid");
    blank->layers().push_back(std::move(grid));
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    layer->name = tr("Layout");  // as the web names a blank layout's first sheet
    blank->layers().push_back(std::move(layer));
    blank->selectedLayerIndex = static_cast<int>(blank->layers().size()) - 1;
    blank->nbItems = 0;
    clearActiveView();
    mapView_->loadMap(std::move(blank));
    layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    modulesPanel_->setMap(mapView_->currentMap());
    currentFilePath_.clear();
    mapView_->undoStack()->clear();
    mapView_->undoStack()->setClean();
    updateTitle();
    statusBar()->showMessage(tr("New layout"), 3000);
    return true;
}

void MainWindow::startLayoutFromVenue(const core::Venue& venue) {
    if (!newDocument()) return;
    auto* m = mapView_->currentMap();
    if (!m) return;
    core::Venue v = venue;
    v.enabled = true;
    // The venue is part of the new layout's starting point, like the
    // template, so it isn't an undo step and the layout starts clean.
    mapView_->undoStack()->push(new edit::SetVenueCommand(*m, std::make_optional(v)));
    mapView_->undoStack()->clear();
    mapView_->undoStack()->setClean();
    statusBar()->showMessage(tr("New layout from venue \"%1\"").arg(v.name), 3000);
}

// ---------- Part-list export / About --------------------------------------

void MainWindow::onExportPartList() {
    auto* map = mapView_->currentMap();
    if (!map) return;
    QSettings settings;
    edit::PartListOptions options;
    options.splitPerLayer = settings.value(QStringLiteral("partList/splitPerLayer"), false).toBool();
    options.includeHiddenLayers = settings.value(QStringLiteral("partList/includeHiddenLayers"), true).toBool();
    options.budget = budget_->budget();
    options.defaultBudgetIsInfinite = BudgetSession::defaultBudgetIsInfinite();
    const auto groups = edit::buildPartList(*map, parts_, options);
    if (groups.empty() || (groups.size() == 1 && groups.front().rows.empty())) {
        QMessageBox::information(this, tr("Export part list"),
            tr("The current layout contains no bricks."));
        return;
    }
    // As BlueBrick: .txt and .csv by extension, HTML otherwise.
    QString selectedFilter;
    const QString base = currentFilePath_.isEmpty() ? QStringLiteral("parts") : QFileInfo(currentFilePath_).completeBaseName();
    QString path = QFileDialog::getSaveFileName(
        this, tr("Export part list"), base + QStringLiteral(".html"),
        tr("HTML (*.html *.htm);;Text (*.txt);;CSV (*.csv)"), &selectedFilter);
    if (path.isEmpty()) return;
    path = withEnding(this, path,
                      selectedFilter.contains(QStringLiteral("*.txt"))   ? QStringLiteral(".txt")
                      : selectedFilter.contains(QStringLiteral("*.csv")) ? QStringLiteral(".csv")
                                                                         : QStringLiteral(".html"),
                      { QStringLiteral(".html"), QStringLiteral(".htm"), QStringLiteral(".txt"), QStringLiteral(".csv") });
    if (path.isEmpty()) return;
    const QString suffix = QFileInfo(path).suffix().toLower();
    const QString mapName = currentFilePath_.isEmpty() ? tr("Untitled.bbm") : QFileInfo(currentFilePath_).fileName();
    const QString title = tr("Part List for file \"%1\"").arg(mapName);
    const bool hasBudget = options.budget != nullptr;
    QString text;
    if (suffix == QLatin1String("txt")) {
        text = edit::partListText(*map, groups, title, hasBudget);
    } else if (suffix == QLatin1String("csv")) {
        text = edit::partListCsv(groups, hasBudget);
    } else {
        text = edit::partListHtml(*map, groups, title, hasBudget, [this](const QString& part) {
            const QPixmap pm = parts_.picture(part, 160);
            if (pm.isNull()) return QImage();
            return pm.toImage().scaled(160, 160, Qt::KeepAspectRatio, Qt::SmoothTransformation);
        });
    }
    QSaveFile f(path);
    const QByteArray bytes = text.toUtf8();
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size() || !f.commit()) {
        QMessageBox::warning(this, tr("Export failed"),
            tr("Cannot write %1: %2").arg(path, f.errorString()));
        return;
    }
    int kinds = 0, total = 0;
    for (const auto& g : groups) { kinds += static_cast<int>(g.rows.size()); total += g.total.count; }
    showFileMessage(statusBar(), tr("Exported %1 part rows, %2 bricks, to %3").arg(kinds).arg(total).arg(fileNameOf(path)), path, 5000);
}

void MainWindow::onAbout() {
    QMessageBox::about(this, tr("About Collaborative Brick Layout Designer"),
        tr("<h3>Collaborative Brick Layout Designer</h3>"
           "<p>Cross-platform C++/Qt 6 fork of <b>BlueBrick</b> by Alban Nanty and contributors.</p>"
           "<p>Adds modules, labels, venues and live editing with your club, and saves everything "
           "in one <i>.bld-layout</i> file. It still opens and exports BlueBrick <i>.bbm</i> files.</p>"
           "<p><b>Made with AI.</b> Much of this app was written with the help of AI "
           "(Anthropic's Claude), directed and reviewed by a person. It is tested, but it can "
           "still contain mistakes. Please report any you find.</p>"
           "<p>Licensed under GPL-3.0, like BlueBrick.</p>"
           "<p>Parts library: %1 parts indexed.</p>")
        .arg(parts_.partCount())
        + QStringLiteral("<p>%1 · <a href=\"%2\">%3</a></p>")
              .arg(versionLine(QCoreApplication::applicationVersion(), core::buildChannel()).toHtmlEscaped(),
                   core::thirdPartyNoticesUrl().toHtmlEscaped(), tr("Third-party licenses"))
        + QStringLiteral("<p>%1</p>").arg(help::sourceLinksHtml()));
}

// ---------- Recent files ---------------------------------------------------

void MainWindow::rebuildRecentMenu() {
    if (!recentMenu_) return;
    recentMenu_->clear();
    const QStringList list = QSettings().value(kRecentListKey).toStringList();
    // Which server each one came from, when it came from one.
    const QVariantMap servers = QSettings().value(QLatin1String(kRecentServersKey)).toMap();
    const sync::ServerList known = sync::ServerList::load();
    for (const QString& p : list) {
        QString label = QFileInfo(p).fileName();
        if (const QString server = servers.value(p).toString(); !server.isEmpty()) {
            const sync::ServerEntry* e = known.find(QUrl(server));
            label = tr("%1 — on %2").arg(label, e ? e->label() : QUrl(server).host());
        }
        QAction* act = recentMenu_->addAction(label);
        act->setToolTip(p);
        connect(act, &QAction::triggered, this, [this, p] {
            if (QFileInfo::exists(p)) {
                openFile(p);
                return;
            }
            // Moved, renamed or deleted since: say so, and take it off the list.
            QSettings s;
            QStringList recent = s.value(kRecentListKey).toStringList();
            recent.removeAll(p);
            s.setValue(kRecentListKey, recent);
            QMessageBox::information(
                this, tr("File not found"),
                tr("%1 isn't there any more. It may have been moved, renamed or deleted, so it's "
                   "been taken off the recent files.\n\n%2")
                    .arg(QFileInfo(p).fileName(), p));
            rebuildRecentMenu();
        });
    }
    if (list.isEmpty()) {
        auto* empty = recentMenu_->addAction(tr("(no recent files)"));
        empty->setEnabled(false);
    } else {
        recentMenu_->addSeparator();
        auto* clear = recentMenu_->addAction(tr("Clear Menu"));
        connect(clear, &QAction::triggered, this, [this]{
            QSettings().remove(QString::fromLatin1(kRecentListKey));
            QSettings().remove(QString::fromLatin1(kRecentServersKey));
            rebuildRecentMenu();
        });
    }
}

void MainWindow::pushRecentFile(const QString& path) {
    QSettings s;
    QStringList list = s.value(kRecentListKey).toStringList();
    list.removeAll(path);
    list.prepend(path);
    while (list.size() > kRecentMax) list.removeLast();
    s.setValue(kRecentListKey, list);
    // Remember the server it belongs to (none for a local layout).
    QVariantMap servers = s.value(QLatin1String(kRecentServersKey)).toMap();
    const auto source = manifestExtras().source;
    if (source && !source->server.isEmpty()) servers.insert(path, source->server);
    else servers.remove(path);
    for (auto it = servers.begin(); it != servers.end();) it = list.contains(it.key()) ? std::next(it) : servers.erase(it);
    s.setValue(QLatin1String(kRecentServersKey), servers);
    rebuildRecentMenu();
}

// ---------- Autosave + restore ---------------------------------------------

bool MainWindow::performAutosave() {
    const auto* map = mapView_->currentMap();
    if (!map || mapView_->undoStack()->isClean()) return false;
    const QString path = autosave_.path();
    QString error;
    QString picture;
    if (!import::writeLayoutFile(*map, path, &error, nullptr, partsToEmbed(), manifestExtras(), &picture)) {
        // Said where it stays seen: a failed autosave used to pass unnoticed.
        if (autosaveLabel_) {
            autosaveLabel_->setText(tr("Autosave failed"));
            autosaveLabel_->setToolTip(tr("Your changes couldn't be kept for recovery: %1").arg(error));
        }
        statusBar()->showMessage(tr("Autosave failed: %1").arg(error), 8000);
        return false;
    }
    rememberOriginals(*map, picture.isEmpty());
    // Which file it was editing, so a recovery names it.
    autosave_.noteWritten(currentFilePath_);
    if (autosaveLabel_) {
        autosaveLabel_->setText(
            tr("Autosaved %1").arg(QTime::currentTime().toString(QStringLiteral("HH:mm"))));
        autosaveLabel_->setToolTip(tr("Last successful autosave time"));
    }
    statusBar()->showMessage(tr("Autosaved (%1)").arg(QTime::currentTime().toString("HH:mm:ss")), 2000);
    return true;
}

// Called on every undo-stack mutation: one save a few seconds after the
// first edit of a burst, which takes in every edit made until then, so at
// most ~5 s of work is at risk on a crash. (It used to save the first edit
// and drop the rest until the 60 s tick.)
void MainWindow::performAutosaveThrottled() {
    if (!autosaveSoon_) {
        autosaveSoon_ = new QTimer(this);
        autosaveSoon_->setSingleShot(true);
        autosaveSoon_->setInterval(kAutosaveDelayMs);
        connect(autosaveSoon_, &QTimer::timeout, this, &MainWindow::performAutosave);
    }
    if (!autosaveSoon_->isActive()) autosaveSoon_->start();
}

bool MainWindow::offerRecovery() {
    const QList<AutosaveLeftover> leftovers = AutosaveSlot::leftovers();
    if (leftovers.isEmpty()) return false;
    RecoverDialog dialog(leftovers, this);
    dialog.exec();
    const auto chosen = dialog.chosen();
    const qsizetype more = dialog.remaining().size();
    const bool recovered = chosen && recover(*chosen);
    if (more > 0) {
        notices_->showNotice(QStringLiteral("recover-more"), tr("More unsaved work"),
                             tr("%n more layout(s) with unsaved changes can be recovered any time from "
                                "File › Recover Unsaved Work….",
                                nullptr, static_cast<int>(more)),
                             { NoticeAction{ tr("Show"), [this] { onRecoverUnsavedWork(); } },
                               NoticeAction{ tr("Later"), {} } });
        notices_->addHelp(QStringLiteral("recover-more"), QStringLiteral("file.recover"));
    }
    return recovered;
}

void MainWindow::onRecoverUnsavedWork() {
    notices_->hideNotice(QStringLiteral("recover-more"));
    RecoverDialog dialog(AutosaveSlot::leftovers(), this);
    dialog.exec();
    if (const auto chosen = dialog.chosen()) {
        if (!maybeSave()) return;
        recover(*chosen);
    }
}

bool MainWindow::recover(const AutosaveLeftover& leftover) {
    // The autosave is a whole layout file: labels, modules and venue included.
    auto result = import::readLayoutFile(leftover.layoutPath, layoutAssetDir());
    if (!result.ok()) {
        QMessageBox::warning(
            this, tr("Recovery failed"),
            tr("The unsaved changes to %1 couldn't be read: %2\n\nThey are kept, so you can try again "
               "from File › Recover Unsaved Work….")
                .arg(leftover.displayName(), result.error));
        return false;
    }
    // The layout before it was saved or discarded (maybeSave): its undo
    // history goes first, so clearing it can't clear the recovered changes.
    mapView_->undoStack()->clear();
    // Before the layout is shown: its autosave becomes this window's, so
    // its next autosave and its save go to that file.
    if (!autosave_.adopt(leftover)) {
        QMessageBox::information(
            this, tr("Recover unsaved work"),
            tr("Another copy of the app is already recovering %1.").arg(leftover.displayName()));
        return false;
    }
    forgetFileSource();
    if (live_ && live_->active()) {
        live_->close();
        updateLiveUi();
    }
    takeInOriginals(result.map->sidecar, result.mapSha256, leftover.sourceFile);
    openOnAPartsSheet(*result.map);
    clearActiveView();
    mapView_->loadMap(std::move(result.map));
    layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    modulesPanel_->setMap(mapView_->currentMap());
    // The autosave kept the source and manifest of what was being edited.
    keptManifest_ = result.manifest;
    fileSource_ = result.source;
    keepCopiesBeforeSaving_.clear();

    // Save goes to the file that was being edited, not the autosave, and
    // the layout is unsaved: the title says so, closing asks, and autosave
    // goes on keeping it.
    const QString source = leftover.sourceFile;
    currentFilePath_ = source;
    saveFormatChosen_ = false;
    mapView_->undoStack()->resetClean();
    if (!source.isEmpty()) pushRecentFile(source);
    updateTitle();

    const QString text =
        source.isEmpty()
            ? tr("Recovered the unsaved new layout. Save it to keep it.")
            : tr("Recovered the unsaved changes to %1. Save to keep them.").arg(fileNameOf(source));
    showFileMessage(statusBar(), text, source.isEmpty() ? leftover.layoutPath : source, 8000);
    return true;
}

// ---------- Earlier saves (FileBackups.h) ------------------------------------

void MainWindow::onEarlierSaves() {
    EarlierSavesDialog dialog(currentFilePath_, this);
    if (dialog.exec() != QDialog::Accepted) return;
    const std::optional<SavedCopy> chosen = dialog.chosen();
    if (!chosen) return;
    const SavedCopy& copy = *chosen;
    const QString file = dialog.file();
    if (dialog.action() == EarlierSavesDialog::Action::OpenCopy) {
        openSavedCopy(copy, file);
        return;
    }
    // Put back: the open layout's unsaved changes are asked about first when it is that file.
    const bool isOpen = !currentFilePath_.isEmpty() && QFileInfo(currentFilePath_) == QFileInfo(file);
    if (isOpen) {
        if (!maybeSave()) return;
        mapView_->undoStack()->setClean();
    }
    QString error;
    if (!FileBackups::restore(copy, file, &error)) {
        QMessageBox::warning(this, tr("Put back failed"),
                             tr("The earlier save couldn't be put back in place of %1: %2").arg(fileNameOf(file), error));
        return;
    }
    if (isOpen) openFile(file);
    showFileMessage(statusBar(),
                    tr("Put back the save of %1 from %2. The file as it was is kept in File › Earlier Saves….")
                        .arg(fileNameOf(file), RecoverDialog::whenText(copy.at)),
                    file, 8000);
}

bool MainWindow::openSavedCopy(const SavedCopy& copy, const QString& file) {
    if (!openFile(copy.path)) return false;
    // A new, unsaved layout: Save asks where, and never writes into the copies' folder.
    QSettings s;
    QStringList recent = s.value(kRecentListKey).toStringList();
    recent.removeAll(copy.path);
    s.setValue(kRecentListKey, recent);
    if (s.value(QString::fromLatin1(kLastFileKey)).toString() == copy.path) s.remove(QString::fromLatin1(kLastFileKey));
    rebuildRecentMenu();
    currentFilePath_.clear();
    saveFormatChosen_ = false;
    pauseCopiedSession();
    mapView_->undoStack()->resetClean();
    updateTitle();
    showFileMessage(statusBar(),
                    tr("Opened the save of %1 from %2 as a new layout. Use Save As to keep it; %1 itself is as it was.")
                        .arg(fileNameOf(file), RecoverDialog::whenText(copy.at)),
                    file, 10000);
    return true;
}

// ---------- Where a layout file came from ------------------------------------

void MainWindow::forgetFileSource() {
    // Another document: the module that was open for changing isn't any more.
    clearEditingModule();
    keptManifest_ = {};
    fileSource_.reset();
    if (notices_) {
        notices_->hideNotice(QStringLiteral("layoutSource"));
        notices_->hideNotice(QStringLiteral("live-signed-out"));
    }
}

import::LayoutManifestExtras MainWindow::manifestExtras() const {
    import::LayoutManifestExtras extras{ keptManifest_, fileSource_ };
    if (live_ && live_->active() && live_->shown() && !liveLayoutId_.isEmpty()) {
        extras.source = import::LayoutSource{
            import::layoutServerBase(liveServer_.toString()), liveLayoutId_, live_->title(),
            QDateTime::currentDateTimeUtc().toString(Qt::ISODateWithMs) };
    }
    return extras;
}

}  // namespace bld::ui
