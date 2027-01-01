#pragma once

// bld-hd-render: sharp pictures for the old part libraries.
//
// BlueBrick's part pictures are .gif files at 8 px a stud. For a part that
// LDraw has, this draws a .png at 32 px a stud with the renderer Tools >
// Import uses, on a canvas of exactly 4 times the .gif's width and height,
// so the part's size, center, connections and <hull> stay the same. The part
// library shows the .png when the part's XML has <PixelsPerStud>
// (PartsLibrary::scanFile); vanilla BlueBrick ignores both.
//
// A part LDraw doesn't have is drawn from its maker's STL files (HdStl.h) or
// from a drawing of our own, an .svg (HdSvg.h). A whole set is drawn from an
// LDraw model of it (HdModel.h).
//
// The library read is never changed: everything is written to another folder.

#include "HdModel.h"
#include "HdRelief.h"
#include "geom/Mesh.h"
#include "parts/PartsLibrary.h"

#include <QByteArray>
#include <QHash>
#include <QImage>
#include <QJsonObject>
#include <QMap>
#include <QPointF>
#include <QRectF>
#include <QString>
#include <QStringList>
#include <QVector>

#include <array>
#include <optional>
#include <utility>

namespace bld::hdrender {

inline constexpr int kGifPxPerStud = 8;
inline constexpr int kHdPxPerStud = 32;
inline constexpr int kScale = kHdPxPerStud / kGifPxPerStud;

// ----- Placement --------------------------------------------------------------

// Where an LDraw part goes on a part's picture, as BlueBrick writes the part
// to an LDraw file (saveOneBrickInLDRAW): turned by `angle` degrees, moved by
// `offset` (LDraw x and z, in LDU) from the picture's center, at `height`
// (LDraw y, down is positive).
struct Placement {
    double angle = 0.0;
    QPointF offset;
    double height = 0.0;
    // Where a piece at `piece` of a part goes when the part is placed here.
    Placement of(const Placement& piece) const;
};

// The placement the part's own <LDraw> block gives, for the part turned by
// `orientation` degrees with its center at `centerStuds` of the picture (x
// right, y down, from the picture's center).
Placement placementFor(const parts::PartMetadata& meta, double orientation = 0.0, QPointF centerStuds = {});

// Adds an LDraw part's mesh (raw LDraw coordinates, as LDrawMeshLoader gives
// it) to `out`, which is in the rasterizer's frame: x right, z down the
// picture, y up, with the picture's center at the origin.
void place(const geom::Mesh& part, const Placement& at, geom::Mesh& out);

// Cuts away what lies past the line through `point` (studs) across the
// direction `angle` (degrees, clockwise on the picture). A sleeper is laid
// across the joint of two rails; each rail's picture shows its own half.
void cutPast(geom::Mesh& mesh, QPointF point, double angle);

// The canvas for a .gif of this size, in studs around the picture's center.
QRectF canvasFor(QSize gifSize);

// ----- The part's XML -----------------------------------------------------------

// `xml` with one line, <PixelsPerStud>32</PixelsPerStud>, added after the
// part's description; every other byte stays. Empty, with the reason in
// *error, when there is no place for it or it has one already.
QByteArray withPixelsPerStud(const QByteArray& xml, QString* error = nullptr);

// ----- Overrides ----------------------------------------------------------------

// What the overrides file says about one part ("2889.7"). See
// scripts/hd-parts/README.md for the file.
struct Override {
    // Another part on this one: a tile in a road plate's recess, a switch's
    // lever. Placed in the main part's own LDraw coordinates, in its color
    // unless it has one.
    // A track LEGO never made can be put together from pieces of ones it did:
    // what lies past a cut is left out.
    struct Cut {
        QPointF point;       // studs from the picture's center, x right, y down
        double angle = 0.0;  // of "past", as in cutPast()
    };
    struct Piece {
        QString ldraw;
        QString stl;               // instead of `ldraw`: a file in the STL folder
        std::optional<int> color;
        std::optional<int> rails;  // of an STL: the color of its railheads
        double roll = 0.0;         // of an STL: degrees, as in StlLook
        double tilt = 0.0;
        QVector<Cut> cuts;
        Placement at;
        QString model;             // instead of `ldraw`: a file in the models folder
        QString submodel;          // of a model: draw only this one
        QStringList without;       // of a model: submodels and parts to leave out
        QStringList only;          // of a model: leave out everything else
    };
    QString ldraw;                    // the LDraw file to draw instead of <part>.dat
    QString stl;                      // the STL file to draw instead; with `rails`, `roll` and `tilt` as in Piece
    QString model;                    // the set's model to draw instead; with `submodel`, `without` and `only` as in Piece
    QString submodel;
    QStringList without, only;
    std::optional<int> rails;
    double roll = 0.0;
    double tilt = 0.0;
    QVector<Cut> cuts;
    std::optional<int> color;         // LDraw color code instead of the one in the name
    std::optional<Placement> place;   // instead of the <LDraw> block's
    std::optional<QString> sleeper;   // instead of <SleeperID>; "" for none
    QVector<Piece> add;
    std::optional<Relief::Kind> heights;  // instead of what the mesh says; needs `why`
    QString skip;                     // not drawn, and why
    QString why;                      // how the match was confirmed
    // Drawn with more detail than the old picture, and what: only the outer box,
    // the connections and that nothing sticks out are compared, not every gap.
    QString detail;
    QString look;                     // what looked wrong to whoever compared the pictures
};
struct Overrides : QHash<QString, Override> {  // by lower-case part key
    QHash<QString, QString> skippedFolders;    // by lower-case name, and why
};

// Reads the overrides; nothing, with the reason in *error, when the file
// isn't valid (an unknown field is an error: a typo must not go unnoticed).
std::optional<Overrides> readOverrides(const QByteArray& json, QString* error = nullptr);

// ----- Colors -------------------------------------------------------------------

// LEGO retired its Grey and Dark Grey (LDraw 7 and 8), which have a green
// tint, for Medium and Dark Stone Grey (71 and 72). The old pictures are in
// those neutral grays, whatever the part's name says, so the new ones are too,
// in prints and on sleepers as well.
inline constexpr std::array<std::pair<int, int>, 2> kCurrentGrays{ { { 7, 71 }, { 8, 72 } } };

// ----- Checks -------------------------------------------------------------------

inline constexpr double kMinIou = 0.95;
inline constexpr double kMaxBoxOffPx = 1.0;       // .gif pixels
inline constexpr double kMaxCentroidOffPx = 0.5;  // .gif pixels
inline constexpr double kMaxConnectionOffStuds = 0.25;
// Old pictures use older, brighter shades of LDraw's colors and new ones the
// official ones, so a color may differ in shade but not in kind: its hue (in
// degrees of Lab), its lightness, and whether it is a gray.
inline constexpr double kMaxHueOff = 45.0;
inline constexpr double kMaxLightnessOff = 40.0;
// Pixels of the .gif, joined, that are see-through on the HD picture and solid
// on the old one, away from its edges. A stud's hole is 16.
inline constexpr int kMaxSeeThroughPx = 8;
// How much better the new picture may match the old one turned or mirrored
// than as it is. Symmetric parts match (almost) equally well both ways.
inline constexpr double kMaxTurnedGain = 0.02;

struct MaskCheck {
    double iou = 0.0;
    double boxOffPx = 0.0;       // the edge that is off the most
    double centroidOffPx = 0.0;
    bool ok() const { return iou >= kMinIou && boxOffPx <= kMaxBoxOffPx && centroidOffPx <= kMaxCentroidOffPx; }
};
// The shape of the HD picture, brought down to the .gif's pixels, against the
// .gif's.
MaskCheck compareMasks(const QImage& hd, const QImage& gif);

// How much of the HD picture lies on the .gif's shape, give or take one of its
// pixels: 1 when nothing sticks out.
double shareInside(const QImage& hd, const QImage& gif);

// From a point (studs, from the picture's center) to the picture's nearest
// opaque pixel, in studs; a big number for an empty picture.
double distanceToOpaque(const QImage& picture, double pxPerStud, QPointF studs);

// The biggest hole in the HD picture where the .gif is solid, in .gif pixels.
int seeThroughPixels(const QImage& hd, const QImage& gif);

// Each flat color covering a tenth of the HD picture or more, against what
// the .gif mostly has in the same place: those of another kind.
QStringList wrongColors(const QImage& hd, const QImage& gif);

// The CIE76 color difference between the two pictures' mean colors, over the
// pixels both have. For information: LDraw's own colors differ from the old ones.
double meanColorDifference(const QImage& hd, const QImage& gif);

// Whether the new picture looks like the old one, or more like it turned or
// mirrored: the correlation of the two (1 = the same), and the best of the
// other ways round. It compares hue, shape and where the lines are, not how
// light things are: old pictures have light outlines where new ones have dark.
struct OrientationCheck {
    double asIs = 0.0;
    double turned = 0.0;
    QString turnedHow;  // "180 degrees", "mirrored left to right", ...
    bool ok() const { return turned <= asIs + kMaxTurnedGain; }
};
OrientationCheck compareOrientation(const QImage& hd, const QImage& gif);

// ----- The run ------------------------------------------------------------------

enum class Status { Rendered, Skipped, Failed };

struct ConnectionResult {
    QPointF position;
    double angle = 0.0;
    double offStuds = 0.0;     // to the HD picture's nearest opaque pixel
    double gifOffStuds = 0.0;  // to the .gif's
    bool ok() const { return offStuds <= kMaxConnectionOffStuds; }
};

struct PartResult {
    QString key;     // file name without its extension
    QString folder;  // relative to the library
    QString name;    // the part's English description
    Status status = Status::Skipped;
    QStringList reasons;  // why it was skipped, or what failed
    QString ldrawFile;
    QString ldrawTitle;
    QStringList stl;  // the STL files it is drawn from
    QVector<ModelCredit> models;  // the models it is drawn from
    bool svg = false;  // drawn from our own .svg
    QString why;     // the override's
    QString detail;  // the override's
    QString look;    // the override's
    QSize gifSize;
    qint64 pngBytes = 0;
    bool checked = false;
    MaskCheck mask;
    double inside = 0.0;
    int seeThrough = 0;
    double deltaE = 0.0;
    OrientationCheck orientation;
    QVector<ConnectionResult> connections;
    Relief relief;
    Uphill gifArrows = Uphill::None;  // the old picture's, on a ramp
};

struct Options {
    QString library;
    QString ldraw;
    QString stl;        // the folder with the overrides' STL files, or empty
    QString models;     // the folder with the overrides' models of sets, or empty
    QString svg;        // the folder with <folder>/<key>.svg drawings, or empty
    QString overrides;  // a file, or empty
    QString out;
    QStringList folders;  // of the library; empty for all
    QStringList parts;    // keys; empty for all
    bool check = false;
};

struct Report {
    QString error;  // nothing was done
    QString ldrawVersion;
    QVector<PartResult> parts;
    QMap<QString, QString> skippedFolders;  // left out whole, and why
    int count(Status status) const;
    QJsonObject toJson() const;
};

// Draws the parts and writes <out>/<folder>/<key>.png and .xml,
// <out>/report.json and <out>/review/index.html.
Report run(const Options& options);

// The contact sheet: old and new pictures side by side, in one file.
QByteArray contactSheet(const Report& report, const QString& library, const QString& out);

}  // namespace bld::hdrender
