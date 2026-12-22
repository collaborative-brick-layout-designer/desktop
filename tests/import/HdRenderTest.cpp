// bld-hd-render (src/app/hdrender): 32 px/stud pictures for the old part
// libraries. The libraries here are tiny made-up ones, written to a
// temporary folder.

#include "app/hdrender/HdLab.h"
#include "app/hdrender/HdRender.h"
#include "app/hdrender/HdStuds.h"
#include "core/Brick.h"
#include "import/GifWriter.h"
#include "import/mesh/MeshRasterize.h"
#include "parts/BrickPlacement.h"
#include "parts/PartsLibrary.h"
#include "ui/ImportPipeline.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QJsonArray>
#include <QPainter>
#include <QScopeGuard>
#include <QTemporaryDir>
#include <QTransform>
#include <QtMath>

#include <gtest/gtest.h>

#include <array>
#include <cmath>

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
    // Heights can be forced or left out, with a reason.
    const auto h = hdrender::readOverrides(R"({"parts":{"a.0":{"heights":"level","why":"w"}}})");
    ASSERT_TRUE(h);
    EXPECT_EQ(h->value(QStringLiteral("a.0")).heights, hdrender::Relief::Kind::Level);
    EXPECT_FALSE(hdrender::readOverrides(R"({"parts":{"a.0":{"heights":"level"}}})"));
    EXPECT_FALSE(hdrender::readOverrides(R"({"parts":{"a.0":{"heights":"hilly","why":"w"}}})"));
    EXPECT_FALSE(hdrender::readOverrides(R"({"parts":{"a.0":{"why":"w","add":[{"x":1}]}}})"));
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

// The old pictures' own shades of LDraw's colors are fine; another color isn't.
TEST(HdChecks, AShadeIsFineAnotherColorIsNot) {
    const auto all = [](int size, QColor c) { return picture(size, size, { { QRect(0, 0, size, size), c } }); };
    const auto wrong = [&](QColor now, QColor old) { return !hdrender::wrongColors(all(32, now), all(8, old)).isEmpty(); };
    EXPECT_FALSE(wrong(QColor(0x1E5AA8), QColor(0x0033B2)));  // blue
    EXPECT_FALSE(wrong(QColor(0x58AB41), QColor(0x00E614)));  // bright green
    EXPECT_FALSE(wrong(QColor(0x8A928D), QColor(0xC1C2C1)));  // light gray
    EXPECT_FALSE(wrong(QColor(0x545955), QColor(0x635F52)));  // dark gray
    EXPECT_FALSE(wrong(QColor(0x545955), QColor(163, 165, 169)));  // the same in a photo
    EXPECT_FALSE(wrong(QColor(0x1B2A34), QColor(0x212121)));  // black
    EXPECT_TRUE(wrong(QColor(0x1E5AA8), QColor(160, 208, 168)));  // a beach plate's land drawn as sea
    EXPECT_TRUE(wrong(QColor(0x1E5AA8), QColor(0xC1C2C1)));       // a lagoon where the road is
    EXPECT_TRUE(wrong(QColor(0xF4F4F4), QColor(0x212121)));
    // Only part of the picture wrong, the rest right.
    const QImage gif = picture(8, 8, { { QRect(0, 0, 8, 8), kRed }, { QRect(0, 0, 4, 8), kWhite } });
    const QImage hd = picture(32, 32, { { QRect(0, 0, 32, 32), kRed }, { QRect(0, 0, 16, 32), QColor(0x1E5AA8) } });
    EXPECT_EQ(hdrender::wrongColors(hd, gif), QStringList(QStringLiteral("#1e5aa8 where the old picture has #ffffff")));
    // Still reported as a number.
    EXPECT_GT(hdrender::meanColorDifference(hd, gif), 15.0);
}

TEST(HdChecks, FindsAHoleTheOldPictureDoesNotHave) {
    const QImage gif = picture(40, 40, { { QRect(0, 0, 40, 40), kRed } });
    QImage hd = picture(160, 160, { { QRect(0, 0, 160, 160), kRed } });
    EXPECT_EQ(hdrender::seeThroughPixels(hd, gif), 0);
    for (int y = 80; y < 96; ++y)
        for (int x = 80; x < 96; ++x) hd.setPixelColor(x, y, Qt::transparent);
    EXPECT_EQ(hdrender::seeThroughPixels(hd, gif), 16);
    EXPECT_TRUE(hdrender::compareMasks(hd, gif).ok());  // which the overlap lets pass
    // Something missing at the edge is the overlap's business.
    EXPECT_EQ(hdrender::seeThroughPixels(picture(160, 160, { { QRect(8, 0, 152, 160), kRed } }), gif), 0);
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

// ----- Heights and slopes ---------------------------------------------------------

namespace {

// Four corners (LDU; x right, z down the picture, y up) as two triangles.
void face(geom::Mesh& m, std::array<geom::Vec3, 4> c, QColor color = QColor(0, 124, 64)) {
    for (const auto& [a, b, d] : { std::array<size_t, 3>{ 0, 1, 2 }, std::array<size_t, 3>{ 0, 2, 3 } }) {
        geom::Triangle t;
        t.v[0] = c[a];
        t.v[1] = c[b];
        t.v[2] = c[d];
        t.color = color;
        m.tris.push_back(t);
    }
}
void box(geom::Mesh& m, double x0, double z0, double x1, double z1, double y) {
    face(m, { { { x0, y, z0 }, { x1, y, z0 }, { x1, y, z1 }, { x0, y, z1 } } });
}
// 16 x 4 studs, rising 96 LDU to the right, turned clockwise.
geom::Mesh ramp(int quarterTurns) {
    geom::Mesh m;
    face(m, { { { -160, 0, -40 }, { 160, 96, -40 }, { 160, 96, 40 }, { -160, 0, 40 } } }, QColor(0x8A928D));
    for (auto& t : m.tris)
        for (auto& v : t.v)
            for (int i = 0; i < quarterTurns; ++i) v = { -v.z, v.y, v.x };
    return m;
}
const QRectF kRampAlong(-8, -2, 16, 4), kRampAcross(-2, -8, 4, 16), kPlate(-8, -8, 16, 16);

QImage flat(const geom::Mesh& mesh, const QRectF& canvas) {
    import::RasterizeOptions opt = ui::geometryRasterOptions(hdrender::kHdPxPerStud);
    opt.canvasStuds = canvas;
    return import::rasterizeMeshTopDown(mesh, opt).image.convertToFormat(QImage::Format_ARGB32);
}
double lightness(const QImage& image, double x, double y) {
    return hdrender::toLab(image.pixel(int((x + 8) * 32), int((y + 8) * 32)))[0];
}

}  // namespace

TEST(HdRelief, ARampsArrowsPointUphillEachWay) {
    using hdrender::Uphill;
    const Uphill ways[] = { Uphill::Right, Uphill::Down, Uphill::Left, Uphill::Up };
    for (int turn = 0; turn < 4; ++turn) {
        const geom::Mesh mesh = ramp(turn);
        const QRectF canvas = turn % 2 == 0 ? kRampAlong : kRampAcross;
        const auto r = hdrender::reliefOf(mesh, canvas);
        ASSERT_EQ(r.kind, hdrender::Relief::Kind::Ramp) << turn;
        EXPECT_EQ(r.uphill, ways[turn]) << turn;
        EXPECT_NEAR(r.riseLdu, 96, 4);
        const QImage plain = flat(mesh, canvas);
        const auto heights = hdrender::heightsOf(mesh, canvas, 32);
        const QImage shaded = hdrender::shadeRelief(plain, heights, r);
        QImage finished = shaded;
        hdrender::drawArrows(finished, r.uphill);
        EXPECT_EQ(hdrender::readArrows(finished, shaded, 32), ways[turn]) << turn;
        EXPECT_EQ(hdrender::checkRelief(plain, shaded, finished, heights, r), QStringList()) << turn;
        // No arrow, or one the wrong way: turned, or a mirrored picture.
        EXPECT_FALSE(hdrender::checkRelief(plain, shaded, shaded, heights, r).isEmpty()) << turn;
        for (const Uphill wrong : ways) {
            if (wrong == ways[turn]) continue;
            QImage bad = shaded;
            hdrender::drawArrows(bad, wrong);
            EXPECT_FALSE(hdrender::checkRelief(plain, shaded, bad, heights, r).isEmpty()) << turn;
        }
        const QImage mirrored = finished.transformed(turn % 2 == 0 ? QTransform(-1, 0, 0, 1, 0, 0) : QTransform(1, 0, 0, -1, 0, 0));
        EXPECT_FALSE(hdrender::checkRelief(plain, shaded, mirrored, heights, r).isEmpty()) << turn;
        // Clear of the ends, where it connects.
        EXPECT_EQ(finished.copy(0, 0, turn % 2 == 0 ? 64 : finished.width(), turn % 2 == 0 ? finished.height() : 64),
                  shaded.copy(0, 0, turn % 2 == 0 ? 64 : finished.width(), turn % 2 == 0 ? finished.height() : 64));
    }
}

// Monorail track: light gray, and lighter still at the top of the ramp.
TEST(HdRelief, ArrowsShowOnALightGrayPart) {
    for (const int gray : { 190, 200, 210, 222 }) {
        QImage part = picture(512, 128, { { QRect(0, 0, 512, 128), QColor(gray, gray, gray) } });
        const QImage before = part;
        hdrender::drawArrows(part, hdrender::Uphill::Right);
        EXPECT_EQ(hdrender::readArrows(part, before, 32), hdrender::Uphill::Right) << gray;
        EXPECT_EQ(hdrender::readArrows(before, before, 32), hdrender::Uphill::None) << gray;
    }
}

TEST(HdRelief, ArrowsShowOnAWhitePart) {
    QImage part = picture(512, 128, { { QRect(0, 0, 512, 128), kWhite } });
    const QImage before = part;
    hdrender::drawArrows(part, hdrender::Uphill::Left);
    EXPECT_EQ(hdrender::readArrows(part, before, 32), hdrender::Uphill::Left);
}

// A level track with a tall box across one end doesn't climb.
TEST(HdRelief, ABoxAtOneEndIsNotARamp) {
    geom::Mesh m;
    box(m, -160, -40, 160, 40, 0);
    box(m, 125, -40, 160, 40, 100);
    const auto r = hdrender::reliefOf(m, kRampAlong);
    EXPECT_EQ(r.kind, hdrender::Relief::Kind::Level);
    EXPECT_EQ(r.uphill, hdrender::Uphill::None);
}

// The old monorail ramps' arrows: halves, either side of the rail.
TEST(HdRelief, ReadsTheOldPicturesArrows) {
    QImage gif = picture(256, 32, { { QRect(0, 0, 256, 32), QColor(194, 194, 194) } });
    for (int x = 60; x <= 120; x += 15)
        for (int i = 0; i < 8; ++i)
            for (int w = 0; w < 2; ++w) {
                gif.setPixelColor(x + i + w, 4 + i, kWhite);
                gif.setPixelColor(x + i + w, 27 - i, kWhite);
            }
    EXPECT_EQ(hdrender::readOldArrows(gif, true), hdrender::Uphill::Right);
    EXPECT_EQ(hdrender::readOldArrows(gif.transformed(QTransform().rotate(180)), true), hdrender::Uphill::Left);
    EXPECT_EQ(hdrender::readOldArrows(gif.transformed(QTransform().rotate(90)), false), hdrender::Uphill::Down);
    EXPECT_EQ(hdrender::readOldArrows(picture(256, 32, { { QRect(0, 0, 256, 32), kRed } }), true), hdrender::Uphill::None);
}

// Studs, rails and plates are not heights.
TEST(HdRelief, AnOrdinaryPartStaysExactlyAsItWas) {
    geom::Mesh m;
    box(m, -160, -160, 160, 160, 0);
    for (int x = -150; x < 160; x += 20) box(m, x - 6, -6, x + 6, 6, 4);
    box(m, -160, 40, 160, 60, 16);     // a rail
    box(m, 0, -160, 160, -80, 8);      // a plate on it
    box(m, 100, 100, 112, 112, 200);   // a mast
    const auto r = hdrender::reliefOf(m, kPlate);
    EXPECT_EQ(r.kind, hdrender::Relief::Kind::Level);
    const QImage plain = flat(m, kPlate);
    EXPECT_EQ(hdrender::shadeRelief(plain, hdrender::heightsOf(m, kPlate, 32), r), plain);
}

TEST(HdRelief, ARaisedPlateShowsItsLevelsAndSlopesEachWayRound) {
    // Ground, a block 3 bricks high with a drop on two sides, and slopes down
    // to the left and to the bottom.
    geom::Mesh m;
    box(m, -160, -160, 160, 160, 0);
    box(m, -40, -160, 160, 0, 72);
    face(m, { { { -100, 0, -160 }, { -40, 72, -160 }, { -40, 72, 0 }, { -100, 0, 0 } } });
    face(m, { { { -40, 72, 0 }, { 100, 72, 0 }, { 100, 0, 60 }, { -40, 0, 60 } } });
    const auto r = hdrender::reliefOf(m, kPlate);
    ASSERT_EQ(r.kind, hdrender::Relief::Kind::Raised);
    EXPECT_NEAR(r.baseLdu, 0, 0.5);
    EXPECT_NEAR(r.riseLdu, 72, 0.5);
    EXPECT_EQ(r.uphill, hdrender::Uphill::None);
    const QImage plain = flat(m, kPlate);
    const auto heights = hdrender::heightsOf(m, kPlate, 32);
    const QImage shaded = hdrender::shadeRelief(plain, heights, r);
    EXPECT_EQ(shaded.pixel(20, 480), plain.pixel(20, 480));  // the ground's own color
    const double ground = lightness(shaded, -7, 7), top = lightness(shaded, 4, -5);
    const double left = lightness(shaded, -3.5, -5), down = lightness(shaded, 1, 1.5), foot = lightness(shaded, 6.5, 0.05);
    EXPECT_GT(top - ground, 4);
    EXPECT_GT(top - left, 4);
    EXPECT_GT(top - down, 4);
    EXPECT_GT(std::abs(left - down), 2);  // the light
    EXPECT_GT(ground - foot, 10);         // the shadow at the drop
    EXPECT_EQ(hdrender::checkRelief(plain, shaded, shaded, heights, r), QStringList());
    // The check sees a picture without it.
    const QStringList missing = hdrender::checkRelief(plain, plain, plain, heights, r);
    EXPECT_TRUE(missing.join(QLatin1Char(';')).contains(QStringLiteral("8 px/stud")));
    EXPECT_TRUE(missing.join(QLatin1Char(';')).contains(QStringLiteral("32 px/stud")));
    // Turned on the map the light comes from elsewhere; the light alone must
    // not outweigh what is the same every way round.
    EXPECT_LT(std::abs(left - down), 0.8 * std::min(top - left, top - down));
}

// Most of the plate is its plateau: the rise is still from the rim up.
TEST(HdRelief, TheRiseIsFromTheLowestLevel) {
    geom::Mesh m;
    box(m, -160, -160, 160, 160, 0);
    box(m, -150, -150, 150, -102, 36);
    box(m, -150, -102, 150, 150, 72);
    const auto r = hdrender::reliefOf(m, kPlate);
    ASSERT_EQ(r.kind, hdrender::Relief::Kind::Raised);
    EXPECT_NEAR(r.baseLdu, 72, 0.5);
    EXPECT_NEAR(r.riseLdu, 72, 0.5);
}

// ----- Studs ------------------------------------------------------------------

namespace {
// A plate with a stud on each of its 16 x 16 places, as LDraw outlines them.
geom::Mesh studded(QColor color, double radius = 6.0, double apart = 20.0) {
    geom::Mesh m;
    const auto disc = [&m, color, radius](double cx, double cz, double y) {
        for (int i = 0; i < 16; ++i) {
            const auto at = [&](int k) {
                const double a = qDegreesToRadians(22.5 * k);
                return geom::Vec3{ cx + radius * std::cos(a), y, cz + radius * std::sin(a) };
            };
            face(m, { { { cx, y, cz }, at(i), at(i + 1), { cx, y, cz } } }, color);
            m.edges.push_back({ { at(i), at(i + 1) }, QColor(Qt::black) });
        }
    };
    face(m, { { { -160, 0, -160 }, { 160, 0, -160 }, { 160, 0, 160 }, { -160, 0, 160 } } }, color);
    for (double x = -160 + apart / 2; x < 160; x += apart)
        for (double z = -160 + apart / 2; z < 160; z += apart) disc(x, z, 4);
    return m;
}
}  // namespace

TEST(HdStuds, FindsEachStudOnceAndNotTheOnesUnderSomething) {
    geom::Mesh m = studded(QColor(0x8A928D));
    const auto all = hdrender::studsOf(m, kPlate, hdrender::heightsOf(m, kPlate, 32));
    ASSERT_EQ(all.size(), 256);
    EXPECT_NEAR(all[0].radius, 6.0, 0.01);
    EXPECT_NEAR(all[0].top, 4.0, 0.01);
    box(m, -160, -160, 0, 160, 24);  // bricks on half of it
    EXPECT_EQ(hdrender::studsOf(m, kPlate, hdrender::heightsOf(m, kPlate, 32)).size(), 128);
    const geom::Mesh duplo = studded(QColor(0x8A928D), 12.0, 40.0);
    EXPECT_EQ(hdrender::studsOf(duplo, kPlate, hdrender::heightsOf(duplo, kPlate, 32)).size(), 64);
}

// At the 8 px a stud of a zoomed-out map: the importer's thin line fades there.
TEST(HdStuds, TheOutlinesShowOnAZoomedOutMapOnLightAndDarkPlates) {
    for (const QColor color : { QColor(0xF4F4F4), QColor(0x8A928D), QColor(0x00852B), QColor(0xB40000), QColor(0x1B2A34) }) {
        const geom::Mesh m = studded(color);
        const QImage plain = flat(m, kPlate);
        const QImage ringed = hdrender::outlineStuds(plain, hdrender::studsOf(m, kPlate, hdrender::heightsOf(m, kPlate, 32)), kPlate);
        ASSERT_EQ(ringed.size(), plain.size());
        const auto contrast = [](const QImage& image) {
            const QImage map = hdrender::shrunk(image, image.size() / 4);
            double least = 100.0, most = 0.0;
            for (int y = 64; y < 72; ++y)
                for (int x = 64; x < 72; ++x) {
                    const double l = hdrender::toLab(map.pixel(x, y))[0];
                    least = std::min(least, l);
                    most = std::max(most, l);
                }
            return most - least;
        };
        EXPECT_GT(contrast(ringed), 12.0) << color.name().toStdString();
        // Only the rings: a stud's middle and the plate between studs keep LDraw's color.
        EXPECT_EQ(ringed.pixel(16, 16), plain.pixel(16, 16));
        EXPECT_EQ(ringed.pixel(32, 32), plain.pixel(32, 32));
    }
}

// None of this is in what Tools > Import draws.
TEST(HdRelief, TheImportersPicturesAreUntouched) {
    const auto opt = ui::geometryRasterOptions(32);
    EXPECT_FALSE(opt.canvasStuds.has_value());
    const geom::Mesh mesh = ramp(0);
    const auto normal = import::rasterizeMeshTopDown(mesh, opt);
    auto same = opt;
    same.canvasStuds = normal.spriteStuds;
    EXPECT_EQ(import::rasterizeMeshTopDown(mesh, same).image, normal.image);
    for (const QPoint p : { QPoint(100, 40), QPoint(400, 80) }) EXPECT_EQ(normal.image.pixelColor(p), QColor(0x8A928D));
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

// "158-1.set": the part library drops the ".set", the files keep it.
TEST_F(HdRender, DrawsASetThatIsOnePictureAndSkipsOneWithoutAMatch) {
    addPart(QStringLiteral("158-1.set"));
    addPart(QStringLiteral("6399-1.train"));
    addPart(QStringLiteral("7834-1.set"));
    // A set of other parts has no picture of its own to draw.
    write(lib(QStringLiteral("6990-1.set.xml")), "<group><Description><en>Set</en></Description></group>");
    const auto r = run(R"("158-1.set":{"ldraw":"1.dat","color":4,"why":"w"})");
    const auto drawn = part(r, QStringLiteral("158-1.set"));
    EXPECT_EQ(drawn.status, hdrender::Status::Rendered) << drawn.reasons.join(QLatin1Char(';')).toStdString();
    EXPECT_TRUE(drawn.reasons.isEmpty());
    EXPECT_EQ(QImage(out(QStringLiteral("158-1.set.png"))).size(), QSize(128, 64));
    EXPECT_TRUE(read(out(QStringLiteral("158-1.set.xml"))).contains("<PixelsPerStud>32</PixelsPerStud>"));
    for (const char* key : { "6399-1.train", "7834-1.set" }) {
        const auto p = part(r, QString::fromLatin1(key));
        EXPECT_EQ(p.status, hdrender::Status::Skipped) << key;
        EXPECT_TRUE(p.reasons.value(0).startsWith(QStringLiteral("a built LEGO set"))) << key;
    }
    EXPECT_TRUE(part(r, QStringLiteral("6990-1.set")).reasons.value(0).startsWith(QStringLiteral("a set of other parts")));
}

TEST_F(HdRender, ReadsALibraryGivenByARelativePath) {
    // From inside: on Windows the temporary folder can be on another drive,
    // where no relative path leads.
    const QString before = QDir::currentPath();
    ASSERT_TRUE(QDir::setCurrent(dir_.path()));
    const auto back = qScopeGuard([&] { QDir::setCurrent(before); });
    hdrender::Options o;
    o.library = QStringLiteral("lib");
    o.ldraw = path(QStringLiteral("ldraw"));
    o.out = path(QStringLiteral("out"));
    const auto drawn = part(hdrender::run(o), QStringLiteral("1.4"));
    EXPECT_EQ(drawn.status, hdrender::Status::Rendered);
    EXPECT_EQ(drawn.folder, QStringLiteral("Track"));
    EXPECT_TRUE(QFileInfo::exists(out(QStringLiteral("1.4.png"))));
}

// LEGO's current grays for the two it retired; one named outright stays.
TEST_F(HdRender, UsesLegosCurrentGrays) {
    write(ldraw(QStringLiteral("LDConfig.ldr")),
          "0 !COLOUR Light_Grey CODE 7 VALUE #8A928D EDGE #333333\r\n0 !COLOUR Dark_Grey CODE 8 VALUE #545955 EDGE #333333\r\n"
          "0 !COLOUR Light_Bluish_Grey CODE 71 VALUE #969696 EDGE #333333\r\n0 !COLOUR Dark_Bluish_Grey CODE 72 VALUE #646464 EDGE #333333\r\n"
          "0 !COLOUR Very_Light_Bluish_Grey CODE 151 VALUE #C8C8C8 EDGE #333333\r\n0 !COLOUR White CODE 15 VALUE #F4F4F4 EDGE #333333\r\n");
    for (const char* key : { "1.7", "1.8", "2.7" }) addPart(QString::fromLatin1(key));
    run(R"("2.7":{"ldraw":"1.dat","color":151,"why":"w"})");
    const auto color = [&](const char* key) { return QImage(out(QString::fromLatin1(key) + QStringLiteral(".png"))).pixelColor(100, 50); };
    EXPECT_EQ(color("1.7"), QColor(0x969696));
    EXPECT_EQ(color("1.8"), QColor(0x646464));
    EXPECT_EQ(color("2.7"), QColor(0xC8C8C8));
}

// A road plate's recess with a tile in it, placed with the plate.
TEST_F(HdRender, DrawsAnAssembly) {
    // 1.dat with a hole of 1 x 1 stud, and a white tile for it.
    write(ldraw(QStringLiteral("parts/open.dat")),
          "0 Open\r\n" + quad(16, -40, -20, 0, 20) + quad(16, 20, -20, 40, 20) + quad(16, 0, -20, 20, 0) + quad(15, -40, 0, -20, 20, -1));
    write(ldraw(QStringLiteral("parts/tile.dat")), "0 Tile\r\n" + quad(16, -10, -10, 10, 10));
    const auto open = part(run(R"("1.4":{"ldraw":"open.dat","why":"w"})"), QStringLiteral("1.4"));
    EXPECT_EQ(QImage(out(QStringLiteral("1.4.png"))).pixelColor(80, 16).alpha(), 0);
    EXPECT_EQ(open.status, hdrender::Status::Rendered);

    const auto closed = part(run(R"("1.4":{"ldraw":"open.dat","why":"w","add":[{"ldraw":"tile.dat","x":10,"z":10}]})"), QStringLiteral("1.4"));
    EXPECT_TRUE(closed.reasons.isEmpty()) << closed.reasons.join(QLatin1Char(';')).toStdString();
    EXPECT_EQ(QImage(out(QStringLiteral("1.4.png"))).pixelColor(80, 16), kRed);
    // Turned with the plate, and in its own color.
    run(R"("1.4":{"ldraw":"open.dat","why":"w","angle":180,"add":[{"ldraw":"tile.dat","x":10,"z":10,"color":15}]})");
    EXPECT_EQ(QImage(out(QStringLiteral("1.4.png"))).pixelColor(48, 48), kWhite);
    // A tile LDraw doesn't have fails the part.
    EXPECT_EQ(part(run(R"("1.4":{"why":"w","add":[{"ldraw":"none.dat"}]})"), QStringLiteral("1.4")).status, hdrender::Status::Failed);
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
