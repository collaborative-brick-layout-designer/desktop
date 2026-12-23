#include "geom/Mesh.h"
#include "import/mesh/MeshRasterize.h"

#include <gtest/gtest.h>

#include <QColor>
#include <QImage>
#include <QMargins>

#include <limits>

using namespace bld;

TEST(MeshRasterize, EmptyMeshReturnsNullImage) {
    geom::Mesh m;
    const auto r = import::rasterizeMeshTopDown(m);
    EXPECT_TRUE(r.image.isNull());
}

// A model far beyond any layout, or with numbers that aren't numbers, has
// no picture (and nothing overflows on the way: the sanitizer job runs this).
TEST(MeshRasterize, AModelFarBeyondAnyLayoutHasNoPicture) {
    const double nan = std::numeric_limits<double>::quiet_NaN();
    for (const geom::Vec3 far : { geom::Vec3{ 1e70, 0, 0 }, geom::Vec3{ 0, 0, -3e7 }, geom::Vec3{ 0, 1e40, 0 }, geom::Vec3{ nan, 0, 0 },
                                  geom::Vec3{ std::numeric_limits<double>::infinity(), 0, 0 } }) {
        geom::Mesh m;
        geom::Triangle t;
        t.v[0] = { 0, 0, 0 };
        t.v[1] = { 20, 0, 0 };
        t.v[2] = far;
        t.color = QColor::fromRgb(255, 0, 0);
        m.tris.push_back(t);
        const auto r = import::rasterizeMeshTopDown(m);
        EXPECT_TRUE(r.image.isNull());
    }
    // An outline far away is left out; the model still draws.
    geom::Mesh m;
    geom::Triangle t;
    t.v[0] = { 0, 0, 0 };
    t.v[1] = { 20, 0, 0 };
    t.v[2] = { 0, 0, 20 };
    t.color = QColor::fromRgb(255, 0, 0);
    m.tris.push_back(t);
    geom::Edge e;
    e.v[0] = { 0, 0, 0 };
    e.v[1] = { 1e70, 0, 0 };
    e.color = QColor::fromRgb(0, 0, 0);
    m.edges.push_back(e);
    import::RasterizeOptions opt;
    opt.wireframe = true;
    EXPECT_FALSE(import::rasterizeMeshTopDown(m, opt).image.isNull());
}

// Big faces piled on one spot, more than could be painted in a minute: no
// picture. A few of them draw as ever.
TEST(MeshRasterize, FacesPiledUpWithoutEndHaveNoPicture) {
    const auto pile = [](int faces) {
        geom::Triangle t;
        t.v[0] = { 0, 0, 0 };
        t.v[1] = { 2000, 0, 0 };
        t.v[2] = { 0, 0, 2000 };  // 100 x 100 studs
        t.color = QColor::fromRgb(255, 0, 0);
        geom::Mesh m;
        m.tris.assign(static_cast<size_t>(faces), t);
        import::RasterizeOptions opt;
        opt.pxPerStud = 32;
        return import::rasterizeMeshTopDown(m, opt);
    };
    const auto few = pile(3);
    EXPECT_FALSE(few.image.isNull());
    EXPECT_FALSE(few.coarser);
    EXPECT_TRUE(pile(2000).image.isNull());
}

// In between it is drawn less finely, at the same size, and says so.
TEST(MeshRasterize, AHighPileIsDrawnLessFinely) {
    geom::Triangle t;
    t.v[0] = { 0, 0, 0 };
    t.v[1] = { 400, 0, 0 };
    t.v[2] = { 0, 0, 400 };  // 20 x 20 studs
    t.color = QColor::fromRgb(255, 0, 0);
    import::RasterizeOptions opt;
    opt.pxPerStud = 32;
    opt.marginPx = 0;
    geom::Mesh m;
    m.tris.assign(3, t);
    EXPECT_FALSE(import::rasterizeMeshTopDown(m, opt).coarser);
    opt.maxPainted = 3.0 * 641 * 641 * 5;  // room for them at 2 x 2 samples a pixel, not 3 x 3
    const auto pile = import::rasterizeMeshTopDown(m, opt);
    EXPECT_TRUE(pile.coarser);
    EXPECT_EQ(pile.image.size(), QSize(640, 640));
    EXPECT_EQ(pile.image.pixelColor(100, 100), QColor(255, 0, 0));
}

TEST(MeshRasterize, SingleTriangleProducesColoredPixels) {
    geom::Mesh m;
    geom::Triangle t;
    // 1-stud (20 LDU) right triangle in the xz plane.
    t.v[0] = { 0,  0,  0 };
    t.v[1] = { 20, 0, 0 };
    t.v[2] = { 0,  0, 20 };
    t.color = QColor::fromRgb(255, 0, 0);
    m.tris.push_back(t);

    const auto r = import::rasterizeMeshTopDown(m);
    ASSERT_FALSE(r.image.isNull());
    EXPECT_EQ(r.meshBoundsXZ.width(),  1.0);
    EXPECT_EQ(r.meshBoundsXZ.height(), 1.0);

    // At default 8 px/stud + 2 px margin → ~12×12 image. Sample
    // somewhere clearly inside the triangle (a couple of px right /
    // down of the top-left corner) and verify it's red-ish.
    QImage img = r.image.convertToFormat(QImage::Format_ARGB32);
    const QColor px = img.pixelColor(3, 3);
    EXPECT_GT(px.red(), 200);
    EXPECT_LT(px.green(), 50);
    EXPECT_LT(px.blue(), 50);
    EXPECT_GT(px.alpha(), 200);
}

TEST(MeshRasterize, HigherYTrianglePaintsOver) {
    geom::Mesh m;
    geom::Triangle low, hi;
    // Two overlapping squares (split into 2 tris each); low one is
    // green at Y=0, high one is blue at Y=10. Full overlap so every
    // pixel of the visible result should be blue.
    low.color = QColor(0, 200, 0);
    hi.color  = QColor(0, 0, 200);
    low.v[0] = { 0,  0, 0 };
    low.v[1] = { 20, 0, 0 };
    low.v[2] = { 0,  0, 20 };
    hi.v[0] = { 0,  10, 0 };
    hi.v[1] = { 20, 10, 0 };
    hi.v[2] = { 0,  10, 20 };
    m.tris.push_back(low);
    m.tris.push_back(hi);

    const auto r = import::rasterizeMeshTopDown(m);
    ASSERT_FALSE(r.image.isNull());
    QImage img = r.image.convertToFormat(QImage::Format_ARGB32);
    const QColor px = img.pixelColor(3, 3);
    // Sort puts high-Y last → blue should win.
    EXPECT_LT(px.green(), 50);
    EXPECT_GT(px.blue(), 150);
}

namespace {

// A flat rectangle at height `y` (LDU, +Y up), split into two triangles.
void addRect(geom::Mesh& m, double x0, double z0, double x1, double z1, double y, QColor c) {
    geom::Triangle a, b;
    a.v[0] = { x0, y, z0 }; a.v[1] = { x1, y, z0 }; a.v[2] = { x1, y, z1 };
    b.v[0] = { x0, y, z0 }; b.v[1] = { x1, y, z1 }; b.v[2] = { x0, y, z1 };
    a.color = b.color = c;
    m.tris.push_back(a);
    m.tris.push_back(b);
}

}  // namespace

TEST(MeshRasterize, TheBottomLayersStudsStayOnTheGrid) {
    // Aaron: a 16 x 16 baseplate with a roof overhanging it by half a stud
    // on the left. The overhang adds a whole stud; the baseplate keeps its
    // studs on the grid.
    geom::Mesh m;
    addRect(m, 0, 0, 320, 320, 0, Qt::green);       // baseplate, studs 0..16
    addRect(m, -10, 40, 200, 200, 80, Qt::red);     // roof, half a stud past the left edge
    import::RasterizeOptions opt;
    opt.pxPerStud = 8;
    opt.marginPx = 0;
    opt.ssaa = 1;
    const auto r = import::rasterizeMeshTopDown(m, opt);
    ASSERT_FALSE(r.image.isNull());
    EXPECT_EQ(r.spriteStuds, QRectF(-1, 0, 17, 16));
    EXPECT_EQ(r.snapMargin, QMargins(1, 0, 0, 0));
    EXPECT_EQ(r.image.size(), QSize(17 * 8, 16 * 8));
    // The baseplate's left edge is pixel column 8 exactly: stud 1 of the sprite.
    const QImage img = r.image.convertToFormat(QImage::Format_ARGB32);
    EXPECT_EQ(img.pixelColor(7, 100).alpha(), 0);
    EXPECT_GT(img.pixelColor(8, 100).alpha(), 200);
    EXPECT_GT(img.pixelColor(4, 40).alpha(), 200) << "the roof's overhang is drawn";
}

TEST(MeshRasterize, WithoutAFlatWholeStudBottomTheBoundsAreCentred) {
    // A base 3.5 studs wide isn't on a stud lattice: the old rule, the
    // bounds padded to whole studs and centred.
    geom::Mesh m;
    addRect(m, 0, 0, 70, 40, 0, Qt::green);
    const auto r = import::rasterizeMeshTopDown(m);
    EXPECT_EQ(r.spriteStuds, QRectF(-0.25, 0, 4, 2));
    EXPECT_EQ(r.snapMargin, QMargins());
    EXPECT_FALSE(import::baseLattice(m));
}

TEST(MeshRasterize, LddsShortBricksStillFindTheirStuds) {
    // LDD shapes stop 0.1 mm short of the stud on each side; the base of a
    // 2 x 4 brick offset by half a stud still lands on a whole-stud lattice.
    geom::Mesh m;
    addRect(m, 10.25, 0.25, 89.75, 39.75, 0, Qt::red);
    addRect(m, 10.25, 0.25, 89.75, 39.75, 24, Qt::red);
    const auto base = import::baseLattice(m);
    ASSERT_TRUE(base);
    EXPECT_DOUBLE_EQ(base->left(), 0.5);
    EXPECT_DOUBLE_EQ(base->top(), 0.0);
    EXPECT_DOUBLE_EQ(base->width(), 4.0);
    EXPECT_DOUBLE_EQ(base->height(), 2.0);
    const auto r = import::rasterizeMeshTopDown(m);
    EXPECT_EQ(r.spriteStuds, QRectF(0.5, 0, 4, 2));
}

TEST(MeshRasterize, ASmallPartHangingBelowIsntTheBottomLayer) {
    // LEGO 70620's lowest piece is a small part turned 45° hanging below
    // the baseplates; the baseplates are still the layer that goes on the grid.
    geom::Mesh m;
    addRect(m, 0, 0, 640, 640, 0, Qt::green);  // 32 x 32 baseplate
    geom::Triangle t;                          // a small diamond 100 LDU below
    t.v[0] = { 100, -100, 80 };
    t.v[1] = { 120, -100, 100 };
    t.v[2] = { 100, -100, 120 };
    t.color = Qt::black;
    m.tris.push_back(t);
    const auto base = import::baseLattice(m);
    ASSERT_TRUE(base);
    EXPECT_EQ(*base, QRectF(0, 0, 32, 32));
}

TEST(MeshRasterize, SpecksJustBelowTheBaseDontWidenIt) {
    // A small flat piece 2 LDU above the baseplate's underside (inside the
    // band the bottom layer takes in), sticking out past its edge: the
    // baseplate alone sets the lattice.
    geom::Mesh m;
    addRect(m, 0, 0, 640, 640, 0, Qt::green);
    addRect(m, -15, 100, 5, 120, 2, Qt::black);
    const auto base = import::baseLattice(m);
    ASSERT_TRUE(base);
    EXPECT_EQ(*base, QRectF(0, 0, 32, 32));
}

TEST(MeshRasterize, SeeThroughPartsShowWhatIsBelow) {
    // Aaron: a Trans-Clear plate over a red brick shows the red through it,
    // tinted, instead of hiding it; where nothing is below, the sprite stays
    // see-through too.
    geom::Mesh m;
    addRect(m, 0, 0, 40, 40, 0, QColor(200, 0, 0));                  // red brick, 2 x 2
    addRect(m, 0, 0, 80, 40, 24, QColor(255, 255, 255, 128));         // Trans-Clear plate, 4 x 2
    addRect(m, 40, 0, 80, 40, 30, QColor(0, 0, 255, 64));            // Trans-Blue over its right half
    import::RasterizeOptions opt;
    opt.pxPerStud = 8;
    opt.marginPx = 0;
    opt.ssaa = 1;
    const auto r = import::rasterizeMeshTopDown(m, opt);
    const QImage img = r.image.convertToFormat(QImage::Format_ARGB32);
    const QColor overRed = img.pixelColor(8, 8);
    EXPECT_EQ(overRed.alpha(), 255);
    EXPECT_GT(overRed.red(), 200);  // red and white blended: pink
    EXPECT_GT(overRed.green(), 100);
    EXPECT_LT(overRed.green(), 160);
    // Over nothing: half see-through white, then blue on top of that.
    const QColor overNothing = img.pixelColor(24, 8);
    EXPECT_GT(overNothing.alpha(), 128);
    EXPECT_LT(overNothing.alpha(), 255);
    EXPECT_GT(overNothing.blue(), overNothing.red());
    // The see-through plate doesn't hide the red brick's edges either: the
    // depth buffer keeps the brick.
    EXPECT_EQ(r.spriteStuds.width(), 4);
}

TEST(MeshRasterize, OpaqueStillHidesWhatIsBelow) {
    geom::Mesh m;
    // The top one first: the depth buffer, not the order, decides.
    addRect(m, 0, 0, 40, 40, 24, QColor(0, 200, 0));
    addRect(m, 0, 0, 40, 40, 0, QColor(200, 0, 0));
    import::RasterizeOptions opt;
    opt.pxPerStud = 8;
    opt.marginPx = 0;
    opt.ssaa = 1;
    const QImage img = import::rasterizeMeshTopDown(m, opt).image.convertToFormat(QImage::Format_ARGB32);
    EXPECT_EQ(img.pixelColor(8, 8), QColor(0, 200, 0));
}

// Outlines (Aaron, on a big Studio import: "there are a lot of noisy
// lines"). Rendered as the importer does: 32 px/stud, supersampled 4x.
namespace {

import::RasterizeOptions outlinedOptions() {
    import::RasterizeOptions opt;
    opt.pxPerStud = 32;
    opt.marginPx = 0;
    opt.ssaa = 4;
    opt.wireframe = true;
    return opt;
}

void addEdge(geom::Mesh& m, geom::Vec3 a, geom::Vec3 b) {
    geom::Edge e;
    e.v[0] = a;
    e.v[1] = b;
    m.edges.push_back(e); // no color: the default dark outline
}

int lumaOf(QColor c) {
    return (c.red() * 299 + c.green() * 587 + c.blue() * 114) / 1000;
}

// The darkest pixel across a horizontal line near image row `y`, at column
// `x` (a 1 px line can land between two rows).
int darkestAcross(const QImage& img, int x, int y) {
    int dark = 255;
    for (int yy = y - 2; yy <= y + 2; ++yy) dark = std::min(dark, lumaOf(img.pixelColor(x, yy)));
    return dark;
}

QImage outlined(const geom::Mesh& m, bool wireframe = true) {
    import::RasterizeOptions opt = outlinedOptions();
    opt.wireframe = wireframe;
    return import::rasterizeMeshTopDown(m, opt).image.convertToFormat(QImage::Format_ARGB32);
}

const QColor kGround(200, 200, 200);
const QColor kBrick(250, 210, 0);

} // namespace

TEST(MeshRasterizeOutlines, AnEdgeUnderABrickIsHiddenAllTheWayAcross) {
    // A line on the ground runs 16 studs; a brick covers its middle six.
    // Both ends peek out, which used to draw the whole line across the
    // brick's top.
    geom::Mesh m;
    addRect(m, 0, 0, 320, 160, 0, kGround);
    addRect(m, 100, 40, 220, 120, 24, kBrick);
    addEdge(m, { 0, 0, 80 }, { 320, 0, 80 });
    const QImage img = outlined(m);
    // Stud 8 of 16 along, 4 down: the middle of the brick, on the line.
    EXPECT_GT(darkestAcross(img, 8 * 32, 4 * 32), lumaOf(kBrick) - 20) << "no line across the brick's top";
    EXPECT_LT(darkestAcross(img, 2 * 32, 4 * 32), lumaOf(kGround) - 60)
        << "the line still draws on the ground";
}

TEST(MeshRasterizeOutlines, AHalfCoveredEdgeDrawsOnlyWhereItIsSeen) {
    geom::Mesh m;
    addRect(m, 0, 0, 160, 160, 0, kGround);
    addRect(m, 80, 0, 160, 160, 24, kBrick); // covers the right half
    addEdge(m, { 0, 0, 80 }, { 160, 0, 80 });
    const QImage img = outlined(m);
    EXPECT_LT(darkestAcross(img, 1 * 32, 4 * 32), lumaOf(kGround) - 60) << "the open half";
    EXPECT_LT(darkestAcross(img, 3 * 32, 4 * 32), lumaOf(kGround) - 60);
    EXPECT_GT(darkestAcross(img, 5 * 32, 4 * 32), lumaOf(kBrick) - 20) << "the covered half";
    EXPECT_GT(darkestAcross(img, 7 * 32, 4 * 32), lumaOf(kBrick) - 20);
}

TEST(MeshRasterizeOutlines, AnEdgeUnderASeeThroughTileIsFaint) {
    geom::Mesh plain;
    addRect(plain, 0, 0, 160, 160, 0, kGround);
    addRect(plain, 0, 0, 160, 80, 8, QColor(255, 255, 255, 128)); // Trans-Clear tile over the top half
    geom::Mesh m = plain;
    addEdge(m, { 0, 0, 40 }, { 160, 0, 40 });   // under the tile
    addEdge(m, { 0, 0, 120 }, { 160, 0, 120 }); // in the open
    const QImage without = outlined(plain);
    const QImage img = outlined(m);
    const int open = darkestAcross(without, 64, 6 * 32) - darkestAcross(img, 64, 6 * 32);
    const int under = darkestAcross(without, 64, 2 * 32) - darkestAcross(img, 64, 2 * 32);
    EXPECT_GT(open, 60);
    EXPECT_LE(under, open * 6 / 10) << "the tile dims what is under it, outlines too";
}

TEST(MeshRasterizeOutlines, ABricksOwnTopEdgesStillDraw) {
    geom::Mesh m;
    addRect(m, 0, 0, 160, 160, 0, kGround);
    addRect(m, 40, 40, 120, 120, 24, kBrick);
    // The brick top's outline, and its bottom outline on the ground, which
    // lies under the same lines from above.
    for (const double y : { 24.0, 0.0 }) {
        addEdge(m, { 40, y, 40 }, { 120, y, 40 });
        addEdge(m, { 120, y, 40 }, { 120, y, 120 });
        addEdge(m, { 120, y, 120 }, { 40, y, 120 });
        addEdge(m, { 40, y, 120 }, { 40, y, 40 });
    }
    const QImage plain = outlined(m, false);
    const QImage img = outlined(m);
    // The brick's top edge at z = 2 studs, in the middle of its width.
    EXPECT_LT(darkestAcross(img, 4 * 32, 2 * 32), darkestAcross(plain, 4 * 32, 2 * 32) - 60);
    // Inside the brick top, away from its edges, nothing is drawn.
    EXPECT_EQ(img.pixelColor(4 * 32, 4 * 32), plain.pixelColor(4 * 32, 4 * 32));
}

TEST(MeshRasterize, AModelBiggerThanAnyLayoutGivesNoPicture) {
    // Two specks 2 million studs apart (a damaged or hostile file): no
    // picture, not terabytes of buffer.
    geom::Mesh m;
    geom::Triangle a, b;
    a.v[0] = { 0, 0, 0 };
    a.v[1] = { 20, 0, 0 };
    a.v[2] = { 0, 0, 20 };
    b = a;
    for (auto& v : b.v) v.x += 40'000'000;
    a.color = b.color = QColor(255, 0, 0);
    m.tris = { a, b };
    EXPECT_TRUE(import::rasterizeMeshTopDown(m).image.isNull());
    // A big real layout (300 x 300 studs at 32 px) still draws.
    import::RasterizeOptions opt;
    opt.pxPerStud = 32;
    opt.ssaa = 1;
    b = a;
    for (auto& v : b.v) { v.x += 6000; v.z += 6000; }
    m.tris = { a, b };
    EXPECT_FALSE(import::rasterizeMeshTopDown(m, opt).image.isNull());
}
