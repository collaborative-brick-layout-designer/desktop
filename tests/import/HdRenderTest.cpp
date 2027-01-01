// bld-hd-render (src/app/hdrender): 32 px/stud pictures for the old part
// libraries. The libraries here are tiny made-up ones, written to a
// temporary folder.

#include "app/hdrender/HdLab.h"
#include "app/hdrender/HdModel.h"
#include "app/hdrender/HdRender.h"
#include "app/hdrender/HdStl.h"
#include "app/hdrender/HdSvg.h"
#include "core/Brick.h"
#include "import/GifWriter.h"
#include "import/look/StudOutlines.h"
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
#include <QtEndian>
#include <QtMath>

#include <gtest/gtest.h>

#include <array>
#include <bit>
#include <cmath>
#include <limits>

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

// A made-up STL of boxes, in millimeters: x0, y0, z0, x1, y1, z1.
QByteArray stlOf(const QVector<std::array<float, 6>>& boxes) {
    QByteArray faces;
    quint32 count = 0;
    const auto put = [&faces](quint32 v) {
        std::array<char, 4> raw{};
        qToLittleEndian(v, raw.data());
        faces.append(raw.data(), 4);
    };
    for (const auto& b : boxes) {
        const auto corner = [&b](int i) { return std::array{ b[(i & 1) ? 3 : 0], b[(i & 2) ? 4 : 1], b[(i & 4) ? 5 : 2] }; };
        // Two triangles a side, seen counterclockwise from outside.
        constexpr int kSides[6][4] = { { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 }, { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 } };
        for (const auto& q : kSides)
            for (const auto& t : { std::array{ q[0], q[1], q[2] }, std::array{ q[0], q[2], q[3] } }) {
                for (int i = 0; i < 3; ++i) put(0);  // the normal, which isn't used
                for (const int i : t)
                    for (const float v : corner(i)) put(std::bit_cast<quint32>(v));
                faces.append(2, '\0');
                ++count;
            }
    }
    QByteArray out(80, ' ');
    out.append(4, '\0');
    qToLittleEndian(count, out.data() + 80);
    return out + faces;
}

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
        if (QFileInfo(path(QStringLiteral("stl"))).isDir()) o.stl = path(QStringLiteral("stl"));
        if (QFileInfo(path(QStringLiteral("models"))).isDir()) o.models = path(QStringLiteral("models"));
        if (QFileInfo(path(QStringLiteral("svg"))).isDir()) o.svg = path(QStringLiteral("svg"));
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

TEST(HdOverrides, NamesColorsAndSkipsFolders) {
    const auto o = hdrender::readOverrides(R"({"colors":{"lever":14},"folders":{"Logo":{"skip":"theirs"}},
        "parts":{"a.0":{"why":"w","color":"lever","rails":"lever","add":[{"stl":"1.stl","color":"lever","rails":71}]}}})");
    ASSERT_TRUE(o);
    EXPECT_EQ(o->skippedFolders.value(QStringLiteral("logo")), QStringLiteral("theirs"));
    const auto p = o->value(QStringLiteral("a.0"));
    EXPECT_EQ(p.color, 14);
    EXPECT_EQ(p.rails, 14);
    ASSERT_EQ(p.add.size(), 1);
    EXPECT_EQ(p.add[0].color, 14);
    EXPECT_EQ(p.add[0].rails, 71);
    EXPECT_FALSE(hdrender::readOverrides(R"({"parts":{"a.0":{"color":"lever"}}})"));
    EXPECT_FALSE(hdrender::readOverrides(R"({"folders":{"Logo":{"skip":""}},"parts":{}})"));
    EXPECT_FALSE(hdrender::readOverrides(R"({"folders":{"Logo":{"draw":"x"}},"parts":{}})"));
}

// The file the pilot uses is valid.
TEST(HdOverrides, TheRepositorysFileIsValid) {
    QString why;
    const auto o = hdrender::readOverrides(read(QStringLiteral(BLD_SOURCE_DIR "/scripts/hd-parts/overrides.json")), &why);
    ASSERT_TRUE(o) << why.toStdString();
    for (auto it = o->cbegin(); it != o->cend(); ++it)
        EXPECT_TRUE(it->ldraw.isEmpty() || !it->why.isEmpty()) << it.key().toStdString() << " has an alias without its evidence";
}

TEST(HdOverrides, ReadsStlPiecesAndCuts) {
    const auto o = hdrender::readOverrides(R"({"parts":{"a.0":{"stl":"x/1.stl","rails":71,"tilt":20.5,"why":"w","detail":"d","cut":[[1,2,90]],
        "add":[{"stl":"2.stl","roll":90,"color":71,"cut":[[0,0,0],[3,0,180]]}]}}})");
    ASSERT_TRUE(o);
    const auto p = o->value(QStringLiteral("a.0"));
    EXPECT_EQ(p.stl, QStringLiteral("x/1.stl"));
    EXPECT_EQ(p.rails, 71);
    EXPECT_EQ(p.tilt, 20.5);
    EXPECT_EQ(p.detail, QStringLiteral("d"));
    ASSERT_EQ(p.cuts.size(), 1);
    EXPECT_EQ(p.cuts[0].point, QPointF(1, 2));
    EXPECT_EQ(p.cuts[0].angle, 90);
    ASSERT_EQ(p.add.size(), 1);
    EXPECT_EQ(p.add[0].stl, QStringLiteral("2.stl"));
    EXPECT_EQ(p.add[0].roll, 90);
    EXPECT_EQ(p.add[0].cuts.size(), 2);
    for (const char* bad : { R"("stl":"1.stl")", R"("stl":"1.stl","ldraw":"1.dat","why":"w")", R"("cut":[[1,2]],"why":"w")", R"("cut":[],"why":"w")",
                             R"("detail":"d")", R"("why":"w","add":[{"stl":"1.stl","ldraw":"1.dat"}])" })
        EXPECT_FALSE(hdrender::readOverrides(QByteArray(R"({"parts":{"a.0":{)") + bad + "}}}")) << bad;
}

TEST(HdOverrides, ReadsModelsOfSets) {
    const auto read = [](const QByteArray& part) { return hdrender::readOverrides(R"({"parts":{"9-1.set":{)" + part + "}}}"); };
    const auto good = read(R"("model":"9-1.mpd","submodel":"a b.ldr","without":["c.ldr","d.dat"],"only":["e.ldr#2"],"why":"w","angle":90)");
    ASSERT_TRUE(good);
    const auto o = good->value(QStringLiteral("9-1.set"));
    EXPECT_EQ(o.model, QStringLiteral("9-1.mpd"));
    EXPECT_EQ(o.submodel, QStringLiteral("a b.ldr"));
    EXPECT_EQ(o.without, (QStringList{ QStringLiteral("c.ldr"), QStringLiteral("d.dat") }));
    EXPECT_EQ(o.only, QStringList{ QStringLiteral("e.ldr#2") });
    for (const char* bad : { R"("model":"a.mpd")", R"("model":"a.mpd","ldraw":"1.dat","why":"w")", R"("submodel":"a","ldraw":"1.dat","why":"w")",
                             R"("model":"a.mpd","without":[],"why":"w")", R"("model":"a.mpd","without":"b","why":"w")",
                             R"("why":"w","add":[{"ldraw":"1.dat","submodel":"a"}])", R"("why":"w","add":[{"ldraw":"1.dat","only":["a"]}])",
                             R"("why":"w","add":[{"model":"a.mpd","only":[]}])", R"("ldraw":"1.dat","only":["a"],"why":"w")" })
        EXPECT_FALSE(read(bad)) << bad;
}

TEST(HdModel, PicksOneOfSeveralAndNothingElse) {
    const QByteArray model = "0 FILE main.ldr\n1 16 0 0 0 1 0 0 0 1 0 0 0 1 house.ldr\n1 4 5 0 0 1 0 0 0 1 0 0 0 1 Man.ldr\n1 1 9 0 0 1 0 0 0 1 0 0 0 1 man.ldr\n"
                             "0 FILE house.ldr\n1 2 0 0 0 1 0 0 0 1 0 0 0 1 wall.dat\n1 3 0 0 0 1 0 0 0 1 0 0 0 1 cup.dat\n4 16 0 0 0 1 0 0 1 0 1 0 0 1\n"
                             "0 FILE man.ldr\n1 14 0 0 0 1 0 0 0 1 0 0 0 1 head.dat\n1 14 0 0 0 1 0 0 0 1 0 0 0 1 cup.dat\n";
    // The parts placed, by color, name and block.
    const auto placed = [&](const QStringList& without, const QStringList& only) {
        QStringList all;
        QString block;
        const auto picked = hdrender::pickSubmodels(model, {}, without, nullptr, only);
        for (const QByteArray& line : picked.value_or("none").split('\n')) {
            const QStringList f = QString::fromUtf8(line).split(QLatin1Char(' '));
            if (line.startsWith("0 FILE")) block = f[2].left(1);
            else if (f.size() > 5) all << block + f[1] + f.last().section(QLatin1Char('.'), 0, 0);
            else if (!line.isEmpty()) all << f[0];
        }
        return all.join(QLatin1Char(' ')).toStdString();
    };
    EXPECT_EQ(placed({}, {}), "m16house m4Man m1man h2wall h3cup h161 m14head m14cup");
    EXPECT_EQ(placed({ QStringLiteral("man.ldr#2") }, {}), "m16house m4Man h2wall h3cup h161 m14head m14cup");
    EXPECT_EQ(placed({ QStringLiteral("cup.dat#1") }, {}), "m16house m4Man m1man h2wall h161 m14head m14cup");
    // The second man, whole; the first cup, in a house without its walls.
    EXPECT_EQ(placed({}, { QStringLiteral("Man.ldr#2") }), "m1man m14head m14cup");
    EXPECT_EQ(placed({}, { QStringLiteral("cup.dat#1") }), "m16house h3cup");
    EXPECT_EQ(placed({ QStringLiteral("cup.dat#2") }, { QStringLiteral("man.ldr#1") }), "m4Man m14head");
    EXPECT_EQ(placed({ QStringLiteral("man.ldr#3") }, {}), "none");
    EXPECT_EQ(placed({}, { QStringLiteral("cap.dat") }), "none");
}

// ----- STL ----------------------------------------------------------------------

TEST(HdStl, ABoxHasItsTwelveEdgesAndSitsLikeAnLDrawPart) {
    const auto mesh = hdrender::meshFromStl(stlOf({ { 100, 50, 7, 116, 58, 10 } }), { kRed, kWhite });
    ASSERT_TRUE(mesh);
    EXPECT_EQ(mesh->tris.size(), 12U);
    EXPECT_EQ(mesh->edges.size(), 12U);  // not the sides' diagonals
    // 16 x 8 mm is 40 x 20 LDU, 3 mm is 7.5 up, which is minus in LDraw.
    const QRectF box = mesh->bbox2dXZ();
    EXPECT_NEAR(box.left(), -20, 1e-4);
    EXPECT_NEAR(box.right(), 20, 1e-4);
    EXPECT_NEAR(box.top(), -10, 1e-4);
    EXPECT_NEAR(box.bottom(), 10, 1e-4);
    int white = 0;
    for (const auto& t : mesh->tris) {
        for (const auto& v : t.v) EXPECT_TRUE(std::abs(v.y) < 1e-4 || std::abs(v.y + 7.5) < 1e-4) << v.y;
        if (t.color == kWhite) {
            ++white;
            EXPECT_NEAR(t.n[0].y, -1, 1e-6);  // the top
        }
    }
    EXPECT_EQ(white, 2);
}

TEST(HdStl, AStepTooLowToSeeHasNoOutline) {
    // On the box, a lower one: 0.2 mm high it is a part number, 2 mm high a stud.
    const auto lines = [](float height) {
        const auto mesh = hdrender::meshFromStl(stlOf({ { 0, 0, 0, 16, 8, 3 }, { 4, 2, 3, 8, 6, 3 + height } }), { kRed });
        return mesh ? mesh->edges.size() : 0;
    };
    EXPECT_EQ(lines(2.0F), 24U);
    EXPECT_EQ(lines(0.2F), 12U);
}

TEST(HdStl, CanBeTurnedOnItsSideAndTilted) {
    const QByteArray bar = stlOf({ { 0, 0, 0, 40, 8, 2 } });
    const auto side = hdrender::meshFromStl(bar, { kRed, {}, Qt::black, 90.0 });
    ASSERT_TRUE(side);
    EXPECT_NEAR(side->bbox2dXZ().height(), 5, 1e-3);  // its 2 mm, seen from above
    const auto ramp = hdrender::meshFromStl(bar, { kRed, {}, Qt::black, 0.0, 30.0 });
    ASSERT_TRUE(ramp);
    geom::Vec3 right{ -1e9, 0, 0 }, left{ 1e9, 0, 0 };
    for (const auto& t : ramp->tris)
        for (const auto& v : t.v) {
            if (v.x > right.x) right = v;
            if (v.x < left.x) left = v;
        }
    EXPECT_LT(right.y, left.y - 40);  // the right end is up
}

TEST(HdStl, RefusesWhatIsNoSoundModel) {
    const hdrender::StlLook look{ kRed };
    const QByteArray good = stlOf({ { 0, 0, 0, 8, 8, 8 } });
    ASSERT_TRUE(hdrender::meshFromStl(good, look));
    QString why;
    EXPECT_FALSE(hdrender::meshFromStl({}, look, &why));
    EXPECT_FALSE(why.isEmpty());
    EXPECT_FALSE(hdrender::meshFromStl("solid text\nfacet normal 0 0 1\n", look));
    EXPECT_FALSE(hdrender::meshFromStl(good.chopped(1), look));
    EXPECT_FALSE(hdrender::meshFromStl(good + "x", look));
    EXPECT_FALSE(hdrender::meshFromStl(good.left(80) + QByteArray(4, '\0'), look));
    EXPECT_FALSE(hdrender::meshFromStl(good.left(80) + QByteArray(4, '\xff') + good.mid(84), look));
    for (const float bad : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), 1e30F, 3000.0F }) {
        QByteArray broken = good;
        qToLittleEndian(std::bit_cast<quint32>(bad), broken.data() + 84 + 12);
        EXPECT_FALSE(hdrender::meshFromStl(broken, look)) << bad;
    }
}

TEST(HdStl, FilesAreOnlyReadInTheirFolder) {
    QTemporaryDir dir;
    write(dir.filePath(QStringLiteral("in/a/1.stl")), "x");
    write(dir.filePath(QStringLiteral("out.stl")), "x");
    const QString in = dir.filePath(QStringLiteral("in"));
    EXPECT_FALSE(hdrender::stlFile(in, QStringLiteral("a/1.stl")).isEmpty());
    for (const char* bad : { "../out.stl", "a/../../out.stl", "a", "none.stl", "" })
        EXPECT_TRUE(hdrender::stlFile(in, QString::fromLatin1(bad)).isEmpty()) << bad;
}

// ----- SVG ----------------------------------------------------------------------

TEST(HdSvg, OnlyShapesOnTheGifsCanvasInStuds) {
    const auto svg = [](const char* box, const char* body) {
        return QByteArray("<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"") + box + "\">" + body + "</svg>";
    };
    const char* const kHalf = "<rect width=\"1\" height=\"1.5\" fill=\"#b40000\"/>";
    QString why;
    for (const auto& [bad, reason] : { std::pair{ svg("0 0 16 12", kHalf), "viewBox" }, std::pair{ svg("0 0 2 1.5", "<text>a</text>"), "text" },
                                       std::pair{ svg("0 0 2 1.5", "<g><image href=\"a.png\"/></g>"), "image" }, std::pair{ QByteArray("nonsense"), "not an SVG" },
                                       std::pair{ svg("0 0 2 1.5", "<g>"), "the .svg" } }) {
        EXPECT_TRUE(hdrender::drawSvg(bad, QSize(16, 12), &why).isNull()) << reason;
        EXPECT_TRUE(why.contains(QLatin1String(reason))) << why.toStdString();
    }
#ifdef BLD_HD_SVG
    const QImage drawn = hdrender::drawSvg(svg("0 0 2 1.5", kHalf), QSize(16, 12), &why);
    ASSERT_EQ(drawn.size(), QSize(64, 48)) << why.toStdString();
    EXPECT_EQ(drawn.pixelColor(31, 47), kRed);
    EXPECT_EQ(drawn.pixelColor(0, 0), kRed);
    EXPECT_EQ(drawn.pixelColor(32, 20).alpha(), 0);
#endif
}

// Every drawing in the repository is for a part, on its canvas, and draws.
TEST(HdSvg, TheRepositorysDrawingsFitTheirParts) {
#ifndef BLD_HD_SVG
    GTEST_SKIP() << "built without Qt SVG";
#else
    const QDir drawings(QStringLiteral(BLD_SOURCE_DIR "/scripts/hd-parts/svg"));
    int count = 0;
    for (const QString& folder : drawings.entryList(QDir::Dirs | QDir::NoDotAndDotDot))
        for (const QString& file : QDir(drawings.filePath(folder)).entryList({ QStringLiteral("*.svg") }, QDir::Files)) {
            const QString part = folder + QLatin1Char('/') + QFileInfo(file).completeBaseName();
            const QString old = QStringLiteral(BLD_SOURCE_DIR "/parts/BlueBrickParts/parts/") + part;
            ASSERT_TRUE(QFileInfo::exists(old + QStringLiteral(".xml"))) << part.toStdString() << " is no part";
            const QImage gif(old + QStringLiteral(".gif"));
            ASSERT_FALSE(gif.isNull()) << part.toStdString();
            ++count;
            // The big tables take long to draw; one of them will do.
            if (gif.width() * gif.height() > 512 * 512) continue;
            QString why;
            const QImage hd = hdrender::drawSvg(read(drawings.filePath(folder + QLatin1Char('/') + file)), gif.size(), &why);
            ASSERT_FALSE(hd.isNull()) << part.toStdString() << why.toStdString();
            EXPECT_TRUE(hdrender::compareMasks(hd, gif).ok()) << part.toStdString();
        }
    EXPECT_GT(count, 0);
#endif
}

// ----- Checks -------------------------------------------------------------------

TEST(HdChecks, SeesWhatSticksOutOfTheOldShape) {
    const QImage gif = picture(32, 16, { { QRect(8, 0, 16, 16), kRed } });
    EXPECT_DOUBLE_EQ(hdrender::shareInside(picture(128, 64, { { QRect(32, 0, 16, 64), kRed } }), gif), 1.0);
    EXPECT_DOUBLE_EQ(hdrender::shareInside(picture(128, 64, { { QRect(28, 0, 72, 64), kRed } }), gif), 1.0);  // one pixel over
    EXPECT_NEAR(hdrender::shareInside(picture(128, 64, { { QRect(32, 0, 80, 64), kRed } }), gif), 17.0 / 20.0, 1e-9);
    EXPECT_EQ(hdrender::shareInside(picture(128, 64, {}), gif), 0.0);
}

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
    const auto all = import::look::studsOf(m, kPlate, hdrender::heightsOf(m, kPlate, 32));
    ASSERT_EQ(all.size(), 256);
    EXPECT_NEAR(all[0].radius, 6.0, 0.01);
    EXPECT_NEAR(all[0].top, 4.0, 0.01);
    box(m, -160, -160, 0, 160, 24);  // bricks on half of it
    EXPECT_EQ(import::look::studsOf(m, kPlate, hdrender::heightsOf(m, kPlate, 32)).size(), 128);
    const geom::Mesh duplo = studded(QColor(0x8A928D), 12.0, 40.0);
    EXPECT_EQ(import::look::studsOf(duplo, kPlate, hdrender::heightsOf(duplo, kPlate, 32)).size(), 64);
}

// At the 8 px a stud of a zoomed-out map: the importer's thin line fades there.
TEST(HdStuds, TheOutlinesShowOnAZoomedOutMapOnLightAndDarkPlates) {
    for (const QColor color : { QColor(0xF4F4F4), QColor(0x8A928D), QColor(0x00852B), QColor(0xB40000), QColor(0x1B2A34) }) {
        const geom::Mesh m = studded(color);
        const QImage plain = flat(m, kPlate);
        const QImage ringed = import::look::outlineStuds(plain, import::look::studsOf(m, kPlate, hdrender::heightsOf(m, kPlate, 32)), kPlate);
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

// Half of a stud under an awning: the ring stops where the awning starts.
TEST(HdStuds, ARingStaysUnderWhatCoversIt) {
    const QImage plain = picture(64, 64, { { QRect(0, 0, 64, 64), kRed } });
    const QRectF canvas(-1, -1, 2, 2);
    hdrender::HeightMap heights;
    heights.width = heights.height = 64;
    heights.pxPerStud = 32;
    heights.top.assign(64 * 64, 4.0F);
    for (size_t i = 0; i < heights.top.size(); ++i)
        if (i % 64 >= 32) heights.top[i] = 30.0F;
    const QList<import::look::Stud> studs{ { QPointF(0, 0), 6.0, 4.0 } };
    const QImage ringed = import::look::outlineStuds(plain, studs, canvas, &heights);
    const int rim = qRound(6.0 / 20.0 * 32);
    EXPECT_NE(ringed.pixelColor(32 - rim, 32), kRed);
    EXPECT_EQ(ringed.pixelColor(32 + rim, 32), kRed);
    EXPECT_NE(import::look::outlineStuds(plain, studs, canvas).pixelColor(32 + rim, 32), kRed);
    // The awning's outline over the stud's middle doesn't change the ring's color.
    const QImage lined = picture(64, 64, { { QRect(0, 0, 64, 64), kRed }, { QRect(31, 0, 2, 64), Qt::black } });
    EXPECT_EQ(import::look::outlineStuds(lined, studs, canvas, &heights).pixelColor(32 - rim, 32), ringed.pixelColor(32 - rim, 32));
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

// A set from a model of it: one wagon by itself, without its driver, turned
// and moved into place, credited to whoever built the model.
TEST_F(HdRender, DrawsASetFromAModelOfIt) {
    write(ldraw(QStringLiteral("parts/tile.dat")), "0 Tile\r\n" + quad(16, -10, -10, 10, 10));
    write(path(QStringLiteral("models/9-1.mpd")),
          "0 FILE 9 - main.ldr\r\n0 main\r\n0 Author: Somebody [sb]\r\n0 !LICENSE Licensed under CC BY 4.0 : see CAreadme.txt\r\n"
          "1 16 0 0 0 1 0 0 0 1 0 0 0 1 9 - house.ldr\r\n1 16 500 0 0 1 0 0 0 1 0 0 0 1 9 - wagon.ldr\r\n"
          "0 FILE 9 - house.ldr\r\n1 15 0 0 0 1 0 0 0 1 0 0 0 1 1.dat\r\n"
          "0 FILE 9 - wagon.ldr\r\n1 4 100 0 0 1 0 0 0 1 0 0 0 1 1.dat\r\n1 16 100 0 0 1 0 0 0 1 0 0 0 1 9 - driver.ldr\r\n"
          "0 FILE 9 - driver.ldr\r\n1 15 30 -40 -10 1 0 0 0 1 0 0 0 1 tile.dat\r\n");
    addPart(QStringLiteral("9-1.wagon"));
    const char* const kWagon = R"("9-1.wagon":{"model":"9-1.mpd","submodel":"9 - Wagon.ldr","without":["9 - driver.ldr"],"why":"w","x":-100})";
    const auto drawn = part(run(kWagon), QStringLiteral("9-1.wagon"));
    EXPECT_EQ(drawn.status, hdrender::Status::Rendered);
    EXPECT_TRUE(drawn.reasons.isEmpty()) << drawn.reasons.join(QLatin1Char(';')).toStdString();
    ASSERT_EQ(drawn.models.size(), 1);
    EXPECT_EQ(drawn.models[0].author, QStringLiteral("Somebody [sb]"));
    EXPECT_EQ(drawn.models[0].license, QStringLiteral("Licensed under CC BY 4.0 : see CAreadme.txt"));
    // The driver's place: LDraw's -z is down the picture.
    EXPECT_EQ(QImage(out(QStringLiteral("9-1.wagon.png"))).pixelColor(112, 48), kRed);
    run(R"("9-1.wagon":{"model":"9-1.mpd","submodel":"9 - wagon.ldr","why":"w","x":-100})");
    EXPECT_EQ(QImage(out(QStringLiteral("9-1.wagon.png"))).pixelColor(112, 48), kWhite);
    // A submodel that takes the color it is placed in.
    write(path(QStringLiteral("models/any.mpd")), "1 16 0 0 0 1 0 0 0 1 0 0 0 1 1.dat\r\n");
    run(R"("9-1.wagon":{"model":"any.mpd","color":4,"why":"w"})");
    EXPECT_EQ(QImage(out(QStringLiteral("9-1.wagon.png"))).pixelColor(100, 50), kRed);
    // The driver by himself, on another piece.
    run(R"("9-1.wagon":{"ldraw":"1.dat","color":4,"why":"w","add":[{"model":"9-1.mpd","submodel":"9 - driver.ldr","x":-60}]})");
    EXPECT_EQ(QImage(out(QStringLiteral("9-1.wagon.png"))).pixelColor(16, 48), kWhite);

    // The same out of the whole model, by the line that places him.
    run(R"("9-1.wagon":{"ldraw":"1.dat","color":4,"why":"w","add":[{"model":"9-1.mpd","only":["9 - driver.ldr#1"],"x":-660}]})");
    EXPECT_EQ(QImage(out(QStringLiteral("9-1.wagon.png"))).pixelColor(16, 48), kWhite);

    // A roof three bricks up keeps its color, and throws a shadow.
    write(ldraw(QStringLiteral("parts/roof.dat")), "0 Roof\r\n" + quad(16, -20, -20, 20, 20));
    write(path(QStringLiteral("models/tall.mpd")), "1 4 0 0 0 1 0 0 0 1 0 0 0 1 1.dat\r\n1 4 20 -72 0 1 0 0 0 1 0 0 0 1 roof.dat\r\n");
    EXPECT_TRUE(part(run(R"("9-1.wagon":{"model":"tall.mpd","why":"w"})"), QStringLiteral("9-1.wagon")).reasons.isEmpty());
    const QImage tall(out(QStringLiteral("9-1.wagon.png")));
    EXPECT_EQ(tall.pixelColor(96, 32), kRed);
    EXPECT_EQ(tall.pixelColor(40, 50), kRed);
    EXPECT_LT(tall.pixelColor(62, 32).lightness(), kRed.lightness() - 10);

    const auto failure = [&](const QByteArray& o) { return part(run(o), QStringLiteral("9-1.wagon")).reasons.join(QLatin1Char(';')); };
    EXPECT_TRUE(failure(R"("9-1.wagon":{"model":"9-1.mpd","submodel":"none.ldr","why":"w"})").contains(QStringLiteral("no \"none.ldr\"")));
    EXPECT_TRUE(failure(R"("9-1.wagon":{"model":"9-1.mpd","without":["none.ldr"],"why":"w"})").contains(QStringLiteral("no \"none.ldr\"")));
    EXPECT_TRUE(failure(R"("9-1.wagon":{"model":"../ldraw/parts/1.dat","why":"w"})").contains(QStringLiteral("not in the models folder")));
    // Lines from a part written out in the model are drawn, not missed, and an
    // empty primitive is no missing part.
    write(ldraw(QStringLiteral("p/empty.dat")), "0 Empty\r\n");
    write(ldraw(QStringLiteral("p/line.dat")), "0 Line\r\n2 24 -20 0 0 20 0 0\r\n");
    write(path(QStringLiteral("models/9-1.mpd")), "1 4 0 0 0 1 0 0 0 1 0 0 0 1 1.dat\r\n1 4 0 -1 0 1 0 0 0 1 0 0 0 1 line.dat\r\n1 4 0 0 0 1 0 0 0 1 0 0 0 1 empty.dat\r\n");
    EXPECT_TRUE(failure(R"("9-1.wagon":{"model":"9-1.mpd","why":"w"})").isEmpty());
    EXPECT_LT(QImage(out(QStringLiteral("9-1.wagon.png"))).pixelColor(64, 32).lightness(), kRed.lightness());
    // A part LDraw doesn't have would leave a hole.
    write(path(QStringLiteral("models/9-1.mpd")), "1 4 0 0 0 1 0 0 0 1 0 0 0 1 1.dat\r\n1 4 0 0 0 1 0 0 0 1 0 0 0 1 none.dat\r\n");
    const auto broken = part(run(R"("9-1.wagon":{"model":"9-1.mpd","why":"w"})"), QStringLiteral("9-1.wagon"));
    EXPECT_EQ(broken.status, hdrender::Status::Failed);
    EXPECT_TRUE(broken.reasons.value(0).contains(QStringLiteral("none.dat")));
}

// A part from its maker's STL files, with its real gaps where the old picture
// is filled: still in the same box, on its connections and with nothing out.
TEST_F(HdRender, DrawsAPartFromStlFiles) {
    const char* const kPart = R"("1.4":{"stl":"kit/track.stl","color":4,"why":"w","detail":"gaps",
        "add":[{"stl":"kit/lever.stl","color":15,"x":-30,"z":10,"height":-20}]})";
    EXPECT_TRUE(part(run(kPart), QStringLiteral("1.4")).reasons.value(0).contains(QStringLiteral("--stl")));

    // Two rails of 4 studs with two ties, in the red part's 4 x 2 studs; the
    // lever is the white corner.
    const auto track = [&](float out) {
        write(path(QStringLiteral("stl/kit/track.stl")),
              stlOf({ { 0, 0, 0, 32, 3, 3 }, { 0, 13, 0, 32, 16 + out, 3 }, { 0, 0, 0, 6, 16, 3 }, { 26, 0, 0, 32, 16, 3 } }));
    };
    track(0);
    write(path(QStringLiteral("stl/kit/lever.stl")), stlOf({ { 0, 0, 0, 8, 8, 2 } }));
    const auto p = part(run(kPart), QStringLiteral("1.4"));
    EXPECT_EQ(p.status, hdrender::Status::Rendered);
    EXPECT_TRUE(p.reasons.isEmpty()) << p.reasons.join(QLatin1Char(';')).toStdString();
    EXPECT_FALSE(p.mask.ok());
    EXPECT_EQ(p.stl, QStringList({ QStringLiteral("kit/track.stl"), QStringLiteral("kit/lever.stl") }));
    const QImage png(out(QStringLiteral("1.4.png")));
    EXPECT_EQ(png.size(), QSize(128, 64));
    EXPECT_EQ(png.pixelColor(64, 32).alpha(), 0);
    EXPECT_EQ(png.pixelColor(114, 32), kRed);
    EXPECT_EQ(png.pixelColor(16, 16), kWhite);

    // Without the flag the gaps fail it, and with it a wrong box still does.
    EXPECT_FALSE(part(run(QByteArray(kPart).replace(R"(,"detail":"gaps")", "")), QStringLiteral("1.4")).reasons.isEmpty());
    write(path(QStringLiteral("stl/kit/track.stl")), stlOf({ { 0, 0, 0, 24, 16, 3 } }));
    EXPECT_TRUE(part(run(kPart), QStringLiteral("1.4")).reasons.value(0).startsWith(QStringLiteral("shape")));
    write(path(QStringLiteral("stl/kit/track.stl")), "nothing");
    EXPECT_EQ(part(run(kPart), QStringLiteral("1.4")).status, hdrender::Status::Failed);
}

TEST_F(HdRender, DrawsAPartFromOurOwnSvg) {
#ifndef BLD_HD_SVG
    GTEST_SKIP() << "built without Qt SVG";
#else
    addPart(QStringLiteral("table.oak"));
    write(path(QStringLiteral("svg/Track/table.oak.svg")),
          "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 4 2\"><rect width=\"4\" height=\"2\" fill=\"#b40000\"/><rect width=\"1\" height=\"1\" fill=\"#ffffff\"/></svg>");
    const auto r = run();
    const auto p = part(r, QStringLiteral("table.oak"));
    EXPECT_EQ(p.status, hdrender::Status::Rendered);
    EXPECT_TRUE(p.svg);
    EXPECT_TRUE(p.reasons.isEmpty()) << p.reasons.join(QLatin1Char(';')).toStdString();
    EXPECT_EQ(QImage(out(QStringLiteral("table.oak.png"))).pixelColor(100, 50), kRed);
    EXPECT_FALSE(part(r, QStringLiteral("1.4")).svg);
#endif
}

// A folder whose pictures stay as they are is left out whole, with one reason.
TEST_F(HdRender, LeavesAFolderOut) {
    write(path(QStringLiteral("lib/Logo/club.xml")), partXml());
    ASSERT_TRUE(import::writeGif(picture(32, 16, { { QRect(0, 0, 32, 16), kRed } }), path(QStringLiteral("lib/Logo/club.gif"))));
    hdrender::Options o;
    o.library = path(QStringLiteral("lib"));
    o.ldraw = path(QStringLiteral("ldraw"));
    o.out = path(QStringLiteral("out"));
    o.overrides = path(QStringLiteral("overrides.json"));
    write(o.overrides, R"({"folders":{"Logo":{"skip":"club logos keep their own pictures"}},"parts":{}})");
    const auto r = hdrender::run(o);
    ASSERT_TRUE(r.error.isEmpty()) << r.error.toStdString();
    EXPECT_EQ(r.parts.size(), 1);
    EXPECT_EQ(r.skippedFolders.value(QStringLiteral("Logo")), QStringLiteral("club logos keep their own pictures"));
    EXPECT_FALSE(QFileInfo::exists(path(QStringLiteral("out/Logo"))));
    EXPECT_TRUE(read(path(QStringLiteral("out/review/index.html"))).contains("club logos keep their own pictures"));
}

// A track LEGO never made, from the ends of one it did.
TEST_F(HdRender, JoinsCutPieces) {
    // 1.dat is white in its left corner: its right half twice is all red.
    run(R"("1.4":{"why":"w","cut":[[0,0,180]],"add":[{"ldraw":"1.dat","angle":180,"cut":[[0,0,0]]}]})");
    const QImage png(out(QStringLiteral("1.4.png")));
    EXPECT_EQ(png.pixelColor(10, 10), kRed);
    EXPECT_EQ(png.pixelColor(100, 50), kRed);
    run(R"("1.4":{"why":"w","cut":[[0,0,180]]})");
    EXPECT_EQ(QImage(out(QStringLiteral("1.4.png"))).pixelColor(32, 32).alpha(), 0);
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
