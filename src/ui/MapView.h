#pragma once

#include "../core/GridSnap.h"
#include "../core/Brick.h"
#include "../core/Group.h"
#include "../core/LayerArea.h"
#include "../core/ModuleSetup.h"
#include "../core/LayerRuler.h"
#include "../core/Module.h"
#include "../core/Sidecar.h"
#include "../edit/SetUpdates.h"
#include "../edit/SharedLock.h"
#include "ModuleLibraryMenu.h"
#include "PlacementRefusal.h"
#include "SnapFeel.h"

#include <QColor>
#include <QEvent>
#include <QGraphicsView>
#include <QHash>
#include <QJsonObject>
#include <QPoint>
#include <QPointF>
#include <QSet>
#include <QString>

#include <QRectF>
#include <QStringList>

#include <functional>
#include <memory>
#include <optional>
#include <vector>

class QDragLeaveEvent;
class QNativeGestureEvent;
class QPointingDevice;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QTouchEvent;
class QVariantAnimation;
class QGraphicsItem;
class QGraphicsPixmapItem;
class QUndoStack;

namespace bld::core    { class Map; class LayerGrid; }
namespace bld::edit    { class FlexMove; }
namespace bld::parts   { class PartsLibrary; }
#include "../rendering/SceneBuilder.h"
#include "../track/Animation.h"
#include "../track/OpsSession.h"
#include "../track/Routes.h"
#include "../track/TrackNetwork.h"
#include "RunPanel.h"

#include <QElapsedTimer>

class QToolButton;

class QMenu;

namespace bld::ui {

class SelectionOverlay;

// A car standing on the track: its train, its stock record, its index among the placed cars, its middle (studs).
struct CarAt {
    QString train;
    QString stock;
    int unit = 0;
    QPointF middle;
};

class MapView : public QGraphicsView {
    Q_OBJECT
public:
    explicit MapView(parts::PartsLibrary& parts, QWidget* parent = nullptr);
    ~MapView() override;

    void loadMap(std::unique_ptr<core::Map> map);
    // A newer copy of the same layout (the live server's): the view keeps its
    // zoom, scroll and pick, and redraws only what changed.
    void updateMap(std::unique_ptr<core::Map> map);
    // Budget whose limitation (when on) placement and paste respect.
    void setBudget(class BudgetSession* budget) { budget_ = budget; }
    void rebuildScene(); // re-run SceneBuilder against current map, every item made again
    // How much one wheel notch zooms (Settings > Editing > Zoom speed): 1.2 = 20 %.
    void setWheelZoomFactor(double factor);
    double wheelZoomFactor() const { return wheelZoomFactor_; }
    // After an edit (an undo-stack step, a newer live copy): draws again only
    // what changed (SceneBuilder::update), or everything when the change is
    // structural. Keeps the pick, the pick index and the module state.
    void refreshScene();
    // How many times the scene was built whole, and drawn again in part (tests).
    int sceneBuilds() const { return sceneBuilds_; }
    int sceneUpdates() const { return sceneUpdates_; }

    // The loading card over the map (LoadingCard.h). "Opening layout…",
    // painted at once; loadMap() takes it from there.
    void showOpening(const QString& detail);
    void hideOpening();
    // After the parts library changed: reads the layout's pictures again
    // with the loading card, then rebuilds the scene.
    void reloadPictures();
    // An HD pack was turned on or off (PartsLibrary::setHdPacks): the map
    // shows the pictures it has now. What is picked, and undo, stay.
    void hdPicturesChanged();
    class LoadingCard* loadingCard() const { return loadingCard_; }
    // Parts in the layout whose picture couldn't be read (lower-case keys).
    const QStringList& failedPictures() const { return failedPictures_; }
    // How often the card repaints while pictures load (tests: 0, every one).
    static void setPictureProgressStepMs(int ms);

    core::Map* currentMap() { return map_.get(); }
    // The parts library the map draws from (Find & Replace checks new part numbers against it).
    parts::PartsLibrary& partsLibrary() { return parts_; }

    // What a saved view shows on this screen only (never saved in the
    // layout): exactly `sheets` (unset: every sheet as the layout has it),
    // the grid and the labels. It stays across rebuilds and live reloads.
    struct ViewFilter {
        std::optional<QStringList> sheets;
        bool grid = true;
        bool labels = true;
    };
    void setViewFilter(std::optional<ViewFilter> filter);
    const std::optional<ViewFilter>& viewFilter() const { return viewFilter_; }

    // "Fade other sheets while editing": every sheet but the active one
    // draws at kFadedSheetOpacity. A viewer preference (QSettings
    // view/fadeOtherSheets), never in the layout and never synced. Call
    // refreshSheetFade() when the active sheet changes.
    static constexpr double kFadedSheetOpacity = 0.35;
    void setFadeOtherSheets(bool on);
    bool fadeOtherSheets() const { return fadeOtherSheets_; }
    void refreshSheetFade();
    // While one lives, every sheet draws at its own strength and other
    // people's pointers and picks are off the map: a picture, PDF or print
    // made from this view's scene never shows them.
    class SheetFadeOff {
    public:
        explicit SheetFadeOff(MapView* view);
        ~SheetFadeOff();
        SheetFadeOff(const SheetFadeOff&) = delete;
        SheetFadeOff& operator=(const SheetFadeOff&) = delete;
    private:
        MapView* view_;
        QList<QGraphicsItem*> peers_;  // hidden by this one
    };
    // While one lives, others' changes to a live layout wait, as they do
    // during a drag: a change replaces the map, and a window that is open to
    // change something on it would answer about one that is gone.
    struct Holds {
        explicit Holds(MapView* v) : view(v) {}
        MapView* view;  // null once it is gone (closed under an open window)
        int alive = 0;
    };
    class HoldUpdates {
    public:
        explicit HoldUpdates(MapView* view);
        ~HoldUpdates();
        HoldUpdates(const HoldUpdates&) = delete;
        HoldUpdates& operator=(const HoldUpdates&) = delete;
    private:
        std::shared_ptr<Holds> holds_;
    };
    bool holdingUpdates() const { return holds_->alive > 0; }
    // The live layout's part of it: hold (true), or let them come in again.
    std::function<void(bool)> holdUpdates;
    // Everything that shows on the map, in scene px: hidden sheets and other
    // people's pointers and picks don't count. Empty when nothing does.
    QRectF shownRect() const;
    // The part of the map on screen now, in studs; unset with no map.
    std::optional<QRectF> screenRectStuds() const;
    // What Fit (and opening a layout) shows, in scene px: everything drawn,
    // plus the grid's column letters and row numbers when they sit next to
    // it, so column A and row 1 are never cut off (the web's withGridLabels).
    QRectF fitRect() const;
    // Fit fitRect() in the view, with BlueBrick's 50 px margin.
    void fitAll();
    // Fits `studs` into the window.
    void showRegionStuds(const QRectF& studs);
    rendering::SceneBuilder* builder() { return builder_.get(); }
    QUndoStack* undoStack() { return undoStack_.get(); }

    // The stud grid's step, in whole studs (1 by default): what parts,
    // modules, pastes, rulers, labels and text land on. 0 turns it off.
    void  setSnapStepStuds(double studs);
    double snapStepStuds() const { return snapStepStuds_; }
    // How moves snap: onto the stud grid, or whole steps from where things
    // started (new things, with no start, still land on the grid).
    void setSnapMode(gridsnap::SnapMode m) { snapMode_ = m; }
    gridsnap::SnapMode snapMode() const { return snapMode_; }
    // `studs` on the nearest grid point, unless the grid is off or Alt is
    // held: where a ruler end, label, text or venue corner goes.
    QPointF gridPoint(QPointF studs) const;

    // Default rotation step in degrees — used by the menu Rotate CW/CCW
    // actions (the explicit rotateSelected(degrees) call still takes a
    // caller-supplied amount).
    void  setRotationStepDegrees(double deg) { rotationStepDegrees_ = deg; }
    double rotationStepDegrees() const { return rotationStepDegrees_; }

    // Edit operations (invoked by menu/shortcut actions):
    void rotateSelected(float degrees);
    void nudgeSelected(double dxStuds, double dyStuds);
    // An arrow key or Edit > Transform > Move Step: (dx, dy) is the way,
    // each -1, 0 or +1. With the grid on, the selection's lead (its first
    // part's snap corner, else its first ruler end, label or text corner)
    // goes to the next grid line that way, the other axis onto its nearest
    // line; with it off, one stud.
    void nudgeSelectionStep(int dx, int dy);
    // Where the selection's lead sits for the grid (studs), if anything is picked.
    std::optional<QPointF> selectionSnapRef() const;
    void deleteSelected();
    void addPartAtViewCenter(const QString& partKey);
    // `dragSnap`: the snap session of the drag that drops it (its final
    // snap keeps the join the drag held); none for a click or tap.
    void addPartAtScenePos(const QString& partKey, QPointF scenePosPx, snapfeel::Session* dragSnap = nullptr);

    // Resolve where a new part of `partKey` should land if dropped at
    // `cursorScenePx`, applying the same selected-brick anchor + connection
    // snap + grid snap precedence used by addPartAtScenePos. `outCentreStuds`
    // and `outOrientation` describe the would-be placement; `outSnapped` is
    // true when a connection snap (or selection anchor) fired.
    // `outSnapPointScenePx` (when non-null and outSnapped is true) returns
    // the world-snap-point in scene coords so the caller can render a snap
    // ring. Used by the live drag preview.
    // `session`: the drag's snap state (hold, speed gate), or none for a
    // one-off placement; `final` is the drop.
    void resolvePartPlacement(const QString& partKey, QPointF cursorScenePx,
                              QPointF* outCentreStuds, float* outOrientation,
                              bool* outSnapped,
                              QPointF* outSnapPointScenePx,
                              snapfeel::Session* session = nullptr, bool final = false) const;

    // Connection-snap reach in studs for the view as it is: about 14 screen
    // px at the current zoom, kept between 0.5 and 4 studs, scaled by the
    // Snap strength setting (SnapFeel.h).
    double connectionSnapReachStuds() const;
    // The pointer dragging now is a finger (the bigger snap reach).
    bool coarsePointer_ = false;
    // Set while a touch is handed to the mouse handlers as mouse events.
    bool touchAsMouse_ = false;
    // A connection snap is showing (the ring) during a drag.
    bool connectionSnapShown() const { return liveSnapActive_; }
    // Where it shows the ring (scene px).
    QPointF connectionSnapPoint() const { return liveSnapPointScene_; }
    // Alt (Option on a Mac) is held: place without connection snap.
    bool snapBypassed() const;

    // Clipboard / selection ops.
    // Copies the picked parts to the internal clipboard; false: there are none.
    bool copySelection();
    void cutSelection();             // copy + delete
    void pasteClipboard();           // insert clipboard bricks with fresh guids + offset
    void duplicateSelection();       // copy + paste in one command
    void selectAll();
    // Pick exactly these parts (by guid); the selection's group and module rules apply.
    void selectParts(const QSet<QString>& guids);
    void deselectAll();
    // Pick these items (after clearing the selection, with `replace`) and
    // say selectionChanged once. Qt says it for every item picked, and the
    // view's handler reads the whole selection each time: picking a
    // thousand parts one by one did about a million steps.
    void selectItems(const QList<QGraphicsItem*>& items, bool replace = true);
    // How many times the view has said selectionChanged (the perf tests count work).
    int selectionChangeCount() const { return selectionChanges_; }
    // And how many times it has walked every scene item to index them for
    // picking, and worked out the bend handles (the same tests).
    int pickIndexBuilds() const { return pickIndexBuilds_; }
    int bendHandleRefreshes() const { return bendHandleRefreshes_; }
    // Grid lines the last background paint drew. Lines closer on screen
    // than these are left out: the sub-grid's, then the grid's.
    int gridLinesDrawn() const { return gridLinesDrawn_; }
    static constexpr double kMinSubGridSpacingPx = 8.0;
    // The stud grid (one stud apart, what everything snaps to): shown with
    // the grid sheet's lines, fading in from this many screen pixels a stud.
    static constexpr double kMinStudGridSpacingPx = 6.0;
    static constexpr double kFullStudGridSpacingPx = 16.0;
    void setStudGridShown(bool on) {
        studGridShown_ = on;
        if (viewport()) viewport()->update();
        resetCachedContent();
    }
    bool studGridShown() const { return studGridShown_; }
    // Whether the last paint drew the stud grid (for tests).
    bool studGridDrawn() const { return studGridDrawn_; }
    static constexpr double kMinGridSpacingPx = 4.0;
    bool clipboardEmpty() const { return clipboard_.empty(); }

    // What is about to go in the layout, for placementRefusal.
    enum Placing { PlacingPart, PlacingModule, PlacingPaste };
    // Why these parts can't go in this layout now, or empty (MainWindow:
    // live on a server, and only another server has one of them). Asked
    // before a part or a module is placed and before a paste; nothing is
    // placed, and the status bar says why (PlacementRefusal.h).
    std::function<PlacementRefusal(const QStringList& partKeys, int what)> placementRefusal;

    void bringSelectionToFront();
    void sendSelectionToBack();
    // Move the selected parts to that part sheet (an index into the map's
    // layers), or with -1 to a new part sheet. One undo step.
    void moveSelectionToSheet(int layerIndex);
    // The sheets (indexes into the map's layers) the selected parts are on.
    QList<int> selectedSheets() const;

    // Grouping (same-layer vanilla groups — modules span layers).
    void groupSelection();
    void ungroupSelection();
    // What Ungroup would do to the selection: nothing grouped, split it, or
    // only sets that are always used whole.
    enum class UngroupState { Nothing, Splits, AlwaysWhole };
    UngroupState ungroupState() const;
    // Extend selection to every brick reachable via connection links from the
    // current selection (transitive closure over Connexion.linkedToId).
    void selectPath();

    // Text ops.
    void addTextAtViewCenter(const QString& text);
    void addTextAtScenePos(const QString& text, QPointF scenePosPx);
    // Prompt the user to edit the selected single text cell's content.
    void editSelectedTextContent();

    // Active tool — affects left-click behaviour on the map.
    enum class Tool {
        Select, PaintArea, EraseArea, DrawLinearRuler, DrawCircularRuler,
        // Click points to build a venue outline polygon (first point,
        // subsequent points make edges). Right-click or Enter finishes;
        // Escape cancels. Replaces any existing outline.
        DrawVenueOutline,
        // Same interaction, but appends a new obstacle polygon to the
        // current venue (must already have an outline).
        DrawVenueObstacle,
    };
    void setTool(Tool t) { tool_ = t; }
    Tool tool() const { return tool_; }

    // Touch: a part picked by a tap in the parts panel waits for a tap on
    // the map (the action bar says so, with Cancel).
    // Switches (trains design 6.3). Run mode: a click on a switch flips it
    // (one undo step), parts can't be picked, moved or dropped, and there is
    // no right-click menu; each switch shows its arrow. View > Switches
    // shows the arrows while building.
    void setRunMode(bool on);
    bool runMode() const { return runMode_; }
    // Run mode's banner (tests).
    QWidget* runModeBanner() const { return runBar_; }
    QWidget* runTrainsButton() const;
    void setShowSwitches(bool on);
    bool showSwitches() const { return showSwitches_; }
    // The switch a click at `studs` means: the one whose heel or set way is
    // nearest, within `reach` studs.
    std::optional<track::SwitchPoint> switchNear(QPointF studs, double reach) const;
    // Set a switch (back to its default drops its key), as one undo step.
    // In a running session, only a switch your role reaches (else why, and false).
    bool setSwitch(const QString& key, int exit);
    // Run mode's click: flip the switch nearest `studs`; false when none is near.
    bool flipSwitchNear(QPointF studs);
    // Running trains (trains design 5, MapViewRun.cpp): the Run panel in
    // the corner while Run mode is on; Play builds a run of the ticked
    // trains (each on its route, or from where it stands following the
    // switches) and moves it about 60 times a second. Nothing is written
    // to the layout; Restart, a change of trains or leaving Run mode puts
    // the trains back where they stand.
    void playRun(bool play);
    void restartRun();
    void setRunPick(const QString& trainId, const RunPick& pick);
    void setRunMultiplier(double m);
    void setRunRealSpeed(bool on);
    // The layout's train scale (shared, one undo step).
    void setTrainScale(int scale);
    int trainScale() const;
    // A viewer can watch but not change the scale.
    void setRunReadOnly(bool readOnly) { runReadOnly_ = readOnly; }
    // An operating session runs (Live Ops design 4.3; MapViewOps.cpp): the
    // track and sheets are locked for everyone (nothing is picked, moved or
    // dropped), a banner says who you are in it, and each person drags the
    // cars and flips the switches their role reaches; each move or flip is
    // written to the session's log. nullopt: no session runs.
    struct OpsLock {
        track::OpsReach reach;
        QString session;
        QString userId;
        QString banner; // "Session 12 running · you’re the Yardmaster"
        bool operator==(const OpsLock& o) const {
            return reach.all == o.reach.all && reach.role == o.reach.role && reach.bricks == o.reach.bricks
                   && reach.trains == o.reach.trains && reach.why == o.reach.why && session == o.session
                   && userId == o.userId && banner == o.banner;
        }
    };
    void setOpsLock(const std::optional<OpsLock>& lock);
    // Undo and Redo, for a layout on this computer (a live one's go through
    // the shared document). While a session runs only what was done in it
    // can be undone, and that is logged as another move; the steps from
    // before it wait until it is paused or over.
    bool canUndoStep() const;
    bool canRedoStep() const;
    void undoStep();
    void redoStep();
    // A session runs here (`on`), or no longer does.
    void holdUndo(bool on);
    // The steps that set a session up are never undone once it has run.
    void endSessionSetupSteps();
    const std::optional<OpsLock>& opsLock() const { return opsLock_; }
    QWidget* opsBanner() const { return opsBar_; }
    // Why a car move or flip isn't yours (the reach's own words, or a default), translated.
    QString opsWhy(const QString& english) const;
    // One frame of `seconds` (the timer's; tests drive it).
    void stepRun(double seconds);
    const track::TrainRun* trainRun() const { return run_.get(); }
    bool runPlaying() const { return runPlaying_; }
    RunPanel* runPanel() const { return runPanel_; }
    // Drawing a named route (trains design 6.2): a click picks the place on
    // the track nearest it, its start then its end (Shift-click adds a stop
    // on the way); the banner says how long the way found is, takes a name
    // and saves it as one undo step. Nothing is picked or moved meanwhile.
    void startRouteDraft();
    void cancelRouteDraft();
    bool drawingRoute() const { return routeDraft_.has_value(); }
    // A click while drawing (tests call it with a place in studs).
    void routeDraftClick(QPointF studs, bool shift);
    // Save the route drawn, under `name`; false when there is no way to save.
    bool saveRouteDraft(const QString& name);
    // The route drawn so far and the way found (tests).
    struct RouteDraft {
        std::optional<core::TrackPosition> from;
        std::vector<core::TrackPosition> via;
        std::optional<core::TrackPosition> to;
        // Which way the train leaves the start; either (the shortest) when unset.
        std::optional<track::Facing> facing;
        // The train the route starts on (a start clicked on a train's front): it goes the way the train faces.
        QString train;
    };
    // Go the other way: the train leaves the start the other way (round the loop the long way).
    void flipRouteDraft();
    const std::optional<RouteDraft>& routeDraft() const { return routeDraft_; }
    QWidget* routeDraftBanner() const { return routeBar_; }
    // The routes this person hid on their map (not the layout's business).
    void setHiddenRoutes(const QSet<QString>& ids);
    // Putting a train on the track (trains design 6.4): the next click on the
    // track puts its head there, the rest of it the way more track lies, as
    // one undo step. Nothing is picked or moved meanwhile; Esc stops.
    void startTrainPlacing(const QString& trainId);
    // The same for cars, coupled, as a cut (Live Ops design 2.3).
    void startCarsPlacing(const QStringList& stockIds);
    const QStringList& placingCars() const { return placingCars_; }
    void cancelTrainPlacing();
    const QString& placingTrain() const { return placingTrain_; }
    // A click while placing (tests call it with a place in studs); false when it isn't on the track.
    bool trainPlaceClick(QPointF studs);
    QWidget* trainPlaceBanner() const { return trainBar_; }
    // Cars standing on the track (MapViewCars.cpp): the one at a place, dragged along the track, its load, off the track.
    std::optional<CarAt> carAt(QPointF studs) const;
    bool startCarDrag(QPointF studs, QPoint press);
    void moveCarDrag(QPointF studs, QPoint at);
    void endCarDrag(QPoint globalPos);
    void cancelCarDrag();
    bool draggingCar() const { return carDrag_ != nullptr; }
    void setCarLoad(const QString& stockId, const QString& load);
    void takeCarOff(const QString& stockId);
    QMenu* makeCarMenu(const QString& stockId);
    // View > Siding Lengths (trains design 6.2): each run of track labeled with the length a train can stand in.
    void setShowSidingLengths(bool on);
    bool showSidingLengths() const { return showSidingLengths_; }
    // A fit check's Show me: bring the spot (studs) into view, not closer than 2:1, and ring it for a moment.
    void showSpot(QPointF studs);
    // View > Places (Live Ops design 6): the places' brackets and names.
    void setShowPlaces(bool on);
    bool showPlaces() const { return showPlaces_; }
    // Picking track for a place: the next click on the track puts a spot
    // there, as one undo step. Nothing is picked or moved meanwhile; Esc stops.
    struct PlacePick {
        // The module it is on, empty for the layout's own; unset: whichever the track is in.
        std::optional<QString> owner;
        QString place;  // empty: a new place
        QString spot;   // empty: a new spot
    };
    void startPlacePick(const PlacePick& pick);
    void cancelPlacePick();
    bool pickingPlace() const { return placePick_.has_value(); }
    // A click while picking, or Make a place on the menu; false (and it says why) when it can't go there.
    bool placePickClick(QPointF studs, const PlacePick& pick);
    QWidget* placePickBanner() const { return placeBar_; }
    void armPartPlacement(const QString& partKey);
    void cancelPartPlacement();
    const QString& armedPart() const { return armedPart_; }
    // Touch: a part dragged out of the parts panel by a finger (the parts
    // panel keeps the touch, so it reports where it is, in global coords).
    // The ghost follows while over the map; a drop there places it exactly
    // as a mouse drop does. False when the finger ended off the map.
    void touchPartDragTo(const QString& partKey, QPoint globalPos);
    bool touchPartDropAt(const QString& partKey, QPoint globalPos);
    void touchPartDragCancel();
    // The same for a module dragged out of the Module library by touch.
    void touchModuleDragTo(const QString& bbmPath, QPoint globalPos);
    bool touchModuleDropAt(const QString& bbmPath, QPoint globalPos);
    // Places the module saved at `bbmPath` with its centre at `scenePos`
    // (a drop from the Module library); false when it can't be read.
    // `dragSnap`: the snap session of the drag that drops it, if any.
    bool dropModuleAt(const QString& bbmPath, QPointF scenePos, snapfeel::Session* dragSnap = nullptr);
    // Places a module's parts sheets (already read, e.g. from a server) as
    // one module named `name`, centred on `scenePos` (snapped like a drop),
    // reading its part pictures first with the loading card. Selects the
    // placed parts. False when it has no parts.
    // `libraryId` / `libraryVersion`: from the library, the module is linked to it.
    bool placeModule(core::Map& module, const QString& name, const QString& source, QPointF scenePos,
                     snapfeel::Session* dragSnap = nullptr, const QString& libraryId = {}, int libraryVersion = 0,
                     const std::optional<QJsonObject>& shared = std::nullopt, const core::ModuleSetup& setup = {});
    // (`shared`: someone else's module, shared read-only; its sidecar value {by, server}.
    // The placed module is locked and follows its owner's updates.)
    // What a module's library entries are, for its right-click menu (MainWindow knows the library).
    void setModuleLibraryInfo(ModuleLibraryInfoFn fn) { moduleLibraryInfo_ = std::move(fn); }
    // The touch bar's Module button: the picked module's menu, or Make a module.
    void touchModule();
    // The scene point at the middle of what the map shows.
    QPointF viewCentre() const;
    class TouchActionBar* touchActionBar() const { return touchBar_; }
    // The ring filling under a resting finger, until the menu opens.
    bool longPressRingShown() const;
    // How long a finger rests for the context menu.
    static constexpr int kLongPressMs = 500;

    // Edit module: one placed module opened part by part (the web's Edit
    // module). Empty: every module acts as one piece. Entering or leaving
    // clears the selection; the rest of the layout is dimmed and out of
    // reach meanwhile, and a bar at the top says so (with Done).
    void setEditingModule(const QString& moduleId);
    const QString& editingModule() const { return editingModuleId_; }

    // The lock on shared, read-only modules (edit/SharedLock.h). Every step
    // of the undo stack is checked against it: one that would change a
    // shared module's parts, which parts it holds, or its name is taken
    // back at once, and sharedLockTold says why. A module moved or turned
    // as a whole has its placement kept up.
    // True (and the person is told why) when the module is shared, so `what` can't be done to it.
    bool refusedByLock(const QString& moduleId, core::LockedAction what);
    // The same for a change to the parts `ids`; with `whole`, a module whose every part is among them is let through.
    bool refusedByLock(const QSet<QString>& ids, core::LockedAction what, bool whole = false);
    // After the map was changed past the undo stack by something that may
    // (the owner's version put in by the server): the lock starts from here.
    void rebaseSharedLock();
    // Who else is editing which module (from presence): module id -> names.
    void setPeersEditing(const QHash<QString, QStringList>& who);
    class ModuleEditBar* moduleEditBar() const { return editBar_; }
    // Shows the hidden sheets the module being edited has parts on (its edit bar's Show button).
    void showEditedModuleSheets();
    // The edit bar again, after something it reports changed (a sheet shown or hidden, the picked sheet).
    void refreshModuleEditBar();

    // Placed custom sets keep track of their set's version (edit/SetUpdates.h).
    // Which sets are tracked: custom ones, not the bundled library's (none
    // until set). Their "Update available" bar is refreshed after every change.
    void setTrackedSets(edit::TrackedSet tracked);
    const std::vector<edit::SetUpdate>& setUpdates() const { return setUpdates_; }
    class SetUpdatesBar* setUpdatesBar() const { return updatesBar_; }
    // The notices for shared modules, over the bottom of the map (made on first use).
    class SharedModulesBar* sharedModulesBar();
    // What the badge over each shared module says ("🔗 Alice ● v8 is ready"), by module id.
    void setSharedBadges(const QHash<QString, QString>& badges);
    // Pick these parts and bring them into view.
    void showParts(const QSet<QString>& guids);
    // Update these placed copies to their set's current version (one undo step).
    void updatePlacedSets(const std::vector<edit::SetUpdate>& updates);
    // Pick these placed copies and bring them into view.
    void showPlacedSets(const std::vector<edit::SetUpdate>& updates);
    // The bar again, after the parts library changed.
    void refreshSetUpdates();
    class SelectionOverlay* selectionOverlay() const { return selectionOverlay_; }
    // Whether the selection may move or turn as a whole; says why not when
    // a pinned module stops it.
    bool selectionMayMove();
    // Parts placed while a module is edited join it; a set or library
    // module placed meanwhile melts into it. Pushes undo steps.
    void absorbIntoEditedModule(const QSet<QString>& guids);
    // The edited module's outline (its parts on visible sheets, plus the
    // frame's half-stud margin), in studs.
    std::optional<QRectF> editedModuleFrameStuds() const;

    // The live drag pose, shared by everything drawn from the layout that
    // follows parts (module frames and names, rulers fixed to parts,
    // electric circuits, others' selections, the venue check): runs `fn`
    // on the layout with the dragged parts where the drag has them now
    // (their areas moved and turned), then puts them back. Without a drag,
    // `fn` sees the layout as it is. The web's liveDragPose.ts is the same.
    void withLivePose(const std::function<void(const core::Map&)>& fn);
    // Whether parts are being dragged (and have moved).
    bool liveDragging() const { return liveMoved_; }

    // Area paint state (read by the paint handler).
    void setPaintColor(QColor c) { paintColor_ = c; }
    // Read the background picture again (it was chosen again).
    void reloadBackground();
    QColor paintColor() const { return paintColor_; }

signals:
    // The ops banner's Session button.
    void opsSessionRequested();
    void selectionChanged();
    // A change to a shared (read-only) module was refused: why, in plain words.
    void sharedLockTold(const QString& message);
    // Emitted when the layer set changes shape (a new layer was added as
    // part of a paste across layers, an imported module created layers,
    // etc.) so MainWindow can refresh the LayerPanel.
    void layersChanged();
    // A map was put in the view (opened, new, or a live layout reloaded).
    void mapLoaded();
    // The background picture isn't shown until it's chosen here: it is on
    // another computer (its name; core/PathPlace.h), or only the picture's
    // name is known (`file`; core/OriginalFiles.h). Both empty: that's over.
    // Told once for each picture.
    void backgroundIsElsewhere(const QString& computer, const QString& file);
    // The touch bar's Add part: show the parts panel.
    void addPartRequested();
    // The dragged parts moved (every frame of a drag): what follows them
    // can draw again from withLivePose().
    void liveDragMoved();
    // Edit module was entered (an id) or left (empty).
    void editingModuleChanged(const QString& moduleId);
    // The map's right-click menu: a module's Colors...
    void moduleLookRequested(const QString& moduleId);
    // Its table and power (the Table and power dialog).
    void moduleSetupRequested(const QString& moduleId);
    // Its places (the Places panel), and a place put on the track (a new one: its name is asked for).
    void modulePlacesRequested(const QString& moduleId);
    void placePickChanged(bool picking);
    void placePicked(const QString& owner, const QString& placeId, bool fresh);
    // A module's library entry (save, publish or pull), and Make a module for the picked parts.
    void moduleLibraryActionRequested(const QString& moduleId, const QString& action);
    void makeModuleRequested();
    // "Use as Model" on a part's menu: pick that part in the parts list.
    void useAsModelRequested(const QString& partNumber);
    // "Replace with Another File" on an imported part's menu.
    void replaceImportedPartRequested(const QString& partNumber);
    // Parts were placed (a drop, a click, a set) or pasted, onto these
    // sheets; `pickedLayer` was the active sheet before. MainWindow says
    // where they went when that could surprise (a hidden sheet, not the
    // picked one).
    void partsPlaced(const QList<int>& layers, int pickedLayer, int count, bool pasted);
    // Run mode went on or off (the toolbar button and the banner follow).
    void runModeChanged(bool on);
    // Drawing a route started or stopped (the Routes panel's New route follows).
    void routeDraftChanged(bool drawing);
    // Putting a train on the track started (its id) or stopped (empty).
    void trainPlacingChanged(const QString& trainId);
    // The Run panel's Open Trains (a layout with no trains yet).
    void openTrainsRequested();
    // A car's menu asks for its waybill, or where it goes (the Live Ops panel).
    void carOpsRequested(const QString& stockId);

protected:
    // Touch (pinch, two-finger pan, tap, drag, long press) and trackpad
    // gestures, before QGraphicsView sees them.
    bool viewportEvent(QEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    // Viewport event filter — installed on viewport() so wheel events
    // funnel through our wheelEvent() only and never reach the
    // QAbstractScrollArea base class, which would otherwise pan the
    // viewport via (hidden) scrollbars.
    bool eventFilter(QObject* obj, QEvent* ev) override;
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    // Draws the persistent scale-indicator bar in the lower-left of the
    // viewport after the rest of the scene. Using drawForeground keeps
    // the readout pinned to the viewport corner regardless of pan / zoom.
    void drawForeground(QPainter* painter, const QRectF& rect) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void contextMenuEvent(QContextMenuEvent* e) override;
    void dragEnterEvent(QDragEnterEvent* e) override;
    void dragMoveEvent(QDragMoveEvent* e) override;
    void dragLeaveEvent(QDragLeaveEvent* e) override;
    void dropEvent(QDropEvent* e) override;

private:
    bool runMode_ = false;
    std::optional<RouteDraft> routeDraft_;
    QWidget* routeBar_ = nullptr;
    QLabel* routeBarText_ = nullptr;
    QLineEdit* routeName_ = nullptr;
    QPushButton* routeSave_ = nullptr;
    QPushButton* routeFlip_ = nullptr;
    // The banner says what to click next, or the way found; the map shows it.
    void refreshRouteDraft();
    QString placingTrain_;
    QStringList placingCars_;
    struct CarDrag;
    std::shared_ptr<CarDrag> carDrag_;
    bool carsMove() const;
    void showCarMenu(const QString& stockId, QPoint globalPos);
    void beginPlacing(const QString& name);
    bool showPlaces_ = true;
    std::optional<PlacePick> placePick_;
    QWidget* placeBar_ = nullptr;
    QLabel* placeBarText_ = nullptr;
    void addPlaceMenu(class QMenu& menu, QPointF studs);
    bool showSidingLengths_ = false;
    QWidget* trainBar_ = nullptr;
    QLabel* trainBarText_ = nullptr;
    // Run mode, drawing a route or putting a train on the track: clicks belong to them, not the parts.
    bool clicksTaken() const { return runMode_ || routeDraft_.has_value() || !placingTrain_.isEmpty() || placePick_.has_value(); }
    // Run mode's banner over the top of the map: what a click does, and Stop.
    QWidget* runBar_ = nullptr;
    // "Run trains", in the map's top right corner while building.
    QToolButton* runButton_ = nullptr;
    void placeRunBar();
    bool showSwitches_ = false;
    void applySwitchesShown();
    std::unique_ptr<track::TrainRun> run_;
    QTimer* runTimer_ = nullptr;
    QElapsedTimer runClock_;
    bool runPlaying_ = false;
    double runMultiplier_ = 1.0;
    bool runRealSpeed_ = false;
    bool runReadOnly_ = false;
    std::optional<OpsLock> opsLock_;
    // Whether you may change a car's load or take it off the track.
    bool carsChange() const;
    // While a session runs here: the undo stack's place when it started, and
    // how far redo goes.
    std::optional<int> undoFloor_;
    int redoTop_ = 0;
    void stepUndo(bool redo);
    QWidget* opsBar_ = nullptr;
    class QLabel* opsBarText_ = nullptr;
    void placeOpsBar();
    // While a session runs: whether the reach takes anything at all.
    bool opsReachesAny() const;
    int runScaleSeen_ = track::kDefaultScale;
    QHash<QString, RunPick> runPicks_;
    std::vector<ShownNote> runNotes_;
    int runNoteId_ = 0;
    RunPanel* runPanel_ = nullptr;
    QHash<QString, std::optional<RunPick>> runPicksNow(QSet<QString>* onTrack = nullptr, QSet<QString>* broken = nullptr) const;
    void refreshRunPanel();
    void placeRunPanel();
    void showRunFrame();
    void endRun();
    // After the layout changed (an edit, an undo, a live update): the run takes the layout's switches, the panel follows.
    void runMapChanged();
    // Run mode keeps nothing picked (Select All included), so no edit acts on parts.
    void dropRunModePick();
    // The right-click menu's "Set the switch" choices for the switch near `studs`.
    void addSwitchMenu(class QMenu& menu, QPointF studs);

    struct BrickOriginSnapshot {
        QGraphicsItem* item = nullptr;
        int    layerIndex   = -1;
        QString guid;
        QPointF scenePosAtPress;      // item->pos() at mousePress
        QPointF studTopLeftAtPress;   // brick.displayArea.topLeft() at mousePress
        double rotationAtPress = 0;   // item->rotation() at mousePress
    };

    // Ruler / label drag snapshots. One per logical item (rulers may
    // render as multiple scene items; we store the first piece's
    // scenePosAtPress to compute the drag delta).
    struct RulerDragSnapshot {
        QGraphicsItem* anyPiece = nullptr;
        int     layerIndex = -1;
        QString guid;
        QPointF scenePosAtPress;
        bool    text = false;  // a text cell (MoveText), not a ruler
    };
    struct LabelDragSnapshot {
        QGraphicsItem* item = nullptr;
        QString labelId;
        QPointF scenePosAtPress;
    };

    // True when a left press at `viewPos` would start moving the grid's
    // cell-index origin.
    bool wouldDragGridOrigin(QPoint viewPos) const;
    // A selected linear ruler's endpoint handle under `clickScene`; with
    // `startDrag`, the endpoint drag begins.
    bool rulerEndpointAt(QPointF clickScene, bool startDrag);
    // `screenPx` in scene px at the current zoom, never under the handle size.
    double handleRadiusScenePx(double screenPx) const;

    // Touch. One finger on a part (or with a drawing tool) is the mouse's
    // left button, through the same press / move / release code, so
    // selecting, moving, grid and connection snapping are the mouse's. One
    // finger on empty map pans; two pinch and pan.
    enum class TouchState { None, Press, PanOrTap, Pan, Pinch, LongPressed };
    bool handleTouch(QTouchEvent* e);
    bool handleNativeGesture(QNativeGestureEvent* e);
    void sendTouchMouse(QEvent::Type type, QPointF viewPos);
    // Lets go of a one-finger press without a click: a moved part goes back.
    void cancelTouchPress();
    void longPressFired();
    void panBy(QPointF delta);
    // Scale by `factor`, keeping the scene point under `from` (viewport
    // coords) under `to`.
    void zoomAt(QPointF from, QPointF to, double factor);
    void refreshTouchBar();
    TouchState touchState_ = TouchState::None;
    QPointF touchStart_, touchLast_, pinchCentre_;
    double  pinchDist_ = 0.0;
    bool    touchMoved_ = false;
    QTimer* longPressTimer_ = nullptr;
    QVariantAnimation* longPressAnim_ = nullptr;  // the filling ring
    void stopLongPressRing();
    void paintLongPressRing(QPainter* painter);
    class TouchActionBar* touchBar_ = nullptr;
    QString armedPart_;

    void captureDragStart();
    // Draws again what follows the dragged parts, and says so.
    void refreshLiveFollowers();
    bool liveMoved_ = false;
    void commitDragIfMoved();
    // Run connection snap as a single rigid group shift during drag. Called
    // after QGraphicsView::mouseMoveEvent has translated every selected
    // item by the mouse delta. If a snap fires, translates all dragged
    // items by the snap shift so connections take priority over Qt's
    // built-in per-item drag and over grid snap.
    // `fromMove`: Qt has just moved the items (a pointer move); false for
    // a settle re-run, which keeps the last raw delta.
    void applyLiveConnectionSnap(bool fromMove = true);
    // The snap key of the active (grabbed) end, if the grabbed part is
    // being dragged; empty without a grab anchor.
    QString activeKey() const;
    // The drag's delta where the pointer has the parts (scene px), before
    // any snap moved or turned them; none until the first live snap.
    std::optional<QPointF> dragRawDeltaPx_;
    // Snap state of the brick drag, the part dragged in and the module
    // dragged in (hold, pointer speed), and the clock their speeds use.
    // Modifier keys of the latest pointer or drag event (Alt: no connection snap).
    Qt::KeyboardModifiers snapMods_;
    mutable snapfeel::Session dragSnap_;
    mutable snapfeel::Session placeSnap_;
    // A flex move's end snapping (calm snap: hold and switch on targets).
    snapfeel::Session flexSnap_;
    // Bend the flex move's chain to the pointer, its end snapping like a
    // dragged part's grabbed end; `final` on release.
    void bendFlexTo(QPointF mouseStuds, bool final);
    mutable snapfeel::Session moduleSnap_;
    double snapClockMs() const;
    // A pointer move at viewport position `vp` for `session`'s speed.
    void sampleSnapSpeed(snapfeel::Session& session, QPointF vp) const;
    // Re-runs the live snap once a fast drag stops dead.
    class QTimer* snapSettle_ = nullptr;
    // Snap marks: the ring on the target and the dot on the moving connection.
    void setSnapMarks(bool active, QPointF ringScene, std::optional<QPointF> movingScene);
    std::vector<BrickOriginSnapshot> selectedBrickSnapshots() const;

    // Reads the pictures `map` needs that weren't read yet, counting them
    // on the loading card. False when a newer loadMap() ran meanwhile.
    bool preloadPictures(const core::Map& map);
    // Hides the card, or says which pictures couldn't load.
    void finishLoading();
    void retryFailedPictures();
    class LoadingCard* loadingCard_ = nullptr;
    double wheelZoomFactor_ = 1.2;
    QStringList failedPictures_;
    QStringList shownFailures_;
    bool preloading_ = false;
    int loadGeneration_ = 0;

    parts::PartsLibrary& parts_;
    std::unique_ptr<core::Map> map_;
    std::unique_ptr<rendering::SceneBuilder> builder_;
    std::optional<ViewFilter> viewFilter_;
    void applyViewFilter();
    bool fadeOtherSheets_ = false;
    int sheetFadeOff_ = 0;  // SheetFadeOffs alive
    std::shared_ptr<Holds> holds_ = std::make_shared<Holds>(this);  // HoldUpdates alive
    bool sheetFadeShown_ = false;  // some item may be faded now
    // Set each sheet's items to its fade; `only`: just these (new) items.
    void applySheetFade(const QList<QGraphicsItem*>* only = nullptr);
    std::unique_ptr<QUndoStack> undoStack_;
    // Undo / redo pick the parts they bring back (BlueBrick): the parts on
    // the map after the last stack step, of which map, and where the stack was.
    QSet<QString> partsAtLastStep_;
    const core::Map* partsAtLastStepMap_ = nullptr;
    int lastStackIndex_ = 0;
    int lastStackCount_ = 0;
    void pickPartsBroughtBack();
    // What the last refreshScene() did in part (unset after a whole build).
    std::optional<QSet<QString>> lastPartsAdded_, lastPartsRemoved_;
    int sceneBuilds_ = 0;
    int sceneUpdates_ = 0;
    // Drops what points at scene items (drags, previews) before a rebuild.
    void dropLiveState();
    // Patches the pick index after an update of the scene drawn from `before`.
    void patchPickIndex(const rendering::SceneBuilder::Change& change, const core::Map* before);
    // What the module flags and dimming were applied for (the edited module,
    // and the modules when one is edited or pinned): a change redraws all.
    struct ModuleState {
        QString editing;
        std::vector<core::Module> modules;
        bool operator==(const ModuleState&) const = default;
    };
    ModuleState moduleState() const;
    ModuleState appliedModuleState_;

    std::vector<BrickOriginSnapshot> dragStart_;
    std::vector<RulerDragSnapshot>   rulerDragStart_;
    std::vector<LabelDragSnapshot>   labelDragStart_;

    // Middle-mouse pan state.
    bool    panning_ = false;
    QPoint  panAnchor_;

    // Mouse position in scene coords, updated on every press and move. The
    // connection-snap code reads this so the connection point closest to
    // the cursor — not to some arbitrary "anchor" brick — drives snapping
    // for multi-brick group drags.
    QPointF lastMouseScenePos_;

    // BlueBrick-style master-brick snap anchor. Set at mouse-press from
    // whichever brick the user grabbed and which of its connections was
    // closest to the click. Every live-drag snap frame aligns THIS ONE
    // connection to the nearest free compatible target, and the whole
    // selected group follows the shift. Cleared on mouseRelease.
    QString grabBrickGuid_;
    int     grabBrickLayerIndex_ = -1;
    int     grabActiveConnIdx_   = -1;   // index into part meta->connections
    void captureGrabAnchor(QPointF clickScenePos);
    void clearGrabAnchor();
    // The part under the press, which the drag snaps to the grid by.
    QString snapLeadGuid_;
    // The shift from where the pointer has the dragged parts (moved
    // `rawDeltaStuds` from the press) onto the grid; none with the grid off.
    QPointF brickGridShift(QPointF rawDeltaStuds) const;
    // The picked rulers and labels the drag moves (not those riding on a
    // picked part), at their pos() at the press.
    std::vector<std::pair<QGraphicsItem*, QPointF>> annoItemsAtPress_;
    // The point a drag of only rulers and labels snaps to the grid by:
    // the grabbed ruler's first end or centre, or the label's corner (studs).
    std::optional<QPointF> annoSnapRef_;
    QPointF dragPressScene_;
    // Puts the picked rulers and labels `deltaPx` from where they were at
    // the press.
    void shiftAnnoItems(QPointF deltaPx);
    // A drag of only rulers and labels: they follow the pointer, the
    // grabbed one on the grid.
    void applyAnnoGridSnap();

    // Internal (in-process) brick clipboard. Cross-process paste would require
    // serialising to QMimeData via the system clipboard; deferred until a user
    // actually needs it.
    // Clipboard entries carry the source layer's name so paste can route
    // each brick back to a matching layer (creating one if necessary).
    // Copying a multi-layer selection and pasting into any map preserves
    // the layering — otherwise track pieces would flatten onto the first
    // brick layer along with scenery and everything looks broken.
    struct ClipEntry {
        QString     sourceLayerName;
        core::Brick brick;
        // The anchor part of a placed custom set: its link, so a pasted copy keeps track too.
        std::optional<core::PlacedSet> placedSet;
    };
    std::vector<ClipEntry> clipboard_;
    // The groups (sets) above the copied parts, by source layer name.
    QHash<QString, std::vector<core::Group>> clipboardGroups_;
    // The copied parts were exactly this module: a paste makes a copy of it.
    std::optional<core::Module> clipboardModule_;

    // Snap + rotation step config, updated by MainWindow from toolbar + QSettings.
    double snapStepStuds_       = 1.0;     // 0 disables snap
    gridsnap::SnapMode snapMode_ = gridsnap::kDefaultSnapMode;
    double rotationStepDegrees_ = 90.0;

    Tool   tool_ = Tool::Select;
    QColor paintColor_ = QColor(0, 128, 0);
    // Track which cells we already painted in the current stroke so dragging
    // a single cell size across cells adds exactly one change per cell.
    QSet<QPoint> strokeCellsTouched_;
    // Ctrl+drag with Paint / Erase shifts the whole area sheet by cells
    // (BlueBrick MoveArea): the sheet, the cell pressed and last over, and
    // its cells as they were (shown shifted live, put back for the command).
    int areaMoveLayer_ = -1;
    QPoint areaMoveStart_;
    QPoint areaMoveLast_;
    std::vector<core::AreaCell> areaMoveOriginal_;

    // Ruler-draw state: scene pos of the first click-anchor when a ruler
    // tool is active. Released-position pairs with this to create the ruler.
    bool    drawingRuler_ = false;
    QPointF rulerStart_;
    // Endpoint-drag state for selected linear rulers. When the user
    // clicks on a small square handle drawn at point1 or point2, we
    // enter this mode and on release commit a MoveRulerEndpointCommand.
    // Only linear rulers expose handles in this first pass — circular
    // edits still go through Properties for now.
    // BlueBrick's flex move: double-click-drag a piece of a selected
    // chain with hinged connections (flex track, magnet couplings) to
    // bend it. Edits the map live; one undo command on release.
    bool startFlexMove(QGraphicsItem* under, QPointF scenePos);
    // Bend handles: a round handle on each free end of the flexible run
    // the selection holds (flex track, magnet couplings...); dragging one
    // bends the run so that end follows.
    struct BendHandle {
        int layer = -1;
        QString guid;
        int connection = -1;
        QPointF studs;         // where the end is in the map (committed)
        QPointF local;         // the connection on its brick, studs from the sprite centre
        QSet<QString> run;
    };
    std::vector<BendHandle> bendHandles_;
    // The handles' bricks' scene items: a handle is drawn and grabbed where
    // its brick's item is now, so it follows a drag, a turn or a bend
    // before it's committed. Cleared before the scene is rebuilt.
    QHash<QString, QGraphicsItem*> bendItems_;
    QPointF bendHandleScene(const BendHandle& h) const;
    bool bendHandlesWaiting_ = false;  // picked with a box still being dragged out
    bool flexFromHandle_ = false;
    bool overBendHandle_ = false;
    void refreshBendHandles();
public:
    // A bend handle's radius on screen (px, the same at every zoom) and in
    // the scene now; `hit` for the area that grabs it.
    double bendHandleScreenRadius(bool hit = false) const;
    double bendHandleRadiusScenePx(bool hit = false) const;
    // The bend handle under a viewport point, or -1.
    int bendHandleAt(QPoint viewPos) const;
private:
    bool startBendFromHandle(int index);
    void paintBendHandles(QPainter* painter) const;
public:
    // The bend handles now (tests): where each is drawn and grabbed, in studs.
    std::vector<QPointF> bendHandlePositions() const;
private:
    void updateFlexItems();
    void finishFlexMove();
    // BlueBrick's MoveGridOrigin: with the grid layer selected (showing
    // cell indices), dragging empty space moves the index origin by cells.
    bool gridOriginDragging_ = false;
    int     gridLayer_ = -1;
    QPoint  gridDragStartCell_, gridDragLastCell_, gridOriginBefore_;
    QPoint  gridCellAt(QPointF scenePos) const;
    void    drawCellIndices(class QPainter* painter, const QRectF& rect, const core::LayerGrid& grid);
    void    setGridOrigin(QPoint corner);

    // Whether `quantity` more of `part` fit the budget; tells the user
    // when not (as BlueBrick, with an opt-out).
    bool budgetAllows(const QString& part, int quantity = 1);
    // Whether placementRefusal says no; then the status bar says why.
    bool placementRefused(const QStringList& partKeys, Placing what);
    void reportBudgetRefusal();
    class BudgetSession* budget_ = nullptr;

    std::unique_ptr<edit::FlexMove> flex_;
    int     flexLayer_ = -1;
    QString flexGrabbed_;
    bool    flexMoved_ = false;
    QHash<QString, QGraphicsItem*> flexItems_;
    // Bricks selected when the left button last went down: Qt drops the
    // rest of a selection when a click on one of them is released, but
    // the double-click that starts a flex move needs the whole chain.
    QSet<QString> pressSelection_;

    bool    draggingRulerEndpoint_ = false;
    int     rulerEndpointIndex_ = -1;        // 0 = point1, 1 = point2
    int     rulerEndpointLayer_ = -1;
    QString rulerEndpointGuid_;
    QPointF rulerEndpointDragLast_;          // last scene-px pos under cursor
    QPointF rulerEndpointOriginalStuds_;     // pre-drag value, in studs
    // Index 2 drags the offset or radius (BlueBrick ScaleRuler); the ruler
    // as it was, put back when the drag ends or is called off.
    std::optional<core::LayerRuler::AnyRuler> rulerScaleOriginal_;
    void restoreRulerScale();
    // Live preview while the user click-drags a ruler — shows the line
    // (or circle) being drawn plus a label with current length / radius
    // pinned near the cursor. Lets the user dial in a target length
    // before release without watching the status bar.
    class QGraphicsItem* rulerPreviewShape_ = nullptr;
    class QGraphicsSimpleTextItem* rulerPreviewLabel_ = nullptr;
    void updateRulerPreview(QPointF endScene);
    void clearRulerPreview();

    // Venue-draw state: accumulated polygon vertices in scene-stud coords
    // while the user is clicking points in DrawVenueOutline /
    // DrawVenueObstacle mode. Finalised via right-click or Enter key,
    // cancelled via Escape.
    QVector<QPointF> venueDrawPoints_;
    // Preview item shown while drawing so the user sees what's being built.
    class QGraphicsPathItem* venueDrawPreview_ = nullptr;
    void finishVenueDraw();
    void updateVenueDrawPreview(QPointF hoverScenePos = {});

    // Edit module (MapViewModules.cpp).
    QString editingModuleId_;
    edit::SharedLockState sharedLock_;
    int sharedLockIndex_ = 0;   // the undo stack's index when the lock was last checked
    bool sharedLockBusy_ = false;
    void onSharedLockStep(int index);
    void tellSharedLock(const QString& message);
    QHash<QString, QStringList> peersEditing_;
    class ModuleEditBar* editBar_ = nullptr;
    // Placed custom sets and their versions.
    edit::TrackedSet trackedSets_;
    std::vector<edit::SetUpdate> setUpdates_;
    class SetUpdatesBar* updatesBar_ = nullptr;
    class SharedModulesBar* sharedBar_ = nullptr;
    void placeBottomBars();
    // Item flags and dimming for Edit module and pinned modules, after a build.
    void applyModuleState(const QList<QGraphicsItem*>* only = nullptr);
    // Modules picked whole (or only the edited one's parts): called from
    // the scene's selectionChanged. `before` is the selection before.
    void shapeModuleSelection();
    QSet<QString> lastBrickSelection_;
    void paintModuleEdit(QPainter* painter);
    // A press on a selection with a pinned module: the drag is refused.
    bool pinnedDragBlocked_ = false;
    bool pinnedDragTold_ = false;
    // Editing: the module's outline and its parts' areas when the press
    // happened, to tell when a dragged part leaves it.
    std::optional<QRectF> editOutlineAtPress_;
    QHash<QString, QRectF> editAreasAtPress_;
    void checkPartsLeftModule();
    void showStatus(const QString& text, int ms);
    // The topmost item at a viewport point, past module frames and names.
    QGraphicsItem* itemUnder(QPoint viewPos) const;
    // A module's entries at the top of the right-click menu.
    // True when the menu is about a whole module.
    bool addModuleMenu(class QMenu& menu, const QString& clickedBrickGuid);
    ModuleLibraryInfoFn moduleLibraryInfo_;

    // Live overlay item that paints outlines around every selected item.
    // Lives in the scene with a very high z-value so it's always on top.
    // Redrawn whenever scene()->selectionChanged fires.
    SelectionOverlay* selectionOverlay_ = nullptr;
    int selectionChanges_ = 0;
    // What a pick needs to find fast, built once per scene build instead of
    // walking every item and part on each change of the selection (a box
    // pick over 5,000 parts said selectionChanged on every mouse move, and
    // each time walked them all several times over).
    struct PickIndex {
        quint64 generation = 0;
        const core::Map* map = nullptr;
        // A picked item's kind and guid, without reading its data() (a
        // lookup in a scene-wide table, and a QVariant, each time).
        enum class Kind : quint8 { Other, Brick, Ruler, Text, Label };
        struct Item {
            Kind kind = Kind::Other;
            QString guid;
        };
        QHash<const QGraphicsItem*, Item> items;
        Item itemOf(const QGraphicsItem* it) const;  // (from data() if not in here)
        QHash<QString, QList<QGraphicsItem*>> bricks;  // part guid -> its items
        QHash<QString, QList<QGraphicsItem*>> rulers;  // ruler guid -> its pieces
        QList<QGraphicsItem*> glowing;                 // text and labels (they glow when picked)
        // Per sheet (by index): a grouped part's outermost groups, and the
        // parts each outermost group holds.
        struct Sheet {
            QMultiHash<QString, QString> topsOf;
            QHash<QString, QStringList> partsIn;
        };
        QHash<int, Sheet> sheets;
    };
    PickIndex pickIndex_;
    int pickIndexBuilds_ = 0;
    int bendHandleRefreshes_ = 0;
    const PickIndex& pickIndex();
    // The pick index's groups for one sheet.
    void indexSheet(PickIndex& index, int layerIndex) const;
    // The guids of the parts picked now.
    QSet<QString> pickedParts();
    int gridLinesDrawn_ = 0;
    bool studGridShown_ = true;
    bool studGridDrawn_ = false;
    void refreshSelectionOverlay();

    // Set by the live connection-snap hook when the dragged brick is
    // currently locked to a connection; read by the overlay so the
    // selection outline renders in connection-snap color to give the
    // user live feedback. Also stored in scene coords so the overlay can
    // draw a ring at the exact connection point.
    bool    liveSnapActive_ = false;
    QPointF liveSnapPointScene_;
    std::optional<QPointF> liveSnapMovingScene_;

    // Sidecar background-image cache. drawBackground reloads the pixmap
    // only when the path changes so panning over a large image stays
    // cheap. Held by value (no QGraphicsItem) so layer ordering can't
    // accidentally bury it behind other items.
    QPixmap cachedBackgroundImage_;
    QString cachedBackgroundPath_;
    bool backgroundElsewhere_ = false;  // told with backgroundIsElsewhere()

    // Live drag-from-parts-browser preview state. While the user is
    // dragging a part over the map, we paint a translucent ghost showing
    // where it would land — including any connection-snap rotation — so
    // they don't have to drop and undo to see if the snap took. The ghost
    // lives in the scene at a high z-value and is removed on dragLeave or
    // drop.
    QGraphicsPixmapItem* dragPreviewItem_ = nullptr;
    // The "key" identifies what's currently being previewed:
    //   * Empty: no preview.
    //   * "part:<partKey>": a parts-browser drag.
    //   * "module:<bbmPath>": a module-library drag.
    // Stored as a single string so the same dragPreviewItem_ can be
    // rebuilt on key change without juggling two parallel members.
    QString dragPreviewKey_;
    // Cached centroid (in scene px) of the currently-previewed module so
    // the ghost can be repositioned cheaply on every dragMove without
    // re-parsing or re-rasterizing.
    QPointF dragPreviewModuleCentroidScenePx_;
    // The dragged module's bricks, centroid at the origin, for its snap.
    std::vector<core::Brick> dragPreviewModuleBricks_;
    // The connection snap of `bricks` (already placed) onto the map's free
    // ends: the module turns `turn` degrees about `pivot` (its joining
    // connection) and lands it on `to` (turnPoint). Nothing when none.
    struct ModuleSnap {
        QPointF pivot;
        QPointF to;
        double turn = 0;
    };
    std::optional<ModuleSnap> moduleSnapShift(const std::vector<const core::Brick*>& bricks,
                                              QPointF cursorStuds, snapfeel::Session* session,
                                              bool final) const;
    void clearDragPreview();
    void updateDragPreview(const QString& partKey, QPointF cursorScenePx);
    void updateModuleDragPreview(const QString& bbmPath, QPointF cursorScenePx);
    void updateSetDragPreview(const QString& setKey, QPointF cursorScenePx);
    void showDropTargetHint();
    void clearDropTargetHint();
    // The "→ <sheet>" tag beside the pointer while a part is dragged over the map.
    void showDropTag(QPoint viewportPos);
    QLabel* dropTag_ = nullptr;
};

}
