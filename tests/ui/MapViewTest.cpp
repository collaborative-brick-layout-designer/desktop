// MapView scene-rebuild behaviour: every undo-stack change rebuilds the
// QGraphicsScene from core::Map, and the rebuild must keep the user's
// selection (by layer + guid) instead of dropping it with the old items.

#include "ui/MapView.h"
#include "core/Ids.h"
#include "core/LayerArea.h"
#include "core/LayerBrick.h"
#include "core/LayerGrid.h"
#include "core/LayerRuler.h"
#include "core/LayerText.h"
#include "core/Map.h"
#include "core/Module.h"
#include "edit/Connectivity.h"
#include "edit/EditCommands.h"
#include "edit/ModuleCommands.h"
#include "edit/Sets.h"
#include "parts/BrickPlacement.h"
#include "parts/PartsLibrary.h"
#include "rendering/ModuleLabels.h"
#include "rendering/SceneBuilder.h"
#include "saveload/BbmReader.h"
#include "ui/BudgetSession.h"
#include "ui/MapViewInternal.h"
#include "ui/PartUsagePanel.h"

#include "../ProcessStores.h"

#include <gtest/gtest.h>
#include <limits>
#include <QElapsedTimer>

#include <algorithm>
#include <cmath>
#include <cstdio>

#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QHash>
#include <QMouseEvent>
#include <QSet>
#include <QSettings>
#include <QTest>
#include <QUndoStack>

using namespace bld;

namespace {

QString fixture() {
    return QString::fromUtf8(BLD_BBM_CORPUS_DIR) + QStringLiteral("/tight-corner.bbm");
}

QList<QGraphicsItem*> brickItems(QGraphicsScene& scene) {
    QList<QGraphicsItem*> out;
    for (QGraphicsItem* it : scene.items()) {
        if (ui::detail::isBrickItem(it)) out.append(it);
    }
    return out;
}

QStringList selectedBrickGuids(QGraphicsScene& scene) {
    QStringList out;
    for (QGraphicsItem* it : scene.selectedItems()) {
        if (ui::detail::isBrickItem(it)) out.append(it->data(ui::detail::kBrickDataGuid).toString());
    }
    out.sort();
    return out;
}

class MapViewTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!QFile::exists(fixture())) GTEST_SKIP() << "tight-corner.bbm missing";
        const QString partsRoot = QString::fromUtf8(BLD_PARTS_LIBRARY_ROOT);
        if (QDir(partsRoot).exists()) {
            parts_.addSearchPath(partsRoot);
            parts_.scan();
        }
        auto loaded = saveload::readBbm(fixture());
        ASSERT_TRUE(loaded.ok()) << loaded.error.toStdString();
        view_ = std::make_unique<ui::MapView>(parts_);
        view_->loadMap(std::move(loaded.map));
        ASSERT_FALSE(brickItems(*view_->scene()).isEmpty());
    }

    // Select the first brick item and return its (layer, guid).
    edit::BrickRef selectFirstBrick() {
        QGraphicsItem* it = brickItems(*view_->scene()).first();
        it->setSelected(true);
        return { it->data(ui::detail::kBrickDataLayerIndex).toInt(),
                 it->data(ui::detail::kBrickDataGuid).toString() };
    }

    parts::PartsLibrary parts_;
    std::unique_ptr<ui::MapView> view_;
};

TEST_F(MapViewTest, RebuildKeepsSelectionAndItemCount) {
    const auto ref = selectFirstBrick();
    const auto before = view_->scene()->items().size();

    view_->rebuildScene();

    EXPECT_EQ(view_->scene()->items().size(), before);
    EXPECT_EQ(selectedBrickGuids(*view_->scene()), QStringList{ ref.guid });
}

TEST_F(MapViewTest, UndoRedoKeepSelection) {
    const auto ref = selectFirstBrick();

    QPointF topLeft;
    for (const auto& layer : view_->currentMap()->layers()) {
        if (layer->kind() != core::LayerKind::Brick) continue;
        for (const auto& b : static_cast<const core::LayerBrick&>(*layer).bricks) {
            if (b.guid == ref.guid) topLeft = b.displayArea.topLeft();
        }
    }
    std::vector<edit::MoveBricksCommand::Entry> entries{
        { ref, topLeft, topLeft + QPointF(8.0, 0.0) } };
    view_->undoStack()->push(new edit::MoveBricksCommand(*view_->currentMap(), std::move(entries)));
    EXPECT_EQ(selectedBrickGuids(*view_->scene()), QStringList{ ref.guid });

    view_->undoStack()->undo();
    EXPECT_EQ(selectedBrickGuids(*view_->scene()), QStringList{ ref.guid });

    view_->undoStack()->redo();
    EXPECT_EQ(selectedBrickGuids(*view_->scene()), QStringList{ ref.guid });
}

}  // namespace

namespace {

void mouse(QWidget* w, QEvent::Type type, QPoint pos, Qt::MouseButtons buttons) {
    const Qt::MouseButton button = type == QEvent::MouseMove ? Qt::NoButton : Qt::LeftButton;
    QMouseEvent ev(type, QPointF(pos), w->mapToGlobal(QPointF(pos)), button, buttons, Qt::NoModifier);
    QApplication::sendEvent(w, &ev);
}

}  // namespace

TEST_F(MapViewTest, DoubleClickDragBendsFlexTrackInOneUndoStep) {
    // The flex chain is found through the parts' connection points, so the
    // track parts must be in the library (an uninitialised submodule leaves
    // an empty folder).
    for (const char* part : { "2865.8", "88492.8", "88493.8" }) {
        if (!parts_.metadata(QString::fromLatin1(part)))
            GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init); missing " << part;
    }
    auto loaded = saveload::readBbm(QStringLiteral(BLD_SOURCE_DIR "/fixtures/bluebrick-oracle/flex-in.bbm"));
    ASSERT_TRUE(loaded.ok());
    view_->loadMap(std::move(loaded.map));
    view_->resize(800, 600);
    const double px = 8.0;  // SceneBuilder::kPixelsPerStud
    view_->centerOn(QPointF(55, 40) * px);
    for (QGraphicsItem* it : brickItems(*view_->scene())) it->setSelected(true);
    const auto bricks = [&]() -> const std::vector<core::Brick>& {
        for (const auto& l : view_->currentMap()->layers())
            if (l->kind() == core::LayerKind::Brick) return static_cast<const core::LayerBrick&>(*l).bricks;
        throw std::runtime_error("no brick layer");
    };
    const std::vector<core::Brick> before = bricks();

    // Grab the far flex-track end (its free connection is at x = 68).
    QWidget* vp = view_->viewport();
    const QPoint grab = view_->mapFromScene(QPointF(67.5, 40) * px);
    mouse(vp, QEvent::MouseButtonPress, grab, Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, grab, Qt::NoButton);
    mouse(vp, QEvent::MouseButtonDblClick, grab, Qt::LeftButton);
    ASSERT_EQ(selectedBrickGuids(*view_->scene()).size(), 10) << "the chain after the straight";
    for (QPointF p : { QPointF(66, 37), QPointF(63, 32) })
        mouse(vp, QEvent::MouseMove, view_->mapFromScene(p * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, view_->mapFromScene(QPointF(63, 32) * px), Qt::NoButton);

    const auto& after = bricks();
    int moved = 0;
    for (size_t i = 0; i < after.size(); ++i)
        if (after[i].displayArea != before[i].displayArea) ++moved;
    EXPECT_GE(moved, 8);
    EXPECT_EQ(after.front().displayArea, before.front().displayArea) << "the straight stays";
    EXPECT_EQ(view_->undoStack()->count(), 1);
    EXPECT_EQ(view_->undoStack()->undoText(), QStringLiteral("Flex move"));

    view_->undoStack()->undo();
    for (size_t i = 0; i < before.size(); ++i) {
        EXPECT_EQ(bricks()[i].displayArea, before[i].displayArea);
        EXPECT_EQ(bricks()[i].orientation, before[i].orientation);
    }
}

TEST_F(MapViewTest, DoubleClickDragBendsAPlacedFlexTrackSet) {
    // A flex track from the library is a set (flex.group: a female and a
    // male half joined by a hinge), placed as one BlueBrick group, never a
    // module. A click picks it whole; a double-click-drag bends it.
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    map->layers().push_back(std::move(layer));
    view_->loadMap(std::move(map));
    view_->resize(800, 600);
    const double px = 8.0;  // SceneBuilder::kPixelsPerStud
    view_->centerOn(QPointF(0, 0));
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    EXPECT_TRUE(view_->currentMap()->sidecar.modules.empty()) << "a set is not a module";
    const auto layerOf = [&]() -> const core::LayerBrick& {
        for (const auto& l : view_->currentMap()->layers())
            if (l->kind() == core::LayerKind::Brick) return static_cast<const core::LayerBrick&>(*l);
        throw std::runtime_error("no brick layer");
    };
    const auto bricks = [&]() -> const std::vector<core::Brick>& { return layerOf().bricks; };
    ASSERT_EQ(bricks().size(), 2u);
    ASSERT_EQ(layerOf().groups.size(), 1u);
    EXPECT_EQ(layerOf().groups.front().partNumber, QStringLiteral("FLEX.GROUP"));
    for (const auto& b : bricks()) EXPECT_EQ(b.myGroupId, layerOf().groups.front().guid);
    // Its own joint is linked.
    EXPECT_EQ(bricks()[0].connections[1].linkedToId, bricks()[1].connections[1].guid);
    const std::vector<core::Brick> before = bricks();
    const int undoBefore = view_->undoStack()->count();

    // Grab the male half near its free end (x = 0.8 + 1.25 studs).
    QWidget* vp = view_->viewport();
    const QPoint grab = view_->mapFromScene(QPointF(1.8, 0) * px);
    mouse(vp, QEvent::MouseButtonPress, grab, Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, grab, Qt::NoButton);
    EXPECT_EQ(selectedBrickGuids(*view_->scene()).size(), 2) << "a click picks the whole set";
    mouse(vp, QEvent::MouseButtonDblClick, grab, Qt::LeftButton);
    for (QPointF p : { QPointF(1.8, -0.2), QPointF(1.7, -0.6) })
        mouse(vp, QEvent::MouseMove, view_->mapFromScene(p * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, view_->mapFromScene(QPointF(1.7, -0.6) * px), Qt::NoButton);

    EXPECT_EQ(view_->undoStack()->count(), undoBefore + 1);
    EXPECT_EQ(view_->undoStack()->undoText(), QStringLiteral("Flex move"));
    float turned = 0.0f;
    for (size_t i = 0; i < bricks().size(); ++i)
        turned = std::max(turned, std::abs(bricks()[i].orientation - before[i].orientation));
    EXPECT_GT(turned, 1.0f);
    EXPECT_LE(turned, 10.01f) << "the flex pivot bends 10 degrees at most";

}

TEST_F(MapViewTest, ADuplicatedSetStaysASet) {
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->name = QStringLiteral("Tracks");
    layer->guid = core::newBbmId();
    map->layers().push_back(std::move(layer));
    view_->loadMap(std::move(map));
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    ASSERT_EQ(selectedBrickGuids(*view_->scene()).size(), 2) << "the placed set is selected";
    view_->duplicateSelection();
    const auto& L = static_cast<const core::LayerBrick&>(*view_->currentMap()->layers().front());
    ASSERT_EQ(L.bricks.size(), 4u);
    ASSERT_EQ(L.groups.size(), 2u);
    EXPECT_NE(L.groups[0].guid, L.groups[1].guid);
    for (const auto& g : L.groups) EXPECT_EQ(g.partNumber, QStringLiteral("FLEX.GROUP"));
    EXPECT_EQ(L.bricks[2].myGroupId, L.groups[1].guid);
    EXPECT_EQ(L.bricks[3].myGroupId, L.groups[1].guid);
    view_->undoStack()->undo();
    EXPECT_EQ(L.groups.size(), 1u);
}

TEST_F(MapViewTest, APartAddedBesideASelectedSetJoinsItsPreferredEnd) {
    // BlueBrick's GroupConnectionPreferenceList: flex.group's next part goes
    // on rail end 0, then 2 (the female's, then the male's).
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    EXPECT_EQ(parts_.metadata(QStringLiteral("flex.group"))->groupNextPreferred,
              (QHash<int, int>{ { 0, 2 }, { 2, 0 } }));
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    map->layers().push_back(std::move(layer));
    view_->loadMap(std::move(map));
    const double px = 8.0; // SceneBuilder::kPixelsPerStud
    const auto& L = static_cast<const core::LayerBrick&>(*view_->currentMap()->layers().front());
    const auto selectSet = [&] {
        view_->scene()->clearSelection();
        for (QGraphicsItem* it : brickItems(*view_->scene())) {
            const QString g = it->data(ui::detail::kBrickDataGuid).toString();
            if (g == L.bricks[0].guid || g == L.bricks[1].guid) it->setSelected(true);
        }
    };
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    ASSERT_EQ(L.bricks.size(), 2u);
    // Far from the set: it goes on the set's end, not where it was put.
    selectSet();
    view_->addPartAtScenePos(QStringLiteral("2865.8"), QPointF(100, 100) * px);
    ASSERT_EQ(L.bricks.size(), 3u);
    EXPECT_FALSE(L.bricks[0].connections[0].linkedToId.isEmpty()) << "on the female's rail end";
    EXPECT_TRUE(L.bricks[1].connections[0].linkedToId.isEmpty());
    selectSet();
    view_->addPartAtScenePos(QStringLiteral("2865.8"), QPointF(100, 100) * px);
    ASSERT_EQ(L.bricks.size(), 4u);
    EXPECT_FALSE(L.bricks[1].connections[0].linkedToId.isEmpty()) << "then on the male's";
}

TEST_F(MapViewTest, DraggingASetFromThePartsListShowsWhereItWillSnap) {
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    map->layers().push_back(std::move(layer));
    view_->loadMap(std::move(map));
    view_->resize(800, 600);
    const double px = 8.0; // SceneBuilder::kPixelsPerStud
    view_->centerOn(QPointF(2, 0) * px);
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    view_->scene()->clearSelection();
    // A second flex track held just past the first's free end (2.05, 0):
    // its own free end (-1.95 from its origin) is a little way off.
    const QPoint at = view_->viewport()->mapToGlobal(view_->mapFromScene(QPointF(4.3, 0.2) * px));
    view_->touchPartDragTo(QStringLiteral("flex.group"), at);
    ASSERT_TRUE(view_->connectionSnapShown()) << "the ghost shows the snap";
    EXPECT_NEAR(view_->connectionSnapPoint().x(), 2.05 * px, 0.05 * px);
    EXPECT_NEAR(view_->connectionSnapPoint().y(), 0.0, 0.05 * px);
    // And the drop lands where the ghost showed.
    ASSERT_TRUE(view_->touchPartDropAt(QStringLiteral("flex.group"), at));
    const auto& L = static_cast<const core::LayerBrick&>(*view_->currentMap()->layers().front());
    ASSERT_EQ(L.bricks.size(), 4u);
    EXPECT_FALSE(L.bricks[1].connections[0].linkedToId.isEmpty()) << "joined to the first set";
}

TEST_F(MapViewTest, ABendHandleOnTheFreeEndBendsTheWholeRun) {
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    map->layers().push_back(std::move(layer));
    view_->loadMap(std::move(map));
    view_->resize(800, 600);
    const double px = 8.0;  // SceneBuilder::kPixelsPerStud
    view_->centerOn(QPointF(2, 0) * px);
    // Two flex track sets end to end: one run of four halves, two hinges.
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(4, 0) * px);
    const auto& L = static_cast<const core::LayerBrick&>(*view_->currentMap()->layers().front());
    ASSERT_EQ(L.bricks.size(), 4u);
    ASSERT_EQ(L.bricks[1].connections[0].linkedToId, L.bricks[2].connections[0].guid) << "the sets are joined";

    // Selecting the first set shows a handle on each free end of the run.
    view_->scene()->clearSelection();
    for (QGraphicsItem* it : brickItems(*view_->scene()))
        if (it->data(ui::detail::kBrickDataGuid).toString() == L.bricks[0].guid) it->setSelected(true);
    auto handles = view_->bendHandlePositions();
    ASSERT_EQ(handles.size(), 2u);
    std::sort(handles.begin(), handles.end(), [](QPointF a, QPointF b) { return a.x() < b.x(); });
    EXPECT_NEAR(handles[0].x(), -1.95, 0.01);
    EXPECT_NEAR(handles[1].x(), 6.05, 0.01);

    const std::vector<core::Brick> before = L.bricks;
    const int undoBefore = view_->undoStack()->count();
    QWidget* vp = view_->viewport();
    const QPoint grab = view_->mapFromScene(handles[1] * px);
    // A click without a drag changes nothing (and opens nothing).
    mouse(vp, QEvent::MouseButtonPress, grab, Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, grab, Qt::NoButton);
    EXPECT_EQ(view_->undoStack()->count(), undoBefore);
    // A drag bends the run; the far end stays put.
    mouse(vp, QEvent::MouseButtonPress, grab, Qt::LeftButton);
    for (QPointF p : { QPointF(6, -0.5), QPointF(5.8, -1.5) })
        mouse(vp, QEvent::MouseMove, view_->mapFromScene(p * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, view_->mapFromScene(QPointF(5.8, -1.5) * px), Qt::NoButton);
    EXPECT_EQ(view_->undoStack()->count(), undoBefore + 1);
    EXPECT_EQ(view_->undoStack()->undoText(), QStringLiteral("Bend flex track"));
    EXPECT_EQ(L.bricks[0].displayArea, before[0].displayArea) << "the other end stays";
    EXPECT_NE(L.bricks[3].orientation, before[3].orientation);
    EXPECT_EQ(L.groups.size(), 2u) << "still two sets";
}

namespace {

// A brick layer holding one flex track set, selected, for the bend handle.
void oneSelectedFlexSet(ui::MapView& view, QGraphicsScene& scene) {
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    map->layers().push_back(std::move(layer));
    view.loadMap(std::move(map));
    view.resize(800, 600);
    view.addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    for (QGraphicsItem* it : brickItems(scene)) it->setSelected(true);
}

}  // namespace

TEST_F(MapViewTest, ABendHandleKeepsItsScreenSizeAtEveryZoom) {
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    oneSelectedFlexSet(*view_, *view_->scene());
    ASSERT_EQ(view_->bendHandlePositions().size(), 2u);
    const double px = 8.0;  // SceneBuilder::kPixelsPerStud
    // The left end's handle: grabbed from the side away from the other one.
    const auto ends = view_->bendHandlePositions();
    const int left = ends[0].x() < ends[1].x() ? 0 : 1;
    const QPointF handle = ends[left] * px;
    // Zoomed far out, as drawn, and far in: the same 9 px ring, grabbed
    // within 12 px, frame after frame.
    for (double zoom : { 0.25, 1.0, 6.0 }) {
        view_->setTransform(QTransform::fromScale(zoom, zoom));
        view_->centerOn(handle);
        QCoreApplication::processEvents();
        EXPECT_NEAR(view_->bendHandleRadiusScenePx() * zoom, 9.0, 1e-9) << "zoom " << zoom;
        EXPECT_NEAR(view_->bendHandleRadiusScenePx(true) * zoom, 12.0, 1e-9) << "zoom " << zoom;
        const QPoint at = view_->mapFromScene(handle);
        EXPECT_EQ(view_->bendHandleAt(at + QPoint(-10, 0)), left) << "zoom " << zoom;
        EXPECT_EQ(view_->bendHandleAt(at + QPoint(-16, 0)), -1) << "zoom " << zoom;
    }
}

TEST_F(MapViewTest, BendingTheEndOntoTrackAtALargeAngleLinksIt) {
    if (!parts_.metadata(QStringLiteral("flex.group")) || !parts_.metadata(QStringLiteral("2865.8")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    // A straight, six flex track sets, and a straight where the run ends
    // when each set bends 8 degrees: 48 degrees in all.
    const int sets = 6;
    const float bend = 8.0f;
    QPointF at(-1.95, 0.0);
    float turn = 0.0f;
    for (int k = 0; k < sets; ++k) {
        core::Brick female, male;
        female.partNumber = QStringLiteral("88492.8");
        male.partNumber = QStringLiteral("88493.8");
        female.orientation = turn;
        parts::placement::placeByConnection(female, 0, at, parts_);
        male.orientation = turn + bend;
        parts::placement::placeByConnection(male, 1, parts::placement::connectionWorld(female, 1, parts_), parts_);
        at = parts::placement::connectionWorld(male, 0, parts_);
        turn += bend;
    }
    core::Brick target;
    target.guid = core::newBbmId();
    target.partNumber = QStringLiteral("2865.8");
    target.orientation = turn;
    parts::placement::placeByConnection(target, 0, at, parts_);
    core::Brick start;
    start.guid = core::newBbmId();
    start.partNumber = QStringLiteral("2865.8");
    parts::placement::placeByConnection(start, 1, QPointF(-1.95, 0.0), parts_);

    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    layer->bricks.push_back(start);
    for (int k = 0; k < sets; ++k) {
        auto set = edit::expandSet(parts_, QStringLiteral("flex.group"), QPointF(4.0 * k, 0.0));
        for (auto& b : set.bricks) layer->bricks.push_back(b);
        for (auto& g : set.groups) layer->groups.push_back(g);
    }
    layer->bricks.push_back(target);
    map->layers().push_back(std::move(layer));
    edit::rebuildConnectivity(*map, parts_);
    view_->loadMap(std::move(map));
    view_->resize(800, 600);
    const double px = 8.0;  // SceneBuilder::kPixelsPerStud
    view_->centerOn(QPointF(12, -8) * px);
    const auto& L = static_cast<const core::LayerBrick&>(*view_->currentMap()->layers().front());
    const core::Brick& last = L.bricks[2 * sets];  // the last male half
    ASSERT_TRUE(last.connections[0].linkedToId.isEmpty());
    for (QGraphicsItem* it : brickItems(*view_->scene()))
        if (it->data(ui::detail::kBrickDataGuid).toString() == L.bricks[1].guid) it->setSelected(true);
    ASSERT_EQ(view_->bendHandlePositions().size(), 1u) << "one free end: the other is joined to the straight";
    const QPointF handle = view_->bendHandlePositions().front();
    EXPECT_NEAR(handle.x(), 4.0 * sets - 1.95, 0.01);

    // Drag the handle over, with a wobbly hand, to just short of the target.
    QWidget* vp = view_->viewport();
    mouse(vp, QEvent::MouseButtonPress, view_->mapFromScene(handle * px), Qt::LeftButton);
    const QPointF near = at + QPointF(-0.6, 0.4);
    for (int i = 1; i <= 12; ++i) {
        const double f = i / 12.0;
        const QPointF wobble(0.25 * std::sin(i * 1.7), 0.25 * std::cos(i * 2.3));
        mouse(vp, QEvent::MouseMove, view_->mapFromScene((handle + (near - handle) * f + wobble * f) * px), Qt::LeftButton);
    }
    mouse(vp, QEvent::MouseButtonRelease, view_->mapFromScene(near * px), Qt::NoButton);

    EXPECT_EQ(view_->undoStack()->undoText(), QStringLiteral("Bend flex track"));
    EXPECT_EQ(last.connections[0].linkedToId, L.bricks.back().connections[0].guid) << "the end joined the straight";
    EXPECT_NEAR(last.orientation, turn, 2.0) << "facing the straight (the solver stops within about 2 degrees)";
    EXPECT_EQ(L.bricks[1].connections[0].linkedToId, L.bricks[0].connections[1].guid) << "the run still holds on to the first straight";
}

namespace {

// Drags the first bend handle a little: true when it bent (one step).
bool bendByFirstHandle(ui::MapView& view, QPointF by) {
    const double px = 8.0;  // SceneBuilder::kPixelsPerStud
    const auto handles = view.bendHandlePositions();
    if (handles.empty()) return false;
    const int before = view.undoStack()->count();
    QWidget* vp = view.viewport();
    const QPoint at = view.mapFromScene(handles.front() * px);
    mouse(vp, QEvent::MouseButtonPress, at, Qt::LeftButton);
    for (int i = 1; i <= 4; ++i) mouse(vp, QEvent::MouseMove, view.mapFromScene((handles.front() + by * (i / 4.0)) * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, view.mapFromScene((handles.front() + by) * px), Qt::NoButton);
    return view.undoStack()->count() == before + 1 && view.undoStack()->undoText() == QStringLiteral("Bend flex track");
}

std::unique_ptr<core::Map> oneBrickLayer() {
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->guid = core::newBbmId();
    layer->name = QStringLiteral("Tracks");
    map->layers().push_back(std::move(layer));
    return map;
}

}  // namespace

TEST_F(MapViewTest, AHandleOnASingleSetBends) {
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    view_->loadMap(oneBrickLayer());
    view_->resize(800, 600);
    view_->centerOn(QPointF(0, 0));
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    ASSERT_EQ(view_->bendHandlePositions().size(), 2u);
    EXPECT_TRUE(bendByFirstHandle(*view_, { 0.2, 0.6 }));
}

TEST_F(MapViewTest, ADuplicatedSetOnTopOfItsOriginalStillBends) {
    // Aaron's crash: Duplicate puts the copy where the view is (here on the
    // original), and the copy kept the original's connection ids, so the
    // links went round in a circle and the bend never ended.
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    view_->loadMap(oneBrickLayer());
    view_->resize(800, 600);
    view_->centerOn(QPointF(0, 0));
    view_->addPartAtScenePos(QStringLiteral("flex.group"), QPointF(0, 0));
    view_->duplicateSelection();
    view_->duplicateSelection();
    const auto& L = static_cast<const core::LayerBrick&>(*view_->currentMap()->layers().front());
    ASSERT_EQ(L.bricks.size(), 6u);
    QSet<QString> ids;
    for (const auto& b : L.bricks)
        for (const auto& c : b.connections) {
            EXPECT_FALSE(ids.contains(c.guid)) << "a repeated connection id";
            ids.insert(c.guid);
        }
    for (QGraphicsItem* it : brickItems(*view_->scene())) it->setSelected(true);
    ASSERT_FALSE(view_->bendHandlePositions().empty());
    bendByFirstHandle(*view_, { 0.2, 0.6 });  // it ends: that's the test
    view_->undoStack()->undo();
}

TEST_F(MapViewTest, BendingRightAfterModulesBecomeSets) {
    // A layout from before: two flex sets kept as modules, the second a
    // copy that kept the first's connection ids, joined end to end. Opened,
    // they become sets; bending them then must work.
    if (!parts_.metadata(QStringLiteral("flex.group")))
        GTEST_SKIP() << "the BlueBrickParts library isn't checked out (run git submodule update --init)";
    auto map = oneBrickLayer();
    auto& layer = static_cast<core::LayerBrick&>(*map->layers().front());
    for (int k = 0; k < 2; ++k) {
        auto set = edit::expandSet(parts_, QStringLiteral("flex.group"), QPointF(4.0 * k, 0.0));
        core::Module m;
        m.id = core::newBbmId();
        m.name = QStringLiteral("Flex Track");
        for (int i = 0; i < static_cast<int>(set.bricks.size()); ++i) {
            auto& b = set.bricks[i];
            b.myGroupId.clear();
            m.memberIds.insert(b.guid);
            layer.bricks.push_back(b);
        }
        map->sidecar.modules.push_back(m);
    }
    edit::rebuildConnectivity(*map, parts_);
    // The copy's connection ids, as an old Duplicate left them.
    for (int i = 0; i < 2; ++i) layer.bricks[2 + i].connections = layer.bricks[i].connections;
    view_->loadMap(std::move(map));
    view_->resize(800, 600);
    view_->centerOn(QPointF(2, 0) * 8.0);
    auto* cur = view_->currentMap();
    const auto sets = edit::findSetModules(*cur, parts_);
    ASSERT_EQ(sets.size(), 2u);
    view_->undoStack()->push(edit::makeSetsCommand(*cur, sets));
    EXPECT_TRUE(cur->sidecar.modules.empty());
    const auto& L = static_cast<const core::LayerBrick&>(*cur->layers().front());
    for (QGraphicsItem* it : brickItems(*view_->scene()))
        if (it->data(ui::detail::kBrickDataGuid).toString() == L.bricks[0].guid) it->setSelected(true);
    ASSERT_EQ(view_->bendHandlePositions().size(), 2u) << "one run of two sets, two free ends";
    EXPECT_TRUE(bendByFirstHandle(*view_, { 0.2, -0.8 }));
}

TEST_F(MapViewTest, BudgetLimitationRefusesPartsOverTheirLimit) {
    QSettings().setValue(QStringLiteral("general/warnBudgetLimitation"), false);  // no modal message
    ui::BudgetSession budget(parts_);
    view_->setBudget(&budget);
    budget.attach(view_.get());  // the budget is the open layout's
    budget.create();
    budget.setLimit(QStringLiteral("3001.1"), 1);
    const int before = view_->undoStack()->count();

    budget.setUseBudgetLimitation(false);
    view_->addPartAtScenePos(QStringLiteral("3001.1"), QPointF(0, 0));
    view_->addPartAtScenePos(QStringLiteral("3001.1"), QPointF(80, 0));
    EXPECT_EQ(view_->undoStack()->count(), before + 2) << "no limitation: both placed";

    budget.setUseBudgetLimitation(true);
    view_->addPartAtScenePos(QStringLiteral("3001.1"), QPointF(160, 0));
    EXPECT_EQ(view_->undoStack()->count(), before + 2) << "over the limit: refused";
    budget.setLimit(QStringLiteral("3001.1"), 3);  // (an undo step of its own)
    view_->addPartAtScenePos(QStringLiteral("3001.1"), QPointF(160, 0));
    EXPECT_EQ(view_->undoStack()->count(), before + 4) << "raised limit: placed";

    budget.setUseBudgetLimitation(false);
    view_->setBudget(nullptr);
}

TEST_F(MapViewTest, DraggingEmptySpaceMovesTheGridOriginByCells) {
    auto* map = view_->currentMap();
    int gi = -1;
    for (int i = 0; i < static_cast<int>(map->layers().size()); ++i)
        if (map->layers()[i]->kind() == core::LayerKind::Grid) { gi = i; break; }
    ASSERT_GE(gi, 0);
    auto& grid = static_cast<core::LayerGrid&>(*map->layers()[gi]);
    grid.displayCellIndex = true;
    grid.visible = true;
    map->selectedLayerIndex = gi;
    const QPoint before = grid.cellIndexCorner;
    const double px = 8.0, cell = grid.gridSizeInStud;
    view_->resize(800, 600);
    const QPointF start(-40.5 * cell, -40.5 * cell);  // far from any brick
    view_->centerOn(start * px);
    QWidget* vp = view_->viewport();

    // Cancelled with the right button: nothing changes.
    mouse(vp, QEvent::MouseButtonPress, view_->mapFromScene(start * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseMove, view_->mapFromScene((start + QPointF(cell, 0)) * px), Qt::LeftButton);
    QMouseEvent right(QEvent::MouseButtonPress, QPointF(view_->mapFromScene(start * px)), QPointF(), Qt::RightButton,
                      Qt::LeftButton | Qt::RightButton, Qt::NoModifier);
    QApplication::sendEvent(vp, &right);
    EXPECT_EQ(grid.cellIndexCorner, before);
    mouse(vp, QEvent::MouseButtonRelease, view_->mapFromScene(start * px), Qt::NoButton);
    EXPECT_EQ(view_->undoStack()->count(), 0);

    // Two cells right, one down: one undo step.
    mouse(vp, QEvent::MouseButtonPress, view_->mapFromScene(start * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseMove, view_->mapFromScene((start + QPointF(cell, 0)) * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseMove, view_->mapFromScene((start + QPointF(2 * cell, cell)) * px), Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, view_->mapFromScene((start + QPointF(2 * cell, cell)) * px), Qt::NoButton);
    auto& after = static_cast<core::LayerGrid&>(*view_->currentMap()->layers()[gi]);
    EXPECT_EQ(after.cellIndexCorner, before + QPoint(2, 1));
    EXPECT_EQ(view_->undoStack()->count(), 1);
    view_->undoStack()->undo();
    EXPECT_EQ(static_cast<core::LayerGrid&>(*view_->currentMap()->layers()[gi]).cellIndexCorner, before);
}

// A grid of 0 studs (or less) is drawn a stud apart, as the cell indices
// and the snapping take it.
TEST_F(MapViewTest, AGridSizeBelowOneIsDrawnAsOneStud) {
    auto* map = view_->currentMap();
    int gi = -1;
    for (int i = 0; i < static_cast<int>(map->layers().size()); ++i)
        if (map->layers()[i]->kind() == core::LayerKind::Grid) { gi = i; break; }
    ASSERT_GE(gi, 0);
    auto& grid = static_cast<core::LayerGrid&>(*map->layers()[gi]);
    view_->resize(400, 300);
    for (const int size : { 0, -8 }) {
        grid.gridSizeInStud = size;
        grid.visible = true;
        grid.displayGrid = true;
        grid.displaySubGrid = true;
        const QImage shot = view_->grab().toImage();
        EXPECT_FALSE(shot.isNull()) << size;
    }
}

// A subdivision far too fine to see (from a file or a live layout) is
// drawn without its sub-grid lines, at once, instead of billions of them.
TEST_F(MapViewTest, ASubGridTooFineToSeeIsLeftOutAndDrawingFinishes) {
    auto* map = view_->currentMap();
    int gi = -1;
    for (int i = 0; i < static_cast<int>(map->layers().size()); ++i)
        if (map->layers()[i]->kind() == core::LayerKind::Grid) { gi = i; break; }
    ASSERT_GE(gi, 0);
    auto& grid = static_cast<core::LayerGrid&>(*map->layers()[gi]);
    view_->resize(400, 300);
    grid.visible = true;
    grid.displayGrid = true;
    grid.displaySubGrid = true;
    grid.gridSizeInStud = 1;
    grid.subDivisionNumber = std::numeric_limits<int>::max();
    QElapsedTimer timer;
    timer.start();
    const QImage shot = view_->grab().toImage();
    EXPECT_FALSE(shot.isNull());
    EXPECT_LT(timer.elapsed(), 5000);
}

int main(int argc, char** argv) {
    // Run off screen as ctest and CI do, also when started by hand from a
    // desktop session: a real compositor (Wayland) may refuse the popups and
    // focus the tests drive.
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) qputenv("QT_QPA_PLATFORM", "offscreen");
    // No test asks the real list of HD packs; HdPacksTest sets a server of its own.
    if (qEnvironmentVariableIsEmpty("BLD_HD_PACKS_URL")) qputenv("BLD_HD_PACKS_URL", "none");
    QApplication app(argc, argv);
    // Keep MapView's QSettings reads/writes away from the real app's store.
    // A store of this process's own (ProcessStores.h), removed at the end.
    const ProcessStores stores(QStringLiteral("bld_ui_tests"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

// Aaron's approved proposals (2026-10-06): a picked module duplicates and
// pastes as a module copy; the Modules panel's Delete deletes its parts;
// Undo picks what it brings back; the "(partly hidden)" hover name.
namespace {
// Three parts on one sheet; the first two a module with its own look, pinned and linked.
const core::Module& threePartsAndAModule(ui::MapView& view) {
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    layer->name = QStringLiteral("Track");
    layer->guid = core::newBbmId();
    for (int i = 0; i < 3; ++i) {
        core::Brick b;
        b.guid = core::newBbmId();
        b.partNumber = QStringLiteral("3001.1");
        b.displayArea = QRectF(i * 10.0, 0, 4, 2);
        layer->bricks.push_back(b);
    }
    core::Module m;
    m.id = QStringLiteral("harbour");
    m.name = QStringLiteral("Harbour");
    m.memberIds = { layer->bricks[0].guid, layer->bricks[1].guid };
    m.outlineColor = QStringLiteral("#ff0000");
    m.pinned = true;
    m.libraryModuleId = QStringLiteral("lib-1");
    m.libraryVersion = 3;
    map->sidecar.modules.push_back(m);
    map->layers().push_back(std::move(layer));
    view.loadMap(std::move(map));
    return view.currentMap()->sidecar.modules.front();
}
void pick(ui::MapView& view, const QSet<QString>& guids) {
    view.selectParts(guids);
}
const core::LayerBrick& sheet(ui::MapView& view) {
    return static_cast<const core::LayerBrick&>(*view.currentMap()->layers().front());
}
} // namespace

TEST_F(MapViewTest, DuplicatingAPickedModuleMakesAModuleCopy) {
    const QSet<QString> members = threePartsAndAModule(*view_).memberIds;
    pick(*view_, members);
    view_->duplicateSelection();
    const auto& mods = view_->currentMap()->sidecar.modules;
    ASSERT_EQ(mods.size(), 2u);
    const core::Module& copy = mods[1];
    EXPECT_EQ(copy.name, QStringLiteral("Harbour (copy)"));
    EXPECT_EQ(copy.outlineColor, QStringLiteral("#ff0000"));
    EXPECT_FALSE(copy.pinned);
    EXPECT_TRUE(copy.libraryModuleId.isEmpty());
    EXPECT_EQ(copy.libraryVersion, 0);
    EXPECT_EQ(copy.memberIds.size(), 2);
    EXPECT_TRUE((copy.memberIds & members).isEmpty());
    EXPECT_EQ(sheet(*view_).bricks.size(), 5u);
    // One undo step takes the parts and the copy away.
    view_->undoStack()->undo();
    EXPECT_EQ(view_->currentMap()->sidecar.modules.size(), 1u);
    EXPECT_EQ(sheet(*view_).bricks.size(), 3u);
}

TEST_F(MapViewTest, CopyAndPasteOfAPickedModuleMakesAModuleCopyButOtherPartsStayLoose) {
    const auto& mod = threePartsAndAModule(*view_);
    const QString loose = sheet(*view_).bricks[2].guid;
    pick(*view_, mod.memberIds);
    view_->copySelection();
    view_->pasteClipboard();
    ASSERT_EQ(view_->currentMap()->sidecar.modules.size(), 2u);
    EXPECT_EQ(view_->currentMap()->sidecar.modules[1].name, QStringLiteral("Harbour (copy)"));
    // A module and a part more: no module copy.
    QSet<QString> more = view_->currentMap()->sidecar.modules[0].memberIds;
    more.insert(loose);
    pick(*view_, more);
    view_->copySelection();
    view_->pasteClipboard();
    EXPECT_EQ(view_->currentMap()->sidecar.modules.size(), 2u);
}

TEST_F(MapViewTest, DeletingAModuleDeletesItsPartsAndUndoPicksThemAgain) {
    const auto& mod = threePartsAndAModule(*view_);
    const QSet<QString> members = mod.memberIds;
    auto* cmd = edit::deleteModuleWithPartsCommand(*view_->currentMap(), QStringLiteral("harbour"));
    ASSERT_NE(cmd, nullptr);
    view_->undoStack()->push(cmd);
    EXPECT_EQ(sheet(*view_).bricks.size(), 1u);
    EXPECT_TRUE(view_->currentMap()->sidecar.modules.empty());
    view_->scene()->clearSelection();
    view_->undoStack()->undo();
    EXPECT_EQ(sheet(*view_).bricks.size(), 3u);
    ASSERT_EQ(view_->currentMap()->sidecar.modules.size(), 1u);
    QStringList want(members.begin(), members.end());
    want.sort();
    EXPECT_EQ(selectedBrickGuids(*view_->scene()), want) << "Undo picks the parts it brought back";
    // Redo takes them again; Undo once more picks them again.
    view_->undoStack()->redo();
    view_->undoStack()->undo();
    EXPECT_EQ(selectedBrickGuids(*view_->scene()), want);
}

TEST_F(MapViewTest, AnUndoThatBringsNothingBackKeepsThePick) {
    threePartsAndAModule(*view_);
    const QString loose = sheet(*view_).bricks[2].guid;
    std::vector<edit::MoveBricksCommand::Entry> entries{ { { 0, loose }, QPointF(20, 0), QPointF(28, 0) } };
    view_->undoStack()->push(new edit::MoveBricksCommand(*view_->currentMap(), std::move(entries)));
    pick(*view_, { loose });
    view_->undoStack()->undo();
    EXPECT_EQ(selectedBrickGuids(*view_->scene()), QStringList{ loose });
}

// A sheet made for the first text, ruler, area or paste is part of that step:
// Undo takes it away too (it used to leave an empty sheet, in no undo step).
TEST_F(MapViewTest, UndoTakesAwayTheSheetMadeForTheFirstTextRulerAreaOrPaste) {
    threePartsAndAModule(*view_);
    const auto sheets = [&] { return view_->currentMap()->layers().size(); };
    const auto undoAll = [&] {
        while (view_->undoStack()->canUndo()) view_->undoStack()->undo();
    };
    ASSERT_EQ(sheets(), 1u);

    view_->addTextAtScenePos(QStringLiteral("Station"), QPointF(100, 100));
    ASSERT_EQ(sheets(), 2u);
    ASSERT_EQ(static_cast<const core::LayerText&>(*view_->currentMap()->layers()[1]).textCells.size(), 1u);
    view_->undoStack()->undo();
    EXPECT_EQ(sheets(), 1u) << "text";
    view_->undoStack()->redo();
    ASSERT_EQ(sheets(), 2u);
    EXPECT_EQ(static_cast<const core::LayerText&>(*view_->currentMap()->layers()[1]).textCells.size(), 1u);
    undoAll();
    EXPECT_EQ(sheets(), 1u);

    view_->resize(600, 400);
    view_->show();
    const QPoint from(200, 200), to(320, 200);
    for (const auto& [tool, name] : { std::pair{ ui::MapView::Tool::DrawLinearRuler, "ruler" },
                                      std::pair{ ui::MapView::Tool::PaintArea, "area" } }) {
        view_->setTool(tool);
        QTest::mousePress(view_->viewport(), Qt::LeftButton, {}, from);
        QTest::mouseMove(view_->viewport(), to);
        QTest::mouseRelease(view_->viewport(), Qt::LeftButton, {}, to);
        view_->setTool(ui::MapView::Tool::Select);
        ASSERT_EQ(sheets(), 2u) << name;
        undoAll();
        EXPECT_EQ(sheets(), 1u) << name;
    }

    // Pasted into another layout, which has no sheet of that name.
    pick(*view_, { sheet(*view_).bricks[2].guid });
    view_->copySelection();
    auto other = std::make_unique<core::Map>();
    other->layers().push_back(std::make_unique<core::LayerBrick>());
    other->layers().back()->name = QStringLiteral("Roads");
    other->layers().back()->guid = core::newBbmId();
    view_->loadMap(std::move(other));
    view_->pasteClipboard();
    ASSERT_EQ(sheets(), 2u);
    EXPECT_EQ(view_->currentMap()->layers()[1]->name, QStringLiteral("Track"));
    view_->undoStack()->undo();
    EXPECT_EQ(sheets(), 1u) << "paste";
    EXPECT_FALSE(view_->undoStack()->canUndo());
    view_->undoStack()->redo();
    ASSERT_EQ(sheets(), 2u);
    EXPECT_EQ(static_cast<const core::LayerBrick&>(*view_->currentMap()->layers()[1]).bricks.size(), 1u);
}

// Only parts go on the clipboard. Cut took the picked text away for good,
// and copying text emptied the clipboard without a word.
TEST_F(MapViewTest, CutLeavesWhatItCannotCopy) {
    threePartsAndAModule(*view_);
    const QString part = sheet(*view_).bricks[2].guid;
    pick(*view_, { part });
    view_->copySelection();
    view_->addTextAtScenePos(QStringLiteral("Station"), QPointF(100, 100));
    const auto texts = [&] {
        return static_cast<const core::LayerText&>(*view_->currentMap()->layers()[1]).textCells.size();
    };
    const auto pickText = [&](bool andThePart) {
        view_->scene()->clearSelection();
        for (QGraphicsItem* it : view_->scene()->items()) {
            const QString kind = it->data(2).toString();
            if (kind == QLatin1String("text") || (andThePart && it->data(1).toString() == part && kind == QLatin1String("brick")))
                it->setSelected(true);
        }
        ASSERT_FALSE(view_->scene()->selectedItems().isEmpty());
    };
    ASSERT_EQ(texts(), 1u);
    pickText(false);
    view_->cutSelection();
    EXPECT_EQ(texts(), 1u);
    // What was copied before is still there to paste.
    view_->pasteClipboard();
    EXPECT_EQ(sheet(*view_).bricks.size(), 4u);
    view_->undoStack()->undo();
    // A part and a text: the part is cut, the text stays.
    pickText(true);
    view_->cutSelection();
    EXPECT_EQ(sheet(*view_).bricks.size(), 2u);
    EXPECT_EQ(texts(), 1u);
    view_->pasteClipboard();
    EXPECT_EQ(sheet(*view_).bricks.size(), 3u);
}

TEST(ModuleLabels, TheHoverNameSaysPartlyHidden) {
    EXPECT_EQ(rendering::moduleHoverName(QStringLiteral("Harbour"), true, false),
              QStringLiteral("Harbour (partly hidden)"));
    EXPECT_EQ(rendering::moduleHoverName(QStringLiteral("Harbour"), false, true), QStringLiteral("Harbour"));
    EXPECT_TRUE(rendering::moduleHoverName(QStringLiteral("Harbour"), false, false).isEmpty());
    // Long, thin: never taller than half its depth.
    EXPECT_EQ(rendering::moduleLabelFontPx(384, 48, 35), 24);
    EXPECT_EQ(rendering::moduleLabelFontPx(400, 300, 35), 140);
}

namespace {
// A screen point on `item`'s drawn shape (glyphs or line), for a real click.
QPoint pointOn(ui::MapView& view, QGraphicsItem* item) {
    const QRectF r = item->sceneBoundingRect();
    for (int iy = 1; iy < 40; ++iy)
        for (int ix = 1; ix < 40; ++ix) {
            const QPointF at(r.left() + r.width() * ix / 40.0, r.top() + r.height() * iy / 40.0);
            const QPoint screen = view.mapFromScene(at);
            if (item->contains(item->mapFromScene(view.mapToScene(screen))) && view.itemAt(screen) == item)
                return screen;
        }
    return view.mapFromScene(r.center());
}
QGraphicsItem* selectableOf(ui::MapView& view, const QString& kind) {
    for (QGraphicsItem* it : view.scene()->items())
        if (it->data(ui::detail::kBrickDataKind).toString() == kind && (it->flags() & QGraphicsItem::ItemIsSelectable))
            return it;
    return nullptr;
}
}  // namespace

// BlueBrick RotateText / RotateRulers: click a text cell and press R, it
// turns in place; Ctrl+click a ruler too and press R, both turn about
// their shared centre. Undo puts both back.
TEST(MapViewRotate, TextAndRulersTurnWithTheSelection) {
    auto map = std::make_unique<core::Map>();
    auto text = std::make_unique<core::LayerText>();
    core::TextCell cell;
    cell.guid = QStringLiteral("t");
    cell.text = QStringLiteral("MMMMMMMM");
    cell.displayArea = QRectF(10, 10, 8, 2);
    text->textCells.push_back(cell);
    map->layers().push_back(std::move(text));
    auto rulers = std::make_unique<core::LayerRuler>();
    core::LayerRuler::AnyRuler r;
    r.linear.guid = QStringLiteral("r");
    r.linear.point1 = QPointF(0, 20);
    r.linear.point2 = QPointF(8, 20);
    r.linear.displayArea = QRectF(0, 20, 8, 0);
    rulers->rulers.push_back(r);
    map->layers().push_back(std::move(rulers));
    parts::PartsLibrary lib;
    ui::MapView view(lib);
    view.resize(900, 700);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    view.loadMap(std::move(map));
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    view.setTransform(QTransform::fromScale(40.0 / px, 40.0 / px));
    view.centerOn(QPointF(9, 15) * px);
    const auto* T = static_cast<const core::LayerText*>(view.currentMap()->layers()[0].get());
    const auto* R = static_cast<const core::LayerRuler*>(view.currentMap()->layers()[1].get());

    QGraphicsItem* textItem = selectableOf(view, QStringLiteral("text"));
    ASSERT_TRUE(textItem);
    QTest::mouseClick(view.viewport(), Qt::LeftButton, {}, pointOn(view, textItem));
    ASSERT_TRUE(textItem->isSelected());
    QTest::keyClick(&view, Qt::Key_R, Qt::ShiftModifier);  // turns right
    EXPECT_FLOAT_EQ(T->textCells[0].orientation, 90);
    EXPECT_NEAR(T->textCells[0].displayArea.center().x(), 14, 1e-9);
    EXPECT_NEAR(T->textCells[0].displayArea.center().y(), 11, 1e-9);
    EXPECT_NEAR(T->textCells[0].displayArea.width(), 2, 1e-9);
    EXPECT_NEAR(T->textCells[0].displayArea.height(), 8, 1e-9);
    EXPECT_EQ(R->rulers[0].linear.point1, QPointF(0, 20));  // not picked

    textItem = selectableOf(view, QStringLiteral("text"));
    QGraphicsItem* rulerItem = selectableOf(view, QStringLiteral("ruler"));
    ASSERT_TRUE(textItem && rulerItem);
    textItem->setSelected(true);
    QTest::mouseClick(view.viewport(), Qt::LeftButton, Qt::ControlModifier, pointOn(view, rulerItem));
    QTest::keyClick(&view, Qt::Key_R, Qt::ShiftModifier);  // turns right
    // Pivot: the centre of their box, (0, 7)-(15, 20), so (7.5, 13.5)
    // (BlueBrick RotateItems); +90 maps (x, y) to (-y, x).
    EXPECT_FLOAT_EQ(T->textCells[0].orientation, 180);
    EXPECT_NEAR(T->textCells[0].displayArea.center().x(), 10, 1e-9);
    EXPECT_NEAR(T->textCells[0].displayArea.center().y(), 20, 1e-9);
    EXPECT_NEAR(T->textCells[0].displayArea.width(), 8, 1e-9);
    EXPECT_NEAR(R->rulers[0].linear.point1.x(), 1, 1e-9);
    EXPECT_NEAR(R->rulers[0].linear.point1.y(), 6, 1e-9);
    EXPECT_NEAR(R->rulers[0].linear.point2.x(), 1, 1e-9);
    EXPECT_NEAR(R->rulers[0].linear.point2.y(), 14, 1e-9);

    view.undoStack()->undo();
    view.undoStack()->undo();
    EXPECT_FLOAT_EQ(T->textCells[0].orientation, 0);
    EXPECT_EQ(T->textCells[0].displayArea, QRectF(10, 10, 8, 2));
    EXPECT_EQ(R->rulers[0].linear.point1, QPointF(0, 20));
}

// Picked text glows (a drop shadow, wider than the text). Qt sizes a
// shadow in screen pixels, so text with one took up more or less of the
// map at each zoom and the scene's index wasn't told: it kept the text
// under bits of map the text had left, still there once the text was
// deleted, and painting them read freed memory (the 2026-11-18 crash while
// panning). The glow is on copies the index doesn't hold now. Here: zoom
// out and in with text picked, delete it, undo, unpick, redo, and paint.
TEST(MapViewGlow, UnpickedTextDeletedLaterPaintsSafely) {
    auto map = std::make_unique<core::Map>();
    auto text = std::make_unique<core::LayerText>();
    // The index first cuts the map down the middle of what is drawn (x = 0
    // here, between the two far ones). A row of text across that line,
    // a pixel apart: some end just short of it, with their glow over it.
    const auto add = [&text](const QString& guid, double x) {
        core::TextCell cell;
        cell.guid = guid;
        cell.text = QStringLiteral("MM");
        cell.displayArea = QRectF(x, 0, 2, 1);
        text->textCells.push_back(cell);
    };
    add(QStringLiteral("left"), -200);
    add(QStringLiteral("right"), 198);
    for (int i = 0; i < 48; ++i) add(QStringLiteral("t%1").arg(i), -4.0 + i / 8.0);
    map->layers().push_back(std::move(text));
    parts::PartsLibrary lib;
    ui::MapView view(lib);
    view.resize(900, 700);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    view.loadMap(std::move(map));
    const auto* T = static_cast<const core::LayerText*>(view.currentMap()->layers()[0].get());
    // Glowing copies; the text itself never has an effect.
    const auto glowing = [&view] {
        int n = 0;
        for (QGraphicsItem* it : view.scene()->items()) {
            if (!it->graphicsEffect()) continue;
            EXPECT_NE(it->data(ui::detail::kBrickDataKind).toString(), QLatin1String("text"));
            EXPECT_TRUE(it->parentItem() && (it->parentItem()->flags() & QGraphicsItem::ItemContainsChildrenInShape));
            ++n;
        }
        return n;
    };
    const auto pickAllText = [&view] {
        QList<QGraphicsItem*> texts;
        for (QGraphicsItem* it : view.scene()->items())
            if (it->data(ui::detail::kBrickDataKind).toString() == QLatin1String("text")) texts << it;
        view.selectItems(texts);
    };
    const auto paintAll = [&view] {
        view.fitInView(view.scene()->itemsBoundingRect());
        view.viewport()->repaint();
        // Small pieces too, so every cell of the index is drawn.
        view.setTransform(QTransform::fromScale(4, 4));
        const QRectF all = view.scene()->itemsBoundingRect();
        for (double y = all.top(); y <= all.bottom() + 100; y += 100)
            for (double x = all.left(); x <= all.right() + 150; x += 150) {
                view.centerOn(x, y);
                view.viewport()->repaint();
            }
    };
    paintAll();

    pickAllText();
    EXPECT_EQ(glowing(), 50);
    {  // Each copy sits on its text.
        QSet<QString> onText;
        for (QGraphicsItem* it : view.scene()->items())
            if (it->data(ui::detail::kBrickDataKind).toString() == QLatin1String("text"))
                onText.insert(QStringLiteral("%1 %2").arg(it->sceneBoundingRect().x()).arg(it->sceneBoundingRect().y()));
        for (QGraphicsItem* it : view.scene()->items()) {
            if (!it->graphicsEffect()) continue;
            EXPECT_TRUE(onText.contains(
                QStringLiteral("%1 %2").arg(it->sceneBoundingRect().x()).arg(it->sceneBoundingRect().y())));
        }
    }
    paintAll();  // zoomed out and in, picked
    view.deleteSelected();
    ASSERT_TRUE(T->textCells.empty());
    view.undoStack()->undo();
    ASSERT_EQ(T->textCells.size(), 50u);
    pickAllText();
    EXPECT_EQ(glowing(), 50);
    paintAll();
    view.deselectAll();
    EXPECT_EQ(glowing(), 0);
    paintAll();
    view.undoStack()->redo();  // deletes them, none picked
    ASSERT_TRUE(T->textCells.empty());
    paintAll();
    // Asked by place (through the index), the map has no text left.
    int texts = 0;
    for (QGraphicsItem* it : view.scene()->items(view.scene()->sceneRect().adjusted(-1e4, -1e4, 1e4, 1e4)))
        if (it->data(ui::detail::kBrickDataKind).toString() == QLatin1String("text")) ++texts;
    EXPECT_EQ(texts, 0);
}

// BlueBrick MoveArea: with Paint picked, a Ctrl+drag shifts the whole area
// sheet by whole cells (one undo step) and paints nothing.
TEST(MapViewMoveArea, CtrlDragShiftsTheWholeSheet) {
    auto map = std::make_unique<core::Map>();
    auto area = std::make_unique<core::LayerArea>();
    area->areaCellSizeInStud = 4;
    area->cells.push_back({ 0, 0, QColor(Qt::red) });
    area->cells.push_back({ 1, 0, QColor(Qt::blue) });
    map->layers().push_back(std::move(area));
    parts::PartsLibrary lib;
    ui::MapView view(lib);
    view.resize(900, 700);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    view.loadMap(std::move(map));
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    view.setTransform(QTransform::fromScale(10.0 / px, 10.0 / px));
    view.centerOn(QPointF(8, 8) * px);
    view.setTool(ui::MapView::Tool::PaintArea);
    const auto* A = static_cast<const core::LayerArea*>(view.currentMap()->layers()[0].get());
    const auto screen = [&](QPointF studs) { return view.mapFromScene(studs * px); };

    QWidget* vp = view.viewport();
    QTest::mousePress(vp, Qt::LeftButton, Qt::ControlModifier, screen({ 2, 2 }));  // in cell (0, 0)
    for (int i = 1; i <= 8; ++i) {
        const QPoint p = screen(QPointF(2, 2) + QPointF(8, 4) * i / 8.0);
        QMouseEvent move(QEvent::MouseMove, p, vp->mapToGlobal(p), Qt::NoButton, Qt::LeftButton, Qt::ControlModifier);
        QApplication::sendEvent(vp, &move);
    }
    QTest::mouseRelease(vp, Qt::LeftButton, Qt::ControlModifier, screen({ 10, 6 }));  // in cell (2, 1)
    ASSERT_EQ(A->cells.size(), 2U);
    EXPECT_EQ(QPoint(A->cells[0].x, A->cells[0].y), QPoint(2, 1));
    EXPECT_EQ(QPoint(A->cells[1].x, A->cells[1].y), QPoint(3, 1));
    EXPECT_EQ(A->cells[1].color, QColor(Qt::blue));
    EXPECT_EQ(view.undoStack()->count(), 1);
    view.undoStack()->undo();
    EXPECT_EQ(QPoint(A->cells[0].x, A->cells[0].y), QPoint(0, 0));
}

namespace {
const core::LayerRuler::AnyRuler& rulerOf(ui::MapView& view, int i) {
    return static_cast<const core::LayerRuler&>(*view.currentMap()->layers()[0]).rulers[static_cast<std::size_t>(i)];
}
// A slow left drag with the mouse, from `from` to `to` (studs).
void dragStuds(ui::MapView& view, QPointF from, QPointF to) {
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    QWidget* vp = view.viewport();
    const auto screen = [&](QPointF s) { return view.mapFromScene(s * px); };
    QTest::mousePress(vp, Qt::LeftButton, {}, screen(from));
    for (int i = 1; i <= 8; ++i) {
        const QPoint p = screen(from + (to - from) * i / 8.0);
        QMouseEvent move(QEvent::MouseMove, p, vp->mapToGlobal(p), Qt::NoButton, Qt::LeftButton, {});
        QApplication::sendEvent(vp, &move);
    }
    QTest::mouseRelease(vp, Qt::LeftButton, {}, screen(to));
}
}  // namespace

// BlueBrick ScaleRuler: with a ruler picked, dragging the middle of its
// offset line sets the offset, and dragging a circle's rim its radius;
// each is one undo step.
TEST(MapViewScaleRuler, DragTheOffsetAndTheRadiusOnTheMap) {
    auto map = std::make_unique<core::Map>();
    auto rulers = std::make_unique<core::LayerRuler>();
    core::LayerRuler::AnyRuler line;
    line.linear.guid = QStringLiteral("line");
    line.linear.point1 = QPointF(0, 20);
    line.linear.point2 = QPointF(10, 20);
    line.linear.displayArea = QRectF(0, 20, 10, 0);
    line.linear.allowOffset = true;
    line.linear.offsetDistance = 2;  // drawn 2 studs above: (Uy, -Ux) is up
    rulers->rulers.push_back(line);
    core::LayerRuler::AnyRuler circle;
    circle.kind = core::RulerKind::Circular;
    circle.circular.guid = QStringLiteral("circle");
    circle.circular.center = QPointF(30, 20);
    circle.circular.radius = 4;
    circle.circular.displayArea = QRectF(26, 16, 8, 8);
    rulers->rulers.push_back(circle);
    map->layers().push_back(std::move(rulers));
    parts::PartsLibrary lib;
    ui::MapView view(lib);
    view.resize(900, 700);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    view.loadMap(std::move(map));
    view.setSnapStepStuds(0);
    const double px = rendering::SceneBuilder::kPixelsPerStud;
    view.setTransform(QTransform::fromScale(20.0 / px, 20.0 / px));
    view.centerOn(QPointF(18, 18) * px);

    // Click the offset line to pick the ruler, then drag its middle up.
    QTest::mouseClick(view.viewport(), Qt::LeftButton, {}, view.mapFromScene(QPointF(3, 18) * px));
    dragStuds(view, QPointF(5, 18), QPointF(5, 14));
    EXPECT_NEAR(rulerOf(view, 0).linear.offsetDistance, 6, 0.1);
    EXPECT_EQ(rulerOf(view, 0).linear.point1, QPointF(0, 20));  // the ends stay

    // Click the circle to pick it, then drag its rim out.
    QTest::mouseClick(view.viewport(), Qt::LeftButton, {}, view.mapFromScene(QPointF(30, 16) * px));
    dragStuds(view, QPointF(34, 20), QPointF(37, 20));
    EXPECT_NEAR(rulerOf(view, 1).circular.radius, 7, 0.1);
    EXPECT_EQ(rulerOf(view, 1).circular.center, QPointF(30, 20));  // not moved

    EXPECT_EQ(view.undoStack()->count(), 2);
    view.undoStack()->undo();
    EXPECT_FLOAT_EQ(rulerOf(view, 1).circular.radius, 4);
    view.undoStack()->undo();
    EXPECT_FLOAT_EQ(rulerOf(view, 0).linear.offsetDistance, 2);
}

// Perf: Select all on a layout of about a thousand parts (Fordyce 2026)
// says selectionChanged once, not once per part. The view's handler reads
// the whole selection each time, so a thousand separate picks did about a
// million steps in one frame. Counts work, not time. So does the scene
// rebuild after an edit, which picks the same parts again, and picking
// parts by guid (Parts used, Find, a placed set, a paste).
TEST(MapViewSelectAll, PicksAThousandPartsSayingSelectionChangedOnce) {
    const QString fordyce = QString::fromUtf8(BLD_BBM_CORPUS_DIR) + QStringLiteral("/fordyce-2026.bbm");
    if (!QFile::exists(fordyce)) GTEST_SKIP() << "fordyce-2026.bbm missing";
    parts::PartsLibrary parts;
    const QString partsRoot = QString::fromUtf8(BLD_PARTS_LIBRARY_ROOT);
    if (QDir(partsRoot).exists()) {
        parts.addSearchPath(partsRoot);
        parts.scan();
    }
    auto loaded = saveload::readBbm(fordyce);
    ASSERT_TRUE(loaded.ok());
    // No groups: picking half picks exactly half (a grouped part picks its group).
    for (const auto& L : loaded.map->layers())
        if (L->kind() == core::LayerKind::Brick)
            for (auto& b : static_cast<core::LayerBrick&>(*L).bricks) b.myGroupId.clear();
    ui::MapView view(parts);
    view.loadMap(std::move(loaded.map));
    const int all = static_cast<int>(brickItems(*view.scene()).size());
    ASSERT_GT(all, 900);

    int sceneSays = 0;
    QObject::connect(view.scene(), &QGraphicsScene::selectionChanged, [&] { ++sceneSays; });
    int before = view.selectionChangeCount();
    QElapsedTimer t;
    t.start();
    view.selectAll();
    std::printf("select all of %d parts: %lld ms, selectionChanged said %d times\n", all, static_cast<long long>(t.elapsed()),
                view.selectionChangeCount() - before);
    EXPECT_EQ(static_cast<int>(selectedBrickGuids(*view.scene()).size()), all);
    EXPECT_EQ(view.selectionChangeCount() - before, 1);
    EXPECT_EQ(sceneSays, 1);

    // The rebuild after an edit picks them all again, once.
    before = view.selectionChangeCount();
    view.rebuildScene();
    EXPECT_EQ(static_cast<int>(selectedBrickGuids(*view.scene()).size()), all);
    EXPECT_LE(view.selectionChangeCount() - before, 2);

    // Picking by guid: half of them, once.
    QSet<QString> half;
    const QStringList guids = selectedBrickGuids(*view.scene());
    for (int i = 0; i < guids.size(); i += 2) half.insert(guids[i]);
    before = view.selectionChangeCount();
    view.selectParts(half);
    EXPECT_EQ(static_cast<int>(selectedBrickGuids(*view.scene()).size()), static_cast<int>(half.size()));
    EXPECT_EQ(view.selectionChangeCount() - before, 1);

    // Nothing new to pick: nothing said.
    before = view.selectionChangeCount();
    view.selectItems({}, false);
    EXPECT_EQ(view.selectionChangeCount() - before, 0);

    before = view.selectionChangeCount();
    view.deselectAll();
    EXPECT_TRUE(view.scene()->selectedItems().isEmpty());
    EXPECT_EQ(view.selectionChangeCount() - before, 1);
}

namespace {

std::unique_ptr<core::Map> fordyceWithoutGroups(parts::PartsLibrary& parts) {
    const QString fordyce = QString::fromUtf8(BLD_BBM_CORPUS_DIR) + QStringLiteral("/fordyce-2026.bbm");
    if (!QFile::exists(fordyce)) return nullptr;
    const QString partsRoot = QString::fromUtf8(BLD_PARTS_LIBRARY_ROOT);
    if (QDir(partsRoot).exists()) {
        parts.addSearchPath(partsRoot);
        parts.scan();
    }
    auto loaded = saveload::readBbm(fordyce);
    return loaded.ok() ? std::move(loaded.map) : nullptr;
}

}  // namespace

// Perf: with parts picked, an idle view does nothing. The selection outline
// is refreshed whenever the scene changes, and redrawing it said the scene
// changed again: with anything picked the view repainted over and over
// (about 16 times a second on 5,000 parts, as fast as it could on fewer),
// keeping a core busy. Counts scene changes, not time.
TEST(MapViewIdle, AViewWithPartsPickedDoesNotKeepRepainting) {
    parts::PartsLibrary parts;
    auto map = fordyceWithoutGroups(parts);
    if (!map) GTEST_SKIP() << "fordyce-2026.bbm missing";
    ui::MapView view(parts);
    view.resize(800, 600);
    view.show();
    view.loadMap(std::move(map));
    view.fitInView(view.scene()->itemsBoundingRect(), Qt::KeepAspectRatio);
    int changed = 0;
    QObject::connect(view.scene(), &QGraphicsScene::changed, &view, [&] { ++changed; });
    // The pick itself repaints once or twice, which takes a slow machine a
    // while: until nothing has changed for a moment. (A view that never
    // stops is counted below all the same.)
    const auto settle = [&changed] {
        QElapsedTimer t;
        t.start();
        for (int seen = -1; seen != changed && t.elapsed() < 10000;) {
            seen = changed;
            QTest::qWait(150);
        }
        changed = 0;
    };
    view.selectAll();
    settle();
    QTest::qWait(300);
    EXPECT_EQ(changed, 0) << "the view kept repainting with nothing happening";

    // Picked with a box drag over half the map: the same.
    view.deselectAll();
    QWidget* vp = view.viewport();
    const QPoint from(2, 2), to(vp->width() / 2, vp->height() - 2);
    mouse(vp, QEvent::MouseButtonPress, from, Qt::LeftButton);
    for (int i = 1; i <= 10; ++i) mouse(vp, QEvent::MouseMove, from + (to - from) * i / 10, Qt::LeftButton);
    mouse(vp, QEvent::MouseButtonRelease, to, Qt::NoButton);
    ASSERT_FALSE(view.scene()->selectedItems().isEmpty());
    settle();
    QTest::qWait(300);
    EXPECT_EQ(changed, 0) << "the view kept repainting after a box pick";

    // A real change still redraws the outline (a part moved).
    const auto items = brickItems(*view.scene());
    ASSERT_FALSE(items.isEmpty());
    items.front()->moveBy(16, 0);
    EXPECT_TRUE(QTest::qWaitFor([&changed] { return changed > 0; }));
}

// Perf: a box pick says selectionChanged on every mouse move, and each time
// the view walked every part (outermost groups, modules) and every scene
// item (rulers, groups, modules, text glow, bend handles) several times
// over: about 35 ms a move on 5,000 parts. It now looks things up in an
// index built once per scene build, and works out the bend handles once
// the box is let go. Counts work, not time; the pick follows the same rules.
TEST(MapViewBoxPick, LooksUpWhatItPicksInsteadOfWalkingEveryPart) {
    parts::PartsLibrary parts;
    auto map = fordyceWithoutGroups(parts);
    if (!map) GTEST_SKIP() << "fordyce-2026.bbm missing";
    // Sets: every 5 parts a group, every 25 an outermost group round five of
    // them; and two modules.
    core::LayerBrick* layer = nullptr;
    for (const auto& L : map->layers())
        if (L->kind() == core::LayerKind::Brick
            && (!layer || static_cast<core::LayerBrick&>(*L).bricks.size() > layer->bricks.size()))
            layer = static_cast<core::LayerBrick*>(L.get());
    ASSERT_NE(layer, nullptr);
    layer->groups.clear();
    for (size_t i = 0; i < layer->bricks.size(); ++i) {
        const QString group = QStringLiteral("g%1").arg(i / 5), top = QStringLiteral("t%1").arg(i / 25);
        if (i % 25 == 0) {
            core::Group g;
            g.guid = top;
            layer->groups.push_back(g);
        }
        if (i % 5 == 0) {
            core::Group g;
            g.guid = group;
            g.myGroupId = top;
            layer->groups.push_back(g);
        }
        layer->bricks[i].myGroupId = group;
    }
    for (int m = 0; m < 2; ++m) {
        core::Module mod;
        mod.id = QStringLiteral("m%1").arg(m);
        for (size_t i = 0; i < 25; ++i) mod.memberIds.insert(layer->bricks[static_cast<size_t>(m) * 200 + i].guid);
        map->sidecar.modules.push_back(mod);
    }
    QHash<QString, QString> topOf;
    for (size_t i = 0; i < layer->bricks.size(); ++i) topOf.insert(layer->bricks[i].guid, QStringLiteral("t%1").arg(i / 25));
    const auto modules = map->sidecar.modules;

    ui::MapView view(parts);
    view.resize(1200, 800);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    view.loadMap(std::move(map));
    view.fitInView(view.scene()->itemsBoundingRect(), Qt::KeepAspectRatio);
    QApplication::processEvents();

    const int builds = view.pickIndexBuilds(), bends = view.bendHandleRefreshes(), said = view.selectionChangeCount();
    QWidget* vp = view.viewport();
    const QPoint from(2, 2), to(vp->width() / 2, vp->height() - 2);
    mouse(vp, QEvent::MouseButtonPress, from, Qt::LeftButton);
    const int bendsAtPress = view.bendHandleRefreshes();
    for (int i = 1; i <= 12; ++i) mouse(vp, QEvent::MouseMove, from + (to - from) * i / 12, Qt::LeftButton);
    EXPECT_GT(view.selectionChangeCount() - said, 5) << "the box should pick more as it grows";
    // Indexed once at most (the build before had none to use), and no bend
    // handles while the box is out.
    EXPECT_LE(view.pickIndexBuilds() - builds, 1);
    EXPECT_EQ(view.bendHandleRefreshes(), bendsAtPress);
    mouse(vp, QEvent::MouseButtonRelease, to, Qt::NoButton);
    EXPECT_EQ(view.bendHandleRefreshes() - bendsAtPress, 1);
    EXPECT_LE(bendsAtPress - bends, 1);

    // The same rules: a picked part's outermost group is picked whole, and
    // a module whole or not at all.
    const QStringList picked = selectedBrickGuids(*view.scene());
    ASSERT_FALSE(picked.isEmpty());
    const QSet<QString> pickedSet(picked.begin(), picked.end());
    QSet<QString> tops;
    for (const QString& g : picked)
        if (topOf.contains(g)) tops.insert(topOf.value(g));
    for (auto it = topOf.cbegin(); it != topOf.cend(); ++it)
        if (tops.contains(it.value())) {
            EXPECT_TRUE(pickedSet.contains(it.key())) << it.key().toStdString();
        }
    for (const auto& m : modules)
        EXPECT_TRUE(pickedSet.contains(m.memberIds) || !pickedSet.intersects(m.memberIds)) << m.id.toStdString();
    // A rebuild (an edit) makes new items: they're indexed again, once.
    const int beforeRebuild = view.pickIndexBuilds();
    view.rebuildScene();
    view.deselectAll();
    view.selectParts({ picked.front() });
    EXPECT_EQ(view.pickIndexBuilds() - beforeRebuild, 1);
}

// Perf: the parts list counted every part again on each change of the
// selection (a box pick: every mouse move). Picking doesn't change what's
// used; loading a layout and editing it do.
TEST(PartUsagePanelPerf, PickingPartsDoesNotCountThemAgain) {
    if (!QFile::exists(fixture())) GTEST_SKIP() << "tight-corner.bbm missing";
    parts::PartsLibrary parts;
    ui::MapView view(parts);
    ui::PartUsagePanel panel(parts);
    panel.bindMapView(&view);
    auto loaded = saveload::readBbm(fixture());
    ASSERT_TRUE(loaded.ok());
    int before = panel.refreshCount();
    view.loadMap(std::move(loaded.map));
    EXPECT_GT(panel.refreshCount(), before) << "a load counts the parts";

    before = panel.refreshCount();
    view.selectAll();
    const QStringList all = selectedBrickGuids(*view.scene());
    ASSERT_FALSE(all.isEmpty());
    view.deselectAll();
    view.selectParts({ all.front() });
    EXPECT_EQ(panel.refreshCount(), before);

    // An edit does.
    view.selectAll();
    view.deleteSelected();
    EXPECT_GT(panel.refreshCount(), before);
}

// Perf: grid lines closer than a few pixels on screen are left out. Fitting
// a big layout asked for hundreds of hairlines a frame (half the time spent
// drawing it), which only greyed the map over. Counts lines, not time.
TEST(MapViewGrid, LinesTooCloseToSeeApartAreLeftOut) {
    parts::PartsLibrary parts;
    auto map = fordyceWithoutGroups(parts);
    if (!map) GTEST_SKIP() << "fordyce-2026.bbm missing";
    const core::LayerGrid* grid = nullptr;
    for (const auto& L : map->layers())
        if (L->kind() == core::LayerKind::Grid) grid = static_cast<const core::LayerGrid*>(L.get());
    ASSERT_NE(grid, nullptr);
    ASSERT_TRUE(grid->visible && grid->displayGrid && grid->displaySubGrid);
    const double cellPx = grid->gridSizeInStud * rendering::SceneBuilder::kPixelsPerStud;
    const double subPx = cellPx / std::max(grid->subDivisionNumber, 2);
    ui::MapView view(parts);
    view.resize(1200, 800);
    view.show();
    ASSERT_TRUE(QTest::qWaitForWindowExposed(&view));
    view.loadMap(std::move(map));
    const QSize vp = view.viewport()->size();
    const auto linesAt = [&](double scale) {
        view.resetTransform();
        view.scale(scale, scale);
        view.viewport()->repaint();
        return view.gridLinesDrawn();
    };
    // At most one line every so many pixels across and down.
    const auto atMost = [&](double spacing) { return (vp.width() + vp.height()) / spacing + 4; };

    // Close enough: grid and sub-grid, as before.
    const double near = 3 * ui::MapView::kMinSubGridSpacingPx / subPx;
    const int nearLines = linesAt(near);
    EXPECT_GT(nearLines, (vp.width() + vp.height()) / (subPx * near) - 4);
    EXPECT_LE(nearLines, atMost(subPx * near) + atMost(cellPx * near));

    // Sub-grid lines closer than kMinSubGridSpacingPx: only the grid's.
    const double mid = (ui::MapView::kMinSubGridSpacingPx - 1) / subPx;
    ASSERT_GE(cellPx * mid, ui::MapView::kMinGridSpacingPx);
    const int midLines = linesAt(mid);
    EXPECT_GT(midLines, 0);
    EXPECT_LE(midLines, atMost(cellPx * mid));

    // Zoomed far out (a big layout fitted): no lines at all.
    const double far = (ui::MapView::kMinGridSpacingPx - 1) / cellPx;
    EXPECT_EQ(linesAt(far), 0);
}
