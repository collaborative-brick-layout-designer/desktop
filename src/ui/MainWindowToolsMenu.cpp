// Tools menu — manage libraries, reload library, Import submenu
// (LDraw / Studio / LDD → composite library part), Export Part List,
// Preferences. Import has the heaviest payload (render to sprite,
// rebuild connectivity, write composite part XML + GIF, rescan
// library) — that's why this chunk warranted its own TU.
//
// All imports share one `importAsPart` closure so LDraw / Studio /
// LDD go through identical rendering + connectivity + library-
// persist code. Imports ALWAYS produce a composite library part,
// never a loose map — that's the user-confirmed intent.

#include "MainWindow.h"

#include "MapView.h"
#include "ModuleLibraryPanel.h"
#include "PartsBrowser.h"

#include "../core/PathPlace.h"
#include "../parts/PartsLibrary.h"

#include "DownloadCenterDialog.h"
#include "HdPacksSection.h"

#include <QAction>

#include <tuple>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QKeySequence>
#include <QMenu>
#include <QMenuBar>
#include <QMessageBox>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>

#include <algorithm>
#include <cmath>
#include <memory>

namespace bld::ui {

void MainWindow::setupToolsMenu() {
    auto* tools = menuBar()->addMenu(tr("&Tools"));
    // Everything about where parts come from, in one place with plain words:
    // get more, choose the folders, read the folders again. (Server parts
    // live in File, next to the other live-layout actions; re-importing
    // models lives in Import.)
    auto* partsMenu = tools->addMenu(tr("&Parts"));
    partsMenu->setObjectName(QStringLiteral("menu.tools.parts"));
    auto* dlAct = partsMenu->addAction(tr("&Get More Parts…"));
    dlAct->setObjectName(QStringLiteral("act.parts.getMore"));
    dlAct->setToolTip(tr("Find part packs online and add them to your parts"));
    auto* zipAct = partsMenu->addAction(tr("Add Parts from a &Zip…"));
    zipAct->setObjectName(QStringLiteral("act.parts.addZip"));
    zipAct->setToolTip(tr("Add a folder of parts sent as a zip, such as a Brick Track Designer export"));
    connect(zipAct, &QAction::triggered, this, [this] {
        const QString zip = askPartsZip
                                ? askPartsZip()
                                : QFileDialog::getOpenFileName(this, tr("Add Parts from a Zip"), {},
                                                               tr("Zip files (*.zip);;All files (*)"));
        if (zip.isEmpty()) return;
        QString error;
        if (!addPartsFromZip(zip, &error))
            QMessageBox::warning(
                this, tr("Add Parts from a Zip"),
                tr("No parts were added from %1.\n\n%2").arg(QFileInfo(zip).fileName(), error));
    });
    auto* libAct = partsMenu->addAction(tr("Parts &Folders…"));
    libAct->setObjectName(QStringLiteral("act.parts.folders"));
    libAct->setToolTip(tr("Choose the folders on this computer your parts come from"));
    connect(libAct, &QAction::triggered, this, &MainWindow::onManageLibraries);
    auto* reloadAct = partsMenu->addAction(tr("&Reload Parts"));
    reloadAct->setObjectName(QStringLiteral("act.parts.reload"));
    reloadAct->setToolTip(tr("Read the parts folders again after you changed files in them"));
    connect(reloadAct, &QAction::triggered, this, &MainWindow::onReloadLibrary);
    tools->addSeparator();

    auto* importMenu = tools->addMenu(tr("&Import"));
    const auto addImport = [this, importMenu](const QString& label, const QString& title,
                                              const QString& filter, const QString& tip) {
        auto* act = importMenu->addAction(label);
        act->setToolTip(tip);
        connect(act, &QAction::triggered, this, [this, title, filter]{
            const QString in = QFileDialog::getOpenFileName(this, title, {}, filter);
            core::paths::rememberChosen(in);
            if (!in.isEmpty()) importModelFile(in);
        });
    };
    addImport(tr("&LDraw (.ldr / .dat / .mpd)…"), tr("Import LDraw file"),
              tr("LDraw (*.ldr *.dat *.mpd);;All files (*)"),
              tr("Turn an LDraw model into a part you can place"));
    addImport(tr("&Studio (.io)…"), tr("Import Studio .io"),
              tr("Studio (*.io);;All files (*)"),
              tr("Turn a BrickLink Studio model into a part you can place"));
    addImport(tr("L&DD (.lxf / .lxfml)…"), tr("Import LDD file"),
              tr("LDD (*.lxf *.lxfml);;All files (*)"),
              tr("Turn a LEGO Digital Designer model into a part you can place"));
    importMenu->addSeparator();
    auto* batchAct = importMenu->addAction(tr("&Batch Import…"));
    batchAct->setToolTip(tr("Turn many LDraw / Studio / LDD files into custom parts at once"));
    connect(batchAct, &QAction::triggered, this, &MainWindow::onBatchImport);
    auto* reimportAct = importMenu->addAction(tr("&Re-import Changed Parts…"));
    reimportAct->setToolTip(tr("Re-import every imported part whose original file changed since, "
                                "and find the ones whose file has moved"));
    connect(reimportAct, &QAction::triggered, this, &MainWindow::onReimportChangedParts);

    // Part list (BlueBrick's part usage export): HTML, text or CSV.
    auto* partListMenu = tools->addMenu(tr("Part &List"));
    auto* partListAct = partListMenu->addAction(tr("&Export Part List…"));
    partListAct->setToolTip(tr("Save the list of parts in this layout to a file"));
    connect(partListAct, &QAction::triggered, this, &MainWindow::onExportPartList);
    partListMenu->addSeparator();
    for (const auto& [label, key, def] : { std::tuple{ tr("&Split by Sheet"), "partList/splitPerLayer", false },
                                     std::tuple{ tr("Include &Hidden Sheets"), "partList/includeHiddenLayers", true } }) {
        auto* opt = partListMenu->addAction(label);
        opt->setCheckable(true);
        const QString settingsKey = QLatin1String(key);
        opt->setChecked(QSettings().value(settingsKey, def).toBool());
        connect(opt, &QAction::toggled, this, [settingsKey](bool on){ QSettings().setValue(settingsKey, on); });
    }

    connect(dlAct, &QAction::triggered, this, [this] {
        // Packs always go to your own parts folder, never the first one
        // listed in Parts Folders… (often a server's, which then labelled
        // every part as that server's). Every parts folder is checked for
        // what's already there.
        const QString destRoot = QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation))
                                     .filePath(QStringLiteral("parts"));
        DownloadCenterDialog dlg(destRoot, allLibraryPaths(), this);
        const auto packages = parts_.packages();
        connect(dlg.addHdPacks(HdPackStore(), HdPackStore::listAddress(), { packages.keyBegin(), packages.keyEnd() }),
                &HdPacksSection::changed, this, &MainWindow::showHdPictures);
        dlg.exec();
        if (dlg.installedCount() == 0) return;
        QStringList userPaths = loadUserLibraryPaths();
        if (!userPaths.contains(destRoot)) {
            userPaths.append(destRoot);
            saveUserLibraryPaths(userPaths);
        }
        onReloadLibrary();
        statusBar()->showMessage(
            tr("Installed %n part pack(s); parts reloaded.", nullptr, dlg.installedCount()), 5000);
    });

    // Preferences moved to Edit menu (BlueBrick parity).
}

}  // namespace bld::ui
