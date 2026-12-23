#include "saveload/SidecarIO.h"

#include "core/Sidecar.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QTemporaryDir>
#include <QUuid>

using namespace bld;

TEST(Sidecar, RoundTripEmptyReports) {
    core::Sidecar sc;
    QTemporaryDir dir;
    const QString path = dir.filePath("t.bbm.bld");
    const QByteArray bbm = "<dummy bbm>";
    QString err;
    ASSERT_TRUE(saveload::writeSidecar(path, bbm, sc, &err)) << err.toStdString();

    core::Sidecar back;
    auto r = saveload::readSidecar(path, bbm, back);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_FALSE(r.hashMismatch);
    EXPECT_TRUE(back.isEmpty());
}

TEST(Sidecar, RoundTripAnchoredLabels) {
    core::Sidecar sc;
    core::AnchoredLabel a;
    a.id = QUuid::createUuid().toString(QUuid::WithoutBraces);
    a.text = QStringLiteral("Station A");
    a.font.familyName = QStringLiteral("Arial");
    a.font.sizePt = 12.0f;
    a.font.styleString = QStringLiteral("Bold");
    a.color = core::ColorSpec::fromArgb(QColor(200, 100, 50));
    a.kind = core::AnchorKind::Brick;
    a.targetId = QStringLiteral("brick-guid-123");
    a.offset = QPointF(5.5, -3.25);
    a.offsetRotation = 45.0f;
    a.minZoom = 0.5;
    sc.anchoredLabels.push_back(a);

    QTemporaryDir dir;
    const QString path = dir.filePath("a.bbm.bld");
    const QByteArray bbm = "bbm-bytes";
    ASSERT_TRUE(saveload::writeSidecar(path, bbm, sc));

    core::Sidecar back;
    auto r = saveload::readSidecar(path, bbm, back);
    ASSERT_TRUE(r.ok);
    ASSERT_EQ(back.anchoredLabels.size(), 1u);
    const auto& b = back.anchoredLabels[0];
    EXPECT_EQ(b.id, a.id);
    EXPECT_EQ(b.text, a.text);
    EXPECT_EQ(b.font.familyName, a.font.familyName);
    EXPECT_FLOAT_EQ(b.font.sizePt, a.font.sizePt);
    EXPECT_EQ(b.font.styleString, a.font.styleString);
    EXPECT_EQ(b.color.color.rgba(), a.color.color.rgba());
    EXPECT_EQ(b.kind, a.kind);
    EXPECT_EQ(b.targetId, a.targetId);
    EXPECT_EQ(b.offset, a.offset);
    EXPECT_FLOAT_EQ(b.offsetRotation, a.offsetRotation);
    EXPECT_DOUBLE_EQ(b.minZoom, a.minZoom);
}

TEST(Sidecar, RoundTripModules) {
    core::Sidecar sc;
    core::Module m;
    m.id = QStringLiteral("mod-1");
    m.name = QStringLiteral("Main station");
    m.memberIds.insert(QStringLiteral("brick-a"));
    m.memberIds.insert(QStringLiteral("brick-b"));
    m.transform = QTransform().translate(100, 50).rotate(30);
    m.sourceFile = QStringLiteral("/path/to/station.bbm");
    m.importedAt = QDateTime::currentDateTimeUtc();
    sc.modules.push_back(m);

    QTemporaryDir dir;
    const QString path = dir.filePath("m.bbm.bld");
    const QByteArray bbm = "x";
    ASSERT_TRUE(saveload::writeSidecar(path, bbm, sc));

    core::Sidecar back;
    ASSERT_TRUE(saveload::readSidecar(path, bbm, back).ok);
    ASSERT_EQ(back.modules.size(), 1u);
    const auto& bm = back.modules[0];
    EXPECT_EQ(bm.id, m.id);
    EXPECT_EQ(bm.name, m.name);
    EXPECT_EQ(bm.memberIds, m.memberIds);
    EXPECT_EQ(bm.transform, m.transform);
    // The file's name; where it is stays with this computer (OriginalFiles.h).
    EXPECT_EQ(bm.sourceFile, QStringLiteral("station.bbm"));
    // importedAt is stored at second-level precision via ISODate.
    EXPECT_EQ(bm.importedAt.toString(Qt::ISODate), m.importedAt.toString(Qt::ISODate));
}

// A module's own look (and pin) are written only when not the default, as
// the web writes them, and fields this build doesn't know are kept.
TEST(Sidecar, RoundTripModuleLook) {
    core::Sidecar sc;
    core::Module m;
    m.id = QStringLiteral("m1");
    m.name = QStringLiteral("Harbour");
    m.memberIds = { QStringLiteral("b1") };
    m.showName = false;
    m.outlineColor = QStringLiteral("#ff8800");
    m.nameColor = QStringLiteral("#112233");
    m.sameColor = false;
    m.pinned = true;
    m.extras.insert(QStringLiteral("fromTheFuture"), QJsonObject{ { QStringLiteral("x"), 1 } });
    sc.modules.push_back(m);
    core::Module plain;
    plain.id = QStringLiteral("m2");
    plain.name = QStringLiteral("Town");
    sc.modules.push_back(plain);

    const QJsonObject json = saveload::sidecarToJson(sc);
    const QJsonArray mods = json.value(QStringLiteral("modules")).toArray();
    ASSERT_EQ(mods.size(), 2);
    const QJsonObject a = mods[0].toObject();
    EXPECT_EQ(a.value(QStringLiteral("showName")), QJsonValue(false));
    EXPECT_EQ(a.value(QStringLiteral("outlineColor")).toString(), QStringLiteral("#ff8800"));
    EXPECT_EQ(a.value(QStringLiteral("nameColor")).toString(), QStringLiteral("#112233"));
    EXPECT_EQ(a.value(QStringLiteral("sameColor")), QJsonValue(false));
    EXPECT_EQ(a.value(QStringLiteral("pinned")), QJsonValue(true));
    EXPECT_EQ(a.value(QStringLiteral("fromTheFuture")).toObject().value(QStringLiteral("x")).toInt(), 1);
    // The default look writes nothing extra.
    const QJsonObject b = mods[1].toObject();
    for (const char* key : { "showName", "outlineColor", "nameColor", "sameColor", "pinned" })
        EXPECT_FALSE(b.contains(QLatin1String(key))) << key;

    core::Sidecar back;
    saveload::sidecarFromJson(json, back);
    ASSERT_EQ(back.modules.size(), 2u);
    EXPECT_FALSE(back.modules[0].showName);
    EXPECT_EQ(back.modules[0].outlineColor, QStringLiteral("#ff8800"));
    EXPECT_EQ(back.modules[0].nameColor, QStringLiteral("#112233"));
    EXPECT_FALSE(back.modules[0].sameColor);
    EXPECT_TRUE(back.modules[0].pinned);
    EXPECT_FALSE(back.modules[1].pinned);
    EXPECT_TRUE(back.modules[0].extras.contains(QStringLiteral("fromTheFuture")));
    EXPECT_TRUE(back.modules[1].showName);
    EXPECT_TRUE(back.modules[1].sameColor);
    EXPECT_TRUE(back.modules[1].outlineColor.isEmpty());
    EXPECT_TRUE(back.modules[1].extras.isEmpty());
}

// A shared (read-only) module's `shared` value (docs/shared-modules.md) is
// kept as it is, with whatever a newer build put in it; a module without
// one writes none.
TEST(Sidecar, RoundTripSharedModule) {
    core::Sidecar sc;
    core::Module m;
    m.id = QStringLiteral("m1");
    m.name = QStringLiteral("Harbor crane");
    m.libraryModuleId = QStringLiteral("11111111-1111-4111-8111-111111111111");
    m.libraryVersion = 7;
    m.shared = QJsonObject{ { QStringLiteral("by"), QStringLiteral("Alice") },
                            { QStringLiteral("server"), QStringLiteral("https://bricks.example") },
                            { QStringLiteral("placement"),
                              QJsonObject{ { QStringLiteral("degrees"), 90 }, { QStringLiteral("x"), 120.5 }, { QStringLiteral("y"), -48 },
                                           { QStringLiteral("sheets"), QJsonObject{ { QStringLiteral("Track"), QStringLiteral("l1") } } } } },
                            { QStringLiteral("later"), QStringLiteral("kept") } };
    sc.modules.push_back(m);
    core::Module plain;
    plain.id = QStringLiteral("m2");
    sc.modules.push_back(plain);
    const QJsonObject json = saveload::sidecarToJson(sc);
    const QJsonArray mods = json.value(QStringLiteral("modules")).toArray();
    EXPECT_EQ(mods[0].toObject().value(QStringLiteral("shared")).toObject(), *m.shared);
    EXPECT_FALSE(mods[1].toObject().contains(QStringLiteral("shared")));

    core::Sidecar back;
    saveload::sidecarFromJson(json, back);
    ASSERT_EQ(back.modules.size(), 2u);
    EXPECT_EQ(back.modules[0].shared, m.shared);
    EXPECT_EQ(back.modules[0].libraryVersion, 7);
    EXPECT_TRUE(back.modules[0].extras.isEmpty());
    EXPECT_FALSE(back.modules[1].shared);
    EXPECT_EQ(saveload::sidecarToJson(back), json) << "saving it again changes nothing";
}

// The link to the library (libraryModuleId, libraryVersion): written only
// when set, read back, and never kept among the unknown fields.
TEST(Sidecar, RoundTripModuleLibraryLink) {
    core::Sidecar sc;
    core::Module m;
    m.id = QStringLiteral("m1");
    m.libraryModuleId = QStringLiteral("11111111-1111-4111-8111-111111111111");
    m.libraryVersion = 3;
    sc.modules.push_back(m);
    core::Module plain;
    plain.id = QStringLiteral("m2");
    sc.modules.push_back(plain);
    const QJsonObject json = saveload::sidecarToJson(sc);
    const QJsonArray mods = json.value(QStringLiteral("modules")).toArray();
    EXPECT_EQ(mods[0].toObject().value(QStringLiteral("libraryModuleId")).toString(), m.libraryModuleId);
    EXPECT_EQ(mods[0].toObject().value(QStringLiteral("libraryVersion")).toInt(), 3);
    EXPECT_FALSE(mods[1].toObject().contains(QStringLiteral("libraryModuleId")));
    EXPECT_FALSE(mods[1].toObject().contains(QStringLiteral("libraryVersion")));
    core::Sidecar back;
    saveload::sidecarFromJson(json, back);
    EXPECT_EQ(back.modules[0].libraryModuleId, m.libraryModuleId);
    EXPECT_EQ(back.modules[0].libraryVersion, 3);
    EXPECT_TRUE(back.modules[0].extras.isEmpty());
    EXPECT_EQ(back.modules[1].libraryVersion, 0);
}

TEST(Sidecar, RoundTripVenue) {
    core::Sidecar sc;
    core::Venue v;
    v.name = QStringLiteral("Spring Show Hall A");
    v.minWalkwayStuds = 96.0;
    v.layoutBoundsStuds = QRectF(-100, -50, 400, 200);

    core::VenueEdge e1;
    e1.kind = core::EdgeKind::Wall;
    e1.polyline = { QPointF(0, 0), QPointF(300, 0) };
    e1.label = QStringLiteral("North wall");
    v.edges.append(e1);

    core::VenueEdge e2;
    e2.kind = core::EdgeKind::Door;
    e2.polyline = { QPointF(300, 0), QPointF(300, 15) };
    e2.doorWidthStuds = 15.0;
    e2.label = QStringLiteral("Main entrance");
    v.edges.append(e2);

    core::VenueObstacle ob;
    ob.polygon = { QPointF(150, 100), QPointF(170, 100), QPointF(170, 120), QPointF(150, 120) };
    ob.label = QStringLiteral("Pillar A");
    v.obstacles.append(ob);

    sc.venue = v;

    QTemporaryDir dir;
    const QString path = dir.filePath("v.bbm.bld");
    const QByteArray bbm = "y";
    ASSERT_TRUE(saveload::writeSidecar(path, bbm, sc));

    core::Sidecar back;
    ASSERT_TRUE(saveload::readSidecar(path, bbm, back).ok);
    ASSERT_TRUE(back.venue.has_value());
    EXPECT_EQ(back.venue->name, v.name);
    EXPECT_DOUBLE_EQ(back.venue->minWalkwayStuds, v.minWalkwayStuds);
    EXPECT_EQ(back.venue->layoutBoundsStuds, v.layoutBoundsStuds);
    ASSERT_EQ(back.venue->edges.size(), 2);
    EXPECT_EQ(back.venue->edges[0].kind, core::EdgeKind::Wall);
    EXPECT_EQ(back.venue->edges[1].kind, core::EdgeKind::Door);
    EXPECT_DOUBLE_EQ(back.venue->edges[1].doorWidthStuds, 15.0);
    ASSERT_EQ(back.venue->obstacles.size(), 1);
    EXPECT_EQ(back.venue->obstacles[0].label, QStringLiteral("Pillar A"));
}

TEST(Sidecar, HashMismatchDetected) {
    core::Sidecar sc;
    core::AnchoredLabel label;
    label.id = QStringLiteral("x");
    label.text = QStringLiteral("hi");
    sc.anchoredLabels.push_back(label);

    QTemporaryDir dir;
    const QString path = dir.filePath("h.bbm.bld");
    ASSERT_TRUE(saveload::writeSidecar(path, "original bbm bytes", sc));

    core::Sidecar back;
    auto r = saveload::readSidecar(path, "modified bbm bytes", back);
    ASSERT_TRUE(r.ok);
    EXPECT_TRUE(r.hashMismatch);
}

// Saved views (references/LAYOUT-FILE.md "Saved views"): in list order,
// with every field, and the fields this build doesn't know kept.
TEST(Sidecar, RoundTripSavedViews) {
    core::Sidecar sc;
    core::SavedView whole;
    whole.id = QStringLiteral("view-whole");
    whole.name = QStringLiteral("Whole layout");
    core::SavedView station;
    station.id = QStringLiteral("view-station");
    station.name = QStringLiteral("Station");
    station.fit = false;
    station.rect = QRectF(90, 40, 40, 30.5);
    station.sheets = QStringList{ QStringLiteral("sheet-town"), QStringLiteral("sheet-track") };
    station.grid = false;
    station.labels = false;
    station.extras.insert(QStringLiteral("zoomHint"), 2.5);
    station.extras.insert(QStringLiteral("future"), QJsonObject{ { QStringLiteral("a"), 1 } });
    sc.views = { whole, station };
    EXPECT_FALSE(sc.isEmpty());

    QTemporaryDir dir;
    const QString path = dir.filePath("t.bbm.bld");
    ASSERT_TRUE(saveload::writeSidecar(path, "<bbm>", sc));
    core::Sidecar back;
    ASSERT_TRUE(saveload::readSidecar(path, "<bbm>", back).ok);
    ASSERT_EQ(back.views.size(), 2u);
    EXPECT_EQ(back.views[0], whole);
    EXPECT_EQ(back.views[1], station);
    EXPECT_EQ(back.views[1].extras.value(QLatin1String("zoomHint")).toDouble(), 2.5);

    // The JSON is the web's shape: fit views write rect and all-sheets as null.
    const QJsonObject json = saveload::viewToJson(whole);
    EXPECT_TRUE(json.value(QLatin1String("rect")).isNull());
    EXPECT_TRUE(json.value(QLatin1String("sheets")).isNull());
    EXPECT_EQ(json.value(QLatin1String("fit")).toBool(), true);
    // A fit view that still remembers an area writes it as null too.
    core::SavedView fitted = station;
    fitted.fit = true;
    EXPECT_TRUE(saveload::viewToJson(fitted).value(QLatin1String("rect")).isNull());
    const QJsonObject rect = saveload::viewToJson(station).value(QLatin1String("rect")).toObject();
    EXPECT_EQ(rect.value(QLatin1String("x")).toDouble(), 90.0);
    EXPECT_EQ(rect.value(QLatin1String("h")).toDouble(), 30.5);
}

// Reading is forgiving, like the web's readView: missing fields take their
// defaults, [x, y, w, h] works too, and a view with no id is dropped.
TEST(Sidecar, ReadsViewsWrittenByOtherBuilds) {
    const QJsonArray views{
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("a") } },
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("b") },
                     { QStringLiteral("rect"), QJsonArray{ 1, 2, 3, 4 } } },
        QJsonObject{ { QStringLiteral("id"), QStringLiteral("c") }, { QStringLiteral("fit"), false } },
        QJsonObject{ { QStringLiteral("name"), QStringLiteral("no id") } },
        QStringLiteral("not a view"),
    };
    core::Sidecar sc;
    saveload::sidecarFromJson(QJsonObject{ { QStringLiteral("views"), views } }, sc);
    ASSERT_EQ(sc.views.size(), 3u);
    EXPECT_TRUE(sc.views[0].fit);
    EXPECT_TRUE(sc.views[0].grid);
    EXPECT_TRUE(sc.views[0].labels);
    EXPECT_FALSE(sc.views[0].sheets.has_value());
    // An area and no "fit": it uses the area.
    EXPECT_FALSE(sc.views[1].fit);
    EXPECT_EQ(sc.views[1].rect, QRectF(1, 2, 3, 4));
    // "Use this area" with no usable area can only fit.
    EXPECT_TRUE(sc.views[2].fit);
    // No views: none written.
    EXPECT_FALSE(saveload::sidecarToJson(core::Sidecar{}).contains(QLatin1String("views")));
}

// The map's ids renumbered on reading (BbmReader's renamedIds): the
// sidecar's references follow, and the rest are left alone.
TEST(Sidecar, ReferencesFollowRenumberedIds) {
    core::Sidecar sc;
    core::SavedView v;
    v.id = QStringLiteral("v");
    v.sheets = QStringList{ QStringLiteral("sheet-town"), QStringLiteral("42") };
    sc.views = { v, core::SavedView{} };
    core::AnchoredLabel l;
    l.targetId = QStringLiteral("brick-a");
    sc.anchoredLabels = { l };
    core::Module m;
    m.memberIds = { QStringLiteral("brick-a"), QStringLiteral("7") };
    sc.modules = { m };
    saveload::renameSidecarIds(sc, { { QStringLiteral("sheet-town"), QStringLiteral("111") },
                                     { QStringLiteral("brick-a"), QStringLiteral("222") } });
    EXPECT_EQ(sc.views[0].sheets, (QStringList{ QStringLiteral("111"), QStringLiteral("42") }));
    EXPECT_FALSE(sc.views[1].sheets);
    EXPECT_EQ(sc.anchoredLabels[0].targetId, QStringLiteral("222"));
    EXPECT_EQ(sc.modules[0].memberIds, (QSet<QString>{ QStringLiteral("222"), QStringLiteral("7") }));
}

// Placed custom sets and the version each came from (`sets`, as the web
// writes it): round-tripped, with fields a newer build added kept.
TEST(Sidecar, RoundTripPlacedSets) {
    const QJsonObject json{
        { QStringLiteral("schemaVersion"), 1 },
        { QStringLiteral("sets"),
          QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("g1") },
                                   { QStringLiteral("version"), QStringLiteral("1572ba9befec980c") },
                                   { QStringLiteral("anchor"),
                                     QJsonObject{ { QStringLiteral("brick"), QStringLiteral("b1") },
                                                  { QStringLiteral("x"), 0 },
                                                  { QStringLiteral("y"), -4 },
                                                  { QStringLiteral("angle"), 90 } } },
                                   { QStringLiteral("later"), true } },
                      QJsonObject{ { QStringLiteral("id"), QStringLiteral("g2") } }, // no version: dropped
                      QJsonObject{ { QStringLiteral("id"), QStringLiteral("g3") },
                                   { QStringLiteral("version"), QStringLiteral("aa") } } } }
    };
    core::Sidecar sc;
    saveload::sidecarFromJson(json, sc);
    ASSERT_EQ(sc.sets.size(), 2u);
    EXPECT_EQ(sc.sets[0].groupId, QStringLiteral("g1"));
    EXPECT_EQ(sc.sets[0].version, QStringLiteral("1572ba9befec980c"));
    EXPECT_EQ(sc.sets[0].anchorBrick, QStringLiteral("b1"));
    EXPECT_EQ(sc.sets[0].anchorPos, QPointF(0, -4));
    EXPECT_EQ(sc.sets[0].anchorAngle, 90.0);
    EXPECT_TRUE(sc.sets[1].anchorBrick.isEmpty());
    EXPECT_FALSE(sc.isEmpty());
    const QJsonArray back = saveload::sidecarToJson(sc).value(QStringLiteral("sets")).toArray();
    ASSERT_EQ(back.size(), 2);
    EXPECT_EQ(back[0].toObject(), json.value(QStringLiteral("sets")).toArray()[0].toObject());
    EXPECT_FALSE(back[1].toObject().contains(QStringLiteral("anchor")));
    // None: no field.
    EXPECT_FALSE(saveload::sidecarToJson(core::Sidecar{}).contains(QStringLiteral("sets")));
}

// What a newer version or the web wrote is kept, not dropped, and a newer
// file says so (it used to be read and saved back as version 1 without a word).
TEST(Sidecar, KeepsWhatANewerVersionWrote) {
    const QByteArray json = R"({
        "schemaVersion": 2,
        "bbmHashSha256": "",
        "zones": [ { "id": "z1", "name": "Yard" } ],
        "anchoredLabels": [ { "id": "l1", "text": "Station", "kind": 0, "glow": true,
                              "font": { "family": "Arial", "size": 12, "style": "Regular" },
                              "color": { "known": false, "argb": 4278190080 } } ]
    })";
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("t.bbm.bld"));
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(json);
    f.close();

    core::Sidecar back;
    const auto r = saveload::readSidecar(path, {}, back);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_TRUE(r.newerVersion);
    EXPECT_TRUE(back.fromNewerVersion());
    ASSERT_EQ(back.anchoredLabels.size(), 1u);
    EXPECT_EQ(back.anchoredLabels[0].text, QStringLiteral("Station"));
    EXPECT_TRUE(back.anchoredLabels[0].extras.value(QStringLiteral("glow")).toBool());
    EXPECT_FALSE(back.isEmpty());

    const QJsonObject again = saveload::sidecarToJson(back);
    EXPECT_EQ(again.value(QStringLiteral("schemaVersion")).toInt(), 2);
    EXPECT_EQ(again.value(QStringLiteral("zones")).toArray().size(), 1);
    EXPECT_EQ(
        again.value(QStringLiteral("zones")).toArray()[0].toObject().value(QStringLiteral("name")).toString(),
        QStringLiteral("Yard"));
    EXPECT_TRUE(again.value(QStringLiteral("anchoredLabels"))
                    .toArray()[0]
                    .toObject()
                    .value(QStringLiteral("glow"))
                    .toBool());

    // Only extras: still written, not thrown away as an empty sidecar.
    core::Sidecar onlyExtras;
    onlyExtras.extras.insert(QStringLiteral("zones"), QJsonArray{});
    EXPECT_FALSE(onlyExtras.isEmpty());
}

// The budget travels in the sidecar as `budgetLimits` (area 7, Bug 1):
// part number -> limit, kept even when empty (the layout has a budget with
// no limits yet), and absent when the layout has none.
TEST(Sidecar, RoundTripBudgetLimits) {
    core::Sidecar sc;
    sc.budgetLimits = QMap<QString, int>{ { QStringLiteral("3001.1"), 12 }, { QStringLiteral("3005.4"), 0 } };
    EXPECT_FALSE(sc.isEmpty());
    const QJsonObject json = saveload::sidecarToJson(sc);
    EXPECT_EQ(json.value(QLatin1String("budgetLimits")).toObject().value(QLatin1String("3001.1")).toInt(), 12);
    EXPECT_EQ(json.value(QLatin1String("budgetLimits")).toObject().value(QLatin1String("3005.4")).toInt(), 0);

    QTemporaryDir dir;
    const QString path = dir.filePath("b.bbm.bld");
    const QByteArray bbm = "<dummy bbm>";
    QString err;
    ASSERT_TRUE(saveload::writeSidecar(path, bbm, sc, &err)) << err.toStdString();
    core::Sidecar back;
    ASSERT_TRUE(saveload::readSidecar(path, bbm, back).ok);
    ASSERT_TRUE(back.budgetLimits);
    EXPECT_EQ(*back.budgetLimits, *sc.budgetLimits);
    EXPECT_TRUE(back.extras.isEmpty());  // a known key, not an extra

    // Empty stays "has a budget"; none stays none.
    core::Sidecar empty;
    empty.budgetLimits = QMap<QString, int>{};
    EXPECT_FALSE(empty.isEmpty());
    core::Sidecar emptyBack;
    saveload::sidecarFromJson(saveload::sidecarToJson(empty), emptyBack);
    ASSERT_TRUE(emptyBack.budgetLimits);
    EXPECT_TRUE(emptyBack.budgetLimits->isEmpty());
    core::Sidecar none;
    EXPECT_FALSE(saveload::sidecarToJson(none).contains(QLatin1String("budgetLimits")));

    // Only whole numbers of 0 or more count; part numbers are upper-cased; not an object: no budget.
    core::Sidecar odd;
    saveload::sidecarFromJson(QJsonObject{ { QStringLiteral("budgetLimits"),
                                            QJsonObject{ { QStringLiteral("a.1"), 3 }, { QStringLiteral("b"), -1 },
                                                         { QStringLiteral("c"), QStringLiteral("x") },
                                                         { QStringLiteral("d"), 2.7 } } } },
                              odd);
    ASSERT_TRUE(odd.budgetLimits);
    EXPECT_EQ(*odd.budgetLimits, (QMap<QString, int>{ { QStringLiteral("A.1"), 3 }, { QStringLiteral("D"), 2 } }));
    core::Sidecar notObj;
    saveload::sidecarFromJson(QJsonObject{ { QStringLiteral("budgetLimits"), QJsonArray{ 1, 2 } } }, notObj);
    EXPECT_FALSE(notObj.budgetLimits);
}

// Switch settings (trains design 2.2): "<brick>/<heel>" to an exit, written
// only when one is set, kept through a save, and their bricks follow ids
// renumbered on reading.
TEST(Sidecar, RoundTripSwitchStates) {
    core::Sidecar sc;
    EXPECT_FALSE(saveload::sidecarToJson(sc).contains(QLatin1String("switchStates")));
    sc.switchStates = { { QStringLiteral("17/0"), 2 }, { QStringLiteral("a/b/1"), 0 } };
    EXPECT_FALSE(sc.isEmpty());
    QTemporaryDir dir;
    const QString path = dir.filePath("s.bbm.bld");
    const QByteArray bbm = "<dummy bbm>";
    QString err;
    ASSERT_TRUE(saveload::writeSidecar(path, bbm, sc, &err)) << err.toStdString();
    core::Sidecar back;
    ASSERT_TRUE(saveload::readSidecar(path, bbm, back).ok);
    EXPECT_EQ(back.switchStates, sc.switchStates);
    EXPECT_TRUE(back.extras.isEmpty());

    // Only whole exits of 0 or more on "<brick>/<heel>" keys.
    core::Sidecar odd;
    saveload::sidecarFromJson(QJsonObject{ { QStringLiteral("switchStates"),
                                            QJsonObject{ { QStringLiteral("P/0"), 2 }, { QStringLiteral("bad"), 1 },
                                                         { QStringLiteral("Q/0"), -1 }, { QStringLiteral("R/0"), 1.5 },
                                                         { QStringLiteral("S/0"), QStringLiteral("1") } } } },
                              odd);
    EXPECT_EQ(odd.switchStates, (QMap<QString, int>{ { QStringLiteral("P/0"), 2 } }));

    // Bricks renumbered on reading take their settings along.
    saveload::renameSidecarIds(sc, { { QStringLiteral("17"), QStringLiteral("170") } });
    EXPECT_EQ(sc.switchStates, (QMap<QString, int>{ { QStringLiteral("170/0"), 2 }, { QStringLiteral("a/b/1"), 0 } }));
}

// The train scale (trains design 5): written only when set, kept through a
// save, and a value out of range (or not a whole number) reads as unset.
TEST(Sidecar, RoundTripTrainScale) {
    core::Sidecar sc;
    EXPECT_FALSE(saveload::sidecarToJson(sc).contains(QLatin1String("trainScale")));
    sc.trainScale = 87;
    EXPECT_FALSE(sc.isEmpty());
    QTemporaryDir dir;
    const QString path = dir.filePath("s.bbm.bld");
    const QByteArray bbm = "<dummy bbm>";
    QString err;
    ASSERT_TRUE(saveload::writeSidecar(path, bbm, sc, &err)) << err.toStdString();
    core::Sidecar back;
    ASSERT_TRUE(saveload::readSidecar(path, bbm, back).ok);
    EXPECT_EQ(back.trainScale, 87);
    EXPECT_TRUE(back.extras.isEmpty());
    for (const QJsonValue& bad : { QJsonValue(3), QJsonValue(500), QJsonValue(38.5), QJsonValue(QStringLiteral("38")) }) {
        core::Sidecar odd;
        saveload::sidecarFromJson(QJsonObject{ { QStringLiteral("trainScale"), bad } }, odd);
        EXPECT_FALSE(odd.trainScale.has_value());
    }
}

// Named routes (trains design 2.5): kept through a save with fields this
// build doesn't know, entries without an id left out, bricks renamed.
TEST(Sidecar, RoundTripRoutes) {
    core::Sidecar sc;
    EXPECT_FALSE(saveload::sidecarToJson(sc).contains(QLatin1String("routes")));
    core::Route r;
    r.id = QStringLiteral("r1");
    r.name = QStringLiteral("Main");
    r.from = { QStringLiteral("17"), 0, 1, 2.5 };
    r.to = { QStringLiteral("23"), 1, 0, 4 };
    r.via = { { { QStringLiteral("19"), 0, 2, 1 }, false } };
    r.steps = { { QStringLiteral("17"), 0, 1 }, { QStringLiteral("23"), 1, 0 } };
    r.color = QStringLiteral("#A855F7");
    r.extras = QJsonObject{ { QStringLiteral("future"), 3 } };
    sc.routes = { r };
    EXPECT_FALSE(sc.isEmpty());
    QJsonObject json = saveload::sidecarToJson(sc);
    QJsonArray list = json.value(QLatin1String("routes")).toArray();
    list.append(QJsonObject{ { QStringLiteral("name"), QStringLiteral("no id") } });
    json.insert(QStringLiteral("routes"), list);
    core::Sidecar back;
    saveload::sidecarFromJson(json, back);
    ASSERT_EQ(back.routes.size(), 1u);
    EXPECT_EQ(back.routes[0], r);
    EXPECT_TRUE(back.extras.isEmpty());
    EXPECT_TRUE(saveload::routeToJson(r).value(QLatin1String("train")).isNull());
    saveload::renameSidecarIds(back, { { QStringLiteral("17"), QStringLiteral("170") }, { QStringLiteral("19"), QStringLiteral("190") } });
    EXPECT_EQ(back.routes[0].from.brick, QStringLiteral("170"));
    EXPECT_EQ(back.routes[0].steps[0].brick, QStringLiteral("170"));
    EXPECT_EQ(back.routes[0].via[0].at.brick, QStringLiteral("190"));
    EXPECT_EQ(back.routes[0].to.brick, QStringLiteral("23"));
}

// Rolling stock and trains (trains design 2.3, 2.4): kept through a save
// with fields this build doesn't know, entries without an id left out, a
// train's head renamed with its brick; none in an empty sidecar.
TEST(Sidecar, RoundTripRollingStockAndTrains) {
    core::Sidecar sc;
    EXPECT_FALSE(saveload::sidecarToJson(sc).contains(QLatin1String("rollingStock")));
    EXPECT_FALSE(saveload::sidecarToJson(sc).contains(QLatin1String("trains")));
    core::RollingStock s = core::simpleStock(QStringLiteral("s1"), 28);
    s.number = QStringLiteral("4021");
    s.libraryId = QStringLiteral("L1");
    s.libraryVersion = 2;
    s.extras = QJsonObject{ { QStringLiteral("tags"), QJsonArray{ QStringLiteral("freight") } } };
    core::Train t;
    t.id = QStringLiteral("t1");
    t.name = QStringLiteral("Freight");
    t.units = { { QStringLiteral("s1"), false }, { QStringLiteral("s1"), true } };
    core::TrainPosition p;
    p.brick = QStringLiteral("17");
    p.from = 0;
    p.to = 1;
    p.s = 3.5;
    p.facingTo = false;
    t.position = p;
    t.extras = QJsonObject{ { QStringLiteral("later"), 1 } };
    sc.rollingStock = { s };
    sc.trains = { t };
    EXPECT_FALSE(sc.isEmpty());
    QJsonObject json = saveload::sidecarToJson(sc);
    EXPECT_EQ(json.value(QLatin1String("trains")).toArray()[0].toObject().value(QLatin1String("position")).toObject().value(QLatin1String("facing")).toString(),
              QStringLiteral("from"));
    QJsonArray list = json.value(QLatin1String("rollingStock")).toArray();
    list.append(QJsonObject{ { QStringLiteral("number"), QStringLiteral("no id") } });
    json.insert(QStringLiteral("rollingStock"), list);
    core::Sidecar back;
    saveload::sidecarFromJson(json, back);
    ASSERT_EQ(back.rollingStock.size(), 1u);
    EXPECT_EQ(back.rollingStock[0], s);
    ASSERT_EQ(back.trains.size(), 1u);
    EXPECT_EQ(back.trains[0], t);
    EXPECT_TRUE(back.extras.isEmpty());
    saveload::renameSidecarIds(back, { { QStringLiteral("17"), QStringLiteral("170") } });
    EXPECT_EQ(back.trains[0].position->brick, QStringLiteral("170"));
    // A car without a roster link has neither field (as a web car).
    const QJsonObject plain = saveload::rollingStockToJson(core::simpleStock(QStringLiteral("s2")));
    EXPECT_FALSE(plain.contains(QLatin1String("libraryId")));
    EXPECT_FALSE(plain.contains(QLatin1String("libraryVersion")));
}
