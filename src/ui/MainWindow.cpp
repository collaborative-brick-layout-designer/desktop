#include "MainWindow.h"
#include "SavePath.h"
#include "SharedUpdatesDialog.h"
#include "SheetNames.h"
#include "ConfirmDialog.h"
#include "LoadingCard.h"
#include "SheetChoiceDialog.h"

#include "LayerPanel.h"
#include "BudgetSession.h"
#include "NoticeArea.h"
#include "UpdateCheck.h"
#include "FindDialog.h"
#include "LibraryPathsDialog.h"
#include "VenueDialog.h"
#include "VenueDimensionsDialog.h"
#include "../core/PathPlace.h"
#include "../edit/VenueCommands.h"
#include "../saveload/VenueIO.h"
#include "MapView.h"
#include "ModuleLibraryPanel.h"
#include "ServerLibrary.h"
#include "ModulesPanel.h"
#include "ModuleLookDialog.h"
#include "../core/ModuleLook.h"
#include "../core/ModuleEdit.h"
#include "VenueLibraryPanel.h"
#include "PartsBrowser.h"
#include "PartUsagePanel.h"
#include "SaveSetDialog.h"
#include "help/HelpButton.h"
#include "LiveLayout.h"

#include "../core/Map.h"
#include "../parts/BrickPlacement.h"
#include "../parts/PartsLibrary.h"
#include "../core/Brick.h"
#include "../core/Ids.h"
#include "../core/Layer.h"
#include "../core/LayerArea.h"
#include "../core/LayerBrick.h"
#include "../core/LayerGrid.h"
#include "../core/AnchoredLabel.h"
#include "../core/ColorSpec.h"
#include "../edit/EditCommands.h"
#include "../edit/LabelCommands.h"
#include "../edit/LayerCommands.h"
#include "../edit/ModuleCommands.h"
#include "../edit/OpsCommands.h"
#include "OpsText.h"
#include "../edit/Budget.h"
#include "../edit/VenueValidator.h"

#include <atomic>
#include <functional>
#include "../saveload/BbmReader.h"
#include "../saveload/BbmWriter.h"
#include "../saveload/SetIO.h"
#include "../saveload/SidecarIO.h"
#include "TouchMode.h"
#include "theme/AppIcon.h"
#include "theme/AppPrefs.h"
#include "theme/PanelHeader.h"

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCloseEvent>
#include <QColorDialog>
#include <QComboBox>
#include <QCoreApplication>
#include <QDesktopServices>
#include <QDateEdit>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDateTime>
#include <QDir>
#include <QDockWidget>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QHash>
#include <QImage>
#include <QInputDialog>
#include <QStyle>
#include <QPainter>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QCheckBox>
#include <QMenu>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSpinBox>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTime>
#include <QGuiApplication>
#include <QTimer>
#include <QHBoxLayout>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>
#include <QUndoStack>
#include <QUuid>

namespace bld::ui {

MainWindow::MainWindow(parts::PartsLibrary& parts, QWidget* parent)
    : QMainWindow(parent), parts_(parts) {
    resize(1400, 900);
    // The logo, also in the About box, which takes its parent's icon.
    setWindowIcon(theme::appIcon());

    // Folders the library was given before the window (kept on every rescan).
    startupFolders_ = parts_.searchPaths();
    // Scan every configured library path on startup so the PartsBrowser below
    // reflects the user's full set, not just the vendored submodule.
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

    TouchMode::instance().install();
    mapView_ = new MapView(parts_, this);
    // Placed custom sets keep track of their set's version: yours (your
    // parts folders) and the custom ones a server sent, not a library's.
    mapView_->setTrackedSets([this](const parts::PartMetadata& m) { return isCustomSetFile(m.xmlFilePath); });
    updates_ = new UpdateCheck(this);
    notices_ = new NoticeArea(mapView_);
    watchTokenSaves();
    connect(updates_, &UpdateCheck::updateAvailable, this, &MainWindow::showUpdateNotice);
    // Once the window is up; not in headless runs (tests, CI smoke launches).
    if (QGuiApplication::platformName() != QLatin1String("offscreen") && !qEnvironmentVariableIsSet("BLD_NO_UPDATE_CHECK"))
        QTimer::singleShot(3000, updates_, &UpdateCheck::checkAtStartupIfDue);
    budget_ = new BudgetSession(parts_, this);
    mapView_->setBudget(budget_);
    // The budget is the open layout's: it follows the layout from here on.
    budget_->attach(mapView_);
    setCentralWidget(mapView_);

    layerPanel_ = new LayerPanel(this);
    addDockWidget(Qt::RightDockWidgetArea, layerPanel_);
    connect(layerPanel_, &LayerPanel::addLayerRequested, this, [this](core::LayerKind k){
        if (!mapView_->currentMap()) return;
        mapView_->undoStack()->push(new edit::AddLayerCommand(*mapView_->currentMap(), k));
        layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    });
    connect(layerPanel_, &LayerPanel::deleteLayerRequested, this, [this](int idx){
        if (!mapView_->currentMap()) return;
        mapView_->undoStack()->push(new edit::DeleteLayerCommand(*mapView_->currentMap(), idx));
        layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    });
    connect(layerPanel_, &LayerPanel::moveLayerRequested, this, [this](int idx, int delta){
        if (!mapView_->currentMap()) return;
        mapView_->undoStack()->push(new edit::MoveLayerCommand(*mapView_->currentMap(), idx, delta));
        layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    });
    connect(layerPanel_, &LayerPanel::renameLayerRequested, this, [this](int idx, const QString& name){
        if (!mapView_->currentMap()) return;
        mapView_->undoStack()->push(new edit::RenameLayerCommand(*mapView_->currentMap(), idx, name));
        layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    });
    layerPanel_->holdUpdates = [this]() -> std::shared_ptr<void> {
        return std::make_shared<MapView::HoldUpdates>(mapView_);
    };
    connect(layerPanel_, &LayerPanel::layerOptionsRequested, this, [this](int idx){
        const MapView::HoldUpdates hold(mapView_);
        auto* map = mapView_->currentMap();
        if (!map || idx < 0 || idx >= static_cast<int>(map->layers().size())) return;
        auto& layer = *map->layers()[idx];
        QDialog dlg(this);
        dlg.setWindowTitle(tr("Sheet options"));
        auto* form = new QFormLayout(&dlg);
        form->addRow(help::headingWithHelp(tr("Sheet options"), QStringLiteral("dialog.sheetOptions"), &dlg));
        auto* nameE = new QLineEdit(displaySheetName(layer.name), &dlg);
        form->addRow(tr("Name:"), nameE);
        auto* alphaSpin = new QSpinBox(&dlg);
        alphaSpin->setRange(0, 100); alphaSpin->setSuffix(QStringLiteral(" %"));
        alphaSpin->setValue(layer.transparency);
        form->addRow(tr("Opacity:"), alphaSpin);
        auto* visChk = new QCheckBox(tr("Visible"), &dlg);
        visChk->setChecked(layer.visible);
        form->addRow(visChk);

        // Hull section (vanilla's DisplayHulls on brick/text/ruler layers).
        auto* hullChk = new QCheckBox(tr("Display selection hulls"), &dlg);
        hullChk->setChecked(layer.hull.displayHulls);
        form->addRow(hullChk);
        auto* hullThick = new QSpinBox(&dlg);
        hullThick->setRange(1, 20);
        hullThick->setValue(layer.hull.thickness);
        form->addRow(tr("Hull thickness:"), hullThick);

        // Grid-layer specific section — mirrors LayerGridOptionForm.cs.
        QSpinBox* gridSize = nullptr;
        QSpinBox* gridThick = nullptr;
        QSpinBox* subDiv = nullptr;
        QCheckBox* showGrid = nullptr;
        QCheckBox* showSub = nullptr;
        QCheckBox* showCellIdx = nullptr;
        if (layer.kind() == core::LayerKind::Grid) {
            auto& G = static_cast<core::LayerGrid&>(layer);
            form->addRow(new QLabel(QStringLiteral("<b>%1</b>").arg(tr("Grid sheet")), &dlg));
            gridSize = new QSpinBox(&dlg);
            gridSize->setRange(1, 512); gridSize->setSuffix(tr(" studs"));
            gridSize->setValue(G.gridSizeInStud);
            form->addRow(tr("Cell size:"), gridSize);
            gridThick = new QSpinBox(&dlg);
            gridThick->setRange(1, 20);
            gridThick->setValue(static_cast<int>(G.gridThickness));
            form->addRow(tr("Grid line thickness:"), gridThick);
            subDiv = new QSpinBox(&dlg);
            subDiv->setRange(2, 32);
            subDiv->setValue(G.subDivisionNumber);
            form->addRow(tr("Sub-divisions per cell:"), subDiv);
            showGrid = new QCheckBox(tr("Display grid"), &dlg);
            showGrid->setChecked(G.displayGrid);
            form->addRow(showGrid);
            showSub = new QCheckBox(tr("Display sub-grid"), &dlg);
            showSub->setChecked(G.displaySubGrid);
            form->addRow(showSub);
            showCellIdx = new QCheckBox(tr("Display cell index labels"), &dlg);
            showCellIdx->setChecked(G.displayCellIndex);
            form->addRow(showCellIdx);
        }

        // Brick-layer specific section — mirrors LayerBrickOptionForm.cs
        // (DisplayBrickElevation + a stud-spacing grid override). Since
        // we don't have per-brick-layer snap overrides yet, this just
        // covers the one bool.
        QCheckBox* brickElev = nullptr;
        if (layer.kind() == core::LayerKind::Brick) {
            auto& B = static_cast<core::LayerBrick&>(layer);
            form->addRow(new QLabel(QStringLiteral("<b>%1</b>").arg(tr("Parts sheet")), &dlg));
            brickElev = new QCheckBox(tr("Display brick elevation labels"), &dlg);
            brickElev->setChecked(B.displayBrickElevation);
            form->addRow(brickElev);
        }

        // Area-layer specific section — cell size (in studs).
        QSpinBox* areaCell = nullptr;
        if (layer.kind() == core::LayerKind::Area) {
            auto& A = static_cast<core::LayerArea&>(layer);
            form->addRow(new QLabel(QStringLiteral("<b>%1</b>").arg(tr("Area sheet")), &dlg));
            areaCell = new QSpinBox(&dlg);
            areaCell->setRange(1, 256); areaCell->setSuffix(tr(" studs"));
            areaCell->setValue(A.areaCellSizeInStud);
            form->addRow(tr("Paint cell size:"), areaCell);
            form->addRow(new QLabel(
                tr("Changing cell size on a sheet with painted cells will leave\n"
                   "existing cells at their old indexing — paint over to clean up."), &dlg));
        }

        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        form->addRow(bb);
        connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        if (dlg.exec() != QDialog::Accepted) return;
        // Everything changed is one undo step, and goes to a live layout with it.
        edit::SheetOptions next = edit::sheetOptionsOf(layer);
        next.displayHulls = hullChk->isChecked();
        next.hullThickness = hullThick->value();
        if (gridSize) {
            next.gridSizeInStud = gridSize->value();
            // (The box shows whole numbers: a finer one that wasn't changed stays.)
            if (gridThick->value() != static_cast<int>(next.gridThickness)) next.gridThickness = static_cast<float>(gridThick->value());
            next.subDivisionNumber = subDiv->value();
            next.displayGrid = showGrid->isChecked();
            next.displaySubGrid = showSub->isChecked();
            next.displayCellIndex = showCellIdx->isChecked();
        }
        if (brickElev) next.displayBrickElevation = brickElev->isChecked();
        if (areaCell) next.areaCellSizeInStud = areaCell->value();
        layer.visible = visChk->isChecked();
        const QString name = renamedSheet(layer.name, nameE->text());
        const bool fade = alphaSpin->value() != layer.transparency;
        const bool options = next != edit::sheetOptionsOf(layer);
        if (!name.isEmpty() || fade || options) {
            auto* stack = mapView_->undoStack();
            stack->beginMacro(tr("Sheet options"));
            if (!name.isEmpty()) stack->push(new edit::RenameLayerCommand(*map, idx, name));
            if (fade) stack->push(new edit::SetLayerTransparencyCommand(*map, idx, alphaSpin->value()));
            if (options) stack->push(new edit::SetSheetOptionsCommand(*map, idx, next));
            stack->endMacro();
        }
        mapView_->rebuildScene();
        layerPanel_->setMap(map, mapView_->builder());
    });

    // Settings › Units: lengths drawn on the map (a venue without a unit of
    // its own) follow it the moment it changes, here or on another device.
    connect(&theme::PrefsStore::instance(), &theme::PrefsStore::changed, this,
            [this, unit = theme::PrefsStore::instance().prefs().lengthUnit]() mutable {
                const QString now = theme::PrefsStore::instance().prefs().lengthUnit;
                if (now == unit) return;
                unit = now;
                mapView_->rebuildScene();
                // Module heights in the Modules panel too.
                if (modulesPanel_) modulesPanel_->setMap(mapView_->currentMap());
            });

    partsBrowser_ = new PartsBrowser(parts_, this);
    addDockWidget(Qt::LeftDockWidgetArea, partsBrowser_);
    partsBrowser_->setBudget(budget_, [this]{ return static_cast<const core::Map*>(mapView_->currentMap()); });
    const auto recountBudget = [this]{
        if (budget_->exists() && budget_->showBudgetNumbers()) partsBrowser_->refreshBudget();
    };
    connect(mapView_->undoStack(), &QUndoStack::indexChanged, this, recountBudget);
    connect(mapView_->undoStack(), &QUndoStack::indexChanged, this, [this](int) { ++changes_; });
    connect(mapView_, &MapView::layersChanged, this, recountBudget);
    connect(partsBrowser_, &PartsBrowser::partActivated,
            mapView_, &MapView::addPartAtViewCenter);
    // Live on a server: a part only another server has isn't placed.
    mapView_->placementRefusal = [this](const QStringList& keys, int what) { return otherServerRefusal(keys, what); };
    partsBrowser_->mapIsEmpty = [this] {
        const core::Map* map = mapView_->currentMap();
        if (!map) return false;
        for (const auto& l : map->layers())
            if (l && l->kind() == core::LayerKind::Brick && !static_cast<const core::LayerBrick&>(*l).bricks.empty()) return false;
        return true;
    };
    // Touch: tap a part then the map, or drag it out with a finger; the
    // map's touch bar "Add part" brings the parts panel forward.
    connect(partsBrowser_, &PartsBrowser::partTapped, mapView_, &MapView::armPartPlacement);
    connect(partsBrowser_, &PartsBrowser::touchDragMoved, mapView_, &MapView::touchPartDragTo);
    connect(partsBrowser_, &PartsBrowser::touchDragDropped, mapView_, &MapView::touchPartDropAt);
    connect(partsBrowser_, &PartsBrowser::touchDragCancelled, mapView_, &MapView::touchPartDragCancel);
    connect(mapView_, &MapView::useAsModelRequested, this, &MainWindow::showPartInBrowser);
    connect(mapView_, &MapView::addPartRequested, this, [this] {
        // Not inside the bar button's own click.
        QTimer::singleShot(0, this, [this] {
            theme::PanelHeader::setShown(partsBrowser_, true);
            partsBrowser_->raise();
        });
    });
    // After the user deletes an imported part the on-disk files are
    // gone, but the in-memory parts library still has the entry. Run
    // a full rescan against every configured library path so the
    // deleted part disappears from the grid + part-resolve lookups.
    connect(partsBrowser_, &PartsBrowser::reimportRequested, this, [this](const QString& key){
        reimportPart(key, true);
    });
    connect(partsBrowser_, &PartsBrowser::replaceRequested, this, &MainWindow::replaceImportedPart);
    connect(mapView_, &MapView::replaceImportedPartRequested, this, &MainWindow::replaceImportedPart);
    // Your sets (in your own parts folders) can be renamed and deleted from
    // their menu; the parts are read again at once.
    partsBrowser_->setOwnPartsRoots([this] { return ownPartsRoots(); });
    // …and renamed on a server too, when the set is there (or said to be still there).
    partsBrowser_->findServerSet = [this](const QString& key,
                                          const std::function<void(const ServerSetCopy&)>& found) {
        findServerCopy(key, true, found);
    };
    partsBrowser_->findServerPart = [this](const QString& key,
                                           const std::function<void(const ServerSetCopy&)>& found) {
        findServerCopy(key, false, found);
    };
    connect(partsBrowser_, &PartsBrowser::ownSetsChanged, this, [this] {
        rescanLibrary(allLibraryPaths());
        partsBrowser_->rebuild();
    });
    connect(partsBrowser_, &PartsBrowser::partDeleted, this, [this] {
        rescanLibrary(allLibraryPaths());
        partsBrowser_->rebuild();
        mapView_->reloadPictures();
    });

    modulesPanel_ = new ModulesPanel(this);
    addDockWidget(Qt::RightDockWidgetArea, modulesPanel_);
    moduleLibraryPanel_ = new ModuleLibraryPanel(this);
    moduleLibraryPanel_->setParts(&parts_);
    // Your modules and your clubs' on the server, and the catalog, as tabs.
    connect(moduleLibraryPanel_, &ModuleLibraryPanel::browseCatalogRequested, this, [this] { openCatalogOnWeb(false); });
    connect(moduleLibraryPanel_, &ModuleLibraryPanel::webModulesRequested, this, [this] { openServerHomeOnWeb(); });
    setupServerLibrary();  // (shows "Browse the catalog on the web…" while there is a server)
    connect(partsBrowser_, &PartsBrowser::browseCatalogRequested, this, [this] { openCatalogOnWeb(true); });
    addDockWidget(Qt::RightDockWidgetArea, moduleLibraryPanel_);
    venueLibraryPanel_ = new VenueLibraryPanel(this);
    // Save to Server… in the Venue library and its designer.
    venueLibraryPanel_->setSendToServer([this](const core::Venue& v) { saveVenueToServer(v); });
    addDockWidget(Qt::RightDockWidgetArea, venueLibraryPanel_);
    partUsagePanel_ = new PartUsagePanel(parts_, this);
    addDockWidget(Qt::RightDockWidgetArea, partUsagePanel_);
    partUsagePanel_->bindMapView(mapView_);
    partUsagePanel_->setBudget(budget_);
    setupViews();
    setupRoutes();
    setupTrains();
    setupPlaces();
    setupOps();
    // Stable object names so saveState() / restoreState() know each dock.
    layerPanel_->setObjectName(QStringLiteral("dock.layers"));
    partsBrowser_->setObjectName(QStringLiteral("dock.parts"));
    modulesPanel_->setObjectName(QStringLiteral("dock.modules"));
    moduleLibraryPanel_->setObjectName(QStringLiteral("dock.moduleLibrary"));
    venueLibraryPanel_->setObjectName(QStringLiteral("dock.venueLibrary"));
    partUsagePanel_->setObjectName(QStringLiteral("dock.partUsage"));
    // The web's first layout (dockLayout.ts DEFAULT_LAYOUT): Parts with
    // Sheets under it on the right, the map on the left, and the other
    // panels hidden until the Panels menu or a task tab shows them. A
    // layout saved last time replaces this below.
    addDockWidget(Qt::RightDockWidgetArea, partsBrowser_);
    addDockWidget(Qt::RightDockWidgetArea, layerPanel_);
    for (QDockWidget* d : panelDocks())
        if (d != partsBrowser_ && d != layerPanel_) d->hide();
    // A module dragged out of the library by touch lands where the finger lifts.
    connect(moduleLibraryPanel_, &ModuleLibraryPanel::touchDragMoved, mapView_, &MapView::touchModuleDragTo);
    connect(moduleLibraryPanel_, &ModuleLibraryPanel::touchDragDropped, mapView_, &MapView::touchModuleDropAt);
    connect(moduleLibraryPanel_, &ModuleLibraryPanel::touchDragCancelled, mapView_, &MapView::touchPartDragCancel);
    connect(moduleLibraryPanel_, &ModuleLibraryPanel::moduleImportRequested,
            this, &MainWindow::onImportModuleFromLibraryPath);
    connect(venueLibraryPanel_, &VenueLibraryPanel::venueLoadRequested,
            this, [this](const core::Venue& v){
        const MapView::HoldUpdates hold(mapView_);
        auto* m = mapView_->currentMap();
        if (!m) return;
        if (m->sidecar.venue) {
            const auto btn = QMessageBox::question(this, tr("Replace venue"),
                tr("This project already has a venue. Replace it?"));
            if (btn != QMessageBox::Yes) return;
        }
        mapView_->undoStack()->push(new edit::SetVenueCommand(*m, std::make_optional(v)));
        statusBar()->showMessage(tr("Loaded venue \"%1\"").arg(v.name), 3000);
    });
    connect(venueLibraryPanel_, &VenueLibraryPanel::newLayoutRequested,
            this, [this](const core::Venue& v){ startLayoutFromVenue(v); });
    connect(venueLibraryPanel_, &VenueLibraryPanel::venueSaveRequested,
            this, [this]{
        auto* m = mapView_->currentMap();
        venueLibraryPanel_->saveVenue(m ? m->sidecar.venue : std::nullopt);
    });
    // Delete deletes the module's parts too, after the question; Ungroup keeps them.
    connect(modulesPanel_, &ModulesPanel::moduleDeleteRequested, this, [this](const QString& id) {
        auto* map = mapView_->currentMap();
        if (!map) return;
        const core::Module* mod = core::findModule(map->sidecar.modules, id);
        if (!mod) return;
        const int n = static_cast<int>(mod->memberIds.size());
        DeleteWording w;
        w.removes = tr("The module and its %n part(s) leave the map.", nullptr, n);
        QStringList places;
        for (const auto& p : std::as_const(mod->places)) places << p.toObject().value(QLatin1String("id")).toString();
        if (const QString uses = OpsText::uses(edit::usesOf(*map, places)); !uses.isEmpty()) w.removes += QLatin1Char(' ') + uses;
        w.keeps = tr("The Module library doesn’t change. To keep the parts, choose Ungroup instead.");
        w.undo = ConfirmDialog::undoWithCtrlZ();
        if (!ConfirmDialog::confirmDelete(this, mod->name, w)) return;
        if (auto* cmd = edit::deleteModuleWithPartsCommand(*map, id)) mapView_->undoStack()->push(cmd);
        modulesPanel_->setMap(mapView_->currentMap());
    });
    connect(modulesPanel_, &ModulesPanel::createModuleRequested,
            this, &MainWindow::onMakeModule);
    connect(modulesPanel_, &ModulesPanel::importBbmRequested,
            this, &MainWindow::onImportBbmAsModule);

    // Toggle the module's members on/off in the scene selection. If every
    // member is already selected (and nothing outside the module is
    // selected), clicking the row again deselects. Otherwise set the
    // selection to the module's members — lets the user use the normal
    // selection-based actions (arrow-key nudge, rotate, etc.) on the
    // whole module at once.
    connect(modulesPanel_, &ModulesPanel::selectMembersRequested, this, [this](const QString& id){
        auto* map = mapView_->currentMap();
        if (!map) return;
        const core::Module* mod = nullptr;
        for (const auto& m : map->sidecar.modules) if (m.id == id) { mod = &m; break; }
        if (!mod) return;

        // Check whether the current scene selection already equals the
        // module's member set.
        QSet<QString> currentSel;
        for (QGraphicsItem* it : mapView_->scene()->selectedItems()) {
            if (it->data(2).toString().isEmpty()) continue;
            currentSel.insert(it->data(1).toString());
        }
        const bool alreadySelected = !mod->memberIds.isEmpty() && currentSel == mod->memberIds;

        mapView_->deselectAll();
        if (alreadySelected) return;   // toggle off

        QList<QGraphicsItem*> pick;
        for (QGraphicsItem* it : mapView_->scene()->items()) {
            if (it->data(2).toString().isEmpty()) continue;
            if (mod->memberIds.contains(it->data(1).toString())) pick.append(it);
        }
        mapView_->selectItems(pick, false);
    });

    // Move module by a user-entered delta (studs). Already undoable.
    connect(modulesPanel_, &ModulesPanel::moveRequested, this,
            [this](const QString& id, double dx, double dy){
        if (!mapView_->currentMap() || (dx == 0 && dy == 0)) return;
        if (const auto* m = core::findModule(mapView_->currentMap()->sidecar.modules, id); m && m->pinned) return;
        mapView_->undoStack()->push(new edit::MoveModuleCommand(
            *mapView_->currentMap(), id, QPointF(dx, dy)));
    });

    connect(modulesPanel_, &ModulesPanel::rotateRequested, this,
            [this](const QString& id, double deg){
        if (!mapView_->currentMap()) return;
        if (const auto* m = core::findModule(mapView_->currentMap()->sidecar.modules, id); m && m->pinned) return;
        mapView_->undoStack()->push(new edit::RotateModuleCommand(
            *mapView_->currentMap(), parts_, id, deg));
    });

    connect(modulesPanel_, &ModulesPanel::flattenRequested, this, [this](const QString& id){
        if (!mapView_->currentMap()) return;
        mapView_->undoStack()->push(new edit::FlattenModuleCommand(*mapView_->currentMap(), id));
        modulesPanel_->setMap(mapView_->currentMap());
    });

    // Rename: undoable name edit via a simple input dialog.
    connect(modulesPanel_, &ModulesPanel::renameRequested, this, [this](const QString& id){
        const MapView::HoldUpdates hold(mapView_);
        auto* map = mapView_->currentMap();
        if (!map) return;
        const core::Module* mod = nullptr;
        for (const auto& m : map->sidecar.modules) if (m.id == id) { mod = &m; break; }
        if (!mod) return;
        bool ok = false;
        const QString newName = QInputDialog::getText(this, tr("Rename module"),
            tr("Module name:"), QLineEdit::Normal, mod->name, &ok);
        if (!ok || newName == mod->name) return;
        mapView_->undoStack()->push(new edit::RenameModuleCommand(*map, id, newName));
        modulesPanel_->setMap(map);
    });

    // A module's look: its name on or off, and its colors (Module look).
    connect(modulesPanel_, &ModulesPanel::showNameRequested, this, [this](const QString& id, bool show) {
        auto* map = mapView_->currentMap();
        if (!map) return;
        for (const auto& m : map->sidecar.modules) {
            if (m.id != id || m.showName == show) continue;
            mapView_->undoStack()->push(new edit::UpdateModuleCommand(*map, core::withShowName(m, show),
                                                                      show ? tr("Show module name") : tr("Hide module name")));
            break;
        }
        modulesPanel_->setMap(mapView_->currentMap());
    });
    connect(modulesPanel_, &ModulesPanel::lookRequested, this, &MainWindow::editModuleLook);
    connect(mapView_, &MapView::moduleLookRequested, this, &MainWindow::editModuleLook);
    connect(modulesPanel_, &ModulesPanel::setupRequested, this, &MainWindow::editModuleSetup);
    connect(mapView_, &MapView::moduleSetupRequested, this, &MainWindow::editModuleSetup);
    // Edit module and Pin in place.
    connect(modulesPanel_, &ModulesPanel::editRequested, mapView_, &MapView::setEditingModule);
    connect(mapView_, &MapView::editingModuleChanged, this, [this](const QString& id) {
        modulesPanel_->setEditingModule(id);
    });
    connect(modulesPanel_, &ModulesPanel::pinRequested, this, [this](const QString& id, bool pinned) {
        auto* map = mapView_->currentMap();
        if (!map) return;
        for (const auto& m : map->sidecar.modules) {
            if (m.id != id || m.pinned == pinned) continue;
            mapView_->undoStack()->push(new edit::UpdateModuleCommand(*map, core::withPinned(m, pinned),
                                                                      pinned ? tr("Pin module in place") : tr("Unpin module")));
            break;
        }
        modulesPanel_->setMap(mapView_->currentMap());
    });

    // Clone: duplicate a module in-place so the user can have multiple
    // independent instances. Offset the clone by a small stud delta (or by
    // the module's extent) so the clone doesn't sit on top of the source.
    connect(modulesPanel_, &ModulesPanel::cloneRequested, this, [this](const QString& id){
        auto* map = mapView_->currentMap();
        if (!map) return;
        const core::Module* mod = nullptr;
        for (const auto& m : map->sidecar.modules) if (m.id == id) { mod = &m; break; }
        if (!mod) return;
        // Offset = the module's bounding-box width (so clone lands next to
        // the source instead of overlapping it). If the module has no
        // members, use a trivial 4-stud offset.
        QPointF offset(4, 4);
        QRectF bb;
        for (const auto& L : map->layers()) {
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) {
                if (mod->memberIds.contains(b.guid)) bb = bb.united(b.displayArea);
            }
        }
        if (!bb.isEmpty()) offset = QPointF(bb.width() + 2.0, 0.0);
        mapView_->undoStack()->push(new edit::CloneModuleCommand(
            *map, id, offset, QString()));
        modulesPanel_->setMap(map);
        statusBar()->showMessage(tr("Module cloned"), 3000);
    });

    // A placed module and its library copy: Save to library…, Update library
    // version…, Update from library (MainWindowModuleLibrary.cpp).
    modulesPanel_->setLibraryInfo([this](const core::Module& m) { return moduleLibraryInfo(m); });
    connect(modulesPanel_, &ModulesPanel::libraryActionRequested, this, &MainWindow::onModuleLibraryAction);
    mapView_->setModuleLibraryInfo([this](const core::Module& m) { return moduleLibraryInfo(m); });
    connect(mapView_, &MapView::moduleLibraryActionRequested, this, &MainWindow::onModuleLibraryAction);
    connect(mapView_, &MapView::makeModuleRequested, this, &MainWindow::onMakeModule);

    setupMenus();

    setupShell();

    updateTitle();

    connect(mapView_->undoStack(), &QUndoStack::indexChanged,
            this, [this](int){ updateTitle(); });
    connect(mapView_->undoStack(), &QUndoStack::cleanChanged,
            this, [this](bool){ updateTitle(); });
    // Any undo-stack change can add or remove a module (set expansion,
    // Group-into-Module, import-as-module, flatten, clone, rename,
    // plus undo/redo of any of those). Refresh the panel off the stack
    // so every path stays consistent without each call site remembering.
    connect(mapView_->undoStack(), &QUndoStack::indexChanged,
            this, [this](int){
        if (modulesPanel_) modulesPanel_->setMap(mapView_->currentMap());
    });

    // Permanent right-side status label showing map dimensions in studs,
    // modules (96 studs), and meters (1 stud = 8 mm). Upstream shows the same
    // trio in its status bar. Refreshed on every undo-stack change so it
    // stays live while the user edits.
    auto* dimsLabel = new QLabel(this);
    statusBar()->addPermanentWidget(dimsLabel);
    auto refreshDims = [this, dimsLabel]{
        if (!mapView_->currentMap()) { dimsLabel->clear(); return; }
        const QRectF bb = mapView_->shownRect();
        if (bb.isEmpty()) { dimsLabel->setText(tr("Empty")); return; }
        const double studsPerPx = 1.0 / 8.0;
        const double wStud = bb.width()  * studsPerPx;
        const double hStud = bb.height() * studsPerPx;
        dimsLabel->setText(tr("%1 × %2 studs (%3 × %4 m)")
            .arg(wStud, 0, 'f', 0).arg(hStud, 0, 'f', 0)
            .arg(wStud * 0.008, 0, 'f', 2).arg(hStud * 0.008, 0, 'f', 2));
    };
    connect(mapView_->undoStack(), &QUndoStack::indexChanged, this, [refreshDims](int){ refreshDims(); });
    // Another layout opened, or someone else's change (opening one doesn't
    // move the undo stack when it was empty: the size stayed the last one's).
    connect(mapView_, &MapView::mapLoaded, this, refreshDims);
    QTimer::singleShot(0, this, refreshDims);

    // Live selection readout — helps confirm that clicks and drag-select
    // are actually producing a selection. Updates whenever the scene's
    // selection set changes.
    QLabel* selLabel = new QLabel(this);
    statusBar()->addPermanentWidget(selLabel);
    connect(mapView_, &MapView::selectionChanged, this, [this, selLabel]{
        const int n = mapView_->scene()->selectedItems().size();
        QString text = n == 0 ? QString() : tr("%n selected", nullptr, n);
        // Which sheet the picked parts are on, so it's clear where they live
        // (Bring to Front and Send to Back only change the order inside it).
        const QList<int> sheets = mapView_->selectedSheets();
        const core::Map* map = mapView_->currentMap();
        if (sheets.size() == 1 && map && sheets[0] >= 0 && sheets[0] < static_cast<int>(map->layers().size()))
            text += tr(" · on sheet “%1”").arg(shownSheetName(*map->layers()[sheets[0]]));
        else if (sheets.size() > 1)
            text += tr(" · on %n sheet(s)", nullptr, static_cast<int>(sheets.size()));
        selLabel->setText(text);
    });

    // Venue-validator readout — counts walkway-buffer / outside-outline /
    // obstacle-overlap violations. Clicking the label opens a modeless
    // list dialog. Non-blocking: we never stop the user placing a brick
    // that trips a rule, just surface the warning count.
    QLabel* venueLabel = new QLabel(this);
    venueLabel->setCursor(Qt::PointingHandCursor);
    QWidget* venueItem = help::withHelp(venueLabel, QStringLiteral("status.room"));
    statusBar()->addPermanentWidget(venueItem);
    auto refreshVenueStatus = [this, venueLabel, venueItem]{
        auto* map = mapView_->currentMap();
        const bool shown = map && map->sidecar.venue && map->sidecar.venue->enabled;
        venueItem->setVisible(shown);
        if (!shown) {
            venueLabel->clear();
            venueLabel->setToolTip({});
            return;
        }
        // Against the parts where a drag has them now (MapView's live pose).
        QList<edit::VenueViolation> violations;
        mapView_->withLivePose([&violations](const core::Map& m) { violations = edit::validateVenue(m); });
        if (violations.isEmpty()) {
            venueLabel->setText(tr("Venue: fits"));
            venueLabel->setStyleSheet(QString());
            venueLabel->setToolTip(tr("No layout problems against the venue"));
        } else {
            venueLabel->setText(violations.size() == 1 ? tr("Venue: 1 problem")
                                                      : tr("Venue: %1 problems").arg(violations.size()));
            venueLabel->setStyleSheet(QStringLiteral("color: %1; font-weight: bold;")
                                          .arg(palette().color(QPalette::BrightText).name()));
            QStringList lines;
            for (const auto& v : violations) {
                lines.append(QStringLiteral("• ") + v.description);
                if (lines.size() >= 12) { lines.append(QStringLiteral("…")); break; }
            }
            venueLabel->setToolTip(lines.join(QChar('\n')));
        }
    };
    connect(mapView_->undoStack(), &QUndoStack::indexChanged,
            this, [refreshVenueStatus](int){ refreshVenueStatus(); });
    connect(mapView_, &MapView::layersChanged, this,
            [refreshVenueStatus]{ refreshVenueStatus(); });
    connect(mapView_, &MapView::liveDragMoved, this, [refreshVenueStatus] { refreshVenueStatus(); });
    // A layout opened (or loaded from the server) gets its check at once.
    connect(mapView_, &MapView::mapLoaded, this, [refreshVenueStatus] { refreshVenueStatus(); });
    QTimer::singleShot(0, this, refreshVenueStatus);

    // Budget status readout — mirrors the venue one. Silent without a
    // budget, and with one that sets no limits yet (as on the web): there is
    // nothing to be within.
    QLabel* budgetLabel = new QLabel(this);
    QWidget* budgetItem = help::withHelp(budgetLabel, QStringLiteral("status.budget"));
    statusBar()->addPermanentWidget(budgetItem);
    auto refreshBudgetStatus = [this, budgetLabel, budgetItem]{
        auto* map = mapView_->currentMap();
        const auto* budget = budget_->budget();
        const bool limits = map && budget && !budget->isEmpty();
        budgetItem->setVisible(limits);
        if (!limits) {
            budgetLabel->clear();
            budgetLabel->setToolTip({});
            return;
        }
        const auto violations = edit::checkBudget(*map, *budget);
        if (violations.isEmpty()) {
            budgetLabel->setText(tr("Budget: OK"));
            budgetLabel->setStyleSheet(QString());
            budgetLabel->setToolTip(tr("Every budgeted part is within its limit"));
        } else {
            budgetLabel->setText(tr("Budget: %1 over").arg(violations.size()));
            budgetLabel->setStyleSheet(QStringLiteral("color: %1; font-weight: bold;")
                                           .arg(palette().color(QPalette::BrightText).name()));
            QStringList lines;
            for (const auto& v : violations) {
                lines.append(tr("• %1: %2 / %3  (+%4)")
                    .arg(v.partNumber).arg(v.used).arg(v.limit).arg(v.overBy));
                if (lines.size() >= 15) { lines.append(QStringLiteral("…")); break; }
            }
            budgetLabel->setToolTip(lines.join(QChar('\n')));
        }
    };
    connect(budget_, &BudgetSession::changed, this, refreshBudgetStatus);
    connect(mapView_->undoStack(), &QUndoStack::indexChanged,
            this, [refreshBudgetStatus](int){ refreshBudgetStatus(); });
    QTimer::singleShot(0, this, refreshBudgetStatus);
    connect(mapView_, &MapView::layersChanged, this, [this]{
        layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    });
    // A sheet shown or hidden: the Modules panel says which modules have
    // hidden parts, and the Edit module bar what's hidden; a new picked
    // sheet changes where the bar says new parts go.
    connect(layerPanel_, &LayerPanel::layerVisibilityChanged, this, [this] {
        modulesPanel_->setMap(mapView_->currentMap());
        mapView_->refreshModuleEditBar();
    });
    connect(layerPanel_, &LayerPanel::activeLayerChanged, this, [this] { mapView_->refreshModuleEditBar(); });

    // Auto-save: 60s tick, writes to AppDataLocation/autosave.bld-layout whenever
    // the undo stack is dirty. Cheap enough to run unconditionally; the
    // writeMapTo path is the same used for manual saves.
    autosaveTimer_ = new QTimer(this);
    autosaveTimer_->setInterval(60 * 1000);
    connect(autosaveTimer_, &QTimer::timeout, this, &MainWindow::performAutosave);
    autosaveTimer_->start();

    // Permanent autosave indicator pinned to the status bar's right side.
    // Shows the last successful autosave time; flashes green briefly when
    // a save just completed so the user knows their work is being captured.
    // The transient status-bar message can be missed; a sticky label can't.
    auto* autosaveLabel = new QLabel(this);
    autosaveLabel_ = autosaveLabel;
    autosaveLabel->setToolTip(tr("Last successful autosave time"));
    statusBar()->addPermanentWidget(autosaveLabel);
    // performAutosave sets the label's words (or says it failed); the tick
    // only flashes it.
    connect(autosaveTimer_, &QTimer::timeout, this, [this, autosaveLabel]{
        if (!mapView_->currentMap()) return;
        if (mapView_->undoStack()->isClean()) return;
        autosaveLabel->setStyleSheet(QStringLiteral("QLabel{font-weight:600;}"));
        QTimer::singleShot(1500, autosaveLabel, [autosaveLabel]{
            autosaveLabel->setStyleSheet({});
        });
    });
    // Back as it was saved (a save, or undone back to it): the autosave of
    // those changes isn't recovery any more.
    connect(mapView_->undoStack(), &QUndoStack::cleanChanged, this, [this](bool clean) {
        if (clean) autosave_.removeFile();
    });
    // Also update on the throttled save path so quick edits show the
    // freshest time without waiting for the 60 s tick.
    connect(mapView_->undoStack(), &QUndoStack::indexChanged,
            this, [this, autosaveLabel](int){
        if (!mapView_->currentMap() || mapView_->undoStack()->isClean()) return;
        // performAutosaveThrottled has its own timing; this label just
        // reflects "we're modified — autosave is watching" rather than a
        // hard guarantee a write just happened.
        autosaveLabel->setText(tr("Changed %1, autosaving").arg(QTime::currentTime().toString("HH:mm")));
    });
    // Also autosave on every undo-stack change, throttled so rapid
    // edits don't hit the disk more than once every 5 seconds. This
    // caps crash-related data loss to that window — which is good
    // enough without needing async-signal-safe signal handlers.
    connect(mapView_->undoStack(), &QUndoStack::indexChanged,
            this, [this](int){ performAutosaveThrottled(); });

    addZoomReadout();
    statusBar()->showMessage(
        tr("Parts library: %1 parts indexed").arg(parts_.partCount()));

    // View > Reset Panel Layout goes back to this.
    defaultDockState_ = saveState();
    // Restore the window geometry + dock layout the user left at last exit
    // (each dock is known by its object name, set where it is made).
    QSettings s;
    s.beginGroup(QStringLiteral("ui"));
    const QByteArray geom = s.value(QStringLiteral("geometry")).toByteArray();
    const QByteArray state = s.value(QStringLiteral("state")).toByteArray();
    s.endGroup();
    if (!geom.isEmpty())  restoreGeometry(geom);
    if (!state.isEmpty()) restoreState(state);
}

MainWindow::~MainWindow() {
    // Close a live layout while the map view it draws on still exists.
    if (live_) {
        live_->disconnect(this);
        live_->close();
    }
    // A child of the map view, deleted after this destructor.
    if (partsDownloadCard_) partsDownloadCard_->disconnect(this);
    // Modules › Updates from Shared Modules…, if open: gone while this window
    // still is (it tells this window when it goes).
    delete sharedUpdatesDialog_;
}


QString MainWindow::saveModuleLocally(const core::Map& module, int partCount, const QString& name) {
    // Pick target path: if module library path is configured, default there;
    // otherwise fall back to QFileDialog's default.
    QString startDir = moduleLibraryPanel_->libraryPath();
    QDir().mkpath(startDir);  // best-effort
    const QString rawName = !name.isEmpty() ? name : QInputDialog::getText(
        this, tr("Save module"), tr("Module name:"),
        QLineEdit::Normal, tr("New Module"));
    if (rawName.isEmpty()) return {};
    // Sanitize the filename — same logic as the save-to-library handler.
    auto sanitize = [](QString n) -> QString {
        static const QRegularExpression bad(QStringLiteral(R"([<>:"/\\|?*\x00-\x1F])"));
        n.replace(bad, QStringLiteral("_"));
        while (n.startsWith(QLatin1Char('.')) || n.startsWith(QLatin1Char(' '))) n.remove(0, 1);
        while (n.endsWith(QLatin1Char('.'))  || n.endsWith(QLatin1Char(' ')))  n.chop(1);
        if (n.isEmpty()) n = QStringLiteral("Module");
        return n;
    };
    const QString defaultName = sanitize(rawName);
    QString target;
    if (!name.isEmpty() && !startDir.isEmpty()) {
        // Named in the Save dialog already: straight into the library folder.
        target = QDir(startDir).filePath(defaultName + QStringLiteral(".bbm"));
        if (QFile::exists(target) &&
            QMessageBox::question(this, tr("Save module"), tr("%1 already exists. Replace it?").arg(target)) != QMessageBox::Yes)
            return {};
    } else {
        target = QFileDialog::getSaveFileName(
            this, tr("Save selection as module"),
            startDir.isEmpty() ? defaultName + ".bbm" : QDir(startDir).filePath(defaultName + ".bbm"),
            tr("BlueBrick map (*.bbm)"));
    }
    target = withEnding(this, target, QStringLiteral(".bbm"));
    if (target.isEmpty()) return {};
    core::paths::rememberChosen(target);

    auto r = saveload::writeBbm(module, target);
    if (r.ok) r.ok = saveload::writeModulePlaces(target, module, &r.error);
    if (!r.ok) {
        QMessageBox::warning(this, tr("Save module failed"), r.error);
        return {};
    }
    statusBar()->showMessage(tr("Saved %1 bricks to %2").arg(partCount).arg(target), 4000);
    moduleLibraryPanel_->refresh();
    return target;
}

void MainWindow::onSaveSelectionAsSet() {
    // Export the current brick selection as a BrickTracks-style
    // `.set.xml` — a <group> with one <SubPart> per selected brick,
    // carrying position (rotated-hull-bbox centre, set-local studs) and
    // angle. Matches the schema of the set files under parts/BrickTracks/
    // and parts/TrixBrix/, so the written file drops straight into a
    // BlueBrick-compatible parts library and expands correctly in both
    // vanilla BlueBrick and this app.
    //
    // Only bricks are supported — sets don't carry rulers / labels /
    // areas / text. Pick the geometric centroid of the selected bricks'
    // hull-bbox-centres as the origin so "drop the set on the cursor"
    // lands roughly where the user expects.
    auto* map = mapView_->currentMap();
    if (!map) return;
    struct Picked { core::Brick brick; };
    std::vector<Picked> picks;
    for (QGraphicsItem* it : mapView_->scene()->selectedItems()) {
        if (it->data(2).toString() != QStringLiteral("brick")) continue;
        const int li = it->data(0).toInt();
        const QString guid = it->data(1).toString();
        if (li < 0 || li >= static_cast<int>(map->layers().size())) continue;
        auto* L = map->layers()[li].get();
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        for (const auto& b : static_cast<core::LayerBrick&>(*L).bricks) {
            if (b.guid == guid) { picks.push_back({ b }); break; }
        }
    }
    if (picks.empty()) {
        QMessageBox::information(this, tr("Save set"),
            tr("Select one or more parts first."));
        return;
    }

    // BlueBrick stores each subpart's sp.position as its displayArea
    // centre (Brick.Center).
    std::vector<QPointF> hullCentres;
    hullCentres.reserve(picks.size());
    double sumX = 0.0, sumY = 0.0;
    for (const auto& p : picks) {
        const QPointF hullCentre = p.brick.displayArea.center();
        hullCentres.push_back(hullCentre);
        sumX += hullCentre.x();
        sumY += hullCentre.y();
    }
    const QPointF centroid(sumX / picks.size(), sumY / picks.size());

    saveload::SetManifest manifest;
    manifest.author = map->author.isEmpty()
        ? QStringLiteral("Collaborative Brick Layout Designer")
        : map->author;
    manifest.canUngroup = true;
    manifest.subparts.reserve(picks.size());
    for (size_t i = 0; i < picks.size(); ++i) {
        saveload::SetSubpart sp;
        sp.partKey = picks[i].brick.partNumber;
        sp.positionStuds = hullCentres[i] - centroid;
        sp.angleDegrees = picks[i].brick.orientation;
        manifest.subparts.push_back(std::move(sp));
    }

    // The name, and whether it goes to the server too (remembered).
    const std::optional<SetServer> server = setUploadServer();
    QSettings settings;
    const QString alsoKey = QStringLiteral("sets/alsoOnServer");
    SaveSetDialog dialog(static_cast<int>(picks.size()), server ? server->label : QString(),
                         settings.value(alsoKey, true).toBool(), this);
    QStringList subpartKeys;
    for (const saveload::SetSubpart& sp : manifest.subparts) subpartKeys << sp.partKey;
    dialog.refuseNamesOf(subpartKeys);
    if (!(runSaveSetDialog ? runSaveSetDialog(dialog) : dialog.exec() == QDialog::Accepted)) return;
    const QString rawName = dialog.name();
    const bool alsoOnServer = server && dialog.alsoOnServer();
    if (server) settings.setValue(alsoKey, dialog.serverBox()->isChecked());
    manifest.name = rawName;
    // Its file name (and part number): what a file name can hold.
    const QString safeName = saveload::setFileStem(rawName) + QStringLiteral(".set");

    // Default target: your first parts folder, else "My sets" in the
    // imports folder, so the set is in your parts at once (and can be
    // renamed or deleted from the Parts panel).
    const QStringList userPaths = loadUserLibraryPaths();
    const QString imports = importedPartsRoot();
    const QString startDir = !userPaths.isEmpty() ? userPaths.first()
                             : imports.isEmpty()  ? QDir::homePath()
                                                  : imports + QStringLiteral("/My sets");
    QDir().mkpath(startDir);
    const QString suggested = QDir(startDir).filePath(safeName + QStringLiteral(".xml"));
    QString target = askSetFile ? askSetFile(suggested)
                                : QFileDialog::getSaveFileName(this, tr("Save selection as set"), suggested,
                                                               tr("BlueBrick set (*.set.xml)"));
    if (target.isEmpty()) return;
    if (!target.endsWith(QStringLiteral(".set.xml"), Qt::CaseInsensitive)) {
        if (target.endsWith(QStringLiteral(".xml"), Qt::CaseInsensitive))
            target = target.left(target.size() - 4) + QStringLiteral(".set.xml");
        else
            target += QStringLiteral(".set.xml");
    }
    // The file name is its part number: not one of its own parts' (it would stand in for that part).
    if (const QString part = saveload::partNamedLikeSet(QFileInfo(target).fileName().chopped(8), subpartKeys);
        !part.isEmpty()) {
        QMessageBox::warning(this, tr("Save set"),
                             tr("“%1” is a part in this set, so the set’s file can’t have that name too. "
                                "Save it again under another name.")
                                 .arg(part));
        return;
    }

    QString err;
    if (!saveload::writeSetXml(target, manifest, &err)) {
        QMessageBox::warning(this, tr("Save set failed"), err);
        return;
    }
    statusBar()->showMessage(
        tr("Saved set %1 (%2 subparts) to %3")
            .arg(rawName).arg(picks.size()).arg(target), 4000);
    // Rescan the library so the new set shows up immediately in the
    // Parts panel without needing a manual reload.
    rescanLibrary(allLibraryPaths());
    partsBrowser_->rebuild();

    if (alsoOnServer) {
        // As Upload to server sends a set: its XML, numbered by its file name.
        QString key = QFileInfo(target).fileName();
        key.chop(8);  // ".set.xml"
        sync::LocalPart set{ key, rawName, target, QString() };
        set.isSet = true;
        uploadSet(*server, set);
    }
}

// Build the per-source-layer batches for importing a module .bbm. Each
// brick layer in the file becomes one LayerBatch whose layerName matches
// the source's layer name. The command then resolves names against the
// host map's brick layers and creates new layers when no name matches —
// preserving the module's original z-order.
static std::vector<edit::ImportBbmAsModuleCommand::LayerBatch>
batchesFromModuleMap(const core::Map& loaded) {
    std::vector<edit::ImportBbmAsModuleCommand::LayerBatch> batches;
    for (const auto& L : loaded.layers()) {
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        edit::ImportBbmAsModuleCommand::LayerBatch batch;
        batch.layerName = L->name.isEmpty() ? QStringLiteral("Module") : L->name;
        for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) {
            core::Brick copy = b;
            batch.sourceIds << b.guid;
            copy.guid.clear();  // command mints fresh guids
            batch.bricks.push_back(std::move(copy));
        }
        if (!batch.bricks.empty()) batches.push_back(std::move(batch));
    }
    if (!batches.empty()) batches.front().places = edit::placesInModule(loaded);
    return batches;
}

void MainWindow::onImportModuleFromLibraryPath(const QString& bbmPath) {
    const MapView::HoldUpdates hold(mapView_);
    auto* map = mapView_->currentMap();
    if (!map) return;
    core::paths::rememberChosen(bbmPath);  // from the folder chosen for the Module library
    auto loaded = saveload::readBbm(bbmPath);
    if (!loaded.ok()) {
        QMessageBox::warning(this, tr("Import failed"), loaded.error);
        return;
    }
    saveload::readModulePlaces(bbmPath, *loaded.map);
    parts::placement::fixStaleAreas(*loaded.map, parts_);
    auto batches = batchesFromModuleMap(*loaded.map);
    if (batches.empty()) return;
    int total = 0;
    for (const auto& b : batches) total += static_cast<int>(b.bricks.size());
    const QString name = QFileInfo(bbmPath).completeBaseName();  // ("Yard v1.2" keeps its .2)
    if (!SheetChoiceDialog::choose(this, *map, name, batches)) return;
    mapView_->undoStack()->push(new edit::ImportBbmAsModuleCommand(
        *map, bbmPath, name, std::move(batches)));
    modulesPanel_->setMap(map);
    layerPanel_->setMap(map, mapView_->builder());
    statusBar()->showMessage(
        tr("Imported %1 bricks from module '%2'").arg(total).arg(name), 4000);
}

void MainWindow::onImportBbmAsModule() {
    const MapView::HoldUpdates hold(mapView_);
    auto* map = mapView_->currentMap();
    if (!map) return;
    const QString path = QFileDialog::getOpenFileName(
        this, tr("Import .bbm as module"), {},
        tr("BlueBrick map (*.bbm)"));
    if (path.isEmpty()) return;
    core::paths::rememberChosen(path);
    auto loaded = saveload::readBbm(path);
    if (!loaded.ok()) {
        QMessageBox::warning(this, tr("Import failed"), loaded.error);
        return;
    }
    saveload::readModulePlaces(path, *loaded.map);
    parts::placement::fixStaleAreas(*loaded.map, parts_);
    auto batches = batchesFromModuleMap(*loaded.map);
    if (batches.empty()) {
        QMessageBox::information(this, tr("Import module"),
            tr("The selected file has no parts sheets to import."));
        return;
    }
    int imported = 0;
    for (const auto& b : batches) imported += static_cast<int>(b.bricks.size());
    const QString name = QFileInfo(path).completeBaseName();
    if (!SheetChoiceDialog::choose(this, *map, name, batches)) return;
    mapView_->undoStack()->push(new edit::ImportBbmAsModuleCommand(
        *map, path, name, std::move(batches)));
    modulesPanel_->setMap(map);
    layerPanel_->setMap(map, mapView_->builder());
    statusBar()->showMessage(
        tr("Imported %1 bricks as module '%2'").arg(imported).arg(name), 4000);
}


void MainWindow::onZoomIn()  { mapView_->scale(1.2, 1.2); }
void MainWindow::onZoomOut() { mapView_->scale(1 / 1.2, 1 / 1.2); }

void MainWindow::onFitToView() {
    if (!mapView_->currentMap()) return;
    mapView_->fitAll();
}

void MainWindow::showUpdateNotice(const ReleaseInfo& release) {
    const QString version = release.version;
    const QString url = release.url;
    QList<NoticeAction> actions;
    actions << NoticeAction{ tr("Download"), [url] { QDesktopServices::openUrl(QUrl(url)); }, true };
    if (!release.important)
        actions << NoticeAction{ tr("Skip This Version"), [version] { UpdateCheck::skipVersion(version); } };
    actions << NoticeAction{ tr("Later"), {} };
    const QString mine = QCoreApplication::applicationVersion();
    notices_->showNotice(
        QStringLiteral("update"), tr("Version %1 is ready").arg(version),
        release.important ? tr("This update fixes a security problem. Please install it soon. You have version %1.")
                                .arg(mine)
                          : tr("A new version of Collaborative Brick Layout Designer is ready to download. You have version %1.")
                                .arg(mine),
        actions, release.notes, release.important);
}

}
