// Sync phase P3b: desktop edits become the smallest change to the shared
// document, matched by id, so they merge with other people's concurrent
// edits. Every edit is checked by applying its update to another copy of
// the server's document and reading the layout back.

#include "SyncDoc.h"
#include "WebModel.h"
#include "WebModelWriter.h"

#include "core/Ids.h"
#include "core/LayerArea.h"
#include "core/LayerBrick.h"
#include "core/LayerRuler.h"
#include "core/LayerText.h"
#include "core/Map.h"
#include "saveload/BbmWriter.h"
#include "saveload/SidecarIO.h"

#include <gtest/gtest.h>

#include <algorithm>

#include <QBuffer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>

#include <QDir>
#include <QSaveFile>

#include <functional>

using namespace bld;

namespace {

QByteArray serverDoc() {
    QFile f(QStringLiteral(BLD_SOURCE_DIR "/fixtures/sync/layers.ydoc"));
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

std::unique_ptr<core::Map> mapOf(const sync::SyncDoc& doc) {
    QString err;
    auto map = sync::mapFromDocJson(doc.toJson(), &err);
    EXPECT_TRUE(map) << err.toStdString();
    return map;
}

QByteArray bbm(const core::Map& map) {
    QBuffer buf;
    buf.open(QIODevice::WriteOnly);
    EXPECT_TRUE(saveload::writeBbm(map, buf).ok);
    return buf.data();
}

template <typename T>
T& layerOf(core::Map& map, core::LayerKind kind, int nth = 0) {
    for (auto& l : map.layers())
        if (l->kind() == kind && nth-- == 0) return static_cast<T&>(*l);
    throw std::runtime_error("no such layer");
}

struct Edit {
    const char* name;
    std::function<void(core::Map&)> apply;
};

// Readable names in failure messages.
void PrintTo(const Edit& e, std::ostream* os) { *os << e.name; }

class SyncDocEdit : public ::testing::TestWithParam<Edit> {};

}  // namespace

TEST(SyncDoc, WritingTheSameLayoutChangesNothing) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    const auto map = mapOf(doc);
    EXPECT_TRUE(doc.writeMap(*map).isEmpty());
}

TEST_P(SyncDocEdit, ReachesTheServerCopyIntact) {
    sync::SyncDoc desktop, server;
    ASSERT_TRUE(desktop.applyUpdate(serverDoc()));
    ASSERT_TRUE(server.applyUpdate(serverDoc()));
    auto edited = mapOf(desktop);
    GetParam().apply(*edited);

    const QByteArray update = desktop.writeMap(*edited);
    ASSERT_FALSE(update.isEmpty());
    ASSERT_TRUE(server.applyUpdate(update));
    EXPECT_EQ(bbm(*mapOf(server)), bbm(*edited));
    // Written once: a second write has nothing left to send.
    EXPECT_TRUE(desktop.writeMap(*edited).isEmpty());
}

INSTANTIATE_TEST_SUITE_P(Edits, SyncDocEdit, ::testing::Values(
    Edit{ "MoveBrick", [](core::Map& m) { layerOf<core::LayerBrick>(m, core::LayerKind::Brick).bricks[3].displayArea.translate(8, -4); } },
    Edit{ "TurnBrick", [](core::Map& m) { layerOf<core::LayerBrick>(m, core::LayerKind::Brick).bricks[0].orientation = 22.5f; } },
    Edit{ "AddBrick", [](core::Map& m) {
        auto& bricks = layerOf<core::LayerBrick>(m, core::LayerKind::Brick).bricks;
        core::Brick b = bricks[1];
        b.guid = QStringLiteral("900001");
        for (auto& c : b.connections) { c.guid += QStringLiteral("x"); c.linkedToId.clear(); }
        b.displayArea.moveTo(1000, 1000);
        bricks.insert(bricks.begin() + 2, b);
    } },
    // Deleting doesn't move the document's state vector: still an update.
    Edit{ "DeleteBrick", [](core::Map& m) { auto& b = layerOf<core::LayerBrick>(m, core::LayerKind::Brick).bricks; b.erase(b.begin() + 5); } },
    Edit{ "ReorderBricks", [](core::Map& m) { auto& b = layerOf<core::LayerBrick>(m, core::LayerKind::Brick).bricks; std::swap(b[0], b[1]); } },
    Edit{ "EditText", [](core::Map& m) { layerOf<core::LayerText>(m, core::LayerKind::Text).textCells[0].text = QStringLiteral("Hall B"); } },
    Edit{ "RenameLayer", [](core::Map& m) { m.layers()[1]->name = QStringLiteral("Renamed"); } },
    Edit{ "HideLayer", [](core::Map& m) { m.layers()[1]->visible = !m.layers()[1]->visible; } },
    Edit{ "RemoveLayer", [](core::Map& m) { m.layers().erase(m.layers().begin() + 1); } },
    Edit{ "AddLayer", [](core::Map& m) {
        auto l = std::make_unique<core::LayerArea>();
        l->guid = QStringLiteral("900002");
        l->name = QStringLiteral("New zones");
        l->cells.push_back({ 2, 3, QColor::fromRgba(0xff336699) });
        m.layers().push_back(std::move(l));
    } },
    Edit{ "ReorderLayers", [](core::Map& m) { std::swap(m.layers()[1], m.layers()[2]); } },
    Edit{ "Header", [](core::Map& m) { m.author = QStringLiteral("Desk"); m.date = QDate(2027, 3, 4); } },
    Edit{ "AreaCell", [](core::Map& m) { layerOf<core::LayerArea>(m, core::LayerKind::Area).cells[1].color = QColor::fromRgba(0x40123456); } },
    Edit{ "Ruler", [](core::Map& m) { layerOf<core::LayerRuler>(m, core::LayerKind::Ruler).rulers[0].linear.offsetDistance += 3; } },
    Edit{ "Group", [](core::Map& m) {
        auto& l = layerOf<core::LayerBrick>(m, core::LayerKind::Brick);
        core::Group g;
        g.guid = QStringLiteral("900003");
        l.groups.push_back(g);
        l.bricks[0].myGroupId = g.guid;
        l.bricks[1].myGroupId = g.guid;
    } }),
    [](const auto& info) { return std::string(info.param.name); });

TEST(SyncDoc, ConcurrentEditsToDifferentBricksAndFieldsBothSurvive) {
    sync::SyncDoc a, b;
    ASSERT_TRUE(a.applyUpdate(serverDoc()));
    ASSERT_TRUE(b.applyUpdate(serverDoc()));
    auto mapA = mapOf(a);
    auto mapB = mapOf(b);
    auto& bricksA = layerOf<core::LayerBrick>(*mapA, core::LayerKind::Brick).bricks;
    auto& bricksB = layerOf<core::LayerBrick>(*mapB, core::LayerKind::Brick).bricks;
    // A moves brick 0 and turns brick 2; B moves brick 1 and moves brick 2.
    bricksA[0].displayArea.translate(16, 0);
    bricksA[2].orientation = 90.0f;
    bricksB[1].displayArea.translate(0, 16);
    bricksB[2].displayArea.translate(-8, 0);
    const QByteArray fromA = a.writeMap(*mapA);
    const QByteArray fromB = b.writeMap(*mapB);
    ASSERT_TRUE(a.applyUpdate(fromB));
    ASSERT_TRUE(b.applyUpdate(fromA));

    const auto mergedA = mapOf(a);
    const auto mergedB = mapOf(b);
    EXPECT_EQ(bbm(*mergedA), bbm(*mergedB));
    const auto& merged = layerOf<core::LayerBrick>(*mergedA, core::LayerKind::Brick).bricks;
    EXPECT_EQ(merged[0].displayArea, bricksA[0].displayArea);
    EXPECT_EQ(merged[1].displayArea, bricksB[1].displayArea);
    EXPECT_EQ(merged[2].orientation, 90.0f);
    EXPECT_EQ(merged[2].displayArea, bricksB[2].displayArea);
}

TEST(SyncDoc, BringingAPartToFrontKeepsSomeoneElsesEditToTheOthers) {
    sync::SyncDoc a, b;
    ASSERT_TRUE(a.applyUpdate(serverDoc()));
    ASSERT_TRUE(b.applyUpdate(serverDoc()));
    auto mapA = mapOf(a);
    auto mapB = mapOf(b);
    auto& bricksA = layerOf<core::LayerBrick>(*mapA, core::LayerKind::Brick).bricks;
    auto& bricksB = layerOf<core::LayerBrick>(*mapB, core::LayerKind::Brick).bricks;
    ASSERT_GE(bricksA.size(), 3u);
    // A brings the first part to the front; at the same moment B moves the second.
    const QString first = bricksA[0].guid;
    std::rotate(bricksA.begin(), bricksA.begin() + 1, bricksA.end());
    bricksB[1].displayArea.translate(0, 16);
    const QRectF moved = bricksB[1].displayArea;
    const QString second = bricksB[1].guid;
    const QByteArray fromA = a.writeMap(*mapA);
    const QByteArray fromB = b.writeMap(*mapB);
    ASSERT_TRUE(a.applyUpdate(fromB));
    ASSERT_TRUE(b.applyUpdate(fromA));

    const auto mergedA = mapOf(a);
    EXPECT_EQ(bbm(*mergedA), bbm(*mapOf(b)));
    const auto& merged = layerOf<core::LayerBrick>(*mergedA, core::LayerKind::Brick).bricks;
    ASSERT_EQ(merged.size(), bricksA.size());
    EXPECT_EQ(merged.back().guid, first);  // on top
    const auto it = std::find_if(merged.begin(), merged.end(), [&](const core::Brick& x) { return x.guid == second; });
    ASSERT_NE(it, merged.end());
    EXPECT_EQ(it->displayArea, moved);  // B's move survived
}

TEST(SyncDoc, ExportsAnUpdateForTheWebCheck) {
    // scripts/sync-fixtures/check-desktop-update.mjs applies this update with
    // the web's own Yjs and compares its .bbm with the desktop's. Run with
    // BLD_SYNC_EXPORT_DIR set; there's no web checkout in desktop CI.
    const QString dir = qEnvironmentVariable("BLD_SYNC_EXPORT_DIR");
    if (dir.isEmpty()) GTEST_SKIP() << "BLD_SYNC_EXPORT_DIR not set";
    sync::SyncDoc desktop;
    ASSERT_TRUE(desktop.applyUpdate(serverDoc()));
    auto map = mapOf(desktop);
    auto& bricks = layerOf<core::LayerBrick>(*map, core::LayerKind::Brick).bricks;
    bricks[3].displayArea.translate(8, -4);
    core::Brick added = bricks[1];
    added.guid = QStringLiteral("900001");
    for (auto& c : added.connections) { c.guid += QStringLiteral("x"); c.linkedToId.clear(); }
    added.displayArea.moveTo(1000, 1000);
    bricks.insert(bricks.begin() + 2, added);
    bricks.erase(bricks.begin() + 6);
    layerOf<core::LayerText>(*map, core::LayerKind::Text).textCells[0].text = QStringLiteral("Hall B");
    const QByteArray update = desktop.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    const auto save = [&](const QString& name, const QByteArray& data) {
        QSaveFile f(QDir(dir).filePath(name));
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(data);
        ASSERT_TRUE(f.commit());
    };
    save(QStringLiteral("desktop-update.bin"), update);
    save(QStringLiteral("desktop-expected.bbm"), bbm(*map));
}

namespace {

core::Brick& brickAt(core::Map& m, size_t i) { return layerOf<core::LayerBrick>(m, core::LayerKind::Brick).bricks[i]; }

}  // namespace

TEST(SyncDocUndo, UndoesOnlyThisDesktopsChanges) {
    sync::SyncDoc desktop, other;
    ASSERT_TRUE(desktop.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    const QRectF start0 = brickAt(*mapOf(desktop), 0).displayArea;

    // The desktop moves brick 0; then someone else moves brick 1.
    auto mine = mapOf(desktop);
    brickAt(*mine, 0).displayArea.translate(16, 0);
    ASSERT_TRUE(other.applyUpdate(desktop.writeMap(*mine)));
    auto theirs = mapOf(other);
    brickAt(*theirs, 1).displayArea.translate(0, 32);
    const QRectF moved1 = brickAt(*theirs, 1).displayArea;
    ASSERT_TRUE(desktop.applyUpdate(other.writeMap(*theirs)));

    // Undo reverts the desktop's move and keeps the other one.
    ASSERT_TRUE(desktop.canUndo());
    const QByteArray undo = desktop.undo();
    ASSERT_FALSE(undo.isEmpty());
    auto after = mapOf(desktop);
    EXPECT_EQ(brickAt(*after, 0).displayArea, start0);
    EXPECT_EQ(brickAt(*after, 1).displayArea, moved1);
    // Sent on, it brings the other copy along.
    ASSERT_TRUE(other.applyUpdate(undo));
    EXPECT_EQ(bbm(*mapOf(other)), bbm(*after));
    EXPECT_FALSE(desktop.canUndo());

    // Redo puts the move back.
    ASSERT_TRUE(desktop.canRedo());
    ASSERT_FALSE(desktop.redo().isEmpty());
    EXPECT_EQ(brickAt(*mapOf(desktop), 0).displayArea, start0.translated(16, 0));
}

TEST(SyncDocUndo, OtherPeoplesChangesAloneLeaveNothingToUndo) {
    sync::SyncDoc desktop, other;
    ASSERT_TRUE(desktop.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    auto theirs = mapOf(other);
    brickAt(*theirs, 0).orientation = 90.0f;
    ASSERT_TRUE(desktop.applyUpdate(other.writeMap(*theirs)));
    EXPECT_FALSE(desktop.canUndo());
    EXPECT_TRUE(desktop.undo().isEmpty());
    EXPECT_EQ(brickAt(*mapOf(desktop), 0).orientation, 90.0f);
}

TEST(SyncDocUndo, EachWriteIsOneStepUndoneInReverse) {
    sync::SyncDoc desktop;
    ASSERT_TRUE(desktop.applyUpdate(serverDoc()));
    auto m = mapOf(desktop);
    const QString name = m->layers()[1]->name;
    const QString author = m->author;
    m->layers()[1]->name = QStringLiteral("First");
    desktop.writeMap(*m);
    m->author = QStringLiteral("Second");
    desktop.writeMap(*m);

    ASSERT_FALSE(desktop.undo().isEmpty());
    auto a = mapOf(desktop);
    EXPECT_EQ(a->author, author);
    EXPECT_EQ(a->layers()[1]->name, QStringLiteral("First"));
    ASSERT_FALSE(desktop.undo().isEmpty());
    EXPECT_EQ(mapOf(desktop)->layers()[1]->name, name);
    EXPECT_FALSE(desktop.canUndo());
}

// The sidecar (anchored labels, modules, venue) rides in meta.cache, where
// the web editor keeps it.
TEST(SyncDocSidecar, VenueAndLabelsTravelInTheWebsSidecarCache) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    EXPECT_FALSE(map->sidecar.venue);

    core::Venue hall;
    hall.name = QStringLiteral("Grand Lobby");
    hall.edges.push_back(
        { { QPointF(0, 0), QPointF(160, 0) }, core::EdgeKind::Open, 0.0, QStringLiteral("to the Lobby") });
    hall.obstacles.push_back({ { QPointF(1, 1), QPointF(9, 1), QPointF(9, 9) }, QStringLiteral("stairs") });
    map->sidecar.venue = hall;
    core::AnchoredLabel label;
    label.id = QStringLiteral("lbl-1");
    label.text = QStringLiteral("Power here");
    map->sidecar.anchoredLabels.push_back(label);
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());

    // The same shape the sidecar file has, under meta.cache.
    const QJsonObject cache =
        doc.toJson().value(QLatin1String("meta")).toObject().value(QLatin1String("cache")).toObject();
    EXPECT_EQ(cache.value(QLatin1String("venue")),
              saveload::sidecarToJson(map->sidecar).value(QLatin1String("venue")));
    EXPECT_EQ(cache.value(QLatin1String("anchoredLabels")).toArray().size(), 1);

    // Another copy of the document reads it back.
    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    const auto back = mapOf(other);
    ASSERT_TRUE(back->sidecar.venue);
    EXPECT_EQ(back->sidecar.venue->name, QStringLiteral("Grand Lobby"));
    ASSERT_EQ(back->sidecar.venue->edges.size(), 1);
    EXPECT_EQ(back->sidecar.venue->edges[0].kind, core::EdgeKind::Open);
    ASSERT_EQ(back->sidecar.venue->obstacles.size(), 1);
    EXPECT_EQ(back->sidecar.venue->obstacles[0].label, QStringLiteral("stairs"));
    ASSERT_EQ(back->sidecar.anchoredLabels.size(), 1u);
    EXPECT_EQ(back->sidecar.anchoredLabels[0].text, QStringLiteral("Power here"));

    // Nothing more to write, and clearing the venue removes it.
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());
    map->sidecar.venue.reset();
    ASSERT_FALSE(doc.writeMap(*map).isEmpty());
    EXPECT_FALSE(mapOf(doc)->sidecar.venue);
}

// Saved views live in meta.cache.views (references/LAYOUT-FILE.md "Saved
// views"): written whole, read back with the fields this build doesn't know.
TEST(SyncDocSidecar, SavedViewsTravelInTheSidecarCache) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    EXPECT_TRUE(map->sidecar.views.empty());

    core::SavedView whole;
    whole.id = QStringLiteral("v1");
    whole.name = QStringLiteral("Whole layout");
    core::SavedView station;
    station.id = QStringLiteral("v2");
    station.name = QStringLiteral("Station");
    station.fit = false;
    station.rect = QRectF(90, 40, 40, 30);
    station.sheets = QStringList{ QStringLiteral("sheet-town") };
    station.grid = false;
    station.labels = false;
    station.extras.insert(QStringLiteral("webOnly"), QStringLiteral("kept"));
    map->sidecar.views = { whole, station };
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());

    const QJsonArray cached = doc.toJson()
                                  .value(QLatin1String("meta")).toObject()
                                  .value(QLatin1String("cache")).toObject()
                                  .value(QLatin1String("views")).toArray();
    ASSERT_EQ(cached.size(), 2);
    EXPECT_EQ(cached[1].toObject().value(QLatin1String("rect")).toObject().value(QLatin1String("w")).toDouble(), 40.0);

    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    const auto back = mapOf(other);
    ASSERT_EQ(back->sidecar.views.size(), 2u);
    EXPECT_EQ(back->sidecar.views[0], whole);
    EXPECT_EQ(back->sidecar.views[1], station);

    // Deleting every view empties the list.
    map->sidecar.views.clear();
    ASSERT_FALSE(doc.writeMap(*map).isEmpty());
    EXPECT_TRUE(mapOf(doc)->sidecar.views.empty());
}

TEST(SyncDocSidecar, KeepsWhatTheDesktopDoesntHandle) {
    const QJsonObject webBackground{ { QStringLiteral("url"),
                                       QStringLiteral("/api/layouts/L1/background-image") },
                                     { QStringLiteral("opacity"), 0.4 } };
    const QJsonObject current{ { QStringLiteral("backgroundImage"), webBackground },
                               { QStringLiteral("webOnly"), 1 },
                               { QStringLiteral("anchoredLabels"),
                                 QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("x") } } } },
                               { QStringLiteral("venue"),
                                 QJsonObject{ { QStringLiteral("name"), QStringLiteral("Old") } } } };
    core::Sidecar mine; // the desktop removed the label and the venue
    const QJsonObject merged = sync::mergeSidecarCache(current, mine);
    EXPECT_EQ(merged.value(QLatin1String("backgroundImage")).toObject(), webBackground);
    EXPECT_EQ(merged.value(QLatin1String("webOnly")).toInt(), 1);
    EXPECT_EQ(merged.value(QLatin1String("anchoredLabels")).toArray().size(), 0);
    EXPECT_FALSE(merged.contains(QLatin1String("venue")));
    // No sidecar on either side: nothing is added.
    EXPECT_TRUE(sync::mergeSidecarCache({}, mine).isEmpty());
    // Placed sets' versions are the desktop's too: its own go up, and none clears the web's.
    core::Sidecar placed;
    placed.sets.push_back({ QStringLiteral("g1"), QStringLiteral("v1"), {}, {}, 0.0, {} });
    const QJsonObject withSets = sync::mergeSidecarCache(current, placed);
    ASSERT_EQ(withSets.value(QLatin1String("sets")).toArray().size(), 1);
    EXPECT_EQ(withSets.value(QLatin1String("sets"))
                  .toArray()[0]
                  .toObject()
                  .value(QLatin1String("version"))
                  .toString(),
              QStringLiteral("v1"));
}

// Perf: a live layout of thousands of parts. Each edit wrote the document
// by reading its parts one by one by index (yarray_get walks the array
// from its start every time) and added new parts one insert at a time: a
// move in a layout of 5,000 parts took over half a second, and the first
// sync's read as long. Counts the array work, not time.
TEST(SyncDoc, EditsToABigLayoutTouchTheArrayOnceNotOncePerPart) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    auto& layer = layerOf<core::LayerBrick>(*map, core::LayerKind::Brick);
    ASSERT_FALSE(layer.bricks.empty());
    const core::Brick model = layer.bricks.front();
    const auto addParts = [&](int n) {
        for (int i = 0; i < n; ++i) {
            core::Brick b = model;
            b.guid = core::newBbmId();
            b.myGroupId.clear();
            for (auto& c : b.connections) {
                c.guid = core::newBbmId();
                c.linkedToId.clear();
            }
            b.displayArea.translate(8.0 * (i % 50), 8.0 * (i / 50 + 1));
            layer.bricks.push_back(b);
        }
    };
    addParts(1500);
    ASSERT_FALSE(doc.writeMap(*map).isEmpty());

    // One part moved: no part read by index, nothing inserted.
    layer.bricks.back().displayArea.translate(8, 0);
    auto before = sync::SyncDoc::arrayWork();
    ASSERT_FALSE(doc.writeMap(*map).isEmpty());
    auto after = sync::SyncDoc::arrayWork();
    EXPECT_EQ(after.readsByIndex - before.readsByIndex, 0);
    EXPECT_EQ(after.inserts - before.inserts, 0);

    // 300 pasted: one insert for them all.
    addParts(300);
    before = sync::SyncDoc::arrayWork();
    ASSERT_FALSE(doc.writeMap(*map).isEmpty());
    after = sync::SyncDoc::arrayWork();
    EXPECT_EQ(after.readsByIndex - before.readsByIndex, 0);
    EXPECT_EQ(after.inserts - before.inserts, 1);

    // And the document reads back as written.
    EXPECT_EQ(layerOf<core::LayerBrick>(*mapOf(doc), core::LayerKind::Brick).bricks.size(), layer.bricks.size());
    EXPECT_TRUE(doc.writeMap(*map).isEmpty());
}

// The budget rides at meta.budgetLimits as a Y.Map (part number -> limit),
// where the web editor keeps it, not in meta.cache; one key at a time, so
// edits to different rows merge. No budget: no key.
TEST(SyncDocSidecar, BudgetTravelsAsTheWebsBudgetLimitsMap) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    EXPECT_FALSE(map->sidecar.budgetLimits);

    map->sidecar.budgetLimits = QMap<QString, int>{ { QStringLiteral("3001.1"), 12 }, { QStringLiteral("3005.4"), 0 } };
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    const QJsonObject meta = doc.toJson().value(QLatin1String("meta")).toObject();
    const QJsonObject limits = meta.value(QLatin1String("budgetLimits")).toObject();
    EXPECT_EQ(limits.value(QLatin1String("3001.1")).toInt(), 12);
    EXPECT_EQ(limits.value(QLatin1String("3005.4")).toInt(), 0);
    EXPECT_FALSE(meta.value(QLatin1String("cache")).toObject().contains(QLatin1String("budgetLimits")));

    // Another copy reads it back; nothing more to write.
    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    ASSERT_TRUE(mapOf(other)->sidecar.budgetLimits);
    EXPECT_EQ(*mapOf(other)->sidecar.budgetLimits, *map->sidecar.budgetLimits);
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());

    // One row changed, one dropped: the others' rows stay as they were.
    map->sidecar.budgetLimits = QMap<QString, int>{ { QStringLiteral("3001.1"), 20 } };
    const QByteArray second = doc.writeMap(*map);
    ASSERT_FALSE(second.isEmpty());
    ASSERT_TRUE(other.applyUpdate(second));
    EXPECT_EQ(*mapOf(other)->sidecar.budgetLimits, *map->sidecar.budgetLimits);
    // Removed, and back.
    map->sidecar.budgetLimits.reset();
    ASSERT_FALSE(doc.writeMap(*map).isEmpty());
    EXPECT_FALSE(doc.toJson().value(QLatin1String("meta")).toObject().contains(QLatin1String("budgetLimits")));
    EXPECT_FALSE(mapOf(doc)->sidecar.budgetLimits);
    map->sidecar.budgetLimits = QMap<QString, int>{};
    ASSERT_FALSE(doc.writeMap(*map).isEmpty());
    ASSERT_TRUE(mapOf(doc)->sidecar.budgetLimits);
    EXPECT_TRUE(mapOf(doc)->sidecar.budgetLimits->isEmpty());
}

// Switch settings travel as the web keeps them: a Y.Map at
// meta.switchStates, one key a switch, so flips of different switches merge
// (trains design 2.2). An older web build's copy in meta.cache is read too.
TEST(SyncDocSidecar, SwitchStatesTravelAsTheWebsMap) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    EXPECT_TRUE(map->sidecar.switchStates.isEmpty());
    map->sidecar.switchStates = { { QStringLiteral("P/0"), 2 } };
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    const QJsonObject meta = doc.toJson().value(QLatin1String("meta")).toObject();
    EXPECT_EQ(meta.value(QLatin1String("switchStates")).toObject().value(QLatin1String("P/0")).toInt(), 2);
    EXPECT_FALSE(meta.value(QLatin1String("cache")).toObject().contains(QLatin1String("switchStates")));

    // Another copy flips a different switch at the same time: both stay.
    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    auto theirs = mapOf(other);
    EXPECT_EQ(theirs->sidecar.switchStates, map->sidecar.switchStates);
    theirs->sidecar.switchStates.insert(QStringLiteral("Q/1"), 0);
    const QByteArray fromThem = other.writeMap(*theirs);
    map->sidecar.switchStates.insert(QStringLiteral("R/0"), 3);
    const QByteArray fromMe = doc.writeMap(*map);
    ASSERT_TRUE(doc.applyUpdate(fromThem));
    ASSERT_TRUE(other.applyUpdate(fromMe));
    const QMap<QString, int> both{ { QStringLiteral("P/0"), 2 }, { QStringLiteral("Q/1"), 0 }, { QStringLiteral("R/0"), 3 } };
    EXPECT_EQ(mapOf(doc)->sidecar.switchStates, both);
    EXPECT_EQ(mapOf(other)->sidecar.switchStates, both);

    // Back to the default: the key goes.
    auto mine = mapOf(doc);
    mine->sidecar.switchStates.remove(QStringLiteral("P/0"));
    ASSERT_FALSE(doc.writeMap(*mine).isEmpty());
    EXPECT_FALSE(doc.toJson().value(QLatin1String("meta")).toObject().value(QLatin1String("switchStates")).toObject().contains(QLatin1String("P/0")));
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());
}

TEST(SyncDocSidecar, SwitchStatesAnOlderWebBuildLeftInTheCacheAreRead) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    QJsonObject json = doc.toJson();
    QJsonObject meta = json.value(QLatin1String("meta")).toObject();
    QJsonObject cache = meta.value(QLatin1String("cache")).toObject();
    cache.insert(QStringLiteral("switchStates"), QJsonObject{ { QStringLiteral("P/0"), 2 } });
    meta.insert(QStringLiteral("cache"), cache);
    json.insert(QStringLiteral("meta"), meta);
    auto read = sync::mapFromDocJson(json, nullptr);
    ASSERT_TRUE(read);
    EXPECT_EQ(read->sidecar.switchStates, (QMap<QString, int>{ { QStringLiteral("P/0"), 2 } }));
    // The doc's own map wins over the cache's.
    meta.insert(QStringLiteral("switchStates"), QJsonObject{ { QStringLiteral("P/0"), 1 } });
    json.insert(QStringLiteral("meta"), meta);
    EXPECT_EQ(sync::mapFromDocJson(json, nullptr)->sidecar.switchStates, (QMap<QString, int>{ { QStringLiteral("P/0"), 1 } }));
}

// The train scale travels as the web keeps it: a plain number at
// meta.trainScale, never in the cache; back to 1:38, the key goes. An older
// web build's copy in meta.cache is read too.
TEST(SyncDocSidecar, TrainScaleTravelsAsTheWebsNumber) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    EXPECT_FALSE(map->sidecar.trainScale.has_value());
    map->sidecar.trainScale = 87;
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    QJsonObject meta = doc.toJson().value(QLatin1String("meta")).toObject();
    EXPECT_EQ(meta.value(QLatin1String("trainScale")).toInt(), 87);
    EXPECT_FALSE(meta.value(QLatin1String("cache")).toObject().contains(QLatin1String("trainScale")));
    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    EXPECT_EQ(mapOf(other)->sidecar.trainScale, 87);
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());
    auto mine = mapOf(doc);
    mine->sidecar.trainScale.reset();
    ASSERT_FALSE(doc.writeMap(*mine).isEmpty());
    EXPECT_FALSE(doc.toJson().value(QLatin1String("meta")).toObject().contains(QLatin1String("trainScale")));

    QJsonObject json = doc.toJson();
    meta = json.value(QLatin1String("meta")).toObject();
    QJsonObject cache = meta.value(QLatin1String("cache")).toObject();
    cache.insert(QStringLiteral("trainScale"), 64);
    meta.insert(QStringLiteral("cache"), cache);
    json.insert(QStringLiteral("meta"), meta);
    EXPECT_EQ(sync::mapFromDocJson(json, nullptr)->sidecar.trainScale, 64);
}

// Named routes travel as the web keeps them: a Y.Map at meta.routes, one
// Y.Map a route; a rename here and a new way there both stay; a delete goes.
TEST(SyncDocSidecar, RoutesTravelAsTheWebsMaps) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    core::Route r;
    r.id = QStringLiteral("r1");
    r.name = QStringLiteral("Main");
    r.from = { QStringLiteral("A"), 0, 1, 2 };
    r.to = { QStringLiteral("E"), 0, 1, 8 };
    r.steps = { { QStringLiteral("A"), 0, 1 } };
    map->sidecar.routes = { r };
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    const QJsonObject meta = doc.toJson().value(QLatin1String("meta")).toObject();
    EXPECT_EQ(meta.value(QLatin1String("routes")).toObject().value(QLatin1String("r1")).toObject().value(QLatin1String("name")).toString(),
              QStringLiteral("Main"));
    EXPECT_FALSE(meta.value(QLatin1String("cache")).toObject().contains(QLatin1String("routes")));
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());

    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    auto theirs = mapOf(other);
    ASSERT_EQ(theirs->sidecar.routes.size(), 1u);
    EXPECT_EQ(theirs->sidecar.routes[0], r);
    theirs->sidecar.routes[0].steps = { { QStringLiteral("B"), 0, 1 } };
    const QByteArray fromThem = other.writeMap(*theirs);
    map->sidecar.routes[0].name = QStringLiteral("Main line");
    const QByteArray fromMe = doc.writeMap(*map);
    ASSERT_TRUE(doc.applyUpdate(fromThem));
    ASSERT_TRUE(other.applyUpdate(fromMe));
    for (sync::SyncDoc* d : { &doc, &other }) {
        const auto m = mapOf(*d);
        ASSERT_EQ(m->sidecar.routes.size(), 1u);
        EXPECT_EQ(m->sidecar.routes[0].name, QStringLiteral("Main line"));
        EXPECT_EQ(m->sidecar.routes[0].steps.front().brick, QStringLiteral("B"));
    }
    auto mine = mapOf(doc);
    mine->sidecar.routes.clear();
    ASSERT_FALSE(doc.writeMap(*mine).isEmpty());
    EXPECT_TRUE(mapOf(doc)->sidecar.routes.empty());
}

// The layout's places travel as the web keeps them: a Y.Map at meta.places,
// one Y.Map a place; a rename here and a note there both stay; a module's go
// with its value; a delete goes; what a newer build put there stays.
TEST(SyncDocSidecar, PlacesTravelAsTheWebsMapAndInTheModulesValue) {
    const auto place = [](const QString& id) {
        return QJsonObject{ { QStringLiteral("id"), id },
                            { QStringLiteral("name"), QStringLiteral("Cannery") },
                            { QStringLiteral("kind"), QStringLiteral("industry") },
                            { QStringLiteral("spots"), QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("s1") }, { QStringLiteral("name"), QStringLiteral("Dock") } } } },
                            { QStringLiteral("accepts"), QJsonArray{ QStringLiteral("reefer") } },
                            { QStringLiteral("ships"), QJsonArray() },
                            { QStringLiteral("tags"), QJsonArray() },
                            { QStringLiteral("notes"), QString() },
                            { QStringLiteral("later"), QJsonArray{ 1, 2 } } };
    };
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    map->sidecar.layoutPlaces = QJsonArray{ place(QStringLiteral("p1")) };
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    const QJsonObject meta = doc.toJson().value(QLatin1String("meta")).toObject();
    EXPECT_EQ(meta.value(QLatin1String("places")).toObject().value(QLatin1String("p1")).toObject(), place(QStringLiteral("p1")));
    EXPECT_FALSE(meta.value(QLatin1String("cache")).toObject().contains(QLatin1String("layoutPlaces")));
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());

    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    auto theirs = mapOf(other);
    ASSERT_EQ(theirs->sidecar.layoutPlaces, map->sidecar.layoutPlaces);
    QJsonObject noted = place(QStringLiteral("p1"));
    noted.insert(QStringLiteral("notes"), QStringLiteral("Ice first"));
    theirs->sidecar.layoutPlaces = QJsonArray{ noted };
    const QByteArray fromThem = other.writeMap(*theirs);
    QJsonObject named = place(QStringLiteral("p1"));
    named.insert(QStringLiteral("name"), QStringLiteral("Mill"));
    map->sidecar.layoutPlaces = QJsonArray{ named };
    const QByteArray fromMe = doc.writeMap(*map);
    ASSERT_TRUE(doc.applyUpdate(fromThem));
    ASSERT_TRUE(other.applyUpdate(fromMe));
    for (sync::SyncDoc* d : { &doc, &other }) {
        const QJsonObject p = mapOf(*d)->sidecar.layoutPlaces.at(0).toObject();
        EXPECT_EQ(p.value(QLatin1String("name")).toString(), QStringLiteral("Mill"));
        EXPECT_EQ(p.value(QLatin1String("notes")).toString(), QStringLiteral("Ice first"));
        EXPECT_EQ(p.value(QLatin1String("later")).toArray(), (QJsonArray{ 1, 2 }));
    }

    auto mine = mapOf(doc);
    core::Module m;
    m.id = QStringLiteral("m1");
    m.name = QStringLiteral("Depot");
    m.places = mine->sidecar.layoutPlaces;
    mine->sidecar.modules.push_back(m);
    mine->sidecar.layoutPlaces = QJsonArray();
    ASSERT_FALSE(doc.writeMap(*mine).isEmpty());
    EXPECT_TRUE(mapOf(doc)->sidecar.layoutPlaces.isEmpty());
    const QJsonObject items = doc.toJson().value(QLatin1String("sidecarItems")).toObject();
    EXPECT_EQ(items.value(QLatin1String("m:m1")).toObject().value(QLatin1String("places")).toArray(), m.places);
}

// Waybills and jobs travel as the web keeps them: Y.Maps at meta.waybills
// and meta.opsJobs, one Y.Map a record; different fields and stops merge, in
// the maps the server made, and a delete goes.
TEST(SyncDocSidecar, WaybillsAndJobsTravelAsTheWebsMaps) {
    const QString kId = QStringLiteral("id");
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    map->sidecar.waybills = QJsonArray{ QJsonObject{ { kId, QStringLiteral("w") }, { QStringLiteral("car"), QStringLiteral("a") }, { QStringLiteral("leg"), 1 }, { QStringLiteral("later"), QJsonArray{ 1, 2 } } } };
    map->sidecar.opsJobs = QJsonArray{ QJsonObject{ { kId, QStringLiteral("j") }, { QStringLiteral("stop_a"), QJsonObject{ { QStringLiteral("place"), QStringLiteral("p") }, { QStringLiteral("at"), 1.5 } } } } };
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    const QJsonObject meta = doc.toJson().value(QLatin1String("meta")).toObject();
    EXPECT_EQ(meta.value(QLatin1String("waybills")).toObject().value(QLatin1String("w")).toObject().value(QLatin1String("car")).toString(), QStringLiteral("a"));
    EXPECT_FALSE(meta.value(QLatin1String("cache")).toObject().contains(QLatin1String("waybills")));
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());

    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    auto theirs = mapOf(other);
    ASSERT_EQ(theirs->sidecar.waybills, map->sidecar.waybills);
    ASSERT_EQ(theirs->sidecar.opsJobs, map->sidecar.opsJobs);
    const auto put = [](QJsonArray& list, const QString& key, const QJsonValue& v) {
        QJsonObject r = list.at(0).toObject();
        r.insert(key, v);
        list.replace(0, r);
    };
    const auto stop = [](const char* place, double at) { return QJsonObject{ { QStringLiteral("place"), QLatin1String(place) }, { QStringLiteral("at"), at } }; };
    put(theirs->sidecar.waybills, QStringLiteral("note1"), QStringLiteral("Ice first"));
    put(theirs->sidecar.opsJobs, QStringLiteral("stop_b"), stop("q", 2));
    const QByteArray fromThem = other.writeMap(*theirs);
    put(map->sidecar.waybills, QStringLiteral("leg"), 2);
    put(map->sidecar.opsJobs, QStringLiteral("stop_c"), stop("r", 3));
    const QByteArray fromMe = doc.writeMap(*map);
    ASSERT_TRUE(doc.applyUpdate(fromThem));
    ASSERT_TRUE(other.applyUpdate(fromMe));
    for (sync::SyncDoc* d : { &doc, &other }) {
        const auto m = mapOf(*d);
        const QJsonObject w = m->sidecar.waybills.at(0).toObject();
        EXPECT_EQ(w.value(QLatin1String("note1")).toString(), QStringLiteral("Ice first"));
        EXPECT_EQ(w.value(QLatin1String("leg")).toInt(), 2);
        EXPECT_EQ(w.value(QLatin1String("later")).toArray(), (QJsonArray{ 1, 2 }));
        const QJsonObject j = m->sidecar.opsJobs.at(0).toObject();
        for (const char* k : { "stop_a", "stop_b", "stop_c" }) EXPECT_TRUE(j.contains(QLatin1String(k))) << k;
    }
    // A car's own fields, unset and empty apart.
    auto mine = mapOf(doc);
    core::RollingStock s = core::simpleStock(QStringLiteral("a"), 32);
    s.opsWaybill = QStringLiteral("w");
    s.opsHome = QString();
    s.opsHold = true;
    mine->sidecar.rollingStock = { s };
    mine->sidecar.waybills = QJsonArray();
    ASSERT_FALSE(doc.writeMap(*mine).isEmpty());
    const auto after = mapOf(doc);
    EXPECT_TRUE(after->sidecar.waybills.isEmpty());
    ASSERT_EQ(after->sidecar.rollingStock.size(), 1u);
    EXPECT_EQ(after->sidecar.rollingStock[0], s);
}

// Rolling stock and trains travel as the web keeps them: Y.Maps at
// meta.rollingStock and meta.trains, one Y.Map a record; a car changed here
// and a train moved there both stay; a delete goes.
TEST(SyncDocSidecar, RollingStockAndTrainsTravelAsTheWebsMaps) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    core::RollingStock s = core::simpleStock(QStringLiteral("s1"), 32);
    s.number = QStringLiteral("101");
    core::Train t;
    t.id = QStringLiteral("t1");
    t.name = QStringLiteral("Local");
    t.units = { { QStringLiteral("s1"), false } };
    map->sidecar.rollingStock = { s };
    map->sidecar.trains = { t };
    const QByteArray update = doc.writeMap(*map);
    ASSERT_FALSE(update.isEmpty());
    const QJsonObject meta = doc.toJson().value(QLatin1String("meta")).toObject();
    EXPECT_EQ(meta.value(QLatin1String("rollingStock")).toObject().value(QLatin1String("s1")).toObject().value(QLatin1String("number")).toString(),
              QStringLiteral("101"));
    EXPECT_TRUE(meta.value(QLatin1String("trains")).toObject().value(QLatin1String("t1")).toObject().value(QLatin1String("position")).isNull());
    EXPECT_FALSE(meta.value(QLatin1String("cache")).toObject().contains(QLatin1String("trains")));
    EXPECT_TRUE(doc.writeMap(*mapOf(doc)).isEmpty());

    sync::SyncDoc other;
    ASSERT_TRUE(other.applyUpdate(serverDoc()));
    ASSERT_TRUE(other.applyUpdate(update));
    auto theirs = mapOf(other);
    ASSERT_EQ(theirs->sidecar.rollingStock.size(), 1u);
    EXPECT_EQ(theirs->sidecar.rollingStock[0], s);
    ASSERT_EQ(theirs->sidecar.trains.size(), 1u);
    EXPECT_EQ(theirs->sidecar.trains[0], t);
    core::TrainPosition p;
    p.brick = QStringLiteral("A");
    p.s = 4;
    theirs->sidecar.trains[0].position = p;
    const QByteArray fromThem = other.writeMap(*theirs);
    map->sidecar.rollingStock[0].number = QStringLiteral("102");
    const QByteArray fromMe = doc.writeMap(*map);
    ASSERT_TRUE(doc.applyUpdate(fromThem));
    ASSERT_TRUE(other.applyUpdate(fromMe));
    for (sync::SyncDoc* d : { &doc, &other }) {
        const auto m = mapOf(*d);
        ASSERT_EQ(m->sidecar.rollingStock.size(), 1u);
        EXPECT_EQ(m->sidecar.rollingStock[0].number, QStringLiteral("102"));
        ASSERT_TRUE(m->sidecar.trains[0].position.has_value());
        EXPECT_EQ(m->sidecar.trains[0].position->brick, QStringLiteral("A"));
    }
    auto mine = mapOf(doc);
    mine->sidecar.trains.clear();
    ASSERT_FALSE(doc.writeMap(*mine).isEmpty());
    EXPECT_TRUE(mapOf(doc)->sidecar.trains.empty());
    EXPECT_EQ(mapOf(doc)->sidecar.rollingStock.size(), 1u);
}

// The shared document names the .bbm a module was made from; where that file
// is stays with the computer it is on (core/OriginalFiles.h).
TEST(SyncDocSidecar, AModulesFileGoesInByItsName) {
    sync::SyncDoc doc;
    ASSERT_TRUE(doc.applyUpdate(serverDoc()));
    auto map = mapOf(doc);
    core::Module yard;
    yard.id = QStringLiteral("yard");
    yard.name = QStringLiteral("Yard");
    for (const auto& l : map->layers())
        if (l->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*l).bricks) yard.memberIds.insert(b.guid);
    ASSERT_FALSE(yard.memberIds.isEmpty());
    yard.sourceFile = QStringLiteral("/home/kim/Quillfolder/yard.bbm");
    map->sidecar.modules = { yard };
    map->sidecar.backgroundImagePath = QStringLiteral("D:\\Quillfolder\\hall.png");
    const QByteArray first = doc.writeMap(*map);
    ASSERT_FALSE(first.isEmpty());
    map->sidecar.modules.front().name = QStringLiteral("Harbour yard");
    const QByteArray second = doc.writeMap(*map);
    for (const QByteArray& bytes : { first, second, doc.encodeState(), QJsonDocument(doc.toJson()).toJson() }) {
        EXPECT_FALSE(bytes.contains("Quillfolder"));
        EXPECT_FALSE(bytes.contains("kim"));
    }
    ASSERT_EQ(mapOf(doc)->sidecar.modules.size(), 1u);
    EXPECT_EQ(mapOf(doc)->sidecar.modules.front().sourceFile, QStringLiteral("yard.bbm"));
}

// A record from before that is left word for word until its module changes.
TEST(SyncDocSidecar, AnOlderModuleRecordChangesWithItsModuleOnly) {
    const auto record = [](const char* id, const char* file) {
        core::Sidecar one;
        core::Module m;
        m.id = QString::fromLatin1(id);
        m.name = QStringLiteral("Yard");
        m.memberIds = { QStringLiteral("b1"), QStringLiteral("b2") };
        m.sourceFile = QStringLiteral("x.bbm");
        one.modules = { m };
        QJsonObject o = saveload::sidecarToJson(one).value(QLatin1String("modules")).toArray()[0].toObject();
        o.insert(QStringLiteral("sourceFile"), QString::fromLatin1(file));
        return o;
    };
    const QJsonArray there{ record("a", "/home/kim/Quillfolder/a.bbm"), record("b", "C:\\Quillfolder\\b.bbm") };
    const QJsonObject cache{ { QStringLiteral("modules"), there } };
    core::Sidecar mine;
    saveload::sidecarFromJson(cache, mine);
    EXPECT_EQ(mine.modules[0].sourceFile, QStringLiteral("a.bbm"));
    const auto files = [&] {
        QStringList out;
        for (const auto& v : sync::mergeSidecarCache(cache, mine, there).value(QLatin1String("modules")).toArray())
            out << v.toObject().value(QLatin1String("sourceFile")).toString();
        return out;
    };
    EXPECT_EQ(files(), (QStringList{ QStringLiteral("/home/kim/Quillfolder/a.bbm"), QStringLiteral("C:\\Quillfolder\\b.bbm") }));
    mine.modules[1].name = QStringLiteral("Harbour yard");
    EXPECT_EQ(files(), (QStringList{ QStringLiteral("/home/kim/Quillfolder/a.bbm"), QStringLiteral("b.bbm") }));
}
