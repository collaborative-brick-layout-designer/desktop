// bld-hd-render (src/app/hdrender): 32 px/stud pictures for the old part
// libraries. The libraries here are tiny made-up ones, written to a
// temporary folder.

#include "app/hdrender/HdRender.h"
#include "core/Brick.h"
#include "import/GifWriter.h"
#include "parts/BrickPlacement.h"
#include "parts/PartsLibrary.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPainter>
#include <QTemporaryDir>

#include <gtest/gtest.h>

using namespace bld;

namespace {

void write(const QString& path, const QByteArray& bytes) {
    ASSERT_TRUE(QDir().mkpath(QFileInfo(path).path()));
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    ASSERT_EQ(f.write(bytes), bytes.size());
}

QByteArray read(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

// A flat rectangle in LDraw coordinates, in LDU.
QByteArray quad(int color, double x0, double z0, double x1, double z1, double y = 0) {
    return QStringLiteral("4 %1 %2 %6 %3 %4 %6 %3 %4 %6 %5 %2 %6 %5\r\n")
        .arg(color).arg(x0).arg(z0).arg(x1).arg(z1).arg(y).toUtf8();
}

QImage picture(int w, int h, const QVector<QPair<QRect, QColor>>& boxes) {
    QImage image(w, h, QImage::Format_ARGB32);
    image.fill(Qt::transparent);
    QPainter p(&image);
    for (const auto& [rect, color] : boxes) p.fillRect(rect, color);
    return image;
}

const QColor kRed(180, 0, 0), kWhite(255, 255, 255);

// An LDraw library with 1.dat: 4 x 2 studs, red with a white corner at the
// top left of the picture (LDraw -x, +z), and a parts library with "1.4".
class HdRender : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(dir_.isValid());
        write(ldraw(QStringLiteral("LDConfig.ldr")),
              "0 !LDRAW_ORG Configuration UPDATE 2026-11-09\r\n"
              "0 !COLOUR White CODE 15 VALUE #FFFFFF EDGE #333333\r\n"
              "0 !COLOUR Red CODE 4 VALUE #B40000 EDGE #333333\r\n");
        write(ldraw(QStringLiteral("parts/1.dat")),
              "0 Test  Plate\r\n0 !LDRAW_ORG Part UPDATE 2026-11\r\n" + quad(16, -40, -20, 40, 20) + quad(15, -40, 0, -20, 20, -1));
        write(ldraw(QStringLiteral("parts/hole.dat")), "0 Broken\r\n1 16 0 0 0 1 0 0 0 1 0 0 0 1 nothere.dat\r\n" + quad(16, -40, -20, 40, 20));
        addPart(QStringLiteral("1.4"));
    }
    QString path(const QString& p) const { return dir_.filePath(p); }
    QString ldraw(const QString& p) const { return path(QStringLiteral("ldraw/") + p); }
    QString lib(const QString& p) const { return path(QStringLiteral("lib/Track/") + p); }
    QString out(const QString& p) const { return path(QStringLiteral("out/Track/") + p); }

    static QByteArray partXml(const QByteArray& extra = {}) {
        return "\xEF\xBB\xBF<?xml version=\"1.0\"?>\r\n<part>\r\n\t<Description>\r\n\t\t<en>Test part</en>\r\n\t</Description>\r\n"
               "\t<SnapMargin><left>0.5</left><right>0.5</right><top>0</top><bottom>0</bottom></SnapMargin>\r\n"
               "\t<ConnexionList><connexion><type>1</type><position><x>-2</x><y>0</y></position><angle>180</angle></connexion>"
               "<connexion><type>1</type><position><x>2</x><y>0</y></position><angle>0</angle></connexion></ConnexionList>\r\n"
             + extra + "</part>";
    }
    void addPart(const QString& key, const QByteArray& extra = {}) {
        write(lib(key + QStringLiteral(".xml")), partXml(extra));
        ASSERT_TRUE(import::writeGif(picture(32, 16, { { QRect(0, 0, 32, 16), kRed }, { QRect(0, 0, 8, 8), kWhite } }),
                                     lib(key + QStringLiteral(".gif"))));
    }
    hdrender::Report run(const QByteArray& overrides = {}) {
        hdrender::Options o;
        o.library = path(QStringLiteral("lib"));
        o.ldraw = path(QStringLiteral("ldraw"));
        o.out = path(QStringLiteral("out"));
        o.check = true;
        if (!overrides.isEmpty()) {
            o.overrides = path(QStringLiteral("overrides.json"));
            write(o.overrides, "{\"parts\":{" + overrides + "}}");
        }
        return hdrender::run(o);
    }
    static hdrender::PartResult part(const hdrender::Report& r, const QString& key) {
        for (const auto& p : r.parts)
            if (p.key == key) return p;
        ADD_FAILURE() << "no result for " << key.toStdString();
        return {};
    }

    QTemporaryDir dir_;
};

}  // namespace

// ----- Placement --------------------------------------------------------------

TEST(HdPlacement, FollowsBlueBricksLDrawExport) {
    // LDraw z goes up the picture; the offset is in LDraw's x and z.
    geom::Mesh one, out;
    geom::Triangle t;
    t.v[0] = { 20, -8, 0 };
    t.v[1] = { 0, 0, 40 };
    t.v[2] = { 0, 0, 0 };
    one.tris.push_back(t);
    hdrender::place(one, { 90.0, QPointF(100, 60), -24.0 }, out);
    ASSERT_EQ(out.tris.size(), 1U);
    const auto& v = out.tris[0].v;
    // At 90 degrees the export writes 0 0 1 / 0 1 0 / -1 0 0: (x, z) -> (z, -x).
    EXPECT_NEAR(v[0].x, 100, 1e-9);
    EXPECT_NEAR(v[0].z, -40, 1e-9);
    EXPECT_NEAR(v[0].y, 32, 1e-9);  // 8 above the part's origin, itself 24 up
    EXPECT_NEAR(v[1].x, 140, 1e-9);
    EXPECT_NEAR(v[1].z, -60, 1e-9);
}

TEST(HdPlacement, UsesTheLDrawBlockTurnedWithThePart) {
    parts::PartMetadata meta;
    meta.ldrawAngle = 11.25;
    meta.ldrawTranslation = QPointF(10, 0);
    meta.ldrawPreferredHeight = -8;
    const auto p = hdrender::placementFor(meta);
    EXPECT_DOUBLE_EQ(p.angle, 11.25);
    EXPECT_EQ(p.offset, QPointF(10, 0));
    EXPECT_DOUBLE_EQ(p.height, -8);
    // A sleeper at a connection 2 studs right and 1 down, facing down.
    const auto s = hdrender::placementFor(meta, 90.0, QPointF(2, 1));
    EXPECT_DOUBLE_EQ(s.angle, 101.25);
    EXPECT_NEAR(s.offset.x(), 40, 1e-9);
    EXPECT_NEAR(s.offset.y(), -20 - 10, 1e-9);
}

TEST(HdPlacement, CanvasIsTheGifsSizeEvenWhenNotWholeStuds) {
    EXPECT_EQ(hdrender::canvasFor(QSize(139, 86)), QRectF(-139 / 16.0, -86 / 16.0, 139 / 8.0, 86 / 8.0));
}

TEST(HdPlacement, CutsASleeperAtTheJoint) {
    geom::Mesh m;
    geom::Triangle a, b;
    a.v[0] = { 0, 0, 0 };
    a.v[1] = { 40, 0, 0 };
    a.v[2] = { 0, 0, 40 };
    for (int i = 0; i < 3; ++i) b.v[i] = a.v[i] + geom::Vec3{ 30, 0, 0 };
    m.tris = { a, b };
    m.edges.push_back({ { { 0, 0, 0 }, { 40, 0, 0 } }, {} });
    m.edges.push_back({ { { 30, 0, 0 }, { 40, 0, 0 } }, {} });
    hdrender::cutPast(m, QPointF(1, 0), 0.0);  // nothing right of x = 20
    EXPECT_NEAR(m.bbox2dXZ().right(), 20, 1e-9);
    EXPECT_NEAR(m.bbox2dXZ().bottom(), 40, 1e-9);
    ASSERT_EQ(m.edges.size(), 1U);
    EXPECT_NEAR(m.edges[0].v[1].x, 20, 1e-9);
}

// ----- The XML ------------------------------------------------------------------

TEST(HdXml, AddsOneLineAndNothingElse) {
    const QByteArray before = "\xEF\xBB\xBF<?xml version=\"1.0\"?>\r\n<part>\r\n\t<!-- </Description> -->\r\n\t<Description>\r\n"
                              "\t\t<en>\xC3\xA9</en>\r\n\t</Description>\r\n\t<X/>\n</part>";
    const QByteArray line = "\t<PixelsPerStud>32</PixelsPerStud>\r\n";
    QByteArray after = hdrender::withPixelsPerStud(before);
    const qsizetype at = after.indexOf(line);
    ASSERT_GT(at, 0);
    EXPECT_TRUE(after.left(at).endsWith("\t</Description>\r\n"));
    EXPECT_EQ(after.remove(at, line.size()), before);
}

TEST(HdXml, KeepsTheRestOfALineThatGoesOn) {
    EXPECT_EQ(hdrender::withPixelsPerStud("<part><Description/><Description></Description><X/></part>\n"),
              "<part><Description/><Description></Description>\n<PixelsPerStud>32</PixelsPerStud><X/></part>\n");
}

TEST(HdXml, RefusesWhatItCannotDoCleanly) {
    QString why;
    EXPECT_TRUE(hdrender::withPixelsPerStud("<part></part>", &why).isEmpty());
    EXPECT_FALSE(why.isEmpty());
    why.clear();
    EXPECT_TRUE(hdrender::withPixelsPerStud("<part><Description></Description><PixelsPerStud>16</PixelsPerStud></part>", &why).isEmpty());
    EXPECT_FALSE(why.isEmpty());
}

// ----- Overrides ----------------------------------------------------------------

TEST(HdOverrides, ReadsTheFieldsAndRefusesTypos) {
    const auto o = hdrender::readOverrides(R"({"parts":{"2889.7":{"ldraw":"74780-f1.dat","z":51.25,"sleeper":"","why":"w","look":"l"}}})");
    ASSERT_TRUE(o);
    const auto p = o->value(QStringLiteral("2889.7"));
    EXPECT_EQ(p.ldraw, QStringLiteral("74780-f1.dat"));
    ASSERT_TRUE(p.place);
    EXPECT_EQ(p.place->offset, QPointF(0, 51.25));
    ASSERT_TRUE(p.sleeper);
    EXPECT_TRUE(p.sleeper->isEmpty());
    EXPECT_EQ(p.look, QStringLiteral("l"));

    QString why;
    EXPECT_FALSE(hdrender::readOverrides(R"({"parts":{"1.4":{"anlge":90}}})", &why));
    EXPECT_TRUE(why.contains(QStringLiteral("anlge")));
    EXPECT_FALSE(hdrender::readOverrides(R"({"parts":{"1.4":{"ldraw":"a.dat","skip":"b"}}})"));
    EXPECT_FALSE(hdrender::readOverrides("{"));
}

// The file the pilot uses is valid.
TEST(HdOverrides, TheRepositorysFileIsValid) {
    QString why;
    const auto o = hdrender::readOverrides(read(QStringLiteral(BLD_SOURCE_DIR "/scripts/hd-parts/overrides.json")), &why);
    ASSERT_TRUE(o) << why.toStdString();
    for (auto it = o->cbegin(); it != o->cend(); ++it)
        EXPECT_TRUE(it->ldraw.isEmpty() || !it->why.isEmpty()) << it.key().toStdString() << " has an alias without its evidence";
}

// ----- Checks -------------------------------------------------------------------

TEST(HdChecks, MasksMatchOnlyInPlace) {
    const QImage gif = picture(40, 40, { { QRect(4, 4, 24, 24), kRed } });
    const auto hd = [](int x, int y, int w) { return picture(160, 160, { { QRect(x, y, w, 96), kRed } }); };
    const auto same = hdrender::compareMasks(hd(16, 16, 96), gif);
    EXPECT_DOUBLE_EQ(same.iou, 1.0);
    EXPECT_TRUE(same.ok());
    const auto moved = hdrender::compareMasks(hd(24, 16, 96), gif);
    EXPECT_DOUBLE_EQ(moved.boxOffPx, 2.0);
    EXPECT_NEAR(moved.centroidOffPx, 2.0, 1e-9);
    EXPECT_NEAR(moved.iou, 22.0 / 26.0, 1e-9);
    EXPECT_FALSE(moved.ok());
    EXPECT_FALSE(hdrender::compareMasks(picture(160, 160, {}), gif).ok());
}

TEST(HdChecks, FindsTheDistanceToThePicture) {
    const QImage hd = picture(64, 64, { { QRect(0, 0, 32, 64), kRed } });
    EXPECT_DOUBLE_EQ(hdrender::distanceToOpaque(hd, 32, QPointF(-0.5, 0)), 0.0);
    EXPECT_DOUBLE_EQ(hdrender::distanceToOpaque(hd, 32, QPointF(0.5, 0)), 0.5);
    EXPECT_GT(hdrender::distanceToOpaque(picture(8, 8, {}), 32, {}), 1000.0);
}

TEST(HdChecks, SeesAnotherColor) {
    const QImage gif = picture(8, 8, { { QRect(0, 0, 8, 8), kRed } });
    EXPECT_NEAR(hdrender::meanColorDifference(picture(32, 32, { { QRect(0, 0, 32, 32), kRed } }), gif), 0.0, 1e-9);
    EXPECT_GT(hdrender::meanColorDifference(picture(32, 32, { { QRect(0, 0, 32, 32), QColor(0, 0, 180) } }), gif), hdrender::kMaxDeltaE);
}

// The shapes match either way round; only the picture on them shows it.
TEST(HdChecks, SeesAPartTurnedOrMirrored) {
    const QImage gif = picture(16, 16, { { QRect(0, 0, 16, 16), kRed }, { QRect(1, 1, 6, 3), kWhite } });
    const auto hd = [](QRect mark) { return picture(64, 64, { { QRect(0, 0, 64, 64), kRed }, { mark, kWhite } }); };
    EXPECT_TRUE(hdrender::compareOrientation(hd(QRect(4, 4, 24, 12)), gif).ok());
    const auto turned = hdrender::compareOrientation(hd(QRect(36, 48, 24, 12)), gif);
    EXPECT_FALSE(turned.ok());
    EXPECT_EQ(turned.turnedHow, QStringLiteral("turned 180 degrees"));
    EXPECT_EQ(hdrender::compareOrientation(hd(QRect(36, 4, 24, 12)), gif).turnedHow, QStringLiteral("mirrored left to right"));
    // A plain plate looks the same every way: nothing to report.
    EXPECT_TRUE(hdrender::compareOrientation(hd(QRect(0, 0, 64, 64)), picture(16, 16, { { QRect(0, 0, 16, 16), kRed } })).ok());
}

// ----- The run ------------------------------------------------------------------

TEST_F(HdRender, DrawsAPartAtFourTimesTheGifAndLeavesTheLibraryAlone) {
    const QByteArray xml = read(lib(QStringLiteral("1.4.xml"))), gif = read(lib(QStringLiteral("1.4.gif")));
    const auto report = run();
    ASSERT_TRUE(report.error.isEmpty()) << report.error.toStdString();
    const auto p = part(report, QStringLiteral("1.4"));
    EXPECT_EQ(p.status, hdrender::Status::Rendered);
    EXPECT_TRUE(p.reasons.isEmpty()) << p.reasons.join(QLatin1Char(';')).toStdString();
    EXPECT_EQ(p.ldrawTitle, QStringLiteral("Test Plate"));
    EXPECT_EQ(report.ldrawVersion, QStringLiteral("LDConfig 2026-11-09, parts update 2026-11"));

    const QImage png(out(QStringLiteral("1.4.png")));
    EXPECT_EQ(png.size(), QSize(128, 64));
    EXPECT_EQ(png.pixelColor(10, 10), kWhite);
    EXPECT_EQ(png.pixelColor(100, 50), kRed);

    EXPECT_EQ(read(lib(QStringLiteral("1.4.xml"))), xml);
    EXPECT_EQ(read(lib(QStringLiteral("1.4.gif"))), gif);
    EXPECT_EQ(QDir(lib(QString())).entryList(QDir::Files), QStringList({ QStringLiteral("1.4.gif"), QStringLiteral("1.4.xml") }));
    EXPECT_FALSE(QFileInfo::exists(out(QStringLiteral("1.4.gif"))));
    EXPECT_FALSE(read(path(QStringLiteral("out/report.json"))).isEmpty());

    // The page needs nothing from outside.
    const QByteArray page = read(path(QStringLiteral("out/review/index.html")));
    EXPECT_TRUE(page.contains("data:image/png;base64,"));
    EXPECT_FALSE(page.contains("@DATA@"));
    EXPECT_FALSE(page.contains("src=\"http"));
    EXPECT_FALSE(page.contains("https://"));
}

TEST_F(HdRender, SaysWhyAPartIsSkippedOrFailed) {
    addPart(QStringLiteral("2.4"));
    addPart(QStringLiteral("logo.club"));
    addPart(QStringLiteral("1.99"));
    addPart(QStringLiteral("hole.4"));
    addPart(QStringLiteral("said.4"));
    addPart(QStringLiteral("done.4"), "\t<PixelsPerStud>16</PixelsPerStud>\r\n");
    write(lib(QStringLiteral("sleeper.4.xml")), partXml());
    write(lib(QStringLiteral("group.4.xml")), "<group><Description><en>Set</en></Description></group>");
    const auto r = run(R"("said.4":{"skip":"no such print"},"done.4":{"ldraw":"1.dat","why":"w"})");
    ASSERT_TRUE(r.error.isEmpty()) << r.error.toStdString();
    using hdrender::Status;
    const auto is = [&](const char* key, Status status, const char* reason) {
        const auto p = part(r, QString::fromLatin1(key));
        EXPECT_EQ(p.status, status) << key;
        EXPECT_TRUE(p.reasons.join(QLatin1Char(';')).contains(QLatin1String(reason))) << key << ": " << p.reasons.join(QLatin1Char(';')).toStdString();
        EXPECT_FALSE(QFileInfo::exists(out(QString::fromLatin1(key) + QStringLiteral(".png")))) << key;
        EXPECT_FALSE(QFileInfo::exists(out(QString::fromLatin1(key) + QStringLiteral(".xml")))) << key;
    };
    is("2.4", Status::Skipped, "LDraw has no 2.dat");
    is("logo.club", Status::Skipped, "not an LDraw part number");
    is("said.4", Status::Skipped, "no such print");
    is("done.4", Status::Skipped, "already");
    is("sleeper.4", Status::Skipped, "no .gif");
    is("group.4", Status::Skipped, "a set of other parts");
    is("1.99", Status::Failed, "no color 99");
    is("hole.4", Status::Failed, "nothere.dat");
}

TEST_F(HdRender, FlagsAPartDrawnTheWrongWayRound) {
    const auto wrong = part(run(R"("1.4":{"angle":180})"), QStringLiteral("1.4"));
    EXPECT_TRUE(wrong.mask.ok());
    EXPECT_TRUE(wrong.reasons.join(QLatin1Char(';')).contains(QStringLiteral("turned 180 degrees")));
}

TEST_F(HdRender, NeverWritesIntoTheLibrariesItReads) {
    hdrender::Options o;
    o.library = path(QStringLiteral("lib"));
    o.ldraw = path(QStringLiteral("ldraw"));
    for (const QString& bad : { path(QStringLiteral("lib")), path(QStringLiteral("lib/new/hd")), path(QStringLiteral("ldraw/hd")), dir_.path(), QString() }) {
        o.out = bad;
        EXPECT_FALSE(hdrender::run(o).error.isEmpty()) << bad.toStdString();
    }
    EXPECT_FALSE(QFileInfo::exists(path(QStringLiteral("lib/new"))));
}

// The point of it all: with the HD picture beside it the part is the same
// part, only sharper. One with a <hull> too, which is in the .gif's pixels.
TEST_F(HdRender, ThePartKeepsItsSizeConnectionsAndSnapPosition) {
    addPart(QStringLiteral("hull.4"),
            "\t<hull><point><x>0</x><y>2</y></point><point><x>27</x><y>0</y></point><point><x>20</x><y>15</y></point></hull>\r\n");
    ASSERT_TRUE(run(R"("hull.4":{"ldraw":"1.dat","why":"w"})").error.isEmpty());

    parts::PartsLibrary oldLib, hdLib;
    oldLib.addSearchPath(path(QStringLiteral("lib")));
    oldLib.scan();
    for (const char* key : { "1.4", "hull.4" })
        ASSERT_TRUE(QFile::copy(lib(QLatin1String(key) + QStringLiteral(".gif")), out(QLatin1String(key) + QStringLiteral(".gif"))));
    hdLib.addSearchPath(path(QStringLiteral("out")));
    hdLib.scan();

    for (const char* name : { "1.4", "hull.4" }) {
        const QString key = QLatin1String(name);
        const auto a = oldLib.metadata(key), b = hdLib.metadata(key);
        ASSERT_TRUE(a && b);
        EXPECT_EQ(a->pxPerStud, 8);
        EXPECT_EQ(b->pxPerStud, 32);
        EXPECT_TRUE(b->gifFilePath.endsWith(QStringLiteral(".png")));
        EXPECT_EQ(hdLib.pixmap(key).size(), oldLib.pixmap(key).size() * 4);
        EXPECT_EQ(a->snapMargin, b->snapMargin);
        ASSERT_EQ(a->connections.size(), 2);
        ASSERT_EQ(b->connections.size(), 2);
        for (const float turn : { 0.0F, 90.0F, 22.5F, 201.0F }) {
            const auto fa = oldLib.footprint(key, turn), fb = hdLib.footprint(key, turn);
            ASSERT_TRUE(fa && fb);
            // Exactly: these numbers are saved in .bbm files.
            EXPECT_EQ(fa->size, fb->size) << name << " at " << turn;
            EXPECT_EQ(fa->imageOffset, fb->imageOffset) << name << " at " << turn;
            EXPECT_EQ(fa->imageCorner, fb->imageCorner) << name << " at " << turn;
            core::Brick ba, bb;
            ba.partNumber = bb.partNumber = key;
            ba.orientation = bb.orientation = turn;
            parts::placement::placeByImageCentre(ba, QPointF(10, 20), oldLib);
            parts::placement::placeByImageCentre(bb, QPointF(10, 20), hdLib);
            EXPECT_EQ(ba.displayArea, bb.displayArea);
            EXPECT_EQ(parts::placement::snapCorner(ba, oldLib), parts::placement::snapCorner(bb, hdLib));
            for (int i = 0; i < 2; ++i)
                EXPECT_EQ(parts::placement::connectionWorld(ba, i, oldLib), parts::placement::connectionWorld(bb, i, hdLib));
        }
    }
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QGuiApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
