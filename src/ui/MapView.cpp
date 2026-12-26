#include "MapView.h"
#include "PlacesText.h"
#include "../saveload/SidecarIO.h"
#include "SheetNames.h"
#include "ActiveSheet.h"

#include <QSignalBlocker>
#include "SheetChoiceDialog.h"
#include "../core/ModuleEdit.h"
#include "../rendering/ModuleLabels.h"
#include "ConfirmDialog.h"
#include "LoadingCard.h"

#include "../core/Brick.h"
#include "../core/GridSnap.h"
#include "../core/Groups.h"
#include "../core/Layer.h"
#include "../core/LayerArea.h"
#include "../core/LayerBrick.h"
#include "../core/LayerGrid.h"
#include "../core/LayerRuler.h"
#include "../core/LayerText.h"
#include "../core/Map.h"
#include "../core/TextCell.h"
#include "../core/Venue.h"
#include "../edit/AreaCommands.h"
#include "../edit/Connectivity.h"
#include "../edit/EditCommands.h"
#include "../edit/FlexMove.h"
#include "../edit/LabelCommands.h"
#include "../edit/LayerCommands.h"
#include "../edit/ModuleCommands.h"
#include "../edit/RotateTurn.h"
#include "../edit/RulerCommands.h"
#include "../edit/Sets.h"
#include "../edit/TextCommands.h"
#include "../edit/VenueCommands.h"
#include "../parts/BrickPlacement.h"
#include "../parts/PartsLibrary.h"
#include "../rendering/MapText.h"
#include "../rendering/PartPixmap.h"
#include "../rendering/SceneBuilder.h"
#include "../saveload/BbmReader.h"
#include "BudgetSession.h"
#include "ConnectionSnap.h"
#include "EditDialogs.h"
#include "MapViewInternal.h"
#include "ModuleLibraryPanel.h" // kModuleDragMimeType
#include "PartsBrowser.h"       // kPartMimeType
#include "SelectionOverlay.h"
#include "SelectionStyle.h"
#include "TouchMode.h"
#include "VenueDialog.h"

#include <QDragEnterEvent>
#include <QTimer>
#include <QDragLeaveEvent>
#include <QDragMoveEvent>
#include <QDropEvent>
#include <QGraphicsEllipseItem>
#include <QGraphicsLineItem>
#include <QGraphicsPixmapItem>
#include <QGraphicsSimpleTextItem>
#include <QImage>
#include <QCheckBox>
#include <QSettings>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QHash>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLineEdit>
#include <QMessageBox>
#include <QMimeData>
#include <QMouseEvent>
#include <QFileInfo>
#include <QScrollBar>
#include <QStatusBar>
#include <QLabel>
#include <QPainter>
#include <QPen>
#include <QPixmap>
#include <QSet>
#include <QUndoStack>
#include <QUuid>
#include <QWheelEvent>

#include <cmath>
#include <optional>

namespace bld::ui {

using detail::kBrickDataLayerIndex;
using detail::kBrickDataGuid;
using detail::kBrickDataKind;
using detail::isBrickItem;
using detail::isTextItem;
using detail::isRulerItem;
using detail::isLabelItem;
using detail::isVenueItem;
using detail::studToPx;

using detail::kMinZoom;
using detail::kMaxZoom;

MapView::MapView(parts::PartsLibrary& parts, QWidget* parent)
    : QGraphicsView(parent), parts_(parts) {
    setRenderHints(QPainter::Antialiasing | QPainter::SmoothPixmapTransform);
    setAcceptDrops(true);   // accept part drags from the PartsBrowser panel
    // Left-button drag: rubber-band select (item drag is still available via
    // ItemIsMovable on individual brick items). Middle-button drag: pan the
    // view (handled manually in mousePress/Move/Release).
    setDragMode(QGraphicsView::RubberBandDrag);
    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    // A resize (a panel opened, the window made bigger, touch mode's larger
    // controls) keeps the middle of what you see in the middle; under the
    // mouse, a first touch jumped the layout off to a corner (Bug 9).
    setResizeAnchor(QGraphicsView::AnchorViewCenter);
    // Full-viewport repaints avoid the "trails" behind rotated bricks that
    // SmartViewportUpdate leaves when the item's bounding rect in scene
    // coords changes more than its local rect signals.
    setViewportUpdateMode(QGraphicsView::FullViewportUpdate);
    // No scrollbars: pan is middle-button drag. Visible scrollbars would
    // steal wheel events (breaking zoom when the cursor is over them) and
    // can take keyboard focus. The internal scroll-position machinery is
    // still used by mouseMoveEvent's pan code via scrollBar()->setValue().
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    horizontalScrollBar()->setFocusPolicy(Qt::NoFocus);
    verticalScrollBar()->setFocusPolicy(Qt::NoFocus);
    // Install ourselves as an event filter on the viewport. The filter
    // routes wheel events straight into our wheelEvent() and consumes
    // them so QAbstractScrollArea's base class never gets to pan the
    // viewport via the (invisible) scrollbars. Without this, trackpad
    // wheels ended up zooming AND panning vertically at the same time.
    viewport()->installEventFilter(this);

    auto* scene = new QGraphicsScene(this);
    scene->setBackgroundBrush(QColor(100, 149, 237));
    setScene(scene);

    // Selection overlay: a persistent scene item that paints outlines
    // around every selected brick. Lives with the highest z-value so it's
    // always on top of bricks/text/rulers.
    selectionOverlay_ = new SelectionOverlay();
    scene->addItem(selectionOverlay_);

    connect(scene, &QGraphicsScene::selectionChanged, this, [this]{
        // When the user clicks any single piece of a ruler (one line
        // segment or the midtext label), extend the scene selection to
        // every other piece sharing the same ruler guid. With unique
        // guids (restored by migrateNonNumericIds in 3.78) this scopes
        // to exactly one ruler. Needed so Qt's built-in multi-item drag
        // translates all pieces of the ruler rigidly when the user
        // drags any of them.
        //
        // Same reentrancy guard handles Group expansion: clicking any
        // brick that has myGroupId set auto-selects every sibling in
        // that group. Without this, Group did nothing user-visible —
        // groups were saved/loaded but neither dragged nor selected
        // together. We do this only for bricks we can resolve in the
        // current map; groupId lookups walk every brick layer once.
        static bool reentrant = false;
        if (!reentrant) {
            reentrant = true;
            // What this picks too is said once, below, not once per item.
            const QSignalBlocker quiet(this->scene());
            QSet<QString> rulerGuids;
            QSet<QString> selectedBrickGuids;
            const PickIndex& index = pickIndex();
            for (QGraphicsItem* it : this->scene()->selectedItems()) {
                if (!it) continue;
                const PickIndex::Item item = index.itemOf(it);
                if (item.kind == PickIndex::Kind::Ruler) {
                    if (!item.guid.isEmpty()) rulerGuids.insert(item.guid);
                } else if (item.kind == PickIndex::Kind::Brick) {
                    selectedBrickGuids.insert(item.guid);
                }
            }
            for (const QString& g : std::as_const(rulerGuids))
                for (QGraphicsItem* any : index.rulers.value(g))
                    if (!any->isSelected()) any->setSelected(true);
            if (map_ && !selectedBrickGuids.isEmpty()) {
                // A grouped part picks its outermost group whole (a set,
                // or the user's group around sets), as in BlueBrick.
                QSet<QString> siblingGuids;
                for (const auto& sheet : index.sheets) {
                    if (sheet.topsOf.isEmpty()) continue;
                    QSet<QString> tops;
                    for (const QString& guid : std::as_const(selectedBrickGuids))
                        for (auto t = sheet.topsOf.constFind(guid); t != sheet.topsOf.constEnd() && t.key() == guid; ++t)
                            tops.insert(*t);
                    for (const QString& top : std::as_const(tops))
                        for (const QString& guid : sheet.partsIn.value(top)) siblingGuids.insert(guid);
                }
                for (const QString& guid : std::as_const(siblingGuids))
                    for (QGraphicsItem* any : index.bricks.value(guid))
                        if (!any->isSelected()) any->setSelected(true);
            }
            // Modules are picked whole; while one is edited, only its parts.
            shapeModuleSelection();
            reentrant = false;
        }
        refreshSelectionOverlay();
        // While a box is dragged out the pick changes on every mouse move:
        // the bend handles (which walk the sheet's connections) wait for
        // the release.
        if (rubberBandRect().isNull()) refreshBendHandles();
        else bendHandlesWaiting_ = true;
        ++selectionChanges_;
        emit selectionChanged();
    });
    connect(this, &QGraphicsView::rubberBandChanged, this, [this](QRect band) {
        if (!band.isNull() || !bendHandlesWaiting_) return;
        bendHandlesWaiting_ = false;
        refreshBendHandles();
    });
    // Also refresh the overlay whenever anything in the scene changes
    // geometry — this keeps the outline glued to the brick while the user
    // drags it. Qt debounces `changed` to once per paint cycle, so this
    // doesn't over-fire during live drag.
    connect(scene, &QGraphicsScene::changed, this, [this]{
        if (!this->scene()->selectedItems().isEmpty()) refreshSelectionOverlay();
    });

    builder_ = std::make_unique<rendering::SceneBuilder>(*scene, parts_);
    builder_->setPlaceCars(&PlacesText::capacityOf);
    builder_->setShowPlaces(showPlaces_);
    // "Run trains" sits in the map's corner once there is a map.
    connect(this, &MapView::mapLoaded, this, &MapView::placeRunBar);

    // No per-item live snap hook: connection snap runs as a single rigid
    // group shift in MapView::mouseMoveEvent after Qt has moved each item
    // by the drag delta. See applyLiveConnectionSnap().

    undoStack_ = std::make_unique<QUndoStack>(this);
    // Every undo / redo mutates core::Map; the scene items were built before
    // the mutation, so we need to rebuild the scene afterwards for the UI to
    // reflect the restored state. Without this, Ctrl+Z appears to do nothing.
    // First of all the stack's listeners: a step that breaks the lock on a
    // shared module is taken back before anything draws it or sends it on.
    connect(undoStack_.get(), &QUndoStack::indexChanged, this, &MapView::onSharedLockStep);
    connect(undoStack_.get(), &QUndoStack::indexChanged, this, [this](int){
        if (!map_) return;
        // Recompute every brick's linkedToId against current world
        // positions before rebuilding the scene. Otherwise a brick moved
        // away from its partner keeps the old link, which makes the
        // connection appear "occupied" to snap + display.
        edit::rebuildConnectivity(*map_, parts_);
        // Only what the step changed is drawn again. Goes through
        // refreshScene() (not the builder directly) so an undo / redo fired
        // mid-drag also drops the drag snapshots that point at items.
        refreshScene();
        pickPartsBroughtBack();
    });

    // Touch: fingers reach the viewport as touches (pinch, pan, long
    // press); the touch action bar follows touch mode and the selection.
    viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
    setProperty("bldNoTouchScroll", true);
    connect(this, &MapView::selectionChanged, this, &MapView::refreshTouchBar);
    connect(&TouchMode::instance(), &TouchMode::changed, this, &MapView::refreshTouchBar);

    loadingCard_ = new LoadingCard(this, LoadingCard::Place::Centre);
    // Deferred: Retry rebuilds the scene, and never from inside the click.
    connect(loadingCard_, &LoadingCard::retryRequested, this,
            [this] { QTimer::singleShot(0, this, &MapView::retryFailedPictures); });
    connect(loadingCard_, &QObject::destroyed, this, [this] { loadingCard_ = nullptr; });
}

MapView::PickIndex::Item MapView::PickIndex::itemOf(const QGraphicsItem* it) const {
    if (const auto found = items.constFind(it); found != items.constEnd()) return *found;
    const QString kind = it->data(kBrickDataKind).toString();
    Item out;
    out.kind = kind == QLatin1String("brick")   ? Kind::Brick
               : kind == QLatin1String("ruler") ? Kind::Ruler
               : kind == QLatin1String("text")  ? Kind::Text
               : kind == QLatin1String("label") ? Kind::Label
                                                : Kind::Other;
    if (out.kind != Kind::Other) out.guid = it->data(kBrickDataGuid).toString();
    return out;
}

QSet<QString> MapView::pickedParts() {
    const PickIndex& index = pickIndex();
    QSet<QString> out;
    for (QGraphicsItem* it : scene()->selectedItems())
        if (const PickIndex::Item item = index.itemOf(it); item.kind == PickIndex::Kind::Brick) out.insert(item.guid);
    return out;
}

const MapView::PickIndex& MapView::pickIndex() {
    PickIndex& index = pickIndex_;
    const quint64 generation = builder_ ? builder_->generation() : 0;
    if (index.generation == generation && index.map == map_.get()) return index;
    index = PickIndex();
    index.generation = generation;
    ++pickIndexBuilds_;
    index.map = map_.get();
    for (QGraphicsItem* it : scene()->items()) {
        const PickIndex::Item item = index.itemOf(it);
        if (item.kind == PickIndex::Kind::Other) continue;
        index.items.insert(it, item);
        if (item.kind == PickIndex::Kind::Brick) index.bricks[item.guid] << it;
        else if (item.kind == PickIndex::Kind::Ruler) {
            if (!item.guid.isEmpty()) index.rulers[item.guid] << it;
        } else {
            index.glowing << it;
        }
    }
    if (!map_) return index;
    for (int i = 0; i < static_cast<int>(map_->layers().size()); ++i) indexSheet(index, i);
    return index;
}

void MapView::indexSheet(PickIndex& index, int i) const {
    index.sheets.remove(i);
    if (!map_ || i < 0 || i >= static_cast<int>(map_->layers().size())) return;
    const auto& L = map_->layers()[static_cast<size_t>(i)];
    if (!L || L->kind() != core::LayerKind::Brick) return;
    const auto& BL = static_cast<const core::LayerBrick&>(*L);
    // Each group's outermost group, worked out once per group.
    QHash<QString, QString> topOfGroup;
    PickIndex::Sheet& sheet = index.sheets[i];
    for (const auto& b : BL.bricks) {
        if (b.myGroupId.isEmpty()) continue;
        auto top = topOfGroup.constFind(b.myGroupId);
        if (top == topOfGroup.constEnd())
            top = topOfGroup.insert(b.myGroupId, core::topGroup(BL, b.myGroupId));
        if (top->isEmpty()) continue;
        sheet.topsOf.insert(b.guid, *top);
        sheet.partsIn[*top] << b.guid;
    }
}

void MapView::patchPickIndex(const rendering::SceneBuilder::Change& change, const core::Map* before) {
    PickIndex& index = pickIndex_;
    // Not built for the scene as it was: the next pick builds it whole.
    if (index.generation != builder_->generation() || index.map != before) return;
    const auto drop = [](QHash<QString, QList<QGraphicsItem*>>& by, const QString& guid, QGraphicsItem* it) {
        auto found = by.find(guid);
        if (found == by.end()) return;
        found->removeOne(it);
        if (found->isEmpty()) by.erase(found);
    };
    // Gone first: a new item may have the address a deleted one had.
    for (QGraphicsItem* it : change.removed) {
        const auto found = index.items.constFind(it);
        if (found == index.items.constEnd()) continue;
        const PickIndex::Item& item = *found;
        if (item.kind == PickIndex::Kind::Brick) drop(index.bricks, item.guid, it);
        else if (item.kind == PickIndex::Kind::Ruler) drop(index.rulers, item.guid, it);
        else index.glowing.removeOne(it);
        index.items.erase(found); // (last: `item` is in it)
    }
    for (QGraphicsItem* it : change.added) {
        const PickIndex::Item item = index.itemOf(it);
        if (item.kind == PickIndex::Kind::Other) continue;
        index.items.insert(it, item);
        if (item.kind == PickIndex::Kind::Brick) index.bricks[item.guid] << it;
        else if (item.kind == PickIndex::Kind::Ruler) {
            if (!item.guid.isEmpty()) index.rulers[item.guid] << it;
        } else {
            index.glowing << it;
        }
    }
    index.map = map_.get();
    for (int i : change.sheetsRegrouped) indexSheet(index, i);
}

MapView::~MapView() {
    holds_->view = nullptr;
    // Teardown order matters. QGraphicsView's base destructor will
    // destroy the scene, which deletes items individually. As each
    // selectable item is removed Qt fires selectionChanged on the
    // scene — our handler then walks scene->items() / setSelected on
    // survivors that may already be mid-destruction. Disconnect from
    // the scene signals BEFORE any of that runs.
    if (scene()) scene()->disconnect(this);
    // The card, a child, is deleted after this destructor: its destroyed
    // signal must not reach a MapView that's already gone.
    if (loadingCard_) loadingCard_->disconnect(this);
    // The undo stack's destructor clears it, which says indexChanged: the
    // handler would rebuild the scene of a view being destroyed and tell
    // the main window, already gone, that the selection changed. Let it go
    // quietly, before anything else here is destroyed.
    if (undoStack_) {
        undoStack_->disconnect();
        undoStack_->blockSignals(true);
        undoStack_.reset();
    }
}

void MapView::loadMap(std::unique_ptr<core::Map> map) {
    undoStack_->clear();
    // Another layout: no run (it ran on the old one's track).
    endRun();
    runPicks_.clear();
    // Any in-flight drag snapshots reference QGraphicsItems in the
    // previous scene — builder_->clear() / build() below will delete
    // those. Drop the snapshots first so no mouse event re-enters with
    // dangling pointers.
    dragStart_.clear();
    rulerDragStart_.clear();
    labelDragStart_.clear();
    annoItemsAtPress_.clear();
    areaMoveLayer_ = -1;
    // The handles point at items the rebuild deletes; the selection's
    // return (selectionChanged) puts them back.
    bendHandles_.clear();
    bendItems_.clear();
    flex_.reset();
    flexItems_.clear();
    liveSnapActive_ = false; liveSnapMovingScene_.reset();
    // Any drag-from-browser preview ghost lives in the scene and would
    // dangle after the SceneBuilder rebuild; clear it before the load.
    if (dragPreviewItem_) {
        scene()->removeItem(dragPreviewItem_);
        delete dragPreviewItem_;
        dragPreviewItem_ = nullptr;
        dragPreviewKey_.clear();
    }
    clearRulerPreview();
    // Read the new layout's pictures first, with the loading card. Live
    // updates can arrive while it paints; a newer map loaded meanwhile wins.
    const int generation = ++loadGeneration_;
    if (map && !preloadPictures(*map)) return;
    if (generation != loadGeneration_) return;
    map_ = std::move(map);
    rebaseSharedLock();
    if (!map_) {
        builder_->clear();
        finishLoading();
        emit mapLoaded();
        return;
    }

    scene()->setBackgroundBrush(map_->backgroundColor.color);
    parts::placement::fixStaleAreas(*map_, parts_);
    // Freshly-loaded .bbm may have stale linkedToId values (the file
    // stores the last known state, which can disagree with current world
    // positions after e.g. external edits). Rebuild the connection graph
    // from positions before first render so snap + dot markers are
    // correct from the start.
    edit::rebuildConnectivity(*map_, parts_);
    builder_->build(*map_);
    ++sceneBuilds_;
    lastPartsAdded_.reset();
    lastPartsRemoved_.reset();
    applyViewFilter();
    applyModuleState();
    applySheetFade();
    appliedModuleState_ = moduleState();
    refreshModuleEditBar();
    // Give the view a much bigger scene rect than the current content so
    // the user can pan well outside the existing bricks to add new ones
    // or extend the layout. ~50 000 px = ~6 250 studs on each side, which
    // is well beyond any realistic train-club layout. Without this the
    // sceneRect defaulted to the items bounding box and pan stopped at
    // the last brick.
    const QRectF content = fitRect();
    const double kPadPx = 50000.0;
    const QRectF bigRect = content.isEmpty()
        ? QRectF(-kPadPx, -kPadPx, kPadPx * 2, kPadPx * 2)
        : content.adjusted(-kPadPx, -kPadPx, kPadPx, kPadPx);
    scene()->setSceneRect(bigRect);
    if (!content.isEmpty()) {
        fitInView(content.adjusted(-50, -50, 50, 50), Qt::KeepAspectRatio);
    }
    viewport()->update();
    finishLoading();
    emit selectionChanged();
    emit mapLoaded();
}

void MapView::updateMap(std::unique_ptr<core::Map> map) {
    if (!map_ || !map) return loadMap(std::move(map));
    // The parts that differ from what is drawn: only they can need a
    // picture read or an area fixed (a load does every part).
    std::vector<core::Brick*> changed;
    for (int i = 0; i < static_cast<int>(map->layers().size()); ++i) {
        auto& L = map->layers()[static_cast<size_t>(i)];
        if (L->kind() != core::LayerKind::Brick) continue;
        for (auto& b : static_cast<core::LayerBrick&>(*L).bricks)
            if (!builder_->drawnAsIs(i, b)) changed.push_back(&b);
    }
    // Pictures not read yet (a part placed elsewhere): read with the
    // loading card, as a load does.
    if (std::any_of(changed.begin(), changed.end(),
                    [this](const core::Brick* b) { return !parts_.pixmapTried(b->partNumber.toLower()); })) {
        const int generation = ++loadGeneration_;
        if (!preloadPictures(*map) || generation != loadGeneration_) return;
        finishLoading();
    }
    // The commands on the stack point into the map being replaced.
    undoStack_->clear();
    const QTransform zoom = transform();
    const int h = horizontalScrollBar()->value(), v = verticalScrollBar()->value();
    // Areas stale for the part's picture, and the links, as a load does them
    // (when no part changed, the links are the ones drawn).
    for (core::Brick* b : changed) {
        const auto fp = parts_.footprint(b->partNumber, b->orientation);
        if (fp
            && (std::abs(fp->size.width() - b->displayArea.width()) > 0.01
                || std::abs(fp->size.height() - b->displayArea.height()) > 0.01))
            parts::placement::placeByImageCentre(*b, b->displayArea.center(), parts_);
    }
    if (!changed.empty() || map->layers().size() != map_->layers().size())
        edit::rebuildConnectivity(*map, parts_);
    const core::Map* before = map_.get();
    std::unique_ptr<core::Map> old = std::move(map_);
    map_ = std::move(map);
    rebaseSharedLock();
    scene()->setBackgroundBrush(map_->backgroundColor.color);
    // The pick index carries over (refreshScene() patches it).
    if (pickIndex_.map == before) pickIndex_.map = map_.get();
    // Undo's "parts brought back" starts again from this copy, as after a load.
    partsAtLastStepMap_ = nullptr;
    refreshScene();
    old.reset();
    setTransform(zoom);
    horizontalScrollBar()->setValue(h);
    verticalScrollBar()->setValue(v);
    emit mapLoaded();
}

namespace {

QSet<QString> partGuids(const core::Map& map) {
    QSet<QString> out;
    for (const auto& L : map.layers())
        if (L && L->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) out.insert(b.guid);
    return out;
}
} // namespace

void MapView::selectParts(const QSet<QString>& guids) {
    // Looked up in the pick index, not by walking every item.
    const PickIndex& index = pickIndex();
    QList<QGraphicsItem*> pick;
    for (const QString& guid : guids) pick += index.bricks.value(guid);
    selectItems(pick);
}

void MapView::selectItems(const QList<QGraphicsItem*>& items, bool replace) {
    bool changed = false;
    {
        const QSignalBlocker quiet(scene());
        if (replace && !scene()->selectedItems().isEmpty()) {
            scene()->clearSelection();
            changed = true;
        }
        for (QGraphicsItem* it : items) {
            if (!it || it->isSelected()) continue;
            it->setSelected(true);
            changed = changed || it->isSelected();
        }
    }
    if (changed) emit scene()->selectionChanged();
}

void MapView::pickPartsBroughtBack() {
    const int index = undoStack_->index();
    const int count = undoStack_->count();
    // An undo goes back; a redo goes forward on a stack of the same size (a new step grows it).
    const bool undoOrRedo = index < lastStackIndex_ || (index > lastStackIndex_ && count == lastStackCount_);
    if (lastPartsAdded_ && lastPartsRemoved_ && partsAtLastStepMap_ == map_.get()) {
        // Drawn again in part: the parts that came and went, without
        // walking every part.
        QSet<QString> back = *lastPartsAdded_;
        back.subtract(partsAtLastStep_);
        partsAtLastStep_.subtract(*lastPartsRemoved_);
        partsAtLastStep_.unite(*lastPartsAdded_);
        if (undoOrRedo && !back.isEmpty()) selectParts(back);
    } else {
        QSet<QString> now = partGuids(*map_);
        if (undoOrRedo && partsAtLastStepMap_ == map_.get()) {
            QSet<QString> back = now;
            back.subtract(partsAtLastStep_);
            if (!back.isEmpty()) selectParts(back);
        }
        partsAtLastStep_ = std::move(now);
    }
    partsAtLastStepMap_ = map_.get();
    lastStackIndex_ = index;
    lastStackCount_ = count;
}

void MapView::dropLiveState() {
    // SceneBuilder::build() deletes every QGraphicsItem* before
    // repopulating the scene (update() the ones that changed). Any raw
    // pointers we're holding in drag snapshots (dragStart_ /
    // rulerDragStart_ / labelDragStart_) can dangle after it. If a drag is
    // in progress when something triggers a rebuild (undo/redo, context
    // menu action, tool op) the next mouseMove would segfault on
    // s.item->scenePos(). Cancel any in-flight drag here so callers
    // don't have to remember. Mid-drag rebuild → drag aborts cleanly.
    dragStart_.clear();
    rulerDragStart_.clear();
    labelDragStart_.clear();
    annoItemsAtPress_.clear();
    liveMoved_ = false;
    // A flex move points into the bricks being rebuilt from.
    flex_.reset();
    flexItems_.clear();
    liveSnapActive_ = false; liveSnapMovingScene_.reset();
    if (dragPreviewItem_) {
        scene()->removeItem(dragPreviewItem_);
        delete dragPreviewItem_;
        dragPreviewItem_ = nullptr;
        dragPreviewKey_.clear();
    }
    clearRulerPreview();
}

void MapView::rebuildScene() {
    if (!map_) return;
    dropLiveState();
    ++sceneBuilds_;
    lastPartsAdded_.reset();
    lastPartsRemoved_.reset();

    // Snapshot the currently-selected (layer, guid, kind) triples before
    // the rebuild wipes the scene so we can reselect the same logical
    // items on the rebuilt pixmaps. Without this, moving a brick
    // deselected it the instant the move committed.
    struct SelKey { int layer; QString guid; QString kind; };
    QList<SelKey> preserve;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!it) continue;
        const QString kind = it->data(kBrickDataKind).toString();
        if (kind.isEmpty()) continue;  // e.g. overlay item itself
        preserve.append({ it->data(kBrickDataLayerIndex).toInt(),
                          it->data(kBrickDataGuid).toString(), kind });
    }
    // The rebuild deletes the picked items, and Qt says selectionChanged
    // for each one it takes away; the pick comes back below, said once.
    if (!preserve.isEmpty()) {
        const QSignalBlocker quiet(scene());
        scene()->clearSelection();
    }
    builder_->build(*map_);
    runMapChanged();
    applyViewFilter();
    applyModuleState();
    applySheetFade();
    appliedModuleState_ = moduleState();
    refreshModuleEditBar();
    refreshSetUpdates();
    // Reselect by (layer, guid, kind) — builds a quick index of the new
    // items once so each lookup is O(1).
    if (!preserve.isEmpty()) {
        QHash<QString, QGraphicsItem*> byKey;
        for (QGraphicsItem* it : scene()->items()) {
            const QString kind = it->data(kBrickDataKind).toString();
            if (kind.isEmpty()) continue;
            byKey.insert(QString::number(it->data(kBrickDataLayerIndex).toInt())
                             + QLatin1Char('|') + it->data(kBrickDataGuid).toString()
                             + QLatin1Char('|') + kind,
                         it);
        }
        QList<QGraphicsItem*> pick;
        for (const auto& k : preserve) {
            const QString key = QString::number(k.layer) + QLatin1Char('|')
                                + k.guid + QLatin1Char('|') + k.kind;
            if (auto* it = byKey.value(key)) pick.append(it);
        }
        selectItems(pick, false);
    }
    refreshSelectionOverlay();
    viewport()->update();
    emit selectionChanged();
}

void MapView::refreshScene() {
    if (!map_) return;
    // The flags and dimming of Edit module and pinned modules are applied
    // to every item: when they change, everything is drawn again.
    if (moduleState() != appliedModuleState_) return rebuildScene();
    dropLiveState();
    const bool hadPick = !scene()->selectedItems().isEmpty();
    std::optional<rendering::SceneBuilder::Change> change;
    {
        // Deleting a picked item says selectionChanged; it's said once, below.
        const QSignalBlocker quiet(scene());
        change = builder_->update(*map_);
    }
    if (!change) return rebuildScene(); // structural: nothing was done
    ++sceneUpdates_;
    runMapChanged();
    patchPickIndex(*change, map_.get());
    lastPartsAdded_ = change->partsAdded;
    lastPartsRemoved_ = change->partsRemoved;
    applyModuleState(&change->added);
    applySheetFade(&change->added);
    applyViewFilter();
    refreshModuleEditBar();
    refreshSetUpdates();
    // The pick's rules (groups, modules), the outline and the bend handles,
    // which may point at items drawn again.
    if (hadPick || !scene()->selectedItems().isEmpty()) emit scene() -> selectionChanged();
    refreshSelectionOverlay();
    viewport()->update();
    emit selectionChanged();
}

MapView::ModuleState MapView::moduleState() const {
    ModuleState state;
    if (!map_) return state;
    state.editing = editingModuleId_;
    const auto& mods = map_->sidecar.modules;
    if (!editingModuleId_.isEmpty()
        || std::any_of(mods.begin(), mods.end(), [](const core::Module& m) { return m.pinned; }))
        state.modules = mods;
    return state;
}

void MapView::setViewFilter(std::optional<ViewFilter> filter) {
    viewFilter_ = std::move(filter);
    applyViewFilter();
}

void MapView::applyViewFilter() {
    if (!map_ || !builder_) return;
    const auto& layers = map_->layers();
    for (size_t i = 0; i < layers.size(); ++i) {
        const auto& l = layers[i];
        if (!l || l->kind() == core::LayerKind::Grid) continue;
        const bool on = viewFilter_ && viewFilter_->sheets ? viewFilter_->sheets->contains(l->guid) : l->visible;
        builder_->setLayerVisible(static_cast<int>(i), on);
    }
    builder_->setLabelsVisible(!viewFilter_ || viewFilter_->labels);
    viewport()->update();
}

namespace {
// An item's opacity with no fade, kept while its sheet is faded.
constexpr int kUnfadedOpacityKey = 0x5FADE;
}  // namespace

void MapView::setFadeOtherSheets(bool on) {
    if (fadeOtherSheets_ == on) return;
    fadeOtherSheets_ = on;
    applySheetFade();
}

void MapView::refreshSheetFade() { applySheetFade(); }

void MapView::applySheetFade(const QList<QGraphicsItem*>* only) {
    if (!map_ || !builder_) return;
    const bool on = fadeOtherSheets_ && sheetFadeOff_ == 0;
    // Off, and nothing faded since: nothing to do (the usual case, after every edit).
    if (!on && !sheetFadeShown_) return;
    if (!only) sheetFadeShown_ = on;
    const int active = map_->selectedLayerIndex;
    QSet<QGraphicsItem*> pick;
    if (only) pick = QSet<QGraphicsItem*>(only->begin(), only->end());
    const int n = static_cast<int>(map_->layers().size());
    for (int i = 0; i < n; ++i) {
        const bool faded = on && active >= 0 && i != active;
        for (QGraphicsItem* it : builder_->layerItems(i)) {
            if (only && !pick.contains(it)) continue;
            const QVariant kept = it->data(kUnfadedOpacityKey);
            if (!faded) {
                // Back to exactly what it was: a picture is pixel for pixel the unfaded one.
                if (kept.isValid()) {
                    it->setOpacity(kept.toDouble());
                    it->setData(kUnfadedOpacityKey, QVariant());
                }
                continue;
            }
            const double base = kept.isValid() ? kept.toDouble() : it->opacity();
            if (!kept.isValid()) it->setData(kUnfadedOpacityKey, base);
            it->setOpacity(base * kFadedSheetOpacity);
        }
    }
    viewport()->update();
}

MapView::SheetFadeOff::SheetFadeOff(MapView* view) : view_(view) {
    if (!view_) return;
    if (view_->sheetFadeOff_++ == 0) view_->applySheetFade();
    if (view_->scene())
        for (QGraphicsItem* it : view_->scene()->items())
            if (detail::isPeerItem(it) && it->isVisible()) peers_ << it;
    for (QGraphicsItem* it : std::as_const(peers_)) it->hide();
}

MapView::SheetFadeOff::~SheetFadeOff() {
    if (!view_) return;
    for (QGraphicsItem* it : std::as_const(peers_)) it->show();
    if (--view_->sheetFadeOff_ == 0) view_->applySheetFade();
}

MapView::HoldUpdates::HoldUpdates(MapView* view) : holds_(view->holds_) {
    if (holds_->alive++ == 0 && view->holdUpdates) view->holdUpdates(true);
}

MapView::HoldUpdates::~HoldUpdates() {
    MapView* view = holds_->view;
    if (--holds_->alive == 0 && view && view->holdUpdates) view->holdUpdates(false);
}

QRectF MapView::shownRect() const {
    QRectF r;
    const auto items = scene()->items();
    for (const QGraphicsItem* it : items)
        if (it->isVisible() && !detail::isPeerItem(it->topLevelItem())) r |= it->sceneBoundingRect();
    return r;
}

QRectF MapView::fitRect() const {
    QRectF r = shownRect();
    if (!map_ || r.isEmpty() || (viewFilter_ && !viewFilter_->grid)) return r;
    for (const auto& layer : map_->layers()) {
        if (!layer || layer->kind() != core::LayerKind::Grid || !layer->visible) continue;
        const auto& g = static_cast<const core::LayerGrid&>(*layer);
        // The grid drawn is the first visible one (drawBackground).
        if (!g.displayCellIndex) break;
        const double cell = std::max(1, g.gridSizeInStud) * rendering::SceneBuilder::kPixelsPerStud;
        // A label row far from the content is left out, so a stray origin
        // never shrinks the layout to a speck.
        const double reach = 2 * cell;
        const QPoint c = g.cellIndexCorner;
        const double rowTop = c.y() * cell, rowBottom = rowTop + cell;
        if (rowBottom >= r.top() - reach && rowTop <= r.bottom() + reach) {
            r.setTop(std::min(r.top(), rowTop));
            r.setBottom(std::max(r.bottom(), rowBottom));
        }
        const double colLeft = c.x() * cell, colRight = colLeft + cell;
        if (colRight >= r.left() - reach && colLeft <= r.right() + reach) {
            r.setLeft(std::min(r.left(), colLeft));
            r.setRight(std::max(r.right(), colRight));
        }
        break;
    }
    return r;
}

void MapView::fitAll() {
    const QRectF r = fitRect();
    if (r.isEmpty()) return;
    fitInView(r.adjusted(-50, -50, 50, 50), Qt::KeepAspectRatio);
}

std::optional<QRectF> MapView::screenRectStuds() const {
    if (!map_) return std::nullopt;
    const QRectF px = mapToScene(viewport()->rect()).boundingRect();
    const double k = rendering::SceneBuilder::kPixelsPerStud;
    if (px.isEmpty()) return std::nullopt;
    return QRectF(px.x() / k, px.y() / k, px.width() / k, px.height() / k);
}

void MapView::showRegionStuds(const QRectF& studs) {
    const double k = rendering::SceneBuilder::kPixelsPerStud;
    const QRectF px(studs.x() * k, studs.y() * k, studs.width() * k, studs.height() * k);
    if (px.isEmpty()) return;
    fitInView(px, Qt::KeepAspectRatio);
    viewport()->update();
}

bool MapView::eventFilter(QObject* obj, QEvent* ev) {
    // Intercept wheel events on the viewport so they go through our
    // zoom-only wheelEvent() and never fall through to the base class
    // (which would pan via scrollbars). Returning true marks the event
    // as handled.
    if (obj == viewport() && ev->type() == QEvent::Wheel) {
        wheelEvent(static_cast<QWheelEvent*>(ev));
        return true;
    }
    return QGraphicsView::eventFilter(obj, ev);
}

void MapView::setWheelZoomFactor(double factor) {
    wheelZoomFactor_ = std::clamp(factor, 1.01, 3.0);
}

void MapView::wheelEvent(QWheelEvent* e) {
    // The wheel is ZOOM ONLY. We always accept the event so
    // QAbstractScrollArea's base class doesn't fall through to
    // scrollbar-driven pan — that made horizontal trackpad gestures
    // and "wheel with no vertical delta" events slide the map around,
    // which the user never wants here. Middle-click drag is the only
    // pan mechanism.
    //
    // Step size: proportional to angleDelta (120 units per notch on a
    // classic mouse wheel; smaller numbers for high-res trackpads). The
    // base factor 1.0015^delta_y yields ~1.20× for a full notch —
    // noticeably gentler than a fixed 1.15× step, and fractional
    // increments feel continuous instead of twitchy.
    const double rawDelta = e->angleDelta().y();
    e->accept();   // swallow every wheel event regardless — no pan fallthrough
    if (rawDelta == 0.0) return;
    // One notch (120) zooms by the chosen factor; 1.0015^120 is the 1.2 of old.
    const double kBase = std::pow(wheelZoomFactor_, 1.0 / 120.0);
    // High-res trackpads (especially on macOS) can emit angle deltas
    // >1000 in a single event. 1.0015^1000 ≈ 4.5e6 — one wheel tick
    // blowing through the whole zoom range and yanking the anchored
    // scene point far off-screen. Cap the delta per event so no
    // single wheel event can zoom more than ~2× either direction.
    // Users still accumulate fast zoom across multiple events; we
    // just don't fly across the map in one frame.
    constexpr double kMaxAbsDeltaPerEvent = 480.0;   // ~2× at 1.0015 base
    const double clampedDelta = std::clamp(rawDelta,
                                           -kMaxAbsDeltaPerEvent,
                                            kMaxAbsDeltaPerEvent);
    const double step = std::pow(kBase, clampedDelta);
    const double current = transform().m11();
    const double next = std::clamp(current * step, kMinZoom, kMaxZoom);
    const double actualStep = next / current;
    if (std::abs(actualStep - 1.0) < 1e-5) return;
    scale(actualStep, actualStep);
}


// MapView drag mechanics (selectedBrickSnapshots, captureDragStart, snap
// computations, commitDragIfMoved) live in MapViewDrag.cpp. Clipboard
// ops live in MapViewClipboard.cpp.

bool MapView::wouldDragGridOrigin(QPoint viewPos) const {
    if (!map_ || tool_ != Tool::Select || map_->selectedLayerIndex < 0
        || map_->selectedLayerIndex >= static_cast<int>(map_->layers().size()))
        return false;
    auto* L = map_->layers()[map_->selectedLayerIndex].get();
    QGraphicsItem* under = itemAt(viewPos);
    while (under && under->parentItem()) under = under->parentItem();
    const bool onItem = under && (isBrickItem(under) || isTextItem(under) || isRulerItem(under)
                                  || isLabelItem(under) || isVenueItem(under));
    return L && L->kind() == core::LayerKind::Grid && L->visible && !onItem
        && static_cast<core::LayerGrid&>(*L).displayCellIndex;
}

double MapView::handleRadiusScenePx(double screenPx) const {
    const double scale = std::max(1e-6, transform().m11());
    return std::max(selection::kHandleRadius, screenPx / scale);
}

void MapView::restoreRulerScale() {
    if (!map_ || !rulerScaleOriginal_ || rulerEndpointLayer_ < 0
        || rulerEndpointLayer_ >= static_cast<int>(map_->layers().size()))
        return;
    auto* L = map_->layers()[rulerEndpointLayer_].get();
    if (!L || L->kind() != core::LayerKind::Ruler) return;
    for (auto& any : static_cast<core::LayerRuler&>(*L).rulers) {
        const QString& g = any.kind == core::RulerKind::Linear ? any.linear.guid : any.circular.guid;
        if (g == rulerEndpointGuid_) any = *rulerScaleOriginal_;
    }
}

bool MapView::rulerEndpointAt(QPointF clickScene, bool startDrag) {
    if (!map_ || tool_ != Tool::Select) return false;
    QSet<QString> selRulerGuids;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!it) continue;
        if (it->data(2).toString() == QStringLiteral("ruler"))
            selRulerGuids.insert(it->data(1).toString());
    }
    if (selRulerGuids.size() != 1) return false;
    const QString g = *selRulerGuids.constBegin();
    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    // A generous radius; in touch mode at least a fingertip on screen.
    double hitR = 0.8 * pxPerStud * 1.5;
    if (TouchMode::instance().active()) hitR = std::max(hitR, handleRadiusScenePx(TouchMode::kMinTarget));
    for (int li = 0; li < static_cast<int>(map_->layers().size()); ++li) {
        auto* L = map_->layers()[li].get();
        if (!L || L->kind() != core::LayerKind::Ruler) continue;
        const auto& RL = static_cast<const core::LayerRuler&>(*L);
        for (const auto& any : RL.rulers) {
            auto near = [&](QPointF h) {
                const QPointF d = h - clickScene;
                return std::hypot(d.x(), d.y()) <= hitR;
            };
            int idx = -1;
            if (any.kind == core::RulerKind::Linear) {
                if (any.linear.guid != g) continue;
                if (near(any.linear.point1 * pxPerStud)) idx = 0;
                else if (near(any.linear.point2 * pxPerStud)) idx = 1;
                // BlueBrick ScaleRuler: the offset line's middle drags the offset.
                else if (any.linear.allowOffset && near(edit::rulerScaleHandle(any) * pxPerStud)) idx = 2;
            } else {
                if (any.circular.guid != g) continue;
                // ... and a circle's rim its radius.
                const QPointF d = clickScene - any.circular.center * pxPerStud;
                if (std::abs(std::hypot(d.x(), d.y()) - any.circular.radius * pxPerStud) <= hitR) idx = 2;
            }
            if (idx < 0) continue;
            if (startDrag) {
                draggingRulerEndpoint_ = true;
                rulerEndpointIndex_ = idx;
                rulerEndpointLayer_ = li;
                rulerEndpointGuid_ = g;
                rulerEndpointDragLast_ = clickScene;
                rulerScaleOriginal_ = any;
                if (idx < 2) rulerEndpointOriginalStuds_ = (idx == 0) ? any.linear.point1 : any.linear.point2;
            }
            return true;
        }
    }
    return false;
}

void MapView::mousePressEvent(QMouseEvent* e) {
    snapMods_ = e->modifiers();
    coarsePointer_ = touchAsMouse_;
    if (e->button() == Qt::LeftButton && scene()) {
        pressSelection_.clear();
        for (QGraphicsItem* it : scene()->selectedItems())
            if (isBrickItem(it)) pressSelection_.insert(it->data(kBrickDataGuid).toString());
    }
    lastMouseScenePos_ = mapToScene(e->pos());

    // Run mode (trains design 6.3): a click flips the switch near it, and
    // nothing is picked or moved; the middle button still pans. Drawing a
    // route: a click picks a place on the track.
    if (clicksTaken() && e->button() != Qt::MiddleButton) {
        if (e->button() == Qt::LeftButton && placePick_) {
            const PlacePick pick = *placePick_;
            placePickClick(lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud, pick);
        } else if (e->button() == Qt::LeftButton && !placingTrain_.isEmpty())
            trainPlaceClick(lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud);
        else if (e->button() == Qt::LeftButton && routeDraft_)
            routeDraftClick(lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud, e->modifiers() & Qt::ShiftModifier);
        else if (e->button() == Qt::LeftButton) flipSwitchNear(lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud);
        e->accept();
        return;
    }

    // A car standing on the track is dragged along it (a click opens its menu).
    if (e->button() == Qt::LeftButton && startCarDrag(lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud, e->pos())) {
        e->accept();
        return;
    }
    if (carDrag_) cancelCarDrag();
    // A session runs: the track is locked. A click flips the switch near it
    // (when your role reaches it); nothing is picked or moved.
    if (opsLock_ && e->button() != Qt::MiddleButton) {
        if (e->button() == Qt::LeftButton) {
            const QPointF studs = lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud;
            const double reach =
                std::max(4.0, 28.0 / (transform().m11() * rendering::SceneBuilder::kPixelsPerStud));
            if (switchNear(studs, reach)) flipSwitchNear(studs);
            else
                showStatus(tr("A session is running, so the track is locked: drag a car, or click a switch."),
                           4000);
        }
        e->accept();
        return;
    }

    // A bend handle: the flexible run bends as its end is dragged.
    if (e->button() == Qt::LeftButton && tool_ == Tool::Select && !flex_) {
        const int h = bendHandleAt(e->pos());
        if (h >= 0 && startBendFromHandle(h)) {
            e->accept();
            return;
        }
    }

    // Edit module: a click outside the module (not on one of its parts)
    // goes back to the whole layout.
    if (e->button() == Qt::LeftButton && tool_ == Tool::Select && !editingModuleId_.isEmpty() && map_) {
        QGraphicsItem* under = itemUnder(e->pos());
        while (under && under->parentItem() && !isBrickItem(under)) under = under->parentItem();
        const bool onPart = under && isBrickItem(under)
                            && !core::outsideEdit(under->data(kBrickDataGuid).toString(), map_->sidecar.modules,
                                                  editingModuleId_);
        const auto frame = editedModuleFrameStuds();
        const QPointF at = lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud;
        if (!onPart && (!frame || !frame->contains(at))) {
            setEditingModule({});
            e->accept();
            return;
        }
    }

    if (gridOriginDragging_ && e->button() == Qt::RightButton) {
        // Cancel, as BlueBrick does.
        gridOriginDragging_ = false;
        setGridOrigin(gridOriginBefore_);
        unsetCursor();
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton && wouldDragGridOrigin(e->pos())) {
        auto* L = map_->layers()[map_->selectedLayerIndex].get();
        gridOriginDragging_ = true;
        gridLayer_ = map_->selectedLayerIndex;
        gridOriginBefore_ = static_cast<core::LayerGrid&>(*L).cellIndexCorner;
        gridDragStartCell_ = gridDragLastCell_ = gridCellAt(lastMouseScenePos_);
        setCursor(Qt::SizeAllCursor);
        e->accept();
        return;
    }

    // Endpoint-handle hit-test: if exactly one linear ruler is selected
    // and the click lands on one of its handles, capture the drag and skip
    // Qt's default selection / rubber-band path. Mirrors BlueBrick's "drag
    // the handle to reshape the ruler" behaviour.
    if (e->button() == Qt::LeftButton && rulerEndpointAt(mapToScene(e->pos()), true)) {
        e->accept();
        return;
    }

    if (e->button() == Qt::MiddleButton) {
        panning_ = true;
        panAnchor_ = e->pos();
        setCursor(Qt::ClosedHandCursor);
        e->accept();
        return;
    }
    // Ruler draw tools: record press position; create the ruler on release.
    if (e->button() == Qt::LeftButton && map_ &&
        (tool_ == Tool::DrawLinearRuler || tool_ == Tool::DrawCircularRuler)) {
        drawingRuler_ = true;
        rulerStart_ = mapToScene(e->pos());
        // Snap the start point so a drag from a near-grid spot anchors
        // exactly on the grid intersection. Without this the line jumps
        // visibly when the user moves the mouse and the endpoint snaps.
        rulerStart_ = gridPoint(rulerStart_ / studToPx()) * studToPx();
        e->accept();
        return;
    }

    // Venue outline / obstacle drawing: each left-click adds a vertex.
    // Right-click (or Enter) finishes the polygon. Escape cancels.
    if (e->button() == Qt::LeftButton && map_ &&
        (tool_ == Tool::DrawVenueOutline || tool_ == Tool::DrawVenueObstacle)) {
        const double px = rendering::SceneBuilder::kPixelsPerStud;
        const QPointF scenePos = mapToScene(e->pos());
        // On the grid as the parts are (Alt: where clicked).
        venueDrawPoints_.append(gridPoint(QPointF(scenePos.x() / px, scenePos.y() / px)));
        updateVenueDrawPreview();
        e->accept();
        return;
    }
    if (e->button() == Qt::RightButton && map_ &&
        (tool_ == Tool::DrawVenueOutline || tool_ == Tool::DrawVenueObstacle)) {
        finishVenueDraw();
        e->accept();
        return;
    }

    // Paint / erase: swallow the event so the graphics view doesn't start a
    // rubber band or drag, and stamp the cell under the cursor.
    if (e->button() == Qt::LeftButton && map_ &&
        (tool_ == Tool::PaintArea || tool_ == Tool::EraseArea)) {
        strokeCellsTouched_.clear();
        // Find top-most visible area layer; paint there. If none exists,
        // create one implicitly — same pattern the ruler tool uses, and
        // matches user expectation that "click paint, then click map →
        // it paints" without first needing to manually add a layer.
        int targetLayer = -1;
        core::LayerArea* target = nullptr;
        for (int i = static_cast<int>(map_->layers().size()) - 1; i >= 0; --i) {
            auto* L = map_->layers()[i].get();
            if (L && L->kind() == core::LayerKind::Area && L->visible) {
                targetLayer = i;
                target = static_cast<core::LayerArea*>(L);
                break;
            }
        }
        // (Nothing to erase or to move without one.)
        if (!target && tool_ == Tool::PaintArea && !(e->modifiers() & Qt::ControlModifier)) {
            targetLayer = static_cast<int>(map_->layers().size());
            undoStack_->push(new edit::AddLayerCommand(*map_, core::LayerKind::Area, -1, tr("Area")));
            target = static_cast<core::LayerArea*>(map_->layers()[static_cast<size_t>(targetLayer)].get());
            emit layersChanged();
        }
        if (target && (e->modifiers() & Qt::ControlModifier)) {
            // Ctrl+drag moves the whole sheet (BlueBrick MoveArea).
            const double cell = std::max(1, target->areaCellSizeInStud) * rendering::SceneBuilder::kPixelsPerStud;
            const QPointF sp = mapToScene(e->pos());
            areaMoveLayer_ = targetLayer;
            areaMoveStart_ = QPoint(static_cast<int>(std::floor(sp.x() / cell)), static_cast<int>(std::floor(sp.y() / cell)));
            areaMoveLast_ = areaMoveStart_;
            areaMoveOriginal_ = target->cells;
            e->accept();
            return;
        }
        if (target) {
            const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
            const QPointF sp = mapToScene(e->pos());
            const double cell = std::max(1, target->areaCellSizeInStud) * pxPerStud;
            const int cx = static_cast<int>(std::floor(sp.x() / cell));
            const int cy = static_cast<int>(std::floor(sp.y() / cell));
            strokeCellsTouched_.insert(QPoint(cx, cy));
            std::vector<edit::PaintAreaCellsCommand::Change> chg;
            chg.push_back({ cx, cy,
                tool_ == Tool::PaintArea ? std::optional<QColor>(paintColor_)
                                          : std::nullopt });
            undoStack_->push(new edit::PaintAreaCellsCommand(*map_, targetLayer, std::move(chg)));  // indexChanged handler rebuilds the scene
        }
        e->accept();
        return;
    }
    QGraphicsView::mousePressEvent(e);
    pinnedDragBlocked_ = false;
    pinnedDragTold_ = false;
    editOutlineAtPress_.reset();
    editAreasAtPress_.clear();
    if (e->button() == Qt::LeftButton && map_ && tool_ == Tool::Select) {
        // A press on a picked part starts a drag of the whole selection:
        // refused when a pinned module is in it.
        QGraphicsItem* under = itemUnder(e->pos());
        while (under && under->parentItem() && !isBrickItem(under)) under = under->parentItem();
        if (under && isBrickItem(under) && under->isSelected()) {
            QSet<QString> sel;
            for (QGraphicsItem* it : scene()->selectedItems())
                if (isBrickItem(it)) sel.insert(it->data(kBrickDataGuid).toString());
            if (core::pinnedAmong(sel, map_->sidecar.modules, editingModuleId_)) {
                pinnedDragBlocked_ = true;
            } else if (!editingModuleId_.isEmpty()) {
                // Editing: remember the outline, to tell when a part leaves it.
                editOutlineAtPress_ = editedModuleFrameStuds();
                if (editOutlineAtPress_) {
                    const double p = rendering::kModuleEditPadStuds;
                    editOutlineAtPress_ = editOutlineAtPress_->adjusted(p, p, -p, -p);
                }
                for (const auto& L : map_->layers())
                    if (L && L->kind() == core::LayerKind::Brick)
                        for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks)
                            if (sel.contains(b.guid)) editAreasAtPress_.insert(b.guid, b.displayArea);
            }
        }
    }
    if (e->button() == Qt::LeftButton) {
        captureDragStart();
        // Master-brick snap anchor (BlueBrick-style): remember WHICH brick
        // was clicked and which of its connections was nearest. That one
        // connection is the sole snap lead for the whole drag.
        captureGrabAnchor(lastMouseScenePos_);
    }
}

void MapView::mouseMoveEvent(QMouseEvent* e) {
    if (clicksTaken() && !panning_) {
        e->accept();
        return;
    }
    snapMods_ = e->modifiers();
    lastMouseScenePos_ = mapToScene(e->pos());

    if (carDrag_) {
        moveCarDrag(lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud, e->pos());
        e->accept();
        return;
    }

    // Over a bend handle: a hand says it can be dragged.
    if (e->buttons() == Qt::NoButton) {
        const bool over = bendHandleAt(e->pos()) >= 0;
        if (over != overBendHandle_) {
            overBendHandle_ = over;
            if (over) viewport()->setCursor(Qt::OpenHandCursor);
            else viewport()->unsetCursor();
        }
    }

    // A pinned module in the selection: no drag (said once).
    if (pinnedDragBlocked_ && (e->buttons() & Qt::LeftButton)) {
        if (!pinnedDragTold_) {
            pinnedDragTold_ = true;
            selectionMayMove();
        }
        e->accept();
        return;
    }

    if (gridOriginDragging_) {
        const QPoint cell = gridCellAt(lastMouseScenePos_);
        if (cell != gridDragLastCell_) {
            gridDragLastCell_ = cell;
            setGridOrigin(gridOriginBefore_ + (cell - gridDragStartCell_));
        }
        e->accept();
        return;
    }

    if (flex_ && (e->buttons() & Qt::LeftButton)) {
        sampleSnapSpeed(flexSnap_, e->position());
        bendFlexTo(lastMouseScenePos_ / rendering::SceneBuilder::kPixelsPerStud, false);
        e->accept();
        return;
    }

    // Live update of a ruler endpoint drag: mutate the model in-place so
    // the scene re-renders the line at the new position; commit a real
    // undoable command on release. We don't push a command per
    // mouse-move because the undo stack would balloon.
    if (draggingRulerEndpoint_ && (e->buttons() & Qt::LeftButton) && map_) {
        rulerEndpointDragLast_ = mapToScene(e->pos());
        const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
        QPointF target(rulerEndpointDragLast_.x() / pxPerStud,
                       rulerEndpointDragLast_.y() / pxPerStud);
        target = gridPoint(target);
        if (auto* L = map_->layers()[rulerEndpointLayer_].get();
            L && L->kind() == core::LayerKind::Ruler) {
            auto& RL = static_cast<core::LayerRuler&>(*L);
            for (auto& any : RL.rulers) {
                if (rulerEndpointIndex_ == 2) {
                    // Offset or radius, live (BlueBrick ScaleRuler).
                    const QString& g = any.kind == core::RulerKind::Linear ? any.linear.guid : any.circular.guid;
                    if (g != rulerEndpointGuid_) continue;
                    edit::setRulerScale(any, edit::scaledRulerValue(any, rulerEndpointDragLast_ / pxPerStud));
                    break;
                }
                if (any.kind != core::RulerKind::Linear) continue;
                if (any.linear.guid != rulerEndpointGuid_) continue;
                if (rulerEndpointIndex_ == 0) any.linear.point1 = target;
                else                          any.linear.point2 = target;
                const QPointF& p1 = any.linear.point1;
                const QPointF& p2 = any.linear.point2;
                const QPointF tl(std::min(p1.x(), p2.x()), std::min(p1.y(), p2.y()));
                const QPointF br(std::max(p1.x(), p2.x()), std::max(p1.y(), p2.y()));
                any.linear.displayArea = QRectF(tl, br);
                break;
            }
            rebuildScene();
        }
        e->accept();
        return;
    }
    // While dragging a selected brick, cursor hint "drop here to delete" when
    // the pointer leaves the viewport (over any dock — typically the Parts
    // panel on the left). Restore on re-entry so in-scene dragging keeps the
    // normal arrow/hand cursor.
    if (!dragStart_.empty() && (e->buttons() & Qt::LeftButton)) {
        if (!viewport()->rect().contains(e->pos())) setCursor(Qt::ForbiddenCursor);
        else                                         unsetCursor();
    }

    // Live ruler tooltip: while dragging in one of the ruler tools,
    // show the current length (linear) or radius (circular) in the
    // status bar so the user knows how long the ruler will be before
    // they release.
    if (drawingRuler_ && (e->buttons() & Qt::LeftButton)) {
        const QPointF endScene = mapToScene(e->pos());
        // Live preview: a line (or circle) plus a near-cursor label
        // showing the current length / radius. Status-bar message is
        // also kept as a backup for users who hide the floating label.
        updateRulerPreview(endScene);
        const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
        const QPointF dStuds((endScene.x() - rulerStart_.x()) / pxPerStud,
                             (endScene.y() - rulerStart_.y()) / pxPerStud);
        const double lenStuds = std::hypot(dStuds.x(), dStuds.y());
        const double lenMm = lenStuds * 8.0;
        QString unit;
        if (lenMm >= 1000) unit = QStringLiteral("%1 m").arg(lenMm / 1000.0, 0, 'f', 2);
        else               unit = QStringLiteral("%1 mm").arg(lenMm, 0, 'f', 0);
        if (auto* mw = window())
            if (auto* sb = mw->findChild<QStatusBar*>())
                sb->showMessage(tool_ == Tool::DrawLinearRuler
                    ? tr("Ruler length: %1 studs  (%2)").arg(lenStuds, 0, 'f', 1).arg(unit)
                    : tr("Ruler radius: %1 studs  (%2)").arg(lenStuds, 0, 'f', 1).arg(unit),
                    1200);
    }

    // Continue a paint/erase stroke as long as the left button is held down
    // and we're in a paint tool. Group each cell change as its own command so
    // Ctrl+Z rolls back one cell at a time (matches vanilla BlueBrick's
    // per-click behaviour).
    if (map_ && areaMoveLayer_ >= 0 && areaMoveLayer_ < static_cast<int>(map_->layers().size())
        && (e->buttons() & Qt::LeftButton)) {
        auto* L = map_->layers()[areaMoveLayer_].get();
        if (L && L->kind() == core::LayerKind::Area) {
            auto* area = static_cast<core::LayerArea*>(L);
            const double cell = std::max(1, area->areaCellSizeInStud) * rendering::SceneBuilder::kPixelsPerStud;
            const QPointF sp = mapToScene(e->pos());
            const QPoint at(static_cast<int>(std::floor(sp.x() / cell)), static_cast<int>(std::floor(sp.y() / cell)));
            if (at != areaMoveLast_) {
                areaMoveLast_ = at;
                area->cells = areaMoveOriginal_;
                for (auto& c : area->cells) {
                    c.x += at.x() - areaMoveStart_.x();
                    c.y += at.y() - areaMoveStart_.y();
                }
                rebuildScene();
            }
        }
        e->accept();
        return;
    }
    if (map_ && (tool_ == Tool::PaintArea || tool_ == Tool::EraseArea)
        && (e->buttons() & Qt::LeftButton)) {
        int targetLayer = -1;
        core::LayerArea* target = nullptr;
        for (int i = static_cast<int>(map_->layers().size()) - 1; i >= 0; --i) {
            auto* L = map_->layers()[i].get();
            if (L && L->kind() == core::LayerKind::Area && L->visible) {
                targetLayer = i; target = static_cast<core::LayerArea*>(L); break;
            }
        }
        if (target) {
            const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
            const QPointF sp = mapToScene(e->pos());
            const double cell = std::max(1, target->areaCellSizeInStud) * pxPerStud;
            const int cx = static_cast<int>(std::floor(sp.x() / cell));
            const int cy = static_cast<int>(std::floor(sp.y() / cell));
            const QPoint k(cx, cy);
            if (!strokeCellsTouched_.contains(k)) {
                strokeCellsTouched_.insert(k);
                std::vector<edit::PaintAreaCellsCommand::Change> chg;
                chg.push_back({ cx, cy,
                    tool_ == Tool::PaintArea ? std::optional<QColor>(paintColor_)
                                              : std::nullopt });
                undoStack_->push(new edit::PaintAreaCellsCommand(*map_, targetLayer, std::move(chg)));  // indexChanged handler rebuilds the scene
            }
        }
        e->accept();
        return;
    }
    if (panning_ && (e->buttons() & Qt::MiddleButton)) {
        const QPoint delta = e->pos() - panAnchor_;
        panAnchor_ = e->pos();
        // Scroll by the delta — negated because scrolling right *shows* the
        // left side, i.e. moves scene content the opposite way of the cursor.
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        e->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(e);
    // After Qt has translated every selected movable item by the mouse
    // delta, run connection snap as a single rigid group shift. This
    // guarantees connections win over the per-item grid snap and keeps
    // a multi-brick group perfectly aligned while snapping.
    if (!dragStart_.empty() && (e->buttons() & Qt::LeftButton)) {
        sampleSnapSpeed(dragSnap_, e->position());
        applyLiveConnectionSnap();
        // Module frames and names, rulers fixed to the parts, circuits and
        // the like follow the drag every frame, not only the drop.
        refreshLiveFollowers();
    } else if (!annoItemsAtPress_.empty() && (e->buttons() & Qt::LeftButton)) {
        applyAnnoGridSnap();
    }
}

void MapView::mouseReleaseEvent(QMouseEvent* e) {
    if (clicksTaken() && e->button() != Qt::MiddleButton) {
        e->accept();
        return;
    }
    snapMods_ = e->modifiers();
    if (carDrag_ && e->button() == Qt::LeftButton) {
        endCarDrag(e->globalPosition().toPoint());
        e->accept();
        return;
    }
    if (areaMoveLayer_ >= 0 && e->button() == Qt::LeftButton) {
        const int li = areaMoveLayer_;
        areaMoveLayer_ = -1;
        if (map_ && li < static_cast<int>(map_->layers().size())) {
            auto* L = map_->layers()[li].get();
            if (L && L->kind() == core::LayerKind::Area) static_cast<core::LayerArea*>(L)->cells = areaMoveOriginal_;
            const QPoint d = areaMoveLast_ - areaMoveStart_;
            if (!d.isNull()) undoStack_->push(new edit::MoveAreaCommand(*map_, li, d.x(), d.y()));
            else rebuildScene();
        }
        areaMoveOriginal_.clear();
        e->accept();
        return;
    }
    if (gridOriginDragging_ && e->button() == Qt::LeftButton) {
        gridOriginDragging_ = false;
        unsetCursor();
        const QPoint delta = gridDragLastCell_ - gridDragStartCell_;
        setGridOrigin(gridOriginBefore_);  // the command applies the move
        if (!delta.isNull())
            undoStack_->push(new edit::MoveGridOriginCommand(*map_, gridLayer_, delta.x(), delta.y()));
        e->accept();
        return;
    }
    if (flex_ && e->button() == Qt::LeftButton) {
        // The release settles the join (no speed gate), so it links.
        if (flexMoved_) bendFlexTo(mapToScene(e->pos()) / rendering::SceneBuilder::kPixelsPerStud, true);
        finishFlexMove();
        e->accept();
        return;
    }
    if (e->button() == Qt::MiddleButton && panning_) {
        panning_ = false;
        unsetCursor();
        e->accept();
        return;
    }
    // End an endpoint drag: restore the pre-drag value and push a real
    // undo command with the final position, so the entire drag becomes
    // ONE undo step.
    if (e->button() == Qt::LeftButton && draggingRulerEndpoint_ && map_) {
        draggingRulerEndpoint_ = false;
        const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
        QPointF finalStuds(rulerEndpointDragLast_.x() / pxPerStud,
                           rulerEndpointDragLast_.y() / pxPerStud);
        finalStuds = gridPoint(finalStuds);
        if (rulerEndpointIndex_ == 2) {
            // The live edit goes back; one command makes it for good.
            restoreRulerScale();
            const QPointF at = rulerEndpointDragLast_ / pxPerStud;  // not on the grid, as BlueBrick
            const double value = rulerScaleOriginal_ ? edit::scaledRulerValue(*rulerScaleOriginal_, at) : 0.0;
            const double before = !rulerScaleOriginal_ ? value
                                  : rulerScaleOriginal_->kind == core::RulerKind::Circular ? rulerScaleOriginal_->circular.radius
                                                                                           : rulerScaleOriginal_->linear.offsetDistance;
            if (rulerScaleOriginal_ && std::abs(value - before) > 1e-6)
                undoStack_->push(new edit::ScaleRulerCommand(*map_, rulerEndpointLayer_, rulerEndpointGuid_, value));
            else
                rebuildScene();
        } else
        // Restore pre-drag value so the command's redo() captures the
        // correct `before_` state. Without this the live in-place
        // mutation would fool the command into thinking nothing changed.
        if (auto* L = map_->layers()[rulerEndpointLayer_].get();
            L && L->kind() == core::LayerKind::Ruler) {
            auto& RL = static_cast<core::LayerRuler&>(*L);
            for (auto& any : RL.rulers) {
                if (any.kind != core::RulerKind::Linear) continue;
                if (any.linear.guid != rulerEndpointGuid_) continue;
                if (rulerEndpointIndex_ == 0)
                    any.linear.point1 = rulerEndpointOriginalStuds_;
                else
                    any.linear.point2 = rulerEndpointOriginalStuds_;
                const QPointF& p1 = any.linear.point1;
                const QPointF& p2 = any.linear.point2;
                const QPointF tl(std::min(p1.x(), p2.x()), std::min(p1.y(), p2.y()));
                const QPointF br(std::max(p1.x(), p2.x()), std::max(p1.y(), p2.y()));
                any.linear.displayArea = QRectF(tl, br);
                break;
            }
        }
        if (rulerEndpointIndex_ == 2) {
            // Scaled above.
        } else if (finalStuds != rulerEndpointOriginalStuds_) {
            undoStack_->push(new edit::MoveRulerEndpointCommand(
                *map_, rulerEndpointLayer_, rulerEndpointGuid_,
                rulerEndpointIndex_, finalStuds));  // the undo handler rebuilds
        } else {
            rebuildScene();  // put back the live-dragged ruler
        }
        // Reselect the ruler so subsequent endpoint drags work.
        for (QGraphicsItem* it : scene()->items()) {
            if (it->data(2).toString() == QStringLiteral("ruler")
                && it->data(1).toString() == rulerEndpointGuid_) {
                it->setSelected(true);
            }
        }
        e->accept();
        return;
    }
    // "Drag out to delete": if the user started a drag in Select mode and
    // released outside the map viewport (typically over the Parts panel or
    // any other dock), treat it as a delete rather than a move.
    if (e->button() == Qt::LeftButton && !dragStart_.empty()
        && !viewport()->rect().contains(e->pos())) {
        clearGrabAnchor();
        dragStart_.clear();
        QGraphicsView::mouseReleaseEvent(e);
        deleteSelected();
        e->accept();
        return;
    }
    if (e->button() == Qt::LeftButton && drawingRuler_ && map_) {
        drawingRuler_ = false;
        clearRulerPreview();
        const QPointF endScene = mapToScene(e->pos());
        const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
        // Find or implicitly create a ruler layer.
        int targetLayer = -1;
        for (int i = 0; i < static_cast<int>(map_->layers().size()); ++i) {
            if (map_->layers()[i]->kind() == core::LayerKind::Ruler) { targetLayer = i; break; }
        }
        // (One made here goes with the ruler: one step to undo.)
        const bool fresh = targetLayer < 0;
        if (fresh) targetLayer = static_cast<int>(map_->layers().size());

        core::LayerRuler::AnyRuler any;
        QPointF p1(rulerStart_.x() / pxPerStud, rulerStart_.y() / pxPerStud);
        QPointF p2(endScene.x()    / pxPerStud, endScene.y()    / pxPerStud);
        // Both ends on the nearest grid point, as BlueBrick draws them
        // (the start was put there on the press; Alt draws freely).
        p2 = gridPoint(p2);

        if (tool_ == Tool::DrawLinearRuler) {
            any.kind = core::RulerKind::Linear;
            any.linear.point1 = p1;
            any.linear.point2 = p2;
            const QPointF tl(std::min(p1.x(), p2.x()), std::min(p1.y(), p2.y()));
            const QPointF br(std::max(p1.x(), p2.x()), std::max(p1.y(), p2.y()));
            any.linear.displayArea = QRectF(tl, br);
            any.linear.color = core::ColorSpec::fromKnown(QColor(Qt::black), QStringLiteral("Black"));
            any.linear.lineThickness = 1.0f;
            any.linear.displayDistance = true;
            any.linear.displayUnit = true;
        } else {
            any.kind = core::RulerKind::Circular;
            any.circular.center = p1;
            const QPointF d = p2 - p1;
            const double r = std::hypot(d.x(), d.y());
            any.circular.radius = static_cast<float>(r);
            any.circular.displayArea = QRectF(p1.x() - r, p1.y() - r, 2 * r, 2 * r);
            any.circular.color = core::ColorSpec::fromKnown(QColor(Qt::black), QStringLiteral("Black"));
            any.circular.lineThickness = 1.0f;
            any.circular.displayDistance = true;
            any.circular.displayUnit = true;
        }
        // (The indexChanged handler rebuilds the scene.)
        auto* add = new edit::AddRulerItemCommand(*map_, targetLayer, std::move(any));
        if (fresh) {
            undoStack_->beginMacro(add->text());
            undoStack_->push(new edit::AddLayerCommand(*map_, core::LayerKind::Ruler, -1, tr("Rulers")));
        }
        undoStack_->push(add);
        if (fresh) undoStack_->endMacro();
        e->accept();
        return;
    }
    QGraphicsView::mouseReleaseEvent(e);
    if (e->button() == Qt::LeftButton) {
        pinnedDragBlocked_ = false;
        commitDragIfMoved();
        liveMoved_ = false;
        // Editing a module: parts dragged clear of it may leave it.
        checkPartsLeftModule();
        clearGrabAnchor();
        // Drag is done; clear the "live snap active" indicator so the
        // selection outline returns to its normal yellow color.
        liveSnapActive_ = false; liveSnapMovingScene_.reset();
        refreshSelectionOverlay();
    }
}

void MapView::clearRulerPreview() {
    if (rulerPreviewShape_) {
        scene()->removeItem(rulerPreviewShape_);
        delete rulerPreviewShape_;
        rulerPreviewShape_ = nullptr;
    }
    if (rulerPreviewLabel_) {
        scene()->removeItem(rulerPreviewLabel_);
        delete rulerPreviewLabel_;
        rulerPreviewLabel_ = nullptr;
    }
}

void MapView::updateRulerPreview(QPointF endScene) {
    clearRulerPreview();
    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    // Apply the same grid snap the release-time commit will use, so the
    // preview line matches what the user actually gets on release.
    endScene = gridPoint(endScene / pxPerStud) * pxPerStud;
    const QPointF d = endScene - rulerStart_;
    const double lenScene = std::hypot(d.x(), d.y());
    const double lenStuds = lenScene / pxPerStud;
    const double lenMm    = lenStuds * 8.0;

    if (tool_ == Tool::DrawLinearRuler) {
        auto* line = new QGraphicsLineItem(QLineF(rulerStart_, endScene));
        QPen pen(QColor(20, 20, 20, 200));
        pen.setWidthF(1.5); pen.setCosmetic(true);
        line->setPen(pen);
        line->setZValue(1e8);
        scene()->addItem(line);
        rulerPreviewShape_ = line;
    } else if (tool_ == Tool::DrawCircularRuler) {
        auto* ell = new QGraphicsEllipseItem(QRectF(
            rulerStart_.x() - lenScene, rulerStart_.y() - lenScene,
            lenScene * 2.0, lenScene * 2.0));
        QPen pen(QColor(20, 20, 20, 200));
        pen.setWidthF(1.5); pen.setCosmetic(true);
        ell->setPen(pen);
        ell->setBrush(Qt::NoBrush);
        ell->setZValue(1e8);
        scene()->addItem(ell);
        rulerPreviewShape_ = ell;
    }

    QString unit;
    if (lenMm >= 1000) unit = QStringLiteral("%1 m").arg(lenMm / 1000.0, 0, 'f', 2);
    else               unit = QStringLiteral("%1 mm").arg(lenMm, 0, 'f', 0);
    const QString text = (tool_ == Tool::DrawLinearRuler)
        ? tr("%1 studs (%2)").arg(lenStuds, 0, 'f', 1).arg(unit)
        : tr("r=%1 studs (%2)").arg(lenStuds, 0, 'f', 1).arg(unit);

    rulerPreviewLabel_ = new QGraphicsSimpleTextItem(text);
    QFont f = rulerPreviewLabel_->font();
    f.setPointSizeF(std::max(8.0, f.pointSizeF()));
    rulerPreviewLabel_->setFont(f);
    rulerPreviewLabel_->setBrush(QColor(20, 20, 20));
    rulerPreviewLabel_->setZValue(1e8 + 1);
    rulerPreviewLabel_->setPos(endScene + QPointF(12.0, 12.0));
    scene()->addItem(rulerPreviewLabel_);
}

void MapView::updateVenueDrawPreview(QPointF /*hoverScenePos*/) {
    // Draw / refresh the in-progress polygon as a dashed outline so the
    // user sees what they're building. Persistent scene item; replaced on
    // every click.
    if (venueDrawPreview_) {
        scene()->removeItem(venueDrawPreview_);
        delete venueDrawPreview_;
        venueDrawPreview_ = nullptr;
    }
    if (venueDrawPoints_.isEmpty()) return;
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    QPainterPath path;
    path.moveTo(venueDrawPoints_.first() * px);
    for (int i = 1; i < venueDrawPoints_.size(); ++i) path.lineTo(venueDrawPoints_[i] * px);
    venueDrawPreview_ = new QGraphicsPathItem(path);
    QPen pen(QColor(230, 40, 40));
    pen.setWidthF(2.0); pen.setCosmetic(true); pen.setStyle(Qt::DashLine);
    venueDrawPreview_->setPen(pen);
    venueDrawPreview_->setZValue(1e8);
    scene()->addItem(venueDrawPreview_);
}

void MapView::finishVenueDraw() {
    if (!map_) { venueDrawPoints_.clear(); return; }
    if (venueDrawPoints_.size() < 3) {
        venueDrawPoints_.clear();
        updateVenueDrawPreview();
        if (auto* mw = window())
            if (auto* sb = mw->findChild<QStatusBar*>())
                sb->showMessage(tr("A venue needs at least 3 corners"), 2500);
        return;
    }

    core::Venue v = map_->sidecar.venue.value_or(core::Venue{});
    v.enabled = true;

    if (tool_ == Tool::DrawVenueOutline) {
        // Replace outline: one VenueEdge per polygon side (closed loop).
        v.edges.clear();
        for (int i = 0; i < venueDrawPoints_.size(); ++i) {
            const QPointF a = venueDrawPoints_[i];
            const QPointF b = venueDrawPoints_[(i + 1) % venueDrawPoints_.size()];
            core::VenueEdge e;
            e.polyline = { a, b };
            e.kind = core::EdgeKind::Wall;
            v.edges.push_back(e);
        }
    } else {   // DrawVenueObstacle
        core::VenueObstacle ob;
        ob.polygon = venueDrawPoints_;
        v.obstacles.push_back(ob);
    }

    undoStack_->push(new edit::SetVenueCommand(*map_, std::make_optional(v)));
    venueDrawPoints_.clear();
    updateVenueDrawPreview();

    // Drop back to Select so normal editing resumes after a polygon lands.
    tool_ = Tool::Select;

    if (auto* mw = window())
        if (auto* sb = mw->findChild<QStatusBar*>())
            sb->showMessage(tr("Venue updated"), 2000);
}

void MapView::keyPressEvent(QKeyEvent* e) {
    // Run mode: no key moves, turns or deletes parts; Escape goes back to building.
    if (routeDraft_) {
        if (e->key() == Qt::Key_Escape) cancelRouteDraft();
        e->accept();
        return;
    }
    if (carDrag_ && e->key() == Qt::Key_Escape) {
        cancelCarDrag();
        e->accept();
        return;
    }
    if (placePick_) {
        if (e->key() == Qt::Key_Escape) cancelPlacePick();
        e->accept();
        return;
    }
    if (!placingTrain_.isEmpty()) {
        if (e->key() == Qt::Key_Escape) cancelTrainPlacing();
        e->accept();
        return;
    }
    if (runMode_) {
        if (e->key() == Qt::Key_Escape) setRunMode(false);
        e->accept();
        return;
    }
    if (!map_) { QGraphicsView::keyPressEvent(e); return; }
    // Venue-draw commit/cancel keys.
    if (tool_ == Tool::DrawVenueOutline || tool_ == Tool::DrawVenueObstacle) {
        if (e->key() == Qt::Key_Return || e->key() == Qt::Key_Enter) {
            finishVenueDraw();
            e->accept();
            return;
        }
        if (e->key() == Qt::Key_Escape) {
            venueDrawPoints_.clear();
            updateVenueDrawPreview();
            tool_ = Tool::Select;
            e->accept();
            return;
        }
    }
    if (e->key() == Qt::Key_Escape && !editingModuleId_.isEmpty()) {
        setEditingModule({});
        e->accept();
        return;
    }
    if (e->key() == Qt::Key_Delete || e->key() == Qt::Key_Backspace) {
        deleteSelected();
        e->accept();
        return;
    }
    if (e->key() == Qt::Key_R) {
        // By the toolbar's turn step (90° unless changed), as the web does:
        // R turns left, Shift+R right, as Edit > Transform's items do (in
        // the window those catch the key first).
        const auto step = static_cast<float>(rotationStepDegrees());
        rotateSelected(e->modifiers().testFlag(Qt::ShiftModifier) ? step : -step);
        e->accept();
        return;
    }
    // Arrow keys: the selection to the next grid line that way (a stud
    // with the grid off).
    if (e->key() == Qt::Key_Left  || e->key() == Qt::Key_Right ||
        e->key() == Qt::Key_Up    || e->key() == Qt::Key_Down) {
        int dx = 0, dy = 0;
        if (e->key() == Qt::Key_Left)  dx = -1;
        if (e->key() == Qt::Key_Right) dx =  1;
        if (e->key() == Qt::Key_Up)    dy = -1;
        if (e->key() == Qt::Key_Down)  dy =  1;
        nudgeSelectionStep(dx, dy);
        e->accept();
        return;
    }
    QGraphicsView::keyPressEvent(e);
}

std::optional<QPointF> MapView::selectionSnapRef() const {
    if (!map_) return std::nullopt;
    const auto& layers = map_->layers();
    // The first picked part, in sheet order, by its snap corner.
    const core::Brick* lead = nullptr;
    int leadLi = -1;
    std::ptrdiff_t leadAt = 0;
    std::optional<QPointF> anno;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        const int li = it->data(kBrickDataLayerIndex).toInt();
        const QString guid = it->data(kBrickDataGuid).toString();
        if (isLabelItem(it)) {
            if (!anno) anno = it->scenePos() / studToPx();
            continue;
        }
        if (li < 0 || li >= static_cast<int>(layers.size()) || !layers[li]) continue;
        const auto* L = layers[li].get();
        if (isBrickItem(it) && L->kind() == core::LayerKind::Brick) {
            const auto& bricks = static_cast<const core::LayerBrick&>(*L).bricks;
            for (std::size_t i = 0; i < bricks.size(); ++i) {
                if (bricks[i].guid != guid) continue;
                const auto at = static_cast<std::ptrdiff_t>(i);
                if (!lead || li < leadLi || (li == leadLi && at < leadAt)) {
                    lead = &bricks[i];
                    leadLi = li;
                    leadAt = at;
                }
                break;
            }
        } else if (!anno && isTextItem(it) && L->kind() == core::LayerKind::Text) {
            for (const auto& c : static_cast<const core::LayerText&>(*L).textCells)
                if (c.guid == guid) anno = c.displayArea.topLeft();
        } else if (!anno && isRulerItem(it) && L->kind() == core::LayerKind::Ruler) {
            for (const auto& any : static_cast<const core::LayerRuler&>(*L).rulers) {
                if (any.kind == core::RulerKind::Linear && any.linear.guid == guid) anno = any.linear.point1;
                if (any.kind == core::RulerKind::Circular && any.circular.guid == guid) anno = any.circular.center;
            }
        }
    }
    if (lead)
        return parts::placement::grabSnapCorner(static_cast<const core::LayerBrick&>(*layers[leadLi]), *lead, parts_);
    return anno;
}

void MapView::nudgeSelectionStep(int dx, int dy) {
    if (dx == 0 && dy == 0) return;
    const double step = snapStepStuds_;
    const std::optional<QPointF> ref = step > 0.0 ? selectionSnapRef() : std::nullopt;
    if (!ref) {
        nudgeSelected(step > 0.0 ? dx * step : dx, step > 0.0 ? dy * step : dy);
        return;
    }
    const QPointF delta = gridsnap::nudgeCorner(*ref, dx, dy, step, snapMode_) - *ref;
    nudgeSelected(delta.x(), delta.y());
}

void MapView::nudgeSelected(double dxStuds, double dyStuds) {
    if (!map_ || (dxStuds == 0.0 && dyStuds == 0.0)) return;
    if (!selectionMayMove()) return;
    const QPointF delta(dxStuds, dyStuds);
    std::vector<edit::MoveBricksCommand::Entry> brickEntries;

    // Nudge also moves selected rulers, text + labels. Collect the ruler guids
    // we've already handled so nudging a multi-piece ruler (seg1+seg2+
    // label) only fires one command.
    QSet<QString> rulerSeen;
    QSet<QString> labelSeen;
    struct RulerHit { int li; QString guid; bool text; };
    std::vector<RulerHit> rulerHits;
    QStringList labelIds;

    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (isBrickItem(it)) {
            const int li = it->data(kBrickDataLayerIndex).toInt();
            const QString guid = it->data(kBrickDataGuid).toString();
            if (li < 0 || li >= static_cast<int>(map_->layers().size())) continue;
            auto* L = map_->layers()[li].get();
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            for (const auto& b : static_cast<core::LayerBrick&>(*L).bricks) {
                if (b.guid != guid) continue;
                edit::MoveBricksCommand::Entry e;
                e.ref.layerIndex = li;
                e.ref.guid = guid;
                e.beforeTopLeft = b.displayArea.topLeft();
                e.afterTopLeft  = b.displayArea.topLeft() + delta;
                brickEntries.push_back(e);
                break;
            }
        } else if (isRulerItem(it) || isTextItem(it)) {
            const QString guid = it->data(kBrickDataGuid).toString();
            if (guid.isEmpty() || rulerSeen.contains(guid)) continue;
            rulerSeen.insert(guid);
            rulerHits.push_back({ it->data(kBrickDataLayerIndex).toInt(), guid, isTextItem(it) });
        } else if (isLabelItem(it)) {
            const QString guid = it->data(kBrickDataGuid).toString();
            if (guid.isEmpty() || labelSeen.contains(guid)) continue;
            labelSeen.insert(guid);
            labelIds.append(guid);
        }
    }
    if (brickEntries.empty() && rulerHits.empty() && labelIds.isEmpty()) return;

    undoStack_->beginMacro(tr("Move selection"));
    if (!brickEntries.empty()) {
        undoStack_->push(new edit::MoveBricksCommand(*map_, std::move(brickEntries)));
    }
    for (const auto& h : rulerHits) {
        if (h.text) undoStack_->push(new edit::MoveTextCellCommand(*map_, h.li, h.guid, delta));
        else undoStack_->push(new edit::MoveRulerItemCommand(*map_, h.li, h.guid, delta));
    }
    for (const QString& id : labelIds) {
        undoStack_->push(new edit::MoveAnchoredLabelCommand(*map_, id, delta));
    }
    undoStack_->endMacro();
}

void MapView::rotateSelected(float degrees) {
    if (!map_) return;
    if (!selectionMayMove()) return;
    // Every selected brick turns around the selection's pivot: for a single
    // brick that's its own sprite centre (BlueBrick's pivot), so it turns
    // in place. The displayArea follows the rotated hull.
    // Picked text and rulers turn with them (BlueBrick RotateText and
    // RotateRulers).
    struct Hit { int li; const core::Brick* brick; QPointF centre; };
    std::vector<Hit> hits;
    std::vector<std::pair<int, const core::TextCell*>> texts;
    std::vector<std::pair<int, const core::LayerRuler::AnyRuler*>> rulers;
    QSet<QString> annoSeen;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        const int li = it->data(kBrickDataLayerIndex).toInt();
        const QString guid = it->data(kBrickDataGuid).toString();
        if (li < 0 || li >= static_cast<int>(map_->layers().size())) continue;
        auto* L = map_->layers()[li].get();
        if (L && (isTextItem(it) || isRulerItem(it)) && !annoSeen.contains(guid)) {
            annoSeen.insert(guid);
            if (L->kind() == core::LayerKind::Text)
                for (const auto& c : static_cast<const core::LayerText&>(*L).textCells)
                    if (c.guid == guid) texts.emplace_back(li, &c);
            if (L->kind() == core::LayerKind::Ruler)
                for (const auto& r : static_cast<const core::LayerRuler&>(*L).rulers)
                    if ((r.kind == core::RulerKind::Linear ? r.linear.guid : r.circular.guid) == guid)
                        rulers.emplace_back(li, &r);
            continue;
        }
        if (!isBrickItem(it)) continue;
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        for (const auto& b : static_cast<core::LayerBrick&>(*L).bricks) {
            if (b.guid != guid) continue;
            hits.push_back({ li, &b, parts::placement::imageCentre(b, parts_) });
            break;
        }
    }
    const std::size_t count = hits.size() + texts.size() + rulers.size();
    if (count == 0) return;

    // The pivot (BlueBrick RotateItems): one item turns about its own
    // centre; several about the centre of their bounding box, worked out
    // afresh each turn. (RotateItems keeps sLastCenter for the next turn,
    // but its redo re-selects the items, which clears it: vanilla, run
    // through scripts/bluebrick-oracle/bbrotate.cs, never reuses it.)
    QRectF box;
    for (const auto& h : hits) box = box.united(h.brick->displayArea);
    for (const auto& [li, c] : texts) box = box.united(c->displayArea);
    for (const auto& [li, r] : rulers)
        box = box.united(r->kind == core::RulerKind::Linear ? r->linear.displayArea : r->circular.displayArea);
    QPointF pivot = box.center();
    if (count == 1) {
        if (!hits.empty()) pivot = hits.front().centre;
        else if (!texts.empty()) pivot = texts.front().second->displayArea.center();
        else pivot = edit::rulerCentre(*rulers.front().second);
    }

    // Parts joined to other track step round that join instead, so they
    // stay connected (RotateBrick).
    std::optional<edit::ConnectedTurn> joined;
    if (texts.empty() && rulers.empty()) {
        std::vector<Hit> ordered = hits;
        std::sort(ordered.begin(), ordered.end(), [](const Hit& a, const Hit& b) {
            return a.li != b.li ? a.li < b.li : a.brick < b.brick;  // sheet order
        });
        std::vector<const core::Brick*> picked;
        picked.reserve(ordered.size());
        for (const auto& h : ordered) picked.push_back(h.brick);
        joined = edit::connectedTurn(*map_, picked, degrees > 0 ? 1 : -1, parts_);
        if (joined) degrees = static_cast<float>(joined->degrees);
    }

    std::vector<edit::RotateBricksCommand::Entry> rotates;
    std::vector<core::Brick> turnedBricks;
    turnedBricks.reserve(hits.size());
    for (const auto& h : hits) {
        core::Brick turned = *h.brick;
        turned.orientation = h.brick->orientation + degrees;
        parts::placement::placeByImageCentre(
            turned, pivot + parts::placement::rotated(h.centre - pivot, degrees), parts_);
        turnedBricks.push_back(turned);
    }
    if (joined) {
        // Moved so the new connection sits where the old join was.
        QPointF shift;
        for (const auto& t : turnedBricks)
            if (t.guid == joined->brickGuid)
                shift = joined->at - parts::placement::connectionWorld(t, joined->connection, parts_);
        for (auto& t : turnedBricks) t.displayArea.translate(shift);
    }
    for (std::size_t i = 0; i < hits.size(); ++i) {
        const auto& h = hits[i];
        const core::Brick& turned = turnedBricks[i];
        edit::RotateBricksCommand::Entry r;
        r.ref.layerIndex = h.li;
        r.ref.guid = h.brick->guid;
        r.beforeOrientation = h.brick->orientation;
        r.afterOrientation  = turned.orientation;
        r.beforeArea = h.brick->displayArea;
        r.afterArea  = turned.displayArea;
        rotates.push_back(r);
    }
    std::vector<edit::ReplaceAnnotationsCommand::TextEntry> textTurns;
    textTurns.reserve(texts.size());
    for (const auto& [li, c] : texts) textTurns.push_back({ li, *c, edit::rotatedTextCell(*c, pivot, degrees) });
    std::vector<edit::ReplaceAnnotationsCommand::RulerEntry> rulerTurns;
    rulerTurns.reserve(rulers.size());
    for (const auto& [li, r] : rulers) rulerTurns.push_back({ li, *r, edit::rotatedRuler(*r, pivot, degrees) });
    if (textTurns.empty() && rulerTurns.empty()) {
        undoStack_->push(new edit::RotateBricksCommand(*map_, std::move(rotates)));
    } else {
        undoStack_->beginMacro(tr("Turn"));
        if (!rotates.empty()) undoStack_->push(new edit::RotateBricksCommand(*map_, std::move(rotates)));
        undoStack_->push(new edit::ReplaceAnnotationsCommand(*map_, std::move(textTurns), std::move(rulerTurns)));
        undoStack_->endMacro();
    }
    // Selection is preserved automatically by the undoStack indexChanged
    // handler, which rebuilds the scene + reselects every item by guid.
}

void MapView::addPartAtViewCenter(const QString& partKey) {
    if (!map_) return;
    addPartAtScenePos(partKey, mapToScene(viewport()->rect().center()));
}

void MapView::resolvePartPlacement(const QString& partKey, QPointF cursorScenePx,
                                   QPointF* outCentreStuds, float* outOrientation,
                                   bool* outSnapped,
                                   QPointF* outSnapPointScenePx,
                                   snapfeel::Session* session, bool final) const {
    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    QPointF centreStuds(cursorScenePx.x() / pxPerStud, cursorScenePx.y() / pxPerStud);
    float   orientation = 0.0f;
    bool    snapped = false;
    QPointF snapPoint = cursorScenePx;

    if (!map_) {
        if (outCentreStuds) *outCentreStuds = centreStuds;
        if (outOrientation) *outOrientation = orientation;
        if (outSnapped)     *outSnapped = false;
        if (outSnapPointScenePx) *outSnapPointScenePx = snapPoint;
        return;
    }

    QPixmap pm = parts_.pixmap(partKey);
    auto newMeta = parts_.metadata(partKey);
    // Some imports author at higher DPI than the scene's 8 px/stud.
    // Use the part's authored pxPerStud (recorded in <PixelsPerStud>)
    // to convert pixmap pixels back to studs — otherwise a 16 px/stud
    // sprite renders at twice the right size on the map. Guard against
    // a missing/zero value so we never divide by zero.
    const double partPxPerStud = (newMeta && newMeta->pxPerStud > 0)
        ? newMeta->pxPerStud : 8.0;
    const double widthStuds  = pm.isNull() ? 2.0 : pm.width()  / partPxPerStud;
    const double heightStuds = pm.isNull() ? 2.0 : pm.height() / partPxPerStud;

    // Selection anchor: one selected brick, or one placed set (a library
    // group, such as flex track), with a free compatible connection locks
    // the new piece to it. A brick's connections are tried in order; a
    // set's in its <GroupConnectionPreferenceList> order (BlueBrick's
    // getConnectionNextPreferedIndex), so the next flex track goes on the
    // far rail end.
    bool anchoredToSelection = false;
    if (newMeta && newMeta->kind != parts::PartKind::Group) {
        std::vector<const core::Brick*> selected;
        const core::LayerBrick* selectedLayer = nullptr;
        bool oneLayer = true;
        for (QGraphicsItem* it : scene()->selectedItems()) {
            if (!isBrickItem(it)) continue;
            const int li = it->data(kBrickDataLayerIndex).toInt();
            const QString g = it->data(kBrickDataGuid).toString();
            if (li < 0 || li >= static_cast<int>(map_->layers().size())) continue;
            auto* L = map_->layers()[li].get();
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            const auto& BL = static_cast<const core::LayerBrick&>(*L);
            if (selectedLayer && selectedLayer != &BL) oneLayer = false;
            selectedLayer = &BL;
            for (const auto& bb : BL.bricks) {
                if (bb.guid == g) {
                    selected.push_back(&bb);
                    break;
                }
            }
        }
        std::vector<edit::SetEnd> ends;
        if (selected.size() == 1) {
            const auto meta = parts_.metadata(selected.front()->partNumber);
            for (int i = 0; meta && i < meta->connections.size(); ++i)
                ends.push_back({ selected.front(), i });
        } else if (selected.size() > 1 && oneLayer && selectedLayer) {
            // Exactly the parts of one set.
            const QString top = core::topGroup(*selectedLayer, selected.front()->myGroupId);
            const core::Group* set = core::findGroup(*selectedLayer, top);
            bool same = set && !set->partNumber.isEmpty();
            for (const core::Brick* b : selected)
                if (same && core::topGroup(*selectedLayer, b->myGroupId) != top) same = false;
            if (same
                && core::bricksUnder(*selectedLayer, top).size() == static_cast<qsizetype>(selected.size()))
                ends = edit::setAnchorOrder(parts_, set->partNumber, selected);
        }
        for (const edit::SetEnd& end : ends) {
            const core::Brick* anchor = end.brick;
            const int i = end.connection;
            auto anchorMeta = parts_.metadata(anchor->partNumber);
            if (!anchorMeta || i >= anchorMeta->connections.size()) continue;
            const auto& ac = anchorMeta->connections[i];
            if (ac.type.isEmpty()) continue;
            if (i < static_cast<int>(anchor->connections.size())
                && !anchor->connections[i].linkedToId.isEmpty())
                continue;
            int newCi = -1;
            for (int j = 0; j < newMeta->connections.size(); ++j) {
                if (newMeta->connections[j].type == ac.type) {
                    newCi = j;
                    break;
                }
            }
            if (newCi < 0) continue;
            const auto& nc = newMeta->connections[newCi];
            const QPointF anchorCenter = parts::placement::imageCentre(*anchor, parts_);
            const double rA = anchor->orientation * M_PI / 180.0;
            const double caA = std::cos(rA), saA = std::sin(rA);
            const QPointF acWorld(anchorCenter.x() + ac.position.x() * caA - ac.position.y() * saA,
                                  anchorCenter.y() + ac.position.x() * saA + ac.position.y() * caA);
            const double targetAngle = ac.angleDegrees + anchor->orientation;
            double newOrient = targetAngle + 180.0 - nc.angleDegrees;
            newOrient = std::remainder(newOrient, 360.0); // (-180, 180], no loop on absurd angles
            if (newOrient <= -180.0) newOrient += 360.0;
            const double rN = newOrient * M_PI / 180.0;
            const double caN = std::cos(rN), saN = std::sin(rN);
            centreStuds.setX(acWorld.x() - (nc.position.x() * caN - nc.position.y() * saN));
            centreStuds.setY(acWorld.y() - (nc.position.x() * saN + nc.position.y() * caN));
            orientation = static_cast<float>(newOrient);
            anchoredToSelection = true;
            snapped = true;
            snapPoint = QPointF(acWorld.x() * pxPerStud, acWorld.y() * pxPerStud);
            break;
        }
    }

    // Cursor-proximity connection snap: only when not already anchored.
    // Each connection of the new part, at the cursor, against the map's
    // free ends (SnapFeel: reach, hold, speed gate, Alt).
    if (!anchoredToSelection) {
        std::vector<MovingConn> moving;
        std::vector<int> movingIdx;
        if (newMeta) {
            for (int i = 0; i < newMeta->connections.size(); ++i) {
                const auto& c = newMeta->connections[i];
                if (c.type.isEmpty()) continue;
                // The part is centred on the cursor: a connection's distance
                // to the cursor is its distance from the centre.
                moving.push_back({ QStringLiteral("new#%1").arg(i), c.type,
                                   centreStuds + rotatePoint(c.position, orientation),
                                   std::hypot(c.position.x(), c.position.y()),
                                   c.angleDegrees + orientation });
                movingIdx.push_back(i);
            }
        }
        const double reach = connectionSnapReachStuds();
        // Alt only counts in a drag; a click or tap places as usual.
        const bool bypass = session && snapBypassed();
        const auto targets = reach > 0.0 && !bypass && !moving.empty() ? freeTargets(*map_, parts_)
                                                                        : std::vector<FreeTarget>{};
        const SnapPick pick = pickConnectionSnap(moving, targets, reach, session, bypass, final);
        if (pick.applied()) {
            const auto& c = newMeta->connections[movingIdx[pick.moving]];
            const FreeTarget& tc = targets[pick.target];
            const double newOrient = facingOrientation(tc.angle, c.angleDegrees);
            orientation = static_cast<float>(newOrient);
            centreStuds = tc.world - rotatePoint(c.position, newOrient);
            snapPoint = QPointF(tc.world.x() * pxPerStud, tc.world.y() * pxPerStud);
            snapped = true;
        } else if (snapStepStuds_ > 0.0) {
            // The grid, as BlueBrick drops a part from the library: held
            // by the middle of its box, its snap corner lands on the grid.
            core::Brick probe;
            probe.partNumber = partKey;
            probe.orientation = orientation;
            probe.displayArea = QRectF(0, 0, widthStuds, heightStuds);
            parts::placement::placeByAreaCentre(probe, centreStuds, parts_);
            probe.displayArea.translate(
                gridsnap::gridShift(parts::placement::snapCorner(probe, parts_), snapStepStuds_));
            centreStuds = parts::placement::imageCentre(probe, parts_);
        }
    }

    if (outCentreStuds) *outCentreStuds = centreStuds;
    if (outOrientation) *outOrientation = orientation;
    if (outSnapped)     *outSnapped = snapped;
    if (outSnapPointScenePx) *outSnapPointScenePx = snapPoint;
}

void MapView::addPartAtScenePos(const QString& partKey, QPointF sceneCenterPx, snapfeel::Session* dragSnap) {
    if (!map_) return;
    // A part only used inside sets (<NotListedInLibrary>) isn't placed by itself.
    if (const auto meta = parts_.metadata(partKey); meta && meta->notListed) {
        QString name = partKey;
        for (const auto& d : meta->descriptions)
            if (d.language == QLatin1String("en") && !d.text.isEmpty()) name = d.text;
        if (auto* mw = window())
            if (auto* sb = mw->findChild<QStatusBar*>())
                sb->showMessage(tr("“%1” is only used inside a set, so it isn’t placed by itself. Place its set "
                                   "instead.").arg(name),
                                7000);
        return;
    }
    if (placementRefused({ partKey }, PlacingPart)) return;
    if (!budgetAllows(partKey)) return;

    // Use the active (selected) layer if it's a brick layer — matches
    // BlueBrick's selectedLayerIndex-driven placement. Fall back to the
    // first brick layer if the active one is a different type.
    const int targetLayer = placementLayer(*map_);
    if (targetLayer < 0) return;
    const int pickedLayer = map_->selectedLayerIndex;

    // Sets (PartKind::Group): placed as one BlueBrick group (a nested set
    // is a child group), never a module. The set's free ends snap like a
    // module drop's; its own joints are linked straight away.
    {
        const auto meta = parts_.metadata(partKey);
        if (meta && meta->kind == parts::PartKind::Group && !meta->subparts.isEmpty()) {
            const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
            const QPointF centreStuds(sceneCenterPx.x() / pxPerStud, sceneCenterPx.y() / pxPerStud);
            edit::ExpandedSet set = edit::expandSet(parts_, partKey, centreStuds);
            if (set.bricks.empty()) return;
            std::vector<const core::Brick*> placed;
            placed.reserve(set.bricks.size());
            for (const auto& b : set.bricks) placed.push_back(&b);
            // Turned as a whole about the joining end when the ends don't face.
            if (const auto found = moduleSnapShift(placed, centreStuds, dragSnap, true)) {
                const ModuleSnap& snap = *found;
                for (auto& b : set.bricks) {
                    const QPointF centre = parts::placement::imageCentre(b, parts_);
                    b.displayArea.translate(turnPoint(centre, snap.turn, snap.pivot, snap.to) - centre);
                    if (std::abs(snap.turn) > 1e-6)
                        parts::placement::rotateAroundImageCentre(
                            b, static_cast<float>(snapfeel::wrap180(b.orientation + snap.turn)), parts_);
                }
            }
            if (dragSnap) dragSnap->reset();
            QString setName = partKey;
            for (const auto& d : meta->descriptions) {
                if (d.language == QStringLiteral("en")) { setName = d.text; break; }
            }
            QSet<QString> placedGuids;
            for (const auto& b : set.bricks) placedGuids.insert(b.guid);
            const int count = static_cast<int>(set.bricks.size());
            // A custom set keeps track of the version it came from (sidecar only).
            std::optional<core::PlacedSet> link;
            if (trackedSets_ && trackedSets_(*meta) && !set.groups.empty())
                link = edit::placedSetLink(parts_, partKey, set.groups.front().guid, set.bricks.front().guid,
                                            trackedSets_);
            // Editing a module, the set joins it in the same undo step.
            undoStack_->beginMacro(tr("Place set %1").arg(setName));
            undoStack_->push(new edit::AddBricksCommand(*map_, targetLayer, std::move(set.bricks), std::move(set.groups)));
            if (link) undoStack_->push(new edit::AddPlacedSetsCommand(*map_, { *link }));
            absorbIntoEditedModule(placedGuids);
            undoStack_->endMacro();
            // Set files carry positions, not links: link the joints (and
            // any snapped end) from where the parts sit.
            edit::rebuildConnectivity(*map_, parts_);
            refreshScene();
            selectParts(placedGuids);
            if (auto* mw = window())
                if (auto* sb = mw->findChild<QStatusBar*>())
                    sb->showMessage(tr("Placed set: %1 (%2 parts)").arg(setName).arg(count), 3000);
            emit partsPlaced({ targetLayer }, pickedLayer, count, false);
            return;
        }
    }

    QPointF centreStuds;
    float   orientation = 0.0f;
    bool    connectionSnapped = false;
    // From a drag: the drop's final snap, keeping the join the drag held.
    resolvePartPlacement(partKey, sceneCenterPx,
                         &centreStuds, &orientation, &connectionSnapped, nullptr, dragSnap, dragSnap != nullptr);
    if (dragSnap) dragSnap->reset();

    core::Brick b;
    b.guid = core::newBbmId();
    b.partNumber = partKey;
    b.orientation = orientation;
    parts::placement::placeByImageCentre(b, centreStuds, parts_);

    const QString newGuid = b.guid;
    // Editing a module, the new part joins it in the same undo step.
    const bool joins = !editingModuleId_.isEmpty();
    if (joins) undoStack_->beginMacro(tr("Add part"));
    undoStack_->push(new edit::AddBrickCommand(*map_, targetLayer, std::move(b)));  // indexChanged handler rebuilds the scene
    if (joins) {
        absorbIntoEditedModule({ newGuid });
        undoStack_->endMacro();
    }

    // Select the newly-placed brick so the user can immediately chain
    // another connected placement: the next click-place uses it as the
    // snap source. Clear prior selection so only the new piece is the
    // "current" one.
    scene()->clearSelection();
    for (QGraphicsItem* it : pickIndex().bricks.value(newGuid)) it->setSelected(true);

    if (auto* mw = window())
        if (auto* sb = mw->findChild<QStatusBar*>())
            sb->showMessage(
                connectionSnapped
                    ? tr("Connection snap: %1").arg(partKey)
                    : tr("Placed: %1").arg(partKey), 2000);
    emit partsPlaced({ targetLayer }, pickedLayer, 1, false);
}


void MapView::setSnapStepStuds(double studs) {
    snapStepStuds_ = studs;
}

void MapView::selectAll() {
    QList<QGraphicsItem*> pick;
    for (QGraphicsItem* it : scene()->items())
        if (isBrickItem(it)) pick.append(it);
    selectItems(pick, false);
}

void MapView::deselectAll() {
    scene()->clearSelection();
}

void MapView::bringSelectionToFront() {
    if (!map_) return;
    std::vector<edit::ReorderBricksCommand::Target> targets;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        targets.push_back({ it->data(kBrickDataLayerIndex).toInt(),
                            it->data(kBrickDataGuid).toString() });
    }
    // Text and rulers too, like BlueBrick (BringTextToFront, BringRulerToFront).
    std::vector<edit::ReorderAnnotationsCommand::Target> anno;
    for (QGraphicsItem* it : scene()->selectedItems())
        if (isTextItem(it) || isRulerItem(it))
            anno.push_back({ it->data(kBrickDataLayerIndex).toInt(), it->data(kBrickDataGuid).toString() });
    if (targets.empty() && anno.empty()) return;
    undoStack_->beginMacro(tr("Bring to front"));
    if (!targets.empty())
        undoStack_->push(new edit::ReorderBricksCommand(*map_, std::move(targets), edit::ReorderBricksCommand::ToFront));
    if (!anno.empty())
        undoStack_->push(new edit::ReorderAnnotationsCommand(*map_, std::move(anno), true));
    undoStack_->endMacro();  // indexChanged handler rebuilds the scene
}

QList<int> MapView::selectedSheets() const {
    QList<int> out;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        const int i = it->data(kBrickDataLayerIndex).toInt();
        if (!out.contains(i)) out << i;
    }
    return out;
}

void MapView::moveSelectionToSheet(int layerIndex) {
    if (!map_) return;
    std::vector<edit::MoveBricksToLayerCommand::Target> targets;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        targets.push_back({ it->data(kBrickDataLayerIndex).toInt(), it->data(kBrickDataGuid).toString() });
    }
    if (targets.empty()) return;
    if (layerIndex >= 0) {
        undoStack_->push(new edit::MoveBricksToLayerCommand(*map_, std::move(targets), layerIndex));
        return;
    }
    // A new sheet on top, and the move: one undo step.
    undoStack_->beginMacro(tr("Move to a new sheet"));
    auto* add = new edit::AddLayerCommand(*map_, core::LayerKind::Brick);
    undoStack_->push(add);
    undoStack_->push(new edit::MoveBricksToLayerCommand(*map_, std::move(targets), add->insertedIndex()));
    undoStack_->endMacro();
}

void MapView::sendSelectionToBack() {
    if (!map_) return;
    std::vector<edit::ReorderBricksCommand::Target> targets;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        targets.push_back({ it->data(kBrickDataLayerIndex).toInt(),
                            it->data(kBrickDataGuid).toString() });
    }
    // Text and rulers too, like BlueBrick (BringTextToFront, BringRulerToFront).
    std::vector<edit::ReorderAnnotationsCommand::Target> anno;
    for (QGraphicsItem* it : scene()->selectedItems())
        if (isTextItem(it) || isRulerItem(it))
            anno.push_back({ it->data(kBrickDataLayerIndex).toInt(), it->data(kBrickDataGuid).toString() });
    if (targets.empty() && anno.empty()) return;
    undoStack_->beginMacro(tr("Send to back"));
    if (!targets.empty())
        undoStack_->push(new edit::ReorderBricksCommand(*map_, std::move(targets), edit::ReorderBricksCommand::ToBack));
    if (!anno.empty())
        undoStack_->push(new edit::ReorderAnnotationsCommand(*map_, std::move(anno), false));
    undoStack_->endMacro();  // indexChanged handler rebuilds the scene
}

void MapView::groupSelection() {
    if (!map_) return;
    std::vector<edit::BrickRef> targets;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        targets.push_back({ it->data(kBrickDataLayerIndex).toInt(),
                            it->data(kBrickDataGuid).toString() });
    }
    if (targets.size() < 2) return;   // nothing to group
    auto* cmd = new edit::GroupBricksCommand(*map_, targets);
    if (!cmd->changes()) { delete cmd; return; }
    undoStack_->push(cmd);
}

MapView::UngroupState MapView::ungroupState() const {
    if (!map_) return UngroupState::Nothing;
    bool grouped = false;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        const int li = it->data(kBrickDataLayerIndex).toInt();
        if (li < 0 || li >= static_cast<int>(map_->layers().size())) continue;
        const auto* L = map_->layers()[li].get();
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        const auto& BL = static_cast<const core::LayerBrick&>(*L);
        const QString guid = it->data(kBrickDataGuid).toString();
        for (const auto& b : BL.bricks) {
            if (b.guid != guid) continue;
            const core::Group* top = core::findGroup(BL, core::topGroup(BL, b.myGroupId));
            if (!top) break;
            grouped = true;
            if (top->partNumber.isEmpty()) return UngroupState::Splits;
            const auto meta = parts_.metadata(top->partNumber);
            if (!meta || meta->canUngroup) return UngroupState::Splits;
            break;
        }
    }
    return grouped ? UngroupState::AlwaysWhole : UngroupState::Nothing;
}

void MapView::ungroupSelection() {
    if (!map_) return;
    std::vector<edit::BrickRef> targets;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        targets.push_back({ it->data(kBrickDataLayerIndex).toInt(),
                            it->data(kBrickDataGuid).toString() });
    }
    if (targets.empty()) return;
    auto* cmd = new edit::UngroupBricksCommand(*map_, targets, [this](const core::Group& g) {
        if (g.partNumber.isEmpty()) return true;
        const auto meta = parts_.metadata(g.partNumber);
        return !meta || meta->canUngroup;
    });
    if (cmd->refused() > 0) showStatus(tr("This set is always used whole, so it can't be ungrouped"), 4000);
    if (!cmd->changes()) { delete cmd; return; }
    undoStack_->push(cmd);
}

void MapView::selectPath() {
    if (!map_) return;
    // Build a guid -> (layerIndex, QGraphicsItem*, Brick*) index, plus the
    // starting frontier from the current selection.
    QHash<QString, QGraphicsItem*> itemByGuid;
    QHash<QString, core::Brick*>   brickByGuid;
    QSet<QString> toVisit;
    for (int li = 0; li < static_cast<int>(map_->layers().size()); ++li) {
        auto* L = map_->layers()[li].get();
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        for (auto& b : static_cast<core::LayerBrick&>(*L).bricks) {
            brickByGuid.insert(b.guid, &b);
        }
    }
    for (QGraphicsItem* it : scene()->items()) {
        if (!isBrickItem(it)) continue;
        const QString guid = it->data(kBrickDataGuid).toString();
        itemByGuid.insert(guid, it);
    }
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (!isBrickItem(it)) continue;
        toVisit.insert(it->data(kBrickDataGuid).toString());
    }
    if (toVisit.isEmpty()) return;

    // Transitive BFS over each brick's Connexion.linkedToId. The on-disk
    // .bbm format stores LinkedTo as the partner's *connection-point* guid,
    // but rebuildConnectivity (which runs on every undo-stack change and
    // on load) overwrites it with the partner's *brick* guid. Handle both
    // so the BFS finds neighbours regardless of which form is currently
    // in memory:
    //   * If linkedToId matches a brick guid directly, that's the partner.
    //   * Otherwise, look it up in the connection-guid reverse index.
    QHash<QString, QString> brickGuidForConnGuid;
    for (auto it = brickByGuid.constBegin(); it != brickByGuid.constEnd(); ++it) {
        for (const auto& c : it.value()->connections) {
            if (!c.guid.isEmpty()) brickGuidForConnGuid.insert(c.guid, it.key());
        }
    }

    QSet<QString> visited = toVisit;
    while (!toVisit.isEmpty()) {
        const QString cur = *toVisit.constBegin();
        toVisit.remove(cur);
        auto bit = brickByGuid.constFind(cur);
        if (bit == brickByGuid.constEnd()) continue;
        for (const auto& c : bit.value()->connections) {
            if (c.linkedToId.isEmpty()) continue;
            QString neighbourBrick;
            if (brickByGuid.contains(c.linkedToId)) {
                neighbourBrick = c.linkedToId;
            } else {
                neighbourBrick = brickGuidForConnGuid.value(c.linkedToId);
            }
            if (neighbourBrick.isEmpty() || visited.contains(neighbourBrick)) continue;
            visited.insert(neighbourBrick);
            toVisit.insert(neighbourBrick);
        }
    }
    QList<QGraphicsItem*> pick;
    for (const QString& guid : visited)
        if (auto* it = itemByGuid.value(guid)) pick.append(it);
    selectItems(pick, false);
}

void MapView::editSelectedTextContent() {
    if (!map_) return;
    const HoldUpdates hold(this);
    QGraphicsItem* sel = nullptr;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (isTextItem(it)) { sel = it; break; }
    }
    if (!sel) return;
    const int li = sel->data(kBrickDataLayerIndex).toInt();
    const QString guid = sel->data(kBrickDataGuid).toString();
    if (li < 0 || li >= static_cast<int>(map_->layers().size())) return;
    auto* L = map_->layers()[li].get();
    if (!L || L->kind() != core::LayerKind::Text) return;
    auto& TL = static_cast<core::LayerText&>(*L);
    const core::TextCell* cell = nullptr;
    for (const auto& c : TL.textCells)
        if (c.guid == guid) {
            cell = &c;
            break;
        }
    if (!cell) return;
    const QString current = cell->text;
    bool ok = false;
    const QString next = QInputDialog::getMultiLineText(
        this, tr("Edit text"), tr("Label text:"), current, &ok);
    if (!ok || next == current) return;
    // New words: the box fits them at the same size (as BlueBrick re-measures).
    const QRectF area =
        rendering::refittedTextArea(cell->displayArea, next, cell->font.sizePt, cell->orientation,
                                    rendering::mapLineWidth(cell->font.styleString));
    undoStack_->push(new edit::EditTextCellTextCommand(*map_, li, guid, next, nullptr,
                                                       area)); // indexChanged handler rebuilds the scene
}

void MapView::mouseDoubleClickEvent(QMouseEvent* e) {
    if (clicksTaken()) {
        e->accept();
        return;
    }
    QGraphicsItem* under = itemUnder(e->pos());
    // Connection dots and hull outlines are children of their brick.
    while (under && under->parentItem() && !isBrickItem(under)) under = under->parentItem();
    // Edit module: what's outside the module being edited is out of reach.
    if (under && map_ && !editingModuleId_.isEmpty() && isBrickItem(under)
        && core::outsideEdit(under->data(kBrickDataGuid).toString(), map_->sidecar.modules, editingModuleId_)) {
        e->accept();
        return;
    }
    if (under && map_ && !editingModuleId_.isEmpty() && !isBrickItem(under)) under = nullptr;
    // A hinged chain in the selection bends (a flex track set is placed as
    // a module, so this comes before Edit module); a double-click without
    // a drag still opens Edit module or the properties on release.
    if (under && e->button() == Qt::LeftButton && isBrickItem(under) && startFlexMove(under, mapToScene(e->pos()))) {
        e->accept();
        return;
    }
    // A module's part (not the one being edited) opens Edit module, with
    // that part picked.
    if (under && map_ && e->button() == Qt::LeftButton && isBrickItem(under)) {
        const QString guid = under->data(kBrickDataGuid).toString();
        const core::Module* mod = core::moduleByPart(map_->sidecar.modules).value(guid);
        if (mod && mod->id != editingModuleId_) {
            setEditingModule(mod->id);
            for (QGraphicsItem* it : scene()->items())
                if (isBrickItem(it) && it->data(kBrickDataGuid).toString() == guid) it->setSelected(true);
            e->accept();
            return;
        }
    }
    if (under) {
        const HoldUpdates hold(this);
        scene()->clearSelection();
        under->setSelected(true);
        const int li = under->data(kBrickDataLayerIndex).toInt();
        const QString guid = under->data(kBrickDataGuid).toString();
        bool handled = false;
        if (isBrickItem(under)) {
            handled = editBrickDialog(this, *map_, li, guid, parts_, *undoStack_);
        } else if (isRulerItem(under)) {
            handled = editRulerDialog(this, *map_, li, guid, *undoStack_);
        } else if (isTextItem(under)) {
            handled = editTextDialog(this, *map_, li, guid, *undoStack_);
        } else if (isLabelItem(under)) {
            // Anchored labels: quick text edit via input dialog.
            QString current;
            for (const auto& lbl : map_->sidecar.anchoredLabels) {
                if (lbl.id == guid) { current = lbl.text; break; }
            }
            bool ok = false;
            const QString next = QInputDialog::getText(
                this, tr("Edit label"), tr("Label text:"),
                QLineEdit::Normal, current, &ok);
            if (ok && next != current) {
                undoStack_->push(new edit::EditAnchoredLabelTextCommand(
                    *map_, guid, next));
                handled = true;
            }
        } else if (isVenueItem(under)) {
            // Open the venue-properties dialog; commit any changes
            // through SetVenueCommand.
            VenueDialog dlg(map_->sidecar.venue, this);
            if (dlg.exec() == QDialog::Accepted) {
                undoStack_->push(new edit::SetVenueCommand(*map_,
                    dlg.cleared() ? std::nullopt : dlg.result()));
                handled = true;
            }
        }
        if (handled || isBrickItem(under) || isRulerItem(under)
            || isTextItem(under) || isLabelItem(under) || isVenueItem(under)) {
            e->accept();
            return;
        }
    }
    QGraphicsView::mouseDoubleClickEvent(e);
}

QPoint MapView::gridCellAt(QPointF scenePos) const {
    // LayerGrid.computeGridCoordFromStudCoord: truncate, one less below zero.
    const auto& grid = static_cast<const core::LayerGrid&>(*map_->layers()[gridLayer_]);
    const double size = std::max(1, grid.gridSizeInStud);
    const QPointF studs = scenePos / rendering::SceneBuilder::kPixelsPerStud;
    QPoint cell(static_cast<int>(studs.x() / size), static_cast<int>(studs.y() / size));
    if (studs.x() < 0) cell.rx() -= 1;
    if (studs.y() < 0) cell.ry() -= 1;
    return cell;
}

void MapView::setGridOrigin(QPoint corner) {
    if (!map_ || gridLayer_ < 0 || gridLayer_ >= static_cast<int>(map_->layers().size())) return;
    auto* L = map_->layers()[gridLayer_].get();
    if (!L || L->kind() != core::LayerKind::Grid) return;
    auto& grid = static_cast<core::LayerGrid&>(*L);
    if (grid.cellIndexCorner == corner) return;
    grid.cellIndexCorner = corner;
    viewport()->update();  // indices are painted with the background
}

bool MapView::placementRefused(const QStringList& partKeys, Placing what) {
    if (!placementRefusal) return false;
    const PlacementRefusal why = placementRefusal(partKeys, what);
    if (why.brief.isEmpty()) return false;
    if (auto* mw = window())
        if (auto* sb = mw->findChild<QStatusBar*>()) {
            sb->showMessage(why.brief, 10000);
            // The whole reason for as long as the phrase is there.
            sb->setToolTip(why.reason);
            auto gone = std::make_shared<QMetaObject::Connection>();
            *gone = connect(sb, &QStatusBar::messageChanged, sb, [sb, gone, brief = why.brief](const QString& now) {
                if (now == brief) return;
                sb->setToolTip(QString());
                QObject::disconnect(*gone);
            });
        }
    return true;
}

bool MapView::budgetAllows(const QString& part, int quantity) {
    if (!budget_ || !map_ || budget_->canAdd(*map_, part, quantity)) return true;
    reportBudgetRefusal();
    return false;
}

void MapView::reportBudgetRefusal() {
    if (auto* mw = window())
        if (auto* sb = mw->findChild<QStatusBar*>())
            sb->showMessage(tr("Budget reached: part not added"), 3000);
    const QString key = QStringLiteral("general/warnBudgetLimitation");
    if (!QSettings().value(key, true).toBool()) return;
    QMessageBox box(QMessageBox::Critical, tr("Budget reached"),
                    tr("Cannot add this part because the budget is reached. If you want to add "
                       "this part, increase the budget for this part, disable the Budget "
                       "Limitation or close the budget file."),
                    QMessageBox::Ok, this);
    auto* dontShow = new QCheckBox(tr("Don't show this message again"), &box);
    box.setCheckBox(dontShow);
    box.exec();
    QSettings().setValue(key, !dontShow->isChecked());
}

bool MapView::startFlexMove(QGraphicsItem* under, QPointF scenePos) {
    if (!map_) return false;
    const int li = under->data(kBrickDataLayerIndex).toInt();
    if (li < 0 || li >= static_cast<int>(map_->layers().size())) return false;
    auto* L = map_->layers()[li].get();
    if (!L || L->kind() != core::LayerKind::Brick) return false;
    const QString grabbed = under->data(kBrickDataGuid).toString();
    // The chain is the current selection (made by the double-click's first
    // click, or before it), as in BlueBrick.
    QSet<QString> selection{ grabbed };
    for (QGraphicsItem* it : scene()->selectedItems())
        if (isBrickItem(it) && it->data(kBrickDataLayerIndex).toInt() == li)
            selection.insert(it->data(kBrickDataGuid).toString());
    if (pressSelection_.contains(grabbed)) selection |= pressSelection_;  // other layers' guids never match
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    auto flex = edit::FlexMove::start(static_cast<core::LayerBrick&>(*L), selection, grabbed,
                                      scenePos / px, parts_);
    if (!flex) return false;
    // A pinned module never bends.
    QSet<QString> chain;
    for (const auto& s : flex->initialState()) chain.insert(s.guid);
    if (core::pinnedAmong(chain, map_->sidecar.modules, editingModuleId_)) return false;
    // Nor does a shared module's track: it says why.
    if (refusedByLock(chain, core::LockedAction::Bend)) return false;

    flex_ = std::move(flex);
    flexSnap_.reset();
    flexLayer_ = li;
    flexGrabbed_ = grabbed;
    flexMoved_ = false;
    flexItems_.clear();
    for (QGraphicsItem* it : scene()->items()) {
        if (!isBrickItem(it) || it->data(kBrickDataLayerIndex).toInt() != li) continue;
        const QString guid = it->data(kBrickDataGuid).toString();
        if (chain.contains(guid)) flexItems_.insert(guid, it);
    }
    // Show which pieces bend.
    scene()->clearSelection();
    for (QGraphicsItem* it : std::as_const(flexItems_)) it->setSelected(true);
    return true;
}

void MapView::updateFlexItems() {
    if (!flex_) return;
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    for (const auto& s : flex_->currentState()) {
        QGraphicsItem* it = flexItems_.value(s.guid);
        if (!it) continue;
        core::Brick probe;
        probe.guid = s.guid;
        for (const auto& b : static_cast<core::LayerBrick&>(*map_->layers()[flexLayer_]).bricks)
            if (b.guid == s.guid) { probe = b; break; }
        it->setRotation(s.orientation);
        const QPointF offset = parts_.imageOffset(probe.partNumber, s.orientation) * px;
        it->setTransform(QTransform::fromTranslate(offset.x(), offset.y()));
        it->setPos(s.area.center() * px);
    }
}

void MapView::finishFlexMove() {
    auto flex = std::move(flex_);
    flexItems_.clear();
    setSnapMarks(false, {}, std::nullopt);
    if (!flexMoved_ && flexFromHandle_) {
        // A click on a bend handle without a drag changes nothing.
        flex->restore();
        flexFromHandle_ = false;
        refreshBendHandles();
        viewport()->update();
        return;
    }
    if (!flexMoved_) {
        // A plain double-click: edit the brick, as BlueBrick does, or a
        // module's part opens Edit module with that part picked.
        flex->restore();
        const core::Module* mod = core::moduleByPart(map_->sidecar.modules).value(flexGrabbed_);
        if (mod && mod->id != editingModuleId_) {
            setEditingModule(mod->id);
            for (QGraphicsItem* it : scene()->items())
                if (isBrickItem(it) && it->data(kBrickDataGuid).toString() == flexGrabbed_) it->setSelected(true);
            return;
        }
        editBrickDialog(this, *map_, flexLayer_, flexGrabbed_, parts_, *undoStack_);
        return;
    }
    const auto after = flex->currentState();
    flex->restore();
    std::vector<edit::RotateBricksCommand::Entry> entries;
    const auto& before = flex->initialState();
    for (size_t i = 0; i < before.size() && i < after.size(); ++i) {
        edit::RotateBricksCommand::Entry e;
        e.ref.layerIndex = flexLayer_;
        e.ref.guid = before[i].guid;
        e.beforeOrientation = before[i].orientation;
        e.beforeArea = before[i].area;
        e.afterOrientation = after[i].orientation;
        e.afterArea = after[i].area;
        entries.push_back(e);
    }
    auto* cmd = new edit::RotateBricksCommand(*map_, std::move(entries));
    cmd->setText(flexFromHandle_ ? tr("Bend flex track") : tr("Flex move"));
    flexFromHandle_ = false;
    undoStack_->push(cmd);  // indexChanged handler relinks and rebuilds the scene
}

void MapView::bendFlexTo(QPointF mouseStuds, bool final) {
    if (!flex_) return;
    // The moving end is where the pointer has it (reach from the raw
    // pointer); it joins the nearest free end of its type at any angle,
    // with the calm-snap hold and switch (Alt bends without snapping).
    const auto& targets = flex_->snapTargets();
    std::vector<FreeTarget> free;
    free.reserve(targets.size());
    for (const auto& t : targets) free.push_back({ t.key, t.type, t.world, t.angle });
    const QPointF end = flex_->endFor(mouseStuds);
    const std::vector<MovingConn> moving{ { QStringLiteral("flex"), flex_->endType(), end, 0.0, flex_->endAngle() } };
    const SnapPick pick = pickConnectionSnap(moving, free, connectionSnapReachStuds(), &flexSnap_, snapBypassed(), final);
    const bool joined = flex_->bendTo(mouseStuds, pick.applied() ? pick.target : -1);
    if (pick.applied() && !joined) flexSnap_.lock.reset();  // out of the chain's reach
    flexMoved_ = true;
    updateFlexItems();
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    setSnapMarks(joined, joined ? targets[pick.target].world * px : QPointF(), std::nullopt);
    viewport()->update();
}

void MapView::refreshBendHandles() {
    if (flex_) return;  // the handles follow the bend; they're redone after it
    ++bendHandleRefreshes_;
    const bool had = !bendHandles_.empty();
    bendHandles_.clear();
    bendItems_.clear();
    if (!map_) { if (had) viewport()->update(); return; }
    QHash<int, QSet<QString>> selected;
    for (QGraphicsItem* it : scene()->selectedItems())
        if (isBrickItem(it)) selected[it->data(kBrickDataLayerIndex).toInt()].insert(it->data(kBrickDataGuid).toString());
    for (auto it = selected.cbegin(); it != selected.cend(); ++it) {
        const int li = it.key();
        if (li < 0 || li >= static_cast<int>(map_->layers().size())) continue;
        const auto* L = map_->layers()[li].get();
        if (!L || L->kind() != core::LayerKind::Brick || !L->visible) continue;
        QSet<QString> run;
        const auto ends = edit::flexRunEnds(static_cast<const core::LayerBrick&>(*L), it.value(), parts_, &run);
        // A pinned module (not the one being edited) never bends.
        if (ends.empty() || core::pinnedAmong(run, map_->sidecar.modules, editingModuleId_)) continue;
        // Nor a shared one: no handles to bend it by.
        if (core::sharedLockOn(map_->sidecar.modules, run)) continue;
        const auto& layer = static_cast<const core::LayerBrick&>(*L);
        for (const auto& end : ends) {
            QPointF local;
            for (const auto& b : layer.bricks) {
                if (b.guid != end.guid) continue;
                if (const auto meta = parts_.metadata(b.partNumber); meta && end.connection < meta->connections.size())
                    local = meta->connections[end.connection].position;
                break;
            }
            bendHandles_.push_back({ li, end.guid, end.connection, end.world, local, run });
        }
    }
    if (!bendHandles_.empty()) {
        const PickIndex& index = pickIndex();
        for (const auto& h : bendHandles_) {
            // The handle's part on its own sheet (a guid can repeat across sheets).
            const QList<QGraphicsItem*> items = index.bricks.value(h.guid);
            QGraphicsItem* item = items.isEmpty() ? nullptr : items.front();
            for (QGraphicsItem* it : items)
                if (it->data(kBrickDataLayerIndex).toInt() == h.layer) item = it;
            if (item) bendItems_.insert(h.guid, item);
        }
    }
    if (!bendHandles_.empty() && !had) {
        const QString key = QStringLiteral("hints/bendHandle");
        if (!QSettings().value(key, false).toBool()) {
            QSettings().setValue(key, true);
            showStatus(tr("Drag the round handle at the end of the flex track to bend it"), 8000);
        }
    }
    viewport()->update();
}

double MapView::bendHandleScreenRadius(bool hit) const {
    // A fixed size on screen at every zoom: a 9 px ring for the mouse, 12 px
    // under a finger. It grabs within 12 px; a finger also within 22 px (a
    // 44 px target) where it isn't on a part, so a finger on a short flex
    // set still moves the set.
    const bool touch = TouchMode::instance().active();
    if (hit) return touch ? 22.0 : 12.0;
    return touch ? 12.0 : 9.0;
}

double MapView::bendHandleRadiusScenePx(bool hit) const {
    return bendHandleScreenRadius(hit) / std::max(1e-6, transform().m11());
}

QPointF MapView::bendHandleScene(const BendHandle& h) const {
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    // The connection dots are children of the brick's item at these local
    // coordinates, so this is where the end is drawn now.
    if (QGraphicsItem* item = bendItems_.value(h.guid)) return item->mapToScene(h.local * px);
    return h.studs * px;
}

std::vector<QPointF> MapView::bendHandlePositions() const {
    std::vector<QPointF> out;
    out.reserve(bendHandles_.size());
    for (const auto& h : bendHandles_) out.push_back(bendHandleScene(h) / rendering::SceneBuilder::kPixelsPerStud);
    return out;
}

int MapView::bendHandleAt(QPoint viewPos) const {
    if (bendHandles_.empty()) return -1;
    const QPointF scenePos = mapToScene(viewPos);
    const double scale = std::max(1e-6, transform().m11());
    const double sure = 12.0 / scale;               // on the ring: always the handle
    const double reach = bendHandleRadiusScenePx(true);  // a finger's 44 px target, off the parts
    int best = -1;
    double bestDist = std::numeric_limits<double>::max();
    for (int i = 0; i < static_cast<int>(bendHandles_.size()); ++i) {
        const QPointF d = bendHandleScene(bendHandles_[i]) - scenePos;
        const double dist = std::hypot(d.x(), d.y());
        if (dist < bestDist) { bestDist = dist; best = i; }
    }
    if (best < 0 || bestDist > reach) return -1;
    if (bestDist <= sure) return best;
    // Between the ring and the target's edge: the handle only off the parts.
    QGraphicsItem* under = itemAt(viewPos);
    while (under && under->parentItem()) under = under->parentItem();
    return under && isBrickItem(under) ? -1 : best;
}

bool MapView::startBendFromHandle(int index) {
    const BendHandle h = bendHandles_[index];
    auto* L = map_->layers()[h.layer].get();
    // The pointer grabs the end where it's drawn (the committed place, as
    // nothing else moves the map while a handle is grabbed).
    auto flex = edit::FlexMove::start(static_cast<core::LayerBrick&>(*L), h.run, h.guid, h.studs, parts_, h.connection);
    if (!flex) return false;
    flex_ = std::move(flex);
    flexSnap_.reset();
    flexFromHandle_ = true;
    flexLayer_ = h.layer;
    flexGrabbed_ = h.guid;
    flexMoved_ = false;
    flexItems_.clear();
    QSet<QString> chain;
    for (const auto& st : flex_->initialState()) chain.insert(st.guid);
    for (QGraphicsItem* it : scene()->items()) {
        if (!isBrickItem(it) || it->data(kBrickDataLayerIndex).toInt() != h.layer) continue;
        const QString guid = it->data(kBrickDataGuid).toString();
        if (chain.contains(guid)) flexItems_.insert(guid, it);
    }
    // The handles stay, following the run's ends as it bends (its items).
    for (const auto& handle : bendHandles_)
        if (QGraphicsItem* item = flexItems_.value(handle.guid)) bendItems_.insert(handle.guid, item);
    viewport()->update();
    return true;
}

void MapView::paintBendHandles(QPainter* painter) const {
    if (flex_ && !flex_->hingesAtLimit().empty()) {
        // While bending: each joint at its hinge limit (10 degrees for flex
        // track) gets an amber ring, so it's clear why the end stops.
        const auto limits = flex_->hingesAtLimit();
        const double px = rendering::SceneBuilder::kPixelsPerStud;
        const double r = bendHandleRadiusScenePx() * 0.6;
        painter->save();
        painter->setRenderHint(QPainter::Antialiasing, true);
        QPen pen(QColor(245, 158, 11));
        pen.setCosmetic(true);
        pen.setWidthF(2.5);
        painter->setPen(pen);
        painter->setBrush(QColor(245, 158, 11, 90));
        for (const QPointF& p : limits) painter->drawEllipse(p * px, r, r);
        painter->restore();
    }
    if (bendHandles_.empty()) return;
    const double r = bendHandleRadiusScenePx();
    painter->save();
    painter->setRenderHint(QPainter::Antialiasing, true);
    for (const auto& h : bendHandles_) {
        const QPointF c = bendHandleScene(h);
        QPen ring(QColor(255, 255, 255));
        ring.setCosmetic(true);
        ring.setWidthF(2.0);
        painter->setPen(ring);
        painter->setBrush(selection::kHandleFill);
        painter->drawEllipse(c, r, r);
        // A curved arrow: bend.
        QPen arrow(selection::kHandleStroke);
        arrow.setCosmetic(true);
        arrow.setWidthF(1.6);
        painter->setPen(arrow);
        painter->setBrush(Qt::NoBrush);
        const QRectF arc(c.x() - r * 0.55, c.y() - r * 0.55, r * 1.1, r * 1.1);
        painter->drawArc(arc, 200 * 16, 140 * 16);
        const QPointF tip(c.x() + r * 0.55 * std::cos(qDegreesToRadians(-340.0)), c.y() + r * 0.55 * std::sin(qDegreesToRadians(-340.0)));
        painter->drawLine(tip, tip + QPointF(-r * 0.3, -r * 0.05));
        painter->drawLine(tip, tip + QPointF(-r * 0.05, r * 0.3));
    }
    painter->restore();
}

void MapView::addTextAtViewCenter(const QString& text) {
    if (!map_) return;
    addTextAtScenePos(text, mapToScene(viewport()->rect().center()));
}

void MapView::addTextAtScenePos(const QString& text, QPointF sceneCenterPx) {
    if (!map_ || text.isEmpty()) return;
    // Pick the first text layer; create one if none exists so calling this on
    // a layout that doesn't have a text layer still works.
    int targetLayer = -1;
    for (int i = 0; i < static_cast<int>(map_->layers().size()); ++i) {
        if (map_->layers()[i]->kind() == core::LayerKind::Text) { targetLayer = i; break; }
    }
    // (One made here goes with the text: one step to undo.)
    const bool fresh = targetLayer < 0;
    if (fresh) targetLayer = static_cast<int>(map_->layers().size());

    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    // The box from the text at 12 pt, as BlueBrick sizes it (rendering/MapText.h textBoxStuds).
    const QSizeF box =
        rendering::textBoxStuds(text, 12.0, rendering::mapLineWidth(QStringLiteral("Regular")));
    const double heightStuds = box.height();
    const double widthStuds = box.width();

    core::TextCell c;
    c.guid = core::newBbmId();
    c.text = text;
    c.orientation = 0.0f;
    c.fontColor = core::ColorSpec::fromKnown(QColor(Qt::black), QStringLiteral("Black"));
    c.font.familyName = QStringLiteral("Arial");
    c.font.sizePt = 12.0f;
    c.font.styleString = QStringLiteral("Regular");
    c.alignment = core::TextAlignment::Center;
    // Its top-left corner on the grid, the corner a drag snaps it by.
    const QPointF corner = gridPoint(sceneCenterPx / pxPerStud - QPointF(widthStuds / 2.0, heightStuds / 2.0));
    c.displayArea = QRectF(corner.x(), corner.y(), widthStuds, heightStuds);
    // (The indexChanged handler rebuilds the scene.)
    auto* add = new edit::AddTextCellCommand(*map_, targetLayer, std::move(c));
    if (fresh) {
        undoStack_->beginMacro(add->text());
        undoStack_->push(new edit::AddLayerCommand(*map_, core::LayerKind::Text, -1, tr("Labels")));
    }
    undoStack_->push(add);
    if (fresh) undoStack_->endMacro();
}

void MapView::showDropTargetHint() {
    if (!map_) return;
    auto* sb = window() ? window()->findChild<QStatusBar*>() : nullptr;
    if (!sb) return;

    // Mirror addPartAtScenePos: active layer if brick, else first brick layer.
    const auto& layers = map_->layers();
    const int target = placementLayer(*map_);

    if (target < 0) {
        sb->showMessage(tr("No parts sheet — add one before dropping parts"), 0);
        return;
    }

    const QString name = shownSheetName(*layers[target]);
    const bool isActive = (target == map_->selectedLayerIndex);
    const QString msg = isActive
        ? tr("Drop onto: %1 (active sheet)").arg(name)
        : tr("Drop onto: %1 (the active sheet is not a parts sheet)").arg(name);
    sb->showMessage(msg, 0);
}

void MapView::clearDropTargetHint() {
    if (auto* sb = window() ? window()->findChild<QStatusBar*>() : nullptr)
        sb->clearMessage();
    if (dropTag_) dropTag_->hide();
}

void MapView::showDropTag(QPoint viewportPos) {
    if (!map_) return;
    if (!dropTag_) {
        dropTag_ = new QLabel(viewport());
        dropTag_->setObjectName(QStringLiteral("dropSheetTag"));
        dropTag_->setAttribute(Qt::WA_TransparentForMouseEvents);
    }
    const int target = placementLayer(*map_);
    const core::Layer* L = target >= 0 ? map_->layers()[target].get() : nullptr;
    const QString name = L ? shownSheetName(*L) : QString();
    const bool hidden = L && !L->visible;
    dropTag_->setText(!L ? tr("→ no parts sheet") : hidden ? tr("→ %1 (hidden)").arg(name) : tr("→ %1").arg(name));
    // Accent pill; amber when the sheet is hidden.
    dropTag_->setStyleSheet(hidden
        ? QStringLiteral("QLabel { background: #7A4B00; color: #FFE2A8; border-radius: 9px; padding: 2px 9px; font-weight: 700; }")
        : QStringLiteral("QLabel { background: palette(highlight); color: palette(highlighted-text); border-radius: 9px;"
                         " padding: 2px 9px; font-weight: 700; }"));
    dropTag_->adjustSize();
    dropTag_->move(viewportPos + QPoint(18, 18));
    dropTag_->show();
    dropTag_->raise();
}

void MapView::dragEnterEvent(QDragEnterEvent* e) {
    if (opsLock_) { // a session runs: the track is locked
        e->ignore();
        showStatus(
            tr("A session is running, so the track is locked: the host pauses it to change the track."),
            4000);
        return;
    }
    if (clicksTaken()) {  // no parts are added in Run mode or while drawing a route
        e->ignore();
        showStatus(tr("Stop running trains to add parts."), 4000);
        return;
    }
    coarsePointer_ = false;
    snapMods_ = e->modifiers();
    // A new drag: its own snap state.
    placeSnap_.reset();
    moduleSnap_.reset();
    const QString partMime   = QString::fromLatin1(PartsBrowser::kPartMimeType);
    const QString moduleMime = QString::fromLatin1(kModuleDragMimeType);
    const QPointF scenePos = mapToScene(e->position().toPoint());
    if (e->mimeData()->hasFormat(partMime)) {
        const QString key = QString::fromUtf8(e->mimeData()->data(partMime));
        updateDragPreview(key, scenePos);
        showDropTargetHint();
        showDropTag(e->position().toPoint());
        e->acceptProposedAction();
        return;
    }
    if (e->mimeData()->hasFormat(moduleMime)) {
        const QString path = QString::fromUtf8(e->mimeData()->data(moduleMime));
        updateModuleDragPreview(path, scenePos);
        showDropTargetHint();
        e->acceptProposedAction();
        return;
    }
    QGraphicsView::dragEnterEvent(e);
}

void MapView::dragMoveEvent(QDragMoveEvent* e) {
    snapMods_ = e->modifiers();
    const QString partMime   = QString::fromLatin1(PartsBrowser::kPartMimeType);
    const QString moduleMime = QString::fromLatin1(kModuleDragMimeType);
    const QPointF scenePos = mapToScene(e->position().toPoint());
    if (e->mimeData()->hasFormat(partMime)) {
        const QString key = QString::fromUtf8(e->mimeData()->data(partMime));
        updateDragPreview(key, scenePos);
        showDropTag(e->position().toPoint());
        e->acceptProposedAction();
        return;
    }
    if (e->mimeData()->hasFormat(moduleMime)) {
        const QString path = QString::fromUtf8(e->mimeData()->data(moduleMime));
        updateModuleDragPreview(path, scenePos);
        e->acceptProposedAction();
        return;
    }
    QGraphicsView::dragMoveEvent(e);
}

void MapView::dragLeaveEvent(QDragLeaveEvent* e) {
    clearDragPreview();
    placeSnap_.reset();
    moduleSnap_.reset();
    clearDropTargetHint();
    QGraphicsView::dragLeaveEvent(e);
}

void MapView::clearDragPreview() {
    if (dragPreviewItem_) {
        scene()->removeItem(dragPreviewItem_);
        delete dragPreviewItem_;
        dragPreviewItem_ = nullptr;
    }
    dragPreviewKey_.clear();
    dragPreviewModuleBricks_.clear();
    setSnapMarks(false, {}, std::nullopt);
}

void MapView::updateDragPreview(const QString& partKey, QPointF cursorScenePx) {
    if (!map_ || partKey.isEmpty()) { clearDragPreview(); return; }
    if (const auto meta = parts_.metadata(partKey);
        meta && meta->kind == parts::PartKind::Group && !meta->subparts.isEmpty()) {
        updateSetDragPreview(partKey, cursorScenePx);
        return;
    }

    // Lazy-build the ghost pixmap item the first time we see this key.
    // Re-use the same item when the user drags continuously over the
    // viewport — recreating it every frame would flicker.
    const QString cacheKey = QStringLiteral("part:") + partKey;
    if (!dragPreviewItem_ || dragPreviewKey_ != cacheKey) {
        clearDragPreview();
        QPixmap pm = parts_.pixmap(partKey);
        if (pm.isNull()) return;
        dragPreviewItem_ = new rendering::PartPixmap(pm, parts_, partKey);
        // Rotate around the pixmap centre so part orientations match
        // SceneBuilder's brick rendering.
        dragPreviewItem_->setOffset(-pm.width() / 2.0, -pm.height() / 2.0);
        dragPreviewItem_->setTransformOriginPoint(0.0, 0.0);
        dragPreviewItem_->setOpacity(0.55);
        // Sit above all bricks but below the SelectionOverlay (which uses
        // an even higher z so the snap ring stays on top of the ghost).
        dragPreviewItem_->setZValue(1e8);
        dragPreviewItem_->setTransformationMode(Qt::SmoothTransformation);
        scene()->addItem(dragPreviewItem_);
        dragPreviewKey_ = cacheKey;
    }

    QPointF centreStuds;
    float   orientation = 0.0f;
    bool    snapped = false;
    QPointF snapPointScene;
    sampleSnapSpeed(placeSnap_, mapFromScene(cursorScenePx));
    resolvePartPlacement(partKey, cursorScenePx,
                         &centreStuds, &orientation, &snapped, &snapPointScene, &placeSnap_);

    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    dragPreviewItem_->setRotation(orientation);
    dragPreviewItem_->setPos(centreStuds.x() * pxPerStud,
                              centreStuds.y() * pxPerStud);

    // Pipe through the existing live-snap overlay so the user gets the
    // green ring at the connection point exactly like during a brick drag.
    setSnapMarks(snapped, snapPointScene, snapped ? std::optional<QPointF>(snapPointScene) : std::nullopt);
}

void MapView::updateModuleDragPreview(const QString& bbmPath, QPointF cursorScenePx) {
    if (!map_ || bbmPath.isEmpty()) { clearDragPreview(); return; }

    const QString cacheKey = QStringLiteral("module:") + bbmPath;
    if (!dragPreviewItem_ || dragPreviewKey_ != cacheKey) {
        // First time we see this module in the current drag — parse the
        // .bbm and rasterize it into an offscreen scene so we can show a
        // ghost without re-doing the work every move event. Modules can
        // be expensive (lots of bricks); cache aggressively.
        clearDragPreview();
        auto res = saveload::readBbm(bbmPath);
        if (!res.ok() || !res.map) return;
        parts::placement::fixStaleAreas(*res.map, parts_);

        const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;

        // Walk the bricks once for the centroid (studs) and the box (px).
        QPointF centroidStuds; int count = 0;
        QRectF bboxPx;
        for (const auto& L : res.map->layers()) {
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) {
                centroidStuds += b.displayArea.center();
                ++count;
                const QRectF bp(b.displayArea.x() * pxPerStud,
                                 b.displayArea.y() * pxPerStud,
                                 b.displayArea.width()  * pxPerStud,
                                 b.displayArea.height() * pxPerStud);
                bboxPx = bboxPx.isNull() ? bp : bboxPx.united(bp);
            }
        }
        if (count == 0 || bboxPx.isEmpty()) return;
        centroidStuds /= count;
        // Its bricks around the centroid, for the connection snap.
        std::vector<core::Brick> moduleBricks;
        for (const auto& L : res.map->layers()) {
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) {
                core::Brick copy = b;
                copy.displayArea.translate(-centroidStuds);
                moduleBricks.push_back(std::move(copy));
            }
        }

        // Render the module via a temporary scene + SceneBuilder so we
        // pick up the same pixmaps + transforms users already see. Then
        // rasterize to a QImage we can wrap in a QGraphicsPixmapItem.
        QGraphicsScene tmpScene;
        tmpScene.setBackgroundBrush(Qt::transparent);
        rendering::SceneBuilder builder(tmpScene, parts_);
        builder.build(*res.map);
        const QRectF source = bboxPx.adjusted(-2, -2, 2, 2);
        QImage img(static_cast<int>(std::ceil(source.width())),
                   static_cast<int>(std::ceil(source.height())),
                   QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            tmpScene.render(&p, QRectF(0, 0, img.width(), img.height()), source,
                            Qt::KeepAspectRatio);
        }

        QPixmap pm = QPixmap::fromImage(std::move(img));
        if (pm.isNull()) return;
        dragPreviewItem_ = new QGraphicsPixmapItem(pm);
        // Centre the ghost on the centroid so dragMove can simply set
        // pos = cursor (centroid stays under the cursor as the user
        // drags). The offset is centroid minus the source rect's top-left.
        const QPointF centroidPx(centroidStuds.x() * pxPerStud,
                                 centroidStuds.y() * pxPerStud);
        const QPointF offsetFromCentroid = source.topLeft() - centroidPx;
        dragPreviewItem_->setOffset(offsetFromCentroid);
        dragPreviewItem_->setOpacity(0.55);
        dragPreviewItem_->setZValue(1e8);
        dragPreviewItem_->setTransformationMode(Qt::SmoothTransformation);
        scene()->addItem(dragPreviewItem_);
        dragPreviewKey_ = cacheKey;
        dragPreviewModuleCentroidScenePx_ = centroidPx;
        dragPreviewModuleBricks_ = std::move(moduleBricks);
    }

    // Modules drop centroid-at-cursor with no rotation. On the grid, its
    // lead part's snap corner lands on it, as the drop does.
    QPointF placedScene = cursorScenePx;
    if (snapStepStuds_ > 0.0) {
        const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
        const QPointF cursorStuds = cursorScenePx / pxPerStud;
        if (const core::Brick* lead = parts::placement::snapLead(dragPreviewModuleBricks_, parts_)) {
            const QPointF rawCorner = cursorStuds + parts::placement::snapCorner(*lead, parts_);
            placedScene = (cursorStuds + gridsnap::gridShift(rawCorner, snapStepStuds_)) * pxPerStud;
        }
    }
    // Connection snap, as the drop will do it (with this drag's hold and
    // speed gate).
    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    const QPointF placedStuds(placedScene.x() / pxPerStud, placedScene.y() / pxPerStud);
    std::vector<core::Brick> placed = dragPreviewModuleBricks_;
    std::vector<const core::Brick*> refs;
    for (auto& b : placed) {
        b.displayArea.translate(placedStuds);
        refs.push_back(&b);
    }
    sampleSnapSpeed(moduleSnap_, mapFromScene(cursorScenePx));
    const auto snap = moduleSnapShift(
        refs, QPointF(cursorScenePx.x() / pxPerStud, cursorScenePx.y() / pxPerStud), &moduleSnap_, false);
    // The ghost turns about its centroid (its origin) as the module does.
    if (snap) placedScene = turnPoint(placedStuds, snap->turn, snap->pivot, snap->to) * pxPerStud;
    dragPreviewItem_->setRotation(snap ? snap->turn : 0.0);
    dragPreviewItem_->setPos(placedScene);
    const QPointF ring = snap ? snap->to * pxPerStud : QPointF();
    setSnapMarks(snap.has_value(), ring, snap ? std::optional<QPointF>(ring) : std::nullopt);
}

// A set from the parts list: its parts as one ghost, snapped as the drop
// will snap them (addPartAtScenePos): any free end, turning as one to face
// the end it joins.
void MapView::updateSetDragPreview(const QString& setKey, QPointF cursorScenePx) {
    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    const QString cacheKey = QStringLiteral("set:") + setKey;
    if (!dragPreviewItem_ || dragPreviewKey_ != cacheKey) {
        clearDragPreview();
        // The set about its own origin, drawn once for this drag.
        edit::ExpandedSet set = edit::expandSet(parts_, setKey, QPointF(0, 0));
        if (set.bricks.empty()) return;
        QRectF bboxPx;
        for (const auto& b : set.bricks) {
            const QRectF r(b.displayArea.topLeft() * pxPerStud, b.displayArea.size() * pxPerStud);
            bboxPx = bboxPx.isNull() ? r : bboxPx.united(r);
        }
        if (bboxPx.isEmpty()) return;
        core::Map ghost;
        auto layer = std::make_unique<core::LayerBrick>();
        layer->bricks = set.bricks;
        ghost.layers().push_back(std::move(layer));
        QGraphicsScene tmpScene;
        rendering::SceneBuilder builder(tmpScene, parts_);
        builder.build(ghost);
        const QRectF source = tmpScene.itemsBoundingRect().united(bboxPx).adjusted(-2, -2, 2, 2);
        QImage img(static_cast<int>(std::ceil(source.width())), static_cast<int>(std::ceil(source.height())),
                   QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        {
            QPainter p(&img);
            p.setRenderHint(QPainter::Antialiasing);
            p.setRenderHint(QPainter::SmoothPixmapTransform);
            tmpScene.render(&p, QRectF(0, 0, img.width(), img.height()), source, Qt::KeepAspectRatio);
        }
        dragPreviewItem_ = new QGraphicsPixmapItem(QPixmap::fromImage(std::move(img)));
        // The item's origin is the set's origin: it turns about it.
        dragPreviewItem_->setOffset(source.topLeft());
        dragPreviewItem_->setOpacity(0.55);
        dragPreviewItem_->setZValue(1e8);
        dragPreviewItem_->setTransformationMode(Qt::SmoothTransformation);
        scene()->addItem(dragPreviewItem_);
        dragPreviewKey_ = cacheKey;
        dragPreviewModuleBricks_ = std::move(set.bricks);
    }
    const QPointF cursorStuds(cursorScenePx.x() / pxPerStud, cursorScenePx.y() / pxPerStud);
    std::vector<core::Brick> placed = dragPreviewModuleBricks_;
    std::vector<const core::Brick*> refs;
    for (auto& b : placed) {
        b.displayArea.translate(cursorStuds);
        refs.push_back(&b);
    }
    sampleSnapSpeed(placeSnap_, mapFromScene(cursorScenePx));
    const auto snap = moduleSnapShift(refs, cursorStuds, &placeSnap_, false);
    const QPointF origin = snap ? turnPoint(cursorStuds, snap->turn, snap->pivot, snap->to) : cursorStuds;
    dragPreviewItem_->setRotation(snap ? snap->turn : 0.0);
    dragPreviewItem_->setPos(origin * pxPerStud);
    const QPointF ring = snap ? snap->to * pxPerStud : QPointF();
    setSnapMarks(snap.has_value(), ring, snap ? std::optional<QPointF>(ring) : std::nullopt);
}

bool MapView::dropModuleAt(const QString& bbmPath, QPointF scenePos, snapfeel::Session* dragSnap) {
    clearDragPreview();
    if (bbmPath.isEmpty()) return false;
    auto res = saveload::readBbm(bbmPath);
    if (!res.ok()) return false;
    saveload::readModulePlaces(bbmPath, *res.map);
    return placeModule(*res.map, QFileInfo(bbmPath).completeBaseName(), bbmPath, scenePos, dragSnap);
}

QPointF MapView::viewCentre() const { return mapToScene(viewport()->rect().center()); }

std::optional<MapView::ModuleSnap> MapView::moduleSnapShift(const std::vector<const core::Brick*>& bricks,
                                                            QPointF cursorStuds, snapfeel::Session* session,
                                                            bool final) const {
    if (!map_) return std::nullopt;
    // Every connection of the module's bricks counts: one linked inside
    // the module has its partner moving along, not on the map, so it
    // can't find a target there.
    std::vector<MovingConn> moving;
    int index = 0;
    for (const core::Brick* b : bricks) {
        const int bi = index++;
        auto meta = parts_.metadata(b->partNumber);
        if (!meta) continue;
        const QPointF cen = parts::placement::imageCentre(*b, parts_);
        const auto& conns = meta->connections;
        for (int i = 0; i < conns.size(); ++i) {
            const auto& c = conns[i];
            if (c.type.isEmpty()) continue;
            const QPointF world = cen + rotatePoint(c.position, b->orientation);
            const QPointF d = world - cursorStuds;
            moving.push_back({ QStringLiteral("module#%1#%2").arg(bi).arg(i), c.type, world,
                               std::hypot(d.x(), d.y()), c.angleDegrees + b->orientation });
        }
    }
    const double reach = connectionSnapReachStuds();
    const bool bypass = session && snapBypassed();  // Alt only counts in a drag
    const auto targets = reach > 0.0 && !bypass && !moving.empty() ? freeTargets(*map_, parts_)
                                                                    : std::vector<FreeTarget>{};
    // A module turns as a whole to face the end, at any angle.
    const SnapPick pick = pickConnectionSnap(moving, targets, reach, session, bypass, final);
    if (!pick.applied()) return std::nullopt;
    return ModuleSnap{ moving[pick.moving].world, targets[pick.target].world, pick.turn };
}

bool MapView::placeModule(core::Map& loaded, const QString& name, const QString& source, QPointF scenePos,
                          snapfeel::Session* dragSnap, const QString& libraryId, int libraryVersion,
                          const std::optional<QJsonObject>& shared, const core::ModuleSetup& setup) {
    const HoldUpdates hold(this);
    if (!map_) return false;
    {
        QStringList keys;
        for (const auto& L : loaded.layers()) {
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) keys << b.partNumber;
        }
        if (placementRefused(keys, PlacingModule)) return false;
    }
    parts::placement::fixStaleAreas(loaded, parts_);
    // Its pictures first, with the loading card ("Loading part pictures… 3 of 12").
    if (preloadPictures(loaded)) finishLoading();
    const double px = rendering::SceneBuilder::kPixelsPerStud;

    // Build per-layer batches (preserves the module's z-order /
    // layering so tracks don't land on top of scenery) and translate
    // every batch's bricks so the module's centroid lands at the
    // drop position.
    std::vector<edit::ImportBbmAsModuleCommand::LayerBatch> batches;
    QPointF srcCentre; int count = 0;
    for (const auto& L : loaded.layers()) {
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        edit::ImportBbmAsModuleCommand::LayerBatch batch;
        batch.layerName = L->name.isEmpty() ? QStringLiteral("Module") : L->name;
        for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) {
            srcCentre += b.displayArea.center(); ++count;
            core::Brick copy = b;
            batch.sourceIds << b.guid;
            copy.guid.clear();
            batch.bricks.push_back(std::move(copy));
        }
        // Its sets stay sets, under new ids.
        batch.groups = core::cloneGroups(static_cast<const core::LayerBrick&>(*L), batch.bricks,
                                         [] { return core::newBbmId(); });
        if (!batch.bricks.empty()) batches.push_back(std::move(batch));
    }
    if (batches.empty() || count == 0) return false;
    batches.front().places = edit::placesInModule(loaded);
    srcCentre /= count;
    QPointF targetCentre(scenePos.x() / px, scenePos.y() / px);
    // On the grid, the module's lead part's snap corner lands on it, as
    // BlueBrick drops a group: held by its middle, by the part that holds
    // its first connection.
    if (snapStepStuds_ > 0.0) {
        std::vector<core::Brick> all;
        for (const auto& batch : batches) all.insert(all.end(), batch.bricks.begin(), batch.bricks.end());
        if (const core::Brick* lead = parts::placement::snapLead(all, parts_)) {
            const QPointF rawCorner = parts::placement::snapCorner(*lead, parts_) + targetCentre - srcCentre;
            targetCentre += gridsnap::gridShift(rawCorner, snapStepStuds_);
        }
    }
    const QPointF translation = targetCentre - srcCentre;
    for (auto& batch : batches)
        for (auto& b : batch.bricks) b.displayArea.translate(translation);
    // How the module's own coordinates land on the map (a shared module keeps it: SharedModule.h).
    QPointF moved = translation;
    std::optional<core::DropTurn> dropTurn;

    // Connection-snap pass: if a free connection of the placed module
    // lands within reach of a free compatible end on the map, shift the
    // whole module so they meet, turned as a whole about that connection
    // when the ends don't face yet (SnapFeel: reach, hold, Alt, any angle;
    // from a drag, the drop's final snap keeps the join the drag held).
    {
        std::vector<const core::Brick*> placed;
        for (const auto& batch : batches)
            for (const auto& b : batch.bricks) placed.push_back(&b);
        const auto snap =
            moduleSnapShift(placed, QPointF(scenePos.x() / px, scenePos.y() / px), dragSnap, true);
        if (snap) {
            if (std::abs(snap->turn) > 1e-6) dropTurn = core::DropTurn{ snap->turn, snap->pivot, snap->to };
            else moved += turnPoint(QPointF(), 0.0, snap->pivot, snap->to) - QPointF();
            for (auto& batch : batches) {
                for (auto& b : batch.bricks) {
                    const QPointF centre = parts::placement::imageCentre(b, parts_);
                    b.displayArea.translate(turnPoint(centre, snap->turn, snap->pivot, snap->to) - centre);
                    if (std::abs(snap->turn) > 1e-6)
                        parts::placement::rotateAroundImageCentre(
                            b, static_cast<float>(snapfeel::wrap180(b.orientation + snap->turn)), parts_);
                }
            }
        }
    }
    if (dragSnap) dragSnap->reset();

    // Its sheets go on the layout's sheets with the same names; for the
    // rest, ask where (Cancel puts nothing down).
    if (!SheetChoiceDialog::choose(this, *map_, name, batches)) return false;

    auto* cmd = new edit::ImportBbmAsModuleCommand(
        *map_, source, name, std::move(batches));
    if (!libraryId.isEmpty()) cmd->setLibrary(libraryId, libraryVersion);
    // Its table and power come from the library too.
    cmd->setSetup(setup);
    // Someone else's, shared read-only: locked, following its owner, with where it sits.
    if (shared && !libraryId.isEmpty()) {
        QJsonObject link = *shared;
        link.insert(QStringLiteral("placement"), core::placementJson(core::droppedPlacement(moved, dropTurn)));
        cmd->setShared(link);
    }
    const bool joins = !editingModuleId_.isEmpty();
    if (joins) undoStack_->beginMacro(tr("Insert module"));
    undoStack_->push(cmd);
    const auto placed = cmd->placedBricks();
    if (joins) {
        QSet<QString> guids;
        for (const auto& p : placed) guids.insert(p.guid);
        absorbIntoEditedModule(guids);
        undoStack_->endMacro();
    }
    // Select every just-placed brick so R / Shift+R rotate the
    // freshly-dropped module, and arrow keys nudge it. Without this
    // the user has to rubber-band-select after every drop to do
    // anything else with the module.
    if (!placed.isEmpty()) {
        QSet<QString> wantedGuids;
        QSet<int> wantedLayers;
        for (const auto& p : placed) {
            wantedGuids.insert(p.guid);
            wantedLayers.insert(p.layerIndex);
        }
        QList<QGraphicsItem*> pick;
        const PickIndex& index = pickIndex();
        for (const QString& guid : std::as_const(wantedGuids))
            for (QGraphicsItem* it : index.bricks.value(guid))
                if (wantedLayers.contains(it->data(kBrickDataLayerIndex).toInt())) pick.append(it);
        selectItems(pick);
    }
    return true;
}

void MapView::dropEvent(QDropEvent* e) {
    snapMods_ = e->modifiers();
    clearDropTargetHint();
    const QString partMime   = QString::fromLatin1(PartsBrowser::kPartMimeType);
    const QString moduleMime = QString::fromLatin1(kModuleDragMimeType);
    const QPointF scenePos = mapToScene(e->position().toPoint());

    if (e->mimeData()->hasFormat(moduleMime)) {
        if (dropModuleAt(QString::fromUtf8(e->mimeData()->data(moduleMime)), scenePos, &moduleSnap_)) e->acceptProposedAction();
        else e->ignore();
        return;
    }

    if (!e->mimeData()->hasFormat(partMime)) {
        clearDragPreview();
        QGraphicsView::dropEvent(e);
        return;
    }
    clearDragPreview();
    const QString key = QString::fromUtf8(e->mimeData()->data(partMime));
    if (key.isEmpty()) { e->ignore(); return; }
    addPartAtScenePos(key, scenePos, &placeSnap_);
    e->acceptProposedAction();
}

void MapView::deleteSelected() {
    const HoldUpdates hold(this);
    if (!map_) return;
    std::vector<edit::DeleteBricksCommand::Entry> brickEntries;
    // Keyed hits for other types — bundled into one undo macro.
    struct TextHit  { int li; QString guid; };
    struct RulerHit { int li; QString guid; };
    std::vector<TextHit>  textHits;
    std::vector<RulerHit> rulerHits;
    QStringList labelIds;
    bool venueSelected = false;

    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (isBrickItem(it)) {
            const int li = it->data(kBrickDataLayerIndex).toInt();
            const QString guid = it->data(kBrickDataGuid).toString();
            if (li < 0 || li >= static_cast<int>(map_->layers().size())) continue;
            auto* L = map_->layers()[li].get();
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            auto& BL = static_cast<core::LayerBrick&>(*L);
            for (int i = 0; i < static_cast<int>(BL.bricks.size()); ++i) {
                if (BL.bricks[i].guid == guid) {
                    edit::DeleteBricksCommand::Entry e;
                    e.layerIndex = li;
                    e.indexInLayer = i;
                    e.brick = BL.bricks[i];
                    brickEntries.push_back(std::move(e));
                    break;
                }
            }
        } else if (isTextItem(it)) {
            textHits.push_back({ it->data(kBrickDataLayerIndex).toInt(),
                                  it->data(kBrickDataGuid).toString() });
        } else if (isRulerItem(it)) {
            rulerHits.push_back({ it->data(kBrickDataLayerIndex).toInt(),
                                    it->data(kBrickDataGuid).toString() });
        } else if (isLabelItem(it)) {
            labelIds.append(it->data(kBrickDataGuid).toString());
        } else if (isVenueItem(it)) {
            venueSelected = true;
        }
    }
    if (brickEntries.empty() && textHits.empty() &&
        rulerHits.empty() && labelIds.isEmpty() && !venueSelected) return;

    // Before mutating, find a connected neighbor of the bricks being
    // deleted so we can move the selection to it after the rebuild.
    // Lets the user fan-delete down a track chain without re-clicking.
    struct NeighborRef { int layerIndex; QString guid; };
    std::optional<NeighborRef> survivingNeighbor;
    if (!brickEntries.empty()) {
        QSet<QString> deletedGuids;
        for (const auto& e : brickEntries) deletedGuids.insert(e.brick.guid);
        // Build connectionGuid -> (layerIndex, brickGuid) so we can resolve
        // either flavour of linkedToId: rebuildConnectivity stores the
        // partner's brick guid, while freshly-loaded .bbm files store the
        // partner's connection guid.
        QHash<QString, NeighborRef> brickByConnGuid;
        QHash<QString, NeighborRef> brickByBrickGuid;
        for (int li = 0; li < static_cast<int>(map_->layers().size()); ++li) {
            auto* L = map_->layers()[li].get();
            if (!L || L->kind() != core::LayerKind::Brick) continue;
            const auto& BL = static_cast<const core::LayerBrick&>(*L);
            for (const auto& bb : BL.bricks) {
                brickByBrickGuid.insert(bb.guid, { li, bb.guid });
                for (const auto& c : bb.connections) {
                    if (!c.guid.isEmpty()) brickByConnGuid.insert(c.guid, { li, bb.guid });
                }
            }
        }
        for (const auto& e : brickEntries) {
            for (const auto& c : e.brick.connections) {
                if (c.linkedToId.isEmpty()) continue;
                NeighborRef ref{-1, {}};
                if (auto it = brickByBrickGuid.constFind(c.linkedToId);
                    it != brickByBrickGuid.constEnd()) {
                    ref = it.value();
                } else if (auto it2 = brickByConnGuid.constFind(c.linkedToId);
                           it2 != brickByConnGuid.constEnd()) {
                    ref = it2.value();
                }
                if (ref.layerIndex < 0) continue;
                if (deletedGuids.contains(ref.guid)) continue;
                survivingNeighbor = ref;
                break;
            }
            if (survivingNeighbor) break;
        }
    }

    undoStack_->beginMacro(tr("Delete selection"));
    if (!brickEntries.empty()) {
        undoStack_->push(new edit::DeleteBricksCommand(*map_, std::move(brickEntries)));
    }
    for (const auto& h : textHits) {
        undoStack_->push(new edit::DeleteTextCellCommand(*map_, h.li, h.guid));
    }
    for (const auto& h : rulerHits) {
        undoStack_->push(new edit::DeleteRulerItemCommand(*map_, h.li, h.guid));
    }
    for (const QString& id : labelIds) {
        undoStack_->push(new edit::DeleteAnchoredLabelCommand(*map_, id));
    }
    if (venueSelected) {
        ConfirmOptions clearVenue;
        clearVenue.title = tr("Remove the venue from this layout?");
        clearVenue.removes = tr("The venue’s outline, walls, doors and obstacles leave this layout.");
        clearVenue.keeps = tr("Your parts stay where they are, and the venue stays in the Venue library if you saved it there.");
        clearVenue.undo = ConfirmDialog::undoWithCtrlZ();
        clearVenue.confirmLabel = tr("Remove");
        if (ConfirmDialog::ask(this, clearVenue)) {
            undoStack_->push(new edit::SetVenueCommand(*map_, std::nullopt));
        }
    }
    undoStack_->endMacro();
    // The undo-stack indexChanged handler rebuilds + preserves selection.
    // If a brick we deleted was connected to something that survived,
    // move the selection onto that neighbor so the user can keep
    // deleting / chaining without re-clicking.
    if (survivingNeighbor) {
        scene()->clearSelection();
        for (QGraphicsItem* it : pickIndex().bricks.value(survivingNeighbor->guid)) {
            if (it->data(kBrickDataLayerIndex).toInt() != survivingNeighbor->layerIndex) continue;
            it->setSelected(true);
            break;
        }
    }
}

}
