// The main window's friendlier shell (redesign phase a): a toolbar of
// labelled tools, the Build / Venue / Notes / Parts list task tabs, the same
// header on every panel, and a status bar with the piece count, size,
// current sheet and zoom. Every menu and action stays where it was; the
// toolbar only gathers the everyday ones. UI text says "Sheets" for layers;
// code and files keep their names.

#include "DesktopNotifier.h"
#include "MainWindow.h"
#include "BudgetSession.h"
#include "LiveOpsPanel.h"
#include "PlacesPanel.h"
#include "RoutesPanel.h"
#include "TrainsPanel.h"
#include "NotificationViews.h"
#include "SheetNames.h"
#include "StatusMessages.h"

#include "ActiveSheet.h"
#include "ActiveSheetButton.h"
#include "LayerPanel.h"
#include "NoticeArea.h"
#include "MapView.h"
#include "ModuleLibraryPanel.h"
#include "ModulesPanel.h"
#include "PartUsagePanel.h"
#include "PartsBrowser.h"
#include "SettingsDialog.h"
#include "tours/Tours.h"
#include "VenueLibraryPanel.h"
#include "ViewsPanel.h"
#include "help/HelpButton.h"
#include "theme/AppPrefs.h"
#include "theme/Icons.h"
#include "theme/PanelHeader.h"
#include "PrefsSync.h"
#include "ServerLibrary.h"
#include "ServerList.h"
#include "ServerWindow.h"

#include "../core/GridSnap.h"
#include "../core/Layer.h"
#include "../core/LayerBrick.h"
#include "../core/Map.h"

#include <QAction>
#include <QActionGroup>
#include <QButtonGroup>
#include <QColorDialog>
#include <QEvent>
#include <QFrame>
#include <QGraphicsScene>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPainter>
#include <QFile>
#include <QSettings>
#include <QSignalBlocker>
#include <QLayout>
#include <QStatusBar>
#include <QMenuBar>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QUndoStack>

namespace bld::ui {

namespace {

// The saved snap step: 1 stud when never set; a step that is not a whole
// number of studs any more (0.5) as the nearest one.
double savedSnapStep() {
    return gridsnap::validSnapStep(
        QSettings().value(QStringLiteral("editing/snapStepStuds"), gridsnap::kDefaultSnapStep).toDouble());
}

// How moves snap, as saved: onto the grid unless "steps".
gridsnap::SnapMode savedSnapMode() {
    return gridsnap::snapModeFromId(QSettings().value(QStringLiteral("editing/snapMode")).toString());
}

QString snapButtonText(double step) {
    if (!(step > 0.0)) return MainWindow::tr("Snap off");
    return savedSnapMode() == gridsnap::SnapMode::Steps ? MainWindow::tr("Steps %1").arg(step)
                                                         : MainWindow::tr("Snap %1").arg(step);
}

// Watches the map's viewport paint and reports when the zoom changed.
class ZoomWatcher : public QObject {
public:
    ZoomWatcher(MapView* view, QLabel* label) : QObject(label), view_(view), label_(label) {
        view->viewport()->installEventFilter(this);
    }
    void refresh() {
        const double z = view_->transform().m11();
        if (qFuzzyCompare(z, last_)) return;
        last_ = z;
        label_->setText(QStringLiteral("%1%").arg(qRound(z * 100)));
    }

protected:
    bool eventFilter(QObject*, QEvent* e) override {
        if (e->type() == QEvent::Paint) refresh();
        return false;
    }

private:
    MapView* view_;
    QLabel* label_;
    double last_ = -1;
};

// Keeps everything on the toolbar in sight: when the labelled tools don't
// fit (a narrower window, help buttons on, a language with longer words),
// they show only their icons (the name stays in the tooltip), so the task
// tabs and Help never fold away into the toolbar's tiny "»" (Bug 8).
class ToolbarFitter : public QObject {
public:
    explicit ToolbarFitter(QToolBar* bar) : QObject(bar), bar_(bar) {
        bar->installEventFilter(this);
        QTimer::singleShot(0, this, [this] { fit(); });
    }
    void fit() {
        pending_ = false;
        const auto styleAll = [this](Qt::ToolButtonStyle style) {
            bar_->setToolButtonStyle(style);
            for (auto* b : bar_->findChildren<QToolButton*>())
                if (b->objectName().startsWith(QLatin1String("tool."))) b->setToolButtonStyle(style);
        };
        const auto crowd = [this](bool out) {
            for (auto* h : bar_->findChildren<help::HelpButton*>()) h->setCrowdedOut(out);
        };
        const auto tooWide = [this] {
            bar_->layout()->invalidate();
            return bar_->sizeHint().width() > bar_->width();
        };
        styleAll(Qt::ToolButtonTextUnderIcon);
        crowd(false);
        const bool compact = tooWide();
        // Still too wide with icons only (touch mode's bigger buttons): the
        // toolbar's "?" buttons step aside (the Help menu has their help).
        if (compact) {
            styleAll(Qt::ToolButtonIconOnly);
            if (tooWide()) crowd(true);
        }
        bar_->setProperty("compact", compact);
        bar_->layout()->invalidate();
        lastHint_ = bar_->sizeHint();
        lastWidth_ = bar_->width();
    }

protected:
    bool eventFilter(QObject*, QEvent* e) override {
        // Later, once. A layout request fit() itself caused changes nothing: skipped.
        const bool sizeChanged = e->type() == QEvent::Resize && bar_->width() != lastWidth_;
        const bool contentChanged = e->type() == QEvent::LayoutRequest && bar_->sizeHint() != lastHint_;
        if ((sizeChanged || contentChanged || e->type() == QEvent::LanguageChange) && !pending_) {
            pending_ = true;
            QTimer::singleShot(0, this, [this] { fit(); });
        }
        return false;
    }

private:
    QToolBar* bar_;
    bool pending_ = false;
    QSize lastHint_;
    int lastWidth_ = -1;
};

}  // namespace

void MainWindow::setupShell() {
    auto& prefs = theme::PrefsStore::instance();

    // Panels: plain names and the same header everywhere, each with its
    // "?" (the web's panel help keys).
    layerPanel_->setWindowTitle(tr("Sheets"));
    venueLibraryPanel_->setWindowTitle(tr("Venue library"));
    partUsagePanel_->setWindowTitle(tr("Parts list"));
    theme::PanelHeader::install(partsBrowser_, QStringLiteral("panel.parts"), prefs);
    theme::PanelHeader::install(layerPanel_, QStringLiteral("panel.sheets"), prefs);
    theme::PanelHeader::install(viewsPanel_, QStringLiteral("panel.views"), prefs);
    theme::PanelHeader::install(routesPanel_, QStringLiteral("panel.routes"), prefs);
    theme::PanelHeader::install(placesPanel_, QStringLiteral("ops.places"), prefs);
    theme::PanelHeader::install(opsPanel_, QStringLiteral("ops.waybill"), prefs);
    theme::PanelHeader::install(trainsPanel_, QStringLiteral("panel.trains"), prefs);
    theme::PanelHeader::install(partUsagePanel_, QStringLiteral("panel.partsList"), prefs);
    theme::PanelHeader::install(modulesPanel_, QStringLiteral("panel.modules"), prefs);
    theme::PanelHeader::install(moduleLibraryPanel_, QStringLiteral("panel.moduleLibrary"), prefs);
    theme::PanelHeader::install(venueLibraryPanel_, QStringLiteral("panel.roomLibrary"), prefs);

    // ----- Toolbar: labelled everyday tools, the task tabs in the middle,
    // Help on the right. Cut / Copy / Paste and the stacking order live in
    // the Edit menu and the map's right-click menu.
    auto* toolbar = addToolBar(tr("Toolbar"));
    mainToolbar_ = toolbar;
    toolbar->setObjectName(QStringLiteral("toolbar.main"));  // restoreState() knows it by this
    toolbar->setProperty("mainToolbar", true);
    toolbar->setMovable(false);
    toolbar->setFloatable(false);
    toolbar->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    toolbar->setIconSize(QSize(20, 20));

    const auto addTool = [this, toolbar](const QString& icon, const QString& text, const QString& tip,
                                         std::function<void()> onClick) {
        auto* a = toolbar->addAction(text);
        a->setToolTip(tip);
        a->setObjectName(QStringLiteral("tool.") + icon);
        connect(a, &QAction::triggered, this, std::move(onClick));
        shellIcons_.append({ a, icon });
        return a;
    };

    // New / Open / Save stay in the File menu (and their usual shortcuts),
    // which leaves room for the task tabs.
    // Undo / Redo follow whichever menu action is in use (the live one while
    // a server layout is open).
    auto* undo = addTool(QStringLiteral("undo"), tr("Undo"), tr("Undo the last change"), [this] {
        if (liveUndoAct_ && liveUndoAct_->isVisible()) { liveUndoAct_->trigger(); return; }
        undoAct_->trigger();
    });
    auto* redo = addTool(QStringLiteral("redo"), tr("Redo"), tr("Redo what you undid"), [this] {
        if (liveRedoAct_ && liveRedoAct_->isVisible()) { liveRedoAct_->trigger(); return; }
        redoAct_->trigger();
    });
    const auto syncUndo = [this, undo, redo] {
        QAction* u = undoAct_;
        QAction* r = redoAct_;
        if (liveUndoAct_ && liveUndoAct_->isVisible()) { u = liveUndoAct_; r = liveRedoAct_; }
        undo->setEnabled(u && u->isEnabled());
        redo->setEnabled(r && r->isEnabled());
    };
    for (QAction* a : { undoAct_, redoAct_ })
        if (a) connect(a, &QAction::changed, this, syncUndo);
    for (QAction* a : { liveUndoAct_, liveRedoAct_ })
        if (a) connect(a, &QAction::changed, this, syncUndo);
    syncUndo();
    toolbar->addSeparator();

    // "Adding to: <sheet>": which sheet new parts go on, and a menu to switch it.
    addActiveSheetControl();

    // The drawing tools, one checked at a time.
    auto* tools = new QActionGroup(this);
    tools->setExclusive(true);
    struct ToolEntry { MapView::Tool tool; QString icon, text, tip; };
    const ToolEntry entries[] = {
        { MapView::Tool::Select, QStringLiteral("select"), tr("Select"), tr("Pick and move pieces") },
        { MapView::Tool::PaintArea, QStringLiteral("paint"), tr("Paint"), tr("Paint areas of color on an area sheet. Ctrl+drag moves the whole sheet.") },
        { MapView::Tool::EraseArea, QStringLiteral("erase"), tr("Erase"), tr("Erase painted areas") },
        { MapView::Tool::DrawLinearRuler, QStringLiteral("measure"), tr("Measure"), tr("Draw a ruler to measure a distance") },
        { MapView::Tool::DrawCircularRuler, QStringLiteral("circle"), tr("Circle"), tr("Draw a circle to measure a radius") },
    };
    for (const ToolEntry& e : entries) {
        QAction* a = addTool(e.icon, e.text, e.tip, [this, t = e.tool] { mapView_->setTool(t); });
        a->setCheckable(true);
        a->setChecked(e.tool == MapView::Tool::Select);
        tools->addAction(a);
    }
    // Measure and Circle leave rulers on the map.
    help::HelpButton::addTo(toolbar, QStringLiteral("dialog.measure"),
                            toolbar->widgetForAction(findChild<QAction*>(QStringLiteral("tool.measure"))));

    // The paint color, one click away.
    auto* color = toolbar->addAction(tr("Color"));
    color->setObjectName(QStringLiteral("tool.paintColor"));
    color->setToolTip(tr("The color Paint uses"));
    refreshPaintSwatch_ = [this, color] {
        QPixmap pm(QSize(20, 20) * 2);
        pm.setDevicePixelRatio(2);
        pm.fill(Qt::transparent);
        QPainter p(&pm);
        p.setRenderHint(QPainter::Antialiasing);
        p.setPen(QPen(palette().color(QPalette::Mid), 1));
        p.setBrush(mapView_->paintColor());
        p.drawRoundedRect(QRectF(2.5, 2.5, 15, 15), 4, 4);
        color->setIcon(QIcon(pm));
    };
    {
        QSettings s;
        s.beginGroup(QStringLiteral("editing"));
        QColor saved(s.value(QStringLiteral("paintColor"), QColor(0, 128, 0).name()).toString());
        // A 0-alpha paint color silently does nothing on the canvas.
        if (saved.isValid() && saved.alpha() == 0) saved.setAlpha(255);
        if (saved.isValid()) mapView_->setPaintColor(saved);
    }
    connect(color, &QAction::triggered, this, [this] {
        const QColor c = QColorDialog::getColor(mapView_->paintColor(), this, tr("Paint color"),
                                                QColorDialog::ShowAlphaChannel);
        if (!c.isValid()) return;
        mapView_->setPaintColor(c);
        refreshPaintSwatch_();
        QSettings s;
        s.beginGroup(QStringLiteral("editing"));
        s.setValue(QStringLiteral("paintColor"), c.name(QColor::HexArgb));
    });
    help::HelpButton::addTo(toolbar, QStringLiteral("toolbar.paintColor"), toolbar->widgetForAction(color));
    toolbar->addSeparator();

    addTool(QStringLiteral("turnLeft"), tr("Turn left"), tr("Turn the selected pieces counterclockwise"), [this] {
        mapView_->rotateSelected(static_cast<float>(-mapView_->rotationStepDegrees()));
    });
    addTool(QStringLiteral("turnRight"), tr("Turn right"), tr("Turn the selected pieces clockwise"), [this] {
        mapView_->rotateSelected(static_cast<float>(mapView_->rotationStepDegrees()));
    });
    addTool(QStringLiteral("delete"), tr("Delete"), tr("Remove the selected pieces"), [this] { mapView_->deleteSelected(); });
    toolbar->addSeparator();
    // Share picture: File > Share Picture…, one click away.
    auto* picture = addTool(QStringLiteral("picture"), tr("Picture"), tr("Share a picture of the layout"), [this] { openSharePicture(); });
    tours::tag(toolbar->widgetForAction(picture), QStringLiteral("share.picture"));
    // Everything on your server, one click away (File › Open from Server…).
    addTool(QStringLiteral("server"), tr("Server"), tr("Open from Server: your layouts, venues, modules and parts, and your clubs'"),
            [this] { showServerWindow(); });
    // Folded away in a narrow window: the toolbar, where its » button finds it.
    tours::tag(toolbar, QStringLiteral("share.picture"), true);
    // What the editor tour points at for the map and for saving.
    tours::tag(mapView_, QStringLiteral("map"));
    // Saved or not, in words: what the editor tour's "Saving" step points at.
    saveStatus_ = new QLabel(this);
    saveStatus_->setObjectName(QStringLiteral("SaveStatus"));
    statusBar()->addPermanentWidget(saveStatus_);
    tours::tag(saveStatus_, QStringLiteral("topbar.saveStatus"));
    tours::tag(statusBar(), QStringLiteral("topbar.saveStatus"), true);
    updateTitle();
    toolbar->addSeparator();

    // Snap: click turns it on or off, the arrow picks the step (whole studs
    // only: everything lands on the one stud grid) and shows or hides the
    // stud grid.
    auto* snapBtn = new QToolButton(this);
    snapBtn->setObjectName(QStringLiteral("tool.snap"));
    snapBtn->setPopupMode(QToolButton::MenuButtonPopup);
    snapBtn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    snapBtn->setCheckable(true);
    snapBtn->setToolTip(tr("Line everything up on the stud grid (click to turn on or off, the arrow picks how many studs apart)"));
    auto* snapMenu = new QMenu(snapBtn);
    auto* snapGroup = new QActionGroup(snapBtn);
    QHash<double, QAction*> snapActByValue;
    for (double v : { 1.0, 2.0, 4.0, 8.0, 16.0, 32.0 }) {
        auto* a = snapMenu->addAction(v == 1.0 ? tr("Every stud") : tr("Every %1 studs").arg(v));
        a->setCheckable(true);
        a->setData(v);
        snapGroup->addAction(a);
        snapActByValue.insert(v, a);
        connect(a, &QAction::triggered, this, [this, snapBtn, v] {
            mapView_->setSnapStepStuds(v);
            snapBtn->setChecked(true);
            snapBtn->setText(snapButtonText(v));
            QSettings s;
            s.beginGroup(QStringLiteral("editing"));
            s.setValue(QStringLiteral("snapStepStuds"), v);
        });
    }
    snapMenu->addSeparator();
    // How moves snap: onto the grid, or whole steps from where things were.
    auto* modeGroup = new QActionGroup(snapBtn);
    for (const auto mode : { gridsnap::SnapMode::Grid, gridsnap::SnapMode::Steps }) {
        auto* a = snapMenu->addAction(mode == gridsnap::SnapMode::Grid ? tr("Snap to the grid") : tr("Move in steps"));
        a->setObjectName(QStringLiteral("tool.snap.mode.") + gridsnap::snapModeId(mode));
        a->setToolTip(mode == gridsnap::SnapMode::Grid
                          ? tr("Things land on the nearest stud (or every few studs), so everything lines up")
                          : tr("Things move a whole number of steps from where they were, keeping any offset they had"));
        a->setCheckable(true);
        a->setChecked(mode == savedSnapMode());
        modeGroup->addAction(a);
        connect(a, &QAction::triggered, this, [this, mode] {
            QSettings().setValue(QStringLiteral("editing/snapMode"), gridsnap::snapModeId(mode));
            applySetting(settings::Change::SnapMode);
        });
    }
    snapMenu->addSeparator();
    auto* studGridAct = snapMenu->addAction(tr("Show the stud grid"));
    studGridAct->setObjectName(QStringLiteral("tool.snap.studGrid"));
    studGridAct->setCheckable(true);
    studGridAct->setToolTip(tr("Faint lines one stud apart, shown when you zoom in close enough to see them"));
    studGridAct->setChecked(QSettings().value(QStringLiteral("view/studGrid"), true).toBool());
    connect(studGridAct, &QAction::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("view/studGrid"), on);
        applySetting(settings::Change::StudGrid);
    });
    snapBtn->setMenu(snapMenu);
    connect(snapBtn, &QToolButton::clicked, this, [this, snapBtn](bool on) {
        double v = 0.0;
        if (on) {
            v = gridsnap::kDefaultSnapStep;
            for (QAction* a : snapBtn->menu()->actions())
                if (a->isChecked() && a->data().toDouble() > 0.0) { v = a->data().toDouble(); break; }
        }
        mapView_->setSnapStepStuds(v);
        snapBtn->setText(snapButtonText(v));
        QSettings s;
        s.beginGroup(QStringLiteral("editing"));
        s.setValue(QStringLiteral("snapStepStuds"), v);
    });
    shellIcons_.append({ toolbar->addWidget(snapBtn), QStringLiteral("snap") });
    help::HelpButton::addTo(toolbar, QStringLiteral("toolbar.snap"), snapBtn);

    // How far Turn left / right turns.
    auto* rotBtn = new QToolButton(this);
    rotBtn->setObjectName(QStringLiteral("tool.angle"));
    rotBtn->setPopupMode(QToolButton::InstantPopup);
    rotBtn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    rotBtn->setToolTip(tr("How far Turn left and Turn right turn"));
    auto* rotMenu = new QMenu(rotBtn);
    auto* rotGroup = new QActionGroup(rotBtn);
    QHash<double, QAction*> rotActByValue;
    for (double v : { 90.0, 45.0, 22.5, 11.25, 5.0, 1.0 }) {
        auto* a = rotMenu->addAction(QStringLiteral("%1°").arg(v));
        a->setCheckable(true);
        a->setData(v);
        rotGroup->addAction(a);
        rotActByValue.insert(v, a);
        connect(a, &QAction::triggered, this, [this, rotBtn, v] {
            mapView_->setRotationStepDegrees(v);
            rotBtn->setText(tr("Turn %1°").arg(v));
            QSettings s;
            s.beginGroup(QStringLiteral("editing"));
            s.setValue(QStringLiteral("rotationStepDegrees"), v);
        });
    }
    rotBtn->setMenu(rotMenu);
    shellIcons_.append({ toolbar->addWidget(rotBtn), QStringLiteral("angle") });
    help::HelpButton::addTo(toolbar, QStringLiteral("toolbar.rotateStep"), rotBtn);

    // Panels: the web's toolbar menu, the same one as View > Panels.
    auto* panelsBtn = new QToolButton(toolbar);
    panelsBtn->setObjectName(QStringLiteral("tool.panels"));
    panelsBtn->setText(tr("Panels"));
    panelsBtn->setToolTip(tr("Show or hide the side panels"));
    panelsBtn->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);
    panelsBtn->setPopupMode(QToolButton::InstantPopup);
    panelsBtn->setMenu(panelsMenu_);
    shellIcons_.append({ toolbar->addWidget(panelsBtn), QStringLiteral("panels") });
    help::HelpButton::addTo(toolbar, QStringLiteral("toolbar.panels"), panelsBtn);

    // The steps saved last time.
    {
        QSettings s;
        s.beginGroup(QStringLiteral("editing"));
        const double snap = savedSnapStep();
        const double rot = s.value(QStringLiteral("rotationStepDegrees"), 90.0).toDouble();
        mapView_->setSnapStepStuds(snap);
        mapView_->setSnapMode(savedSnapMode());
        mapView_->setStudGridShown(QSettings().value(QStringLiteral("view/studGrid"), true).toBool());
        mapView_->setRotationStepDegrees(rot);
        snapBtn->setChecked(snap > 0.0);
        snapBtn->setText(snapButtonText(snap));
        if (auto* a = snapActByValue.value(snap > 0.0 ? snap : gridsnap::kDefaultSnapStep)) a->setChecked(true);
        if (auto* a = rotActByValue.value(rot)) a->setChecked(true);
        rotBtn->setText(tr("Turn %1°").arg(rot));
        mapView_->setWheelZoomFactor(QSettings().value(QStringLiteral("general/wheelZoomFactor"), settings::kZoomNormal).toDouble());
    }

    // Task tabs, centred between two stretches.
    const auto spacer = [toolbar] {
        auto* w = new QWidget(toolbar);
        w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
        toolbar->addWidget(w);
    };
    spacer();
    auto* tabs = new QFrame(toolbar);
    tabs->setObjectName(QStringLiteral("TaskTabs"));
    auto* tabsRow = new QHBoxLayout(tabs);
    tabsRow->setContentsMargins(3, 3, 3, 3);
    tabsRow->setSpacing(2);
    auto* tabGroup = new QButtonGroup(tabs);
    tabGroup->setExclusive(true);
    const std::tuple<QString, QString, QString> tasks[] = {
        { QStringLiteral("build"), tr("Build"), tr("Parts, sheets and views, for building the layout") },
        { QStringLiteral("room"), tr("Venue"), tr("The venue the layout goes in") },
        { QStringLiteral("notes"), tr("Notes"), tr("Author, club, event and notes for this layout") },
        { QStringLiteral("parts"), tr("Parts list"), tr("Every part this layout uses") },
    };
    for (const auto& [id, text, tip] : tasks) {
        auto* b = new QToolButton(tabs);
        b->setObjectName(QStringLiteral("task.") + id);
        b->setText(text);
        b->setToolTip(tip);
        b->setCursor(Qt::PointingHandCursor);
        tabsRow->addWidget(b);
        // Notes opens a dialog, so it never stays selected.
        if (id != QLatin1String("notes")) {
            b->setCheckable(true);
            tabGroup->addButton(b);
        }
        connect(b, &QToolButton::clicked, this, [this, id] { showTask(id); });
    }
    if (auto* build = tabs->findChild<QToolButton*>(QStringLiteral("task.build"))) build->setChecked(true);
    toolbar->addWidget(tabs);
    help::HelpButton::addTo(toolbar, QStringLiteral("topbar.tasks"), tabs);
    spacer();

    // The bell: your notifications on every server you're signed in to.
    notificationBell_ = new NotificationBell(*notifications_, toolbar);
    connect(notificationBell_, &QToolButton::clicked, this, [this] {
        QTimer::singleShot(0, this, &MainWindow::toggleNotificationPanel);
    });
    toolbar->addWidget(notificationBell_);
    help::HelpButton::addTo(toolbar, QStringLiteral("notifications.bell"), notificationBell_);

    auto* help = new QToolButton(toolbar);
    help->setObjectName(QStringLiteral("HelpButton"));
    help->setText(QStringLiteral("?"));
    help->setToolTip(tr("Help"));
    help->setAccessibleName(tr("Help"));
    help->setToolButtonStyle(Qt::ToolButtonTextOnly);
    // The Help menu: Getting started, Keyboard shortcuts, help buttons
    // on or off, and the rest.
    help->setPopupMode(QToolButton::InstantPopup);
    help->setMenu(helpMenu_);
    toolbar->addWidget(help);
    tours::tag(help, QStringLiteral("help.menu"));
    new ToolbarFitter(toolbar);
    // When a narrow window folds the toolbar's "?" away, the menu bar's Help is still there.
    tours::tag(menuBar(), QStringLiteral("help.menu"), true);

    // ----- Status bar: pieces and the current sheet on the left of the
    // permanent readouts (size, selection, venue, budget, autosave and the
    // zoom follow).
    auto* pieces = new QLabel(this);
    pieces->setObjectName(QStringLiteral("PiecesLabel"));
    statusBar()->addPermanentWidget(pieces);
    // The current sheet, with its "?"; both hide while there is no sheet.
    auto* sheetItem = new QWidget(this);
    sheetItem->setObjectName(QStringLiteral("SheetItem"));
    auto* sheetRow = new QHBoxLayout(sheetItem);
    sheetRow->setContentsMargins(0, 0, 0, 0);
    sheetRow->setSpacing(0);
    auto* sheet = new QLabel(sheetItem);
    sheet->setObjectName(QStringLiteral("SheetLabel"));
    sheetRow->addWidget(sheet);
    sheetRow->addWidget(new help::HelpButton(QStringLiteral("status.sheet"), sheetItem, sheet));
    statusBar()->addPermanentWidget(sheetItem);
    const auto refresh = [this, pieces, sheet] {
        const core::Map* map = mapView_->currentMap();
        int count = 0;
        QString sheetName;
        if (map) {
            for (const auto& L : map->layers())
                if (L && L->kind() == core::LayerKind::Brick)
                    count += static_cast<int>(static_cast<const core::LayerBrick&>(*L).bricks.size());
            const int i = map->selectedLayerIndex;
            if (i >= 0 && i < static_cast<int>(map->layers().size()) && map->layers()[i])
                sheetName = shownSheetName(*map->layers()[i]);
        }
        pieces->setText(count == 1 ? tr("1 piece") : tr("%1 pieces").arg(count));
        sheet->setText(sheetName.isEmpty() ? QString() : tr("Sheet: %1").arg(sheetName));
        sheet->parentWidget()->setVisible(!sheetName.isEmpty());
    };
    connect(mapView_->undoStack(), &QUndoStack::indexChanged, this, refresh);
    // Opening a file, a new layout and a remote edit put a new map in the
    // view: the undo stack doesn't move when it was already empty, so the
    // count stayed at the last layout's (0 after starting up).
    connect(mapView_, &MapView::mapLoaded, this, refresh);
    connect(mapView_, &MapView::layersChanged, this, refresh);
    connect(layerPanel_, &LayerPanel::activeLayerChanged, this, refresh);
    QTimer::singleShot(0, this, refresh);

    refreshShellIcons();
}

void MainWindow::addZoomReadout() {
    auto* zoom = new QLabel(this);
    zoom->setObjectName(QStringLiteral("ZoomLabel"));
    zoom->setToolTip(tr("Zoom. Press F to fit the whole layout."));
    statusBar()->addPermanentWidget(zoom);
    auto* watcher = new ZoomWatcher(mapView_, zoom);
    watcher->refresh();
    letMessagesFit(statusBar());
}

void MainWindow::refreshShellIcons() {
    for (const auto& [action, name] : std::as_const(shellIcons_)) {
        const QIcon icon = theme::lineIcon(name, palette());
        // Widgets in the toolbar (snap, turn step) carry the icon themselves.
        bool onWidget = false;
        if (mainToolbar_)
            if (auto* b = qobject_cast<QToolButton*>(mainToolbar_->widgetForAction(action));
                b && b->defaultAction() != action) {
                b->setIcon(icon);
                onWidget = true;
            }
        if (!onWidget) action->setIcon(icon);
    }
    if (refreshPaintSwatch_) refreshPaintSwatch_();
}

void MainWindow::changeEvent(QEvent* e) {
    QMainWindow::changeEvent(e);
    if (e->type() == QEvent::PaletteChange) refreshShellIcons();
}

void MainWindow::showTask(const QString& task) {
    // Like the web: a hidden panel comes back on the right side.
    const auto show = [](QDockWidget* d) {
        theme::PanelHeader::setShown(d, true);
        d->raise();
    };
    if (task == QLatin1String("build")) {
        show(partsBrowser_);
        show(layerPanel_);
        show(viewsPanel_);
    } else if (task == QLatin1String("room")) {
        show(venueLibraryPanel_);
    } else if (task == QLatin1String("parts")) {
        show(partUsagePanel_);
    } else if (task == QLatin1String("notes")) {
        if (generalInfoAct_) generalInfoAct_->trigger();
    }
}

QList<QDockWidget*> MainWindow::panelDocks() const {
    return { partsBrowser_, layerPanel_, viewsPanel_, partUsagePanel_,
             modulesPanel_, moduleLibraryPanel_, venueLibraryPanel_, routesPanel_, trainsPanel_, placesPanel_, opsPanel_ };
}

void MainWindow::openSettings() {
    SettingsDialog dialog(theme::PrefsStore::instance(), syncedHost(),
                          [this](settings::Change c) { applySetting(c); }, this,
                          // Once Settings has closed.
                          [this](const QString& id) {
                              QTimer::singleShot(0, this, [this, id] { startTourNamed(id); });
                          },
                          [this] { onManageLibraries(); });
    dialog.setManageServers([this] { onManageServers(); });
    dialog.setNotifications(notifications_);
    dialog.exec();
}

QString MainWindow::fileToReopen() {
    const QSettings s;
    if (!s.value(QStringLiteral("general/reopenLastFile"), true).toBool()) return {};
    const QString last = s.value(QStringLiteral("recent/lastFile")).toString();
    return !last.isEmpty() && QFile::exists(last) ? last : QString();
}

void MainWindow::applySetting(settings::Change c) {
    QSettings s;
    switch (c) {
    case settings::Change::SnapStep: {
        const double v = savedSnapStep();
        mapView_->setSnapStepStuds(v);
        // The toolbar's Snap button says so at once.
        if (auto* b = findChild<QToolButton*>(QStringLiteral("tool.snap"))) {
            b->setChecked(v > 0.0);
            b->setText(snapButtonText(v));
            if (b->menu())
                for (QAction* a : b->menu()->actions())
                    if (a->data().toDouble() > 0.0) a->setChecked(v > 0.0 && qFuzzyCompare(a->data().toDouble(), v));
        }
        break;
    }
    case settings::Change::SnapMode: {
        const auto mode = savedSnapMode();
        mapView_->setSnapMode(mode);
        if (auto* a = findChild<QAction*>(QStringLiteral("tool.snap.mode.") + gridsnap::snapModeId(mode))) {
            const QSignalBlocker block(a);
            a->setChecked(true);
        }
        if (auto* b = findChild<QToolButton*>(QStringLiteral("tool.snap"))) b->setText(snapButtonText(mapView_->snapStepStuds()));
        break;
    }
    case settings::Change::StudGrid: {
        const bool on = s.value(QStringLiteral("view/studGrid"), true).toBool();
        mapView_->setStudGridShown(on);
        if (auto* a = findChild<QAction*>(QStringLiteral("tool.snap.studGrid"))) {
            const QSignalBlocker block(a);
            a->setChecked(on);
        }
        break;
    }
    case settings::Change::TurnStep: {
        const double v = s.value(QStringLiteral("editing/rotationStepDegrees"), 90.0).toDouble();
        mapView_->setRotationStepDegrees(v);
        if (auto* b = findChild<QToolButton*>(QStringLiteral("tool.angle"))) {
            b->setText(tr("Turn %1°").arg(v));
            if (b->menu())
                for (QAction* a : b->menu()->actions()) a->setChecked(qFuzzyCompare(a->data().toDouble(), v));
        }
        break;
    }
    case settings::Change::PaintColor: {
        QColor color(s.value(QStringLiteral("editing/paintColor")).toString());
        if (color.isValid() && color.alpha() == 0) color.setAlpha(255);
        if (color.isValid()) mapView_->setPaintColor(color);
        if (refreshPaintSwatch_) refreshPaintSwatch_();
        break;
    }
    case settings::Change::ZoomSpeed:
        mapView_->setWheelZoomFactor(s.value(QStringLiteral("general/wheelZoomFactor"), settings::kZoomNormal).toDouble());
        break;
    case settings::Change::MapLook:
        mapView_->rebuildScene();
        break;
    case settings::Change::ModuleFolder: {
        const QString dir = s.value(QStringLiteral("modules/libraryPath")).toString();
        if (!dir.isEmpty() && dir != moduleLibraryPanel_->libraryPath()) moduleLibraryPanel_->setLibraryPath(dir);
        break;
    }
    case settings::Change::PartsList:
        partsBrowser_->rebuild();
        break;
    case settings::Change::Budget:
        budget_->settingsChanged();
        break;
    case settings::Change::Notifications:
        if (desktopNotifier_) desktopNotifier_->settingsChanged();
        break;
    }
}

void MainWindow::startTourNamed(const QString& id) {
    auto& store = theme::PrefsStore::instance();
    if (id == QLatin1String("rooms") && mapView_->currentMap()) {
        if (auto* designer = findChild<QAction*>(QStringLiteral("map.roomDesigner"))) {
            tours::startTourOnNext("bld::ui::VenueDesignerDialog", id, store);
            QTimer::singleShot(0, designer, &QAction::trigger);
            return;
        }
    }
    if (id == QLatin1String("clubs")) {
        // Once the server has said which clubs you're in: the steps about a
        // club's page and whose things to show need that.
        const auto ready = [this] { return serverLibrary_->state() != ServerLibrary::State::Loading; };
        if (serverWindow_ && serverWindow_->isVisible()) {
            // Already open: there is no "next window" to wait for.
            showServerWindow(static_cast<int>(serverWindow_->currentTab()));
            tours::startTourWhenReady(serverWindow_, id, store, ready);
            return;
        }
        tours::startTourOnNext("bld::ui::ServerWindow", id, store, ready);
        QTimer::singleShot(0, this, [this] { showServerWindow(); });
        return;
    }
    // The routes, trains and places tours are about their panels: shown first, so their steps have something to point at.
    if (id == QLatin1String("routes") || id == QLatin1String("trains") || id == QLatin1String("ops")) {
        QDockWidget* dock = id == QLatin1String("routes") ? static_cast<QDockWidget*>(routesPanel_)
                            : id == QLatin1String("ops")  ? static_cast<QDockWidget*>(placesPanel_)
                                                           : static_cast<QDockWidget*>(trainsPanel_);
        if (dock && !dock->isVisible()) {
            dock->show();
            dock->raise();
            QTimer::singleShot(0, this, [this, id] { tours::startTour(this, id, theme::PrefsStore::instance()); });
            return;
        }
    }
    tours::startTour(this, id, store);
}

void MainWindow::showWelcomeIfNew() {
    auto& store = theme::PrefsStore::instance();
    const QString id = tours::catalogue().welcome.id;
    if (id.isEmpty() || tours::seen(store, id)) return;
    tours::WelcomeDialog welcome(this);
    // No server set up yet: offer one up front.
    welcome.setServerCardVisible(sync::ServerList::load().servers().isEmpty());
    welcome.exec();
    tours::markSeen(store, id);
    switch (welcome.choice()) {
    case tours::WelcomeDialog::Choice::NewLayout:
        QTimer::singleShot(0, this, &MainWindow::onNew);
        break;
    case tours::WelcomeDialog::Choice::OpenFile:
        if (auto* open = findChild<QAction*>(QStringLiteral("file.open"))) QTimer::singleShot(0, open, &QAction::trigger);
        break;
    case tours::WelcomeDialog::Choice::Server:
    case tours::WelcomeDialog::Choice::Club:
        QTimer::singleShot(0, this, [this] { showServerWindow(); });
        break;
    case tours::WelcomeDialog::Choice::SaveFile:
        QTimer::singleShot(0, this, &MainWindow::saveLayoutFileToServer);
        break;
    case tours::WelcomeDialog::Choice::Tour:
        QTimer::singleShot(0, this, [this] { startTourNamed(QStringLiteral("editor")); });
        break;
    case tours::WelcomeDialog::Choice::None:
        break;
    }
}

QString MainWindow::syncedHost() const {
    if (prefsSync_ && prefsSync_->active()) return prefsSync_->host();
    return {};
}

}  // namespace bld::ui

namespace bld::ui {

void MainWindow::addActiveSheetControl() {
    // A chip over the map's top-left corner, right where parts land: the
    // toolbar has no room left for it beside the task tabs, and the map is
    // always there while editing (a status bar or panel can be hidden).
    auto* chip = new QWidget(mapView_->viewport());
    chip->setObjectName(QStringLiteral("activeSheetChip"));
    auto* row = new QHBoxLayout(chip);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(4);
    // The chip follows its contents' size (a longer name, a new theme's font).
    row->setSizeConstraint(QLayout::SetFixedSize);
    auto* button = new ActiveSheetButton(chip);
    row->addWidget(button);
    row->addWidget(new help::HelpButton(QStringLiteral("toolbar.activeSheet"), chip, button));
    chip->move(10, 10);
    const auto fit = [chip] { chip->adjustSize(); chip->raise(); };
    connect(button, &ActiveSheetButton::changed, chip, fit);
    fit();
    chip->show();
    connect(button, &ActiveSheetButton::sheetPicked, layerPanel_, &LayerPanel::setActiveRow);
    // "Fade other sheets while editing" (off by default), kept on this computer only.
    mapView_->setFadeOtherSheets(ActiveSheetButton::fadeOtherSheetsSetting());
    connect(button, &ActiveSheetButton::fadeOtherSheetsToggled, mapView_, &MapView::setFadeOtherSheets);
    connect(layerPanel_, &LayerPanel::activeLayerChanged, mapView_, &MapView::refreshSheetFade);

    // Everything that names the active sheet reads it again whenever the
    // sheets change: the Sheets panel is rebuilt (a pick, an add, a rename,
    // a delete, a live edit), a sheet is shown or hidden, or an undo.
    const auto sync = [this, button] {
        const core::Map* map = mapView_->currentMap();
        button->refresh(map);
        mapView_->refreshSheetFade();
        // The Parts panel names the sheet its parts go on: "Parts → Tables".
        if (auto* header = qobject_cast<theme::PanelHeader*>(partsBrowser_->titleBarWidget())) {
            const int target = map ? placementLayer(*map) : -1;
            const core::Layer* L = target >= 0 ? map->layers()[target].get() : nullptr;
            header->title()->setText(L ? tr("Parts → %1").arg(shownSheetName(*L))
                                       : partsBrowser_->windowTitle());
        }
    };
    connect(layerPanel_, &LayerPanel::refreshed, this, sync);
    connect(layerPanel_, &LayerPanel::layerVisibilityChanged, this, sync);
    // An undo or redo (a rename, a delete, a new sheet): the panel too.
    connect(mapView_->undoStack(), &QUndoStack::indexChanged, this, [this] {
        layerPanel_->setMap(mapView_->currentMap(), mapView_->builder());
    });
    QTimer::singleShot(0, this, sync);

    // Say where parts went when it could surprise.
    connect(mapView_, &MapView::partsPlaced, this, [this](const QList<int>& layers, int picked, int count, bool pasted) {
        const core::Map* map = mapView_->currentMap();
        if (!map || layers.isEmpty()) return;
        const auto& all = map->layers();
        const int n = static_cast<int>(all.size());
        const auto nameOf = [&all](int i) {
            return all[i]->name.isEmpty() ? MainWindow::tr("(untitled)") : all[i]->name;
        };
        QStringList names;
        QList<int> hidden;
        for (int i : layers) {
            if (i < 0 || i >= n || !all[i]) continue;
            names << tr("“%1”").arg(nameOf(i));
            if (!all[i]->visible) hidden << i;
        }
        if (names.isEmpty()) return;
        const QString what = pasted ? (count == 1 ? tr("The pasted part") : tr("The pasted parts"))
                                    : (count == 1 ? tr("Your part") : tr("The set"));
        if (!hidden.isEmpty()) {
            for (int i : hidden) layerPanel_->flashRow(i);
            QStringList hiddenNames;
            for (int i : hidden) hiddenNames << tr("“%1”").arg(nameOf(i));
            // One whole sentence per case: "it"/"them" and "is"/"are" can't be translated on
            // their own (UiWordingTest.NoSentenceIsBuiltFromTranslatedFragments). One part lands
            // on one sheet, so several sheets means several parts.
            const QString sheet = names.front();
            const QString sheets = names.join(QStringLiteral(", "));
            const QString hiddenList = hiddenNames.join(QStringLiteral(", "));
            QString text;
            if (names.size() == 1) {
                if (pasted)
                    text = count == 1 ? tr("The pasted part went on %1, which is hidden, so you can’t see it.").arg(sheet)
                                      : tr("The pasted parts went on %1, which is hidden, so you can’t see them.").arg(sheet);
                else
                    text = count == 1 ? tr("Your part went on %1, which is hidden, so you can’t see it.").arg(sheet)
                                      : tr("The set went on %1, which is hidden, so you can’t see them.").arg(sheet);
            } else if (hidden.size() == 1) {
                text = pasted ? tr("The pasted parts went on %1. %2 is hidden, so you can’t see all of them.").arg(sheets, hiddenList)
                              : tr("The set went on %1. %2 is hidden, so you can’t see all of them.").arg(sheets, hiddenList);
            } else {
                text = pasted ? tr("The pasted parts went on %1. %2 are hidden, so you can’t see all of them.").arg(sheets, hiddenList)
                              : tr("The set went on %1. %2 are hidden, so you can’t see all of them.").arg(sheets, hiddenList);
            }
            notices_->showNotice(QStringLiteral("sheet.hidden"), tr("Hidden sheet"), text,
                                 { NoticeAction{ hidden.size() == 1 ? tr("Show sheet") : tr("Show sheets"),
                                                 [this, hidden] {
                                                     for (int i : hidden) layerPanel_->setSheetVisible(i, true);
                                                 },
                                                 true } });
            return;
        }
        if (pasted) {
            for (int i : layers) layerPanel_->flashRow(i);
            statusBar()->showMessage(tr("Pasted %1 → %2").arg(count == 1 ? tr("1 part") : tr("%1 parts").arg(count),
                                                             names.join(QStringLiteral(", "))),
                                     5000);
            return;
        }
        // The picked sheet can't hold parts: they went on the first parts sheet.
        if (picked >= 0 && picked < n && all[picked] && !layers.contains(picked)) {
            layerPanel_->flashRow(layers.front());
            notices_->showNotice(QStringLiteral("sheet.redirected"), tr("Placed on another sheet"),
                                 tr("%1 went on %2, not “%3”: that is a %4, which can’t hold parts.")
                                     .arg(what, names.front(), nameOf(picked),
                                          LayerPanel::friendlyKindName(all[picked]->kind()).toLower()),
                                 { NoticeAction{ tr("Make %1 active").arg(names.front()),
                                                 [this, target = layers.front()] { layerPanel_->setActiveRow(target); },
                                                 true },
                                   NoticeAction{ tr("OK"), {}, false, true } });
        }
    });
}

}  // namespace bld::ui
