#include "LDDReader.h"

#include "LDDMatrix.h"

#include <QByteArray>
#include <QCoreApplication>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QTextStream>
#include <QXmlStreamReader>

#include <algorithm>
#include <cmath>
#include <iterator>
#include <vector>

#include "../zip/SafeZip.h"

namespace bld::import {

namespace {

// lupdate reads the context from Q_DECLARE_TR_FUNCTIONS; call Text::tr().
struct Text { Q_DECLARE_TR_FUNCTIONS(bld::import::LDDReader) };

// Pull the LXFML document out of an .lxf ZIP. LDD stores it at the
// archive root with the filename `LXFML` (no extension). Falls back to
// any `.lxfml` file on mismatch.
QByteArray extractLxfmlFromLxf(const QString& path, QString* err) {
    const auto zip = SafeZip::open(path);
    if (!zip) {
        if (err) *err = Text::tr("This isn't an LDD model, or the file is damaged.");
        return {};
    }
    const SafeZip::Entry* entry = zip->find(QStringLiteral("LXFML"), Qt::CaseInsensitive);
    if (!entry) {
        for (const auto& e : zip->entries())
            if (!e.isDir && e.name.endsWith(QStringLiteral(".lxfml"), Qt::CaseInsensitive)) { entry = &e; break; }
    }
    if (!entry) {
        if (err) *err = Text::tr("This LDD file has no model in it.");
        return {};
    }
    constexpr qint64 kMaxModelBytes = qint64(64) << 20;
    auto data = zip->read(*entry, kMaxModelBytes);
    if (!data) {
        if (err) *err = Text::tr("This isn't an LDD model, or the file is damaged.");
        return {};
    }
    return *data;
}

// Parse an LDD transformation string. The 12 values serialize as
// "a,b,c,d,e,f,g,h,i,tx,ty,tz" — despite looking like row-major
// "m00,m01,m02,...", LDD actually stores the rotation **column-major**:
// (a,d,g) is the first column, (b,e,h) the second, etc. (Confirmed
// against lu-toolbox importldd.py, which multiplies via n11/n21/n31
// — the first column.) We transpose into row-major here so every
// downstream consumer can treat LDrawPartRef::m the same as LDraw's.
// Returns a sentinel (ok=false) on parse failure.
struct LddTransform {
    Mat3 m{ 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    double tx = 0, ty = 0, tz = 0;
    bool ok = false;
};

// A number, or 0 when it isn't one ("nan" and "inf" aren't).
double number(QStringView s) {
    const double v = s.toDouble();
    return std::isfinite(v) ? v : 0.0;
}

LddTransform parseTransform(QStringView s) {
    LddTransform t;
    const auto parts = s.split(QLatin1Char(','));
    if (parts.size() < 12) return t;
    double col[9];
    for (int i = 0; i < 9; ++i) col[i] = number(parts[i]);
    // col is in (col0, col1, col2) layout; transpose to row-major.
    t.m = { col[0], col[3], col[6], col[1], col[4], col[7], col[2], col[5], col[8] };
    t.tx = number(parts[9]);
    t.ty = number(parts[10]);
    t.tz = number(parts[11]);
    t.ok = true;
    return t;
}

// `inner`, given in the frame `outer` puts it in.
LddTransform operator*(const LddTransform& outer, const LddTransform& inner) {
    const Mat3& m = outer.m;
    LddTransform t;
    t.m = mul(m, inner.m);
    t.tx = m[0] * inner.tx + m[1] * inner.ty + m[2] * inner.tz + outer.tx;
    t.ty = m[3] * inner.tx + m[4] * inner.ty + m[5] * inner.tz + outer.ty;
    t.tz = m[6] * inner.tx + m[7] * inner.ty + m[8] * inner.tz + outer.tz;
    t.ok = outer.ok && inner.ok;
    return t;
}

// `angle` degrees about (ax, ay, az), +Y when no axis is given, then a move.
LddTransform turned(double ax, double ay, double az, double angle, double x, double y, double z) {
    LddTransform t;
    t.m = axisAngle(ax, ay, az, angle * 3.14159265358979323846 / 180.0);
    t.tx = x;
    t.ty = y;
    t.tz = z;
    t.ok = true;
    return t;
}

// angle ax ay az tx ty tz: a Group or Part in a <Scene>, and some Bones.
LddTransform readTurn(const QXmlStreamAttributes& a) {
    const auto n = [&](const char* name) { return number(a.value(QLatin1String(name))); };
    return turned(n("ax"), a.hasAttribute(QLatin1String("ay")) ? n("ay") : 1.0, n("az"), n("angle"),
                  n("tx"), n("ty"), n("tz"));
}

// angle ax ay az x y z: a Model, Group or Brick in <Models>. It turns about
// its pivot point (rotPivX rotPivY rotPivZ), which stays where it was.
LddTransform readPivotTurn(const QXmlStreamAttributes& a) {
    const auto n = [&](const char* name) { return number(a.value(QLatin1String(name))); };
    const double px = n("rotPivX"), py = n("rotPivY"), pz = n("rotPivZ");
    return turned(n("ax"), n("ay"), n("az"), n("angle"), n("x") + px, n("y") + py, n("z") + pz)
         * turned(0, 1, 0, 0, -px, -py, -pz);
}

LddTransform readBone(const QXmlStreamAttributes& a) {
    if (a.hasAttribute(QLatin1String("transformation"))) return parseTransform(a.value(QLatin1String("transformation")));
    const bool turn = a.hasAttribute(QLatin1String("angle")) || a.hasAttribute(QLatin1String("tx"));
    return turn ? readTurn(a) : LddTransform{};
}

// Parts that got a new number, whatever version the file is in: LDD's bricks
// have no shape under the old one.
struct Renumbered { const char* was; const char* now; };
constexpr Renumbered kRenumbered[] = {
    { "46212", "2454" }, { "82610", "4034" }, { "30007", "4215" }, { "60700", "6015" },
    { "32239", "6588" }, { "71842", "22667" }, { "41070", "32008" }, { "64871", "32278" },
    { "45173", "42060" }, { "88513", "53451" }, { "61988", "53788" }, { "60677", "55676" },
    { "59577", "57558" }, { "86209", "60601" }, { "86210", "60603" }, { "63153", "61804" },
    { "63021", "62699" }, { "57722", "71986" }, { "89500", "85961" }, { "88701", "87777" },
    { "52035", "89536" }, { "47577", "93565" },
};
QString currentNumber(const QString& designID) {
    for (const Renumbered& r : kRenumbered)
        if (designID == QLatin1String(r.was)) return QString::fromLatin1(r.now);
    return designID;
}

// Version 3 knew some parts by other numbers, or drew them another way
// around, than LDD's bricks do now. Each such part is replaced by all of its
// rows: today's part, turned by `angle` about the axis and moved, in the old
// part's own frame.
enum Material { Own = 0, Hands = -1 };  // else the material itself
struct Version3Part {
    int  was;
    bool inAssembly;
    int  now;
    int  material;
    double ax, ay, az, angle, x, y, z;
};
constexpr Version3Part kVersion3Parts[] = {
    { 2377, false, 60032, Own, 0, 1, 0, 0, 0, 0, 0 },
    { 2920, false, 2920, Own, 0, 1, -1, 180, 0, 0, 0 },
    { 70358, false, 70358, 26, 0, 1, 0, 90, 0, 0, 0 },
    // 9V train track. A curve was two of today's, and a point had the curve
    // and the straight after it.
    { 2865, false, 74746, Own, 0, 1, 0, 0, 0, 0, 0 },
    { 2867, false, 74747, Own, 0, 1, 0, 0, 0, 0, 0 },
    { 2867, false, 74747, Own, 0, 1, 0, -22.5, 2.8021, 0, -13.2869 },
    { 75541, false, 75541, Own, 0, 1, 0, 0, 0, 0, 0 },
    { 75541, false, 74747, Own, 0, 1, 0, 180, 18.4, 0, -37.6 },
    { 75541, false, 74746, Own, 0, 1, 0, 0, 0, 0, -25.6 },
    { 75542, false, 75542, Own, 0, 1, 0, 0, 0, 0, 0 },
    { 75542, false, 74747, Own, 0, 1, 0, 22.5, -10.3041, 0, -25.0522 },
    { 75542, false, 74746, Own, 0, 1, 0, 0, 0, 0, -25.6 },
    // Assemblies: one part stood for the whole of it.
    { 3828, true, 3829, 21, 0, 1, 0, 0, 0, 0, 0 },  // steering wheel
    { 3828, true, 3828, 26, 1, 0, 0, 55, 0.4, 1.216, -0.23 },
    { 3819, true, 3814, Own, 0, 1, 0, 0, 0, 0, 0 },  // minifigure: torso, arms, hands
    { 3819, true, 3818, Own, 0, 0, 1, -10.5, -0.22, 0.91, 0 },
    { 3819, true, 3819, Own, 0, 0, 1, 10.5, 1.02, 0.91, 0 },
    { 3819, true, 3820, Hands, 0, 0, 1, -10, -0.478, 0.67, 0.683 },
    { 3819, true, 3820, Hands, 0, 0, 1, 10, 1.278, 0.67, 0.683 },
    { 3816, true, 3816, Own, 0, 1, 0, 0, 0, 0, 0 },  // legs and hips
    { 3816, true, 3815, Own, 0, 1, 0, 0, 0, 1.6, 0 },
    { 3816, true, 3817, Own, 0, 1, 0, 0, 0.8, 0, 0 },
    { 4106, true, 73092, 26, 0, 1, 0, 0, 0, 0, 0 },
    { 57878, true, 74784, 26, 0, 1, 0, 0, 0, 0, 0 },
    { 4593, true, 4592, 26, 0, 1, 0, 0, 0, 0, 0 },  // lever
    { 4593, true, 4593, 26, 0, 1, 0, 0, 0, 0.42, 0 },
};

// Version 4 with a brick set before `major`.`minor`: these parts' own zero
// was a stud further along X than it is now.
struct Version4Shift { const char* designID; int major, minor; };
constexpr Version4Shift kVersion4Shifts[] = {
    { "30363", 38, 0 }, { "30499", 38, 0 }, { "2460", 38, 3 }, { "3788", 39, 0 },
};

// Version 5 with a brick set up to and including `lastSet`: these parts' own
// zero moved since, along Y (up) and Z, and two of them lean about X now.
struct Version5Shift { const char* designID; int lastSet; double angle, y, z; };
constexpr Version5Shift kVersion5Shifts[] = {
    { "32059", 68, 0, 0, -0.4 }, { "30249", 68, 0, 0, -0.4 }, { "3896", 279, 0, 0.96, 0 },
    { "6088", 279, 0, 0.105, 0 }, { "6131", 279, 15, 0.367, 0.097 }, { "30105", 279, 0, -0.11, 0 },
    { "30114", 279, 0, 0.174, 0 }, { "30124", 279, 0, 0.1285, 0 }, { "30138", 279, 0, 0.204, 0 },
    { "30167", 279, 0, 0.239, 0 }, { "30172", 279, 9, 0.193, 0.05 }, { "30273", 279, 0, 0.96, 0 },
    { "30325", 279, 0, 0.263, 0 }, { "30408", 279, 0, 0.27, 0 }, { "40238", 279, 0, 0.17, 0 },
    { "71966", 279, 0, 0.128, 0 }, { "85945", 279, 0, 0.14, 0.002 }, { "87556", 279, 0, -0.054, 0 },
};

// Deeper groups than anyone builds: a damaged file.
constexpr std::size_t kMaxGroupDepth = 1000;

}  // namespace

LDrawReadResult readLDD(const QString& path) {
    LDrawReadResult out;
    out.lddAxes = true;

    // Decide whether the input is a .lxf ZIP or raw .lxfml XML.
    QByteArray xmlBytes;
    const QString lower = path.toLower();
    if (lower.endsWith(QStringLiteral(".lxf"))) {
        xmlBytes = extractLxfmlFromLxf(path, &out.error);
        if (xmlBytes.isEmpty()) return out;
    } else if (lower.endsWith(QStringLiteral(".lxfml"))) {
        QFile f(path);
        if (!f.open(QIODevice::ReadOnly)) {
            out.error = f.errorString();
            return out;
        }
        xmlBytes = f.readAll();
    } else {
        out.error = QStringLiteral("Not a .lxf or .lxfml file: %1").arg(path);
        return out;
    }

    QXmlStreamReader r(xmlBytes);
    // LXFML coordinate system: 1 LDD unit = 1.25 studs (= 0.4 mm
    // unit, with 1 stud = 8 mm; 8 / 6.4 = 1.25). LDU is 1 stud / 20,
    // so 1 LDD unit = 25 LDU. Verified empirically: at 20 the rendered
    // sprite measured 16 studs wide for a brick known to be 20 studs
    // (16/20 = 0.8 = 20/25, exactly the missing factor).
    constexpr double kLddToLdu = 25.0;

    const auto place = [&](const QString& number, int matId, const LddTransform& at) {
        if (!at.ok || number.isEmpty()) return;
        const QString designID = currentNumber(number);
        LDrawPartRef ref;
        ref.colorCode = matId > 0 ? matId : 1;  // default to light-gray
        // LDD ↔ LDraw 1:1 unit mapping; we kept LDD's native axes
        // (Y up, Z toward viewer). MeshRasterize projects (X,Z)
        // for the top-down sprite.
        ref.x = at.tx * kLddToLdu;
        ref.y = at.ty * kLddToLdu;
        ref.z = at.tz * kLddToLdu;
        std::copy(at.m.begin(), at.m.end(), std::begin(ref.m));
        // Part filename: try "<designID>.<matId>.dat" so the
        // existing LDraw → BlueBrick mapping strips the .dat and
        // leaves a `<designID>.<matId>` key that matches our
        // library's naming when available.
        ref.filename = matId > 0 ? QStringLiteral("%1.%2.dat").arg(designID).arg(matId)
                                 : designID + QStringLiteral(".dat");
        out.parts.push_back(ref);
    };

    // The file format's version, not LDD's own; 0 when the file has none.
    // Version 5 lists its parts in <Bricks>. Version 2 to 4 has them in
    // <Scene>/<Model>/<Group>, and version 2.1 has <Models> with groups in
    // groups; both place a part in its group.
    int version = 0;
    bool known = true;
    int brickSetMajor = 0, brickSetMinor = 0;
    bool unreadable = false;  // parts in a version we don't know
    bool inScene = false, inModels = false;
    std::vector<LddTransform> groups;  // the open Models and Groups, multiplied

    // Version 3: the other parts of assemblies, and the parts that came with
    // the one that stood for the whole ("assembly/designID").
    struct AssemblyPart { QString key, designID; int material; LddTransform at; };
    std::vector<AssemblyPart> assemblyParts;
    QSet<QString> brought;

    const auto placeScenePart = [&](const QXmlStreamAttributes& a) {
        // A flexible part is listed once for each point along it.
        if (a.value(QLatin1String("controlPoint")).toInt() > 0) return;
        const QString designID = a.value(QLatin1String("designID")).toString();
        const int material = a.value(QLatin1String("materialID")).toInt();
        LddTransform at = groups.back() * readTurn(a);
        if (version == 3) {
            const bool inAssembly = a.value(QLatin1String("assemblyID")).toInt() != 0;
            const QString assembly = QStringLiteral("%1/%2/").arg(a.value(QLatin1String("assemblyRefID")),
                                                                  a.value(QLatin1String("assemblyID")));
            bool replaced = false;
            for (const Version3Part& p : kVersion3Parts) {
                if (p.inAssembly != inAssembly || designID != QString::number(p.was)) continue;
                const int now = p.material == Own ? material : p.material == Hands ? (material == 1 ? 199 : 24) : p.material;
                place(QString::number(p.now), now, at * turned(p.ax, p.ay, p.az, p.angle, p.x, p.y, p.z));
                if (inAssembly) brought.insert(assembly + QString::number(p.now));
                replaced = true;
            }
            if (replaced) return;
            if (inAssembly) {
                assemblyParts.push_back({ assembly + designID, designID, material, at });
                return;
            }
        }
        if (version == 4 && brickSetMajor > 0) {
            for (const Version4Shift& s : kVersion4Shifts)
                if (designID == QLatin1String(s.designID)
                    && (brickSetMajor < s.major || (brickSetMajor == s.major && brickSetMinor < s.minor)))
                    at = at * turned(0, 1, 0, 0, -0.8, 0, 0);
        }
        place(designID, material, at);
    };

    while (!r.atEnd() && !r.hasError()) {
        const auto token = r.readNext();
        const auto name = r.name();
        if (token == QXmlStreamReader::EndElement) {
            if (name == QStringLiteral("Scene")) {
                inScene = false;
                // Kept where the file has them, but for those that came
                // with the part that stood for the whole.
                for (const AssemblyPart& p : assemblyParts)
                    if (!brought.contains(p.key)) place(p.designID, p.material, p.at);
                assemblyParts.clear();
            }
            else if (name == QStringLiteral("Models")) inModels = false;
            else if (groups.size() > 1 && (inScene || inModels)
                     && (name == QStringLiteral("Model") || name == QStringLiteral("Group"))) groups.pop_back();
            continue;
        }
        if (token != QXmlStreamReader::StartElement) continue;
        const auto attributes = r.attributes();
        if (name == QStringLiteral("LXFML")) {
            out.title = attributes.value(QStringLiteral("name")).toString();
            if (out.title.isEmpty()) out.title = QFileInfo(path).completeBaseName();
            const auto major = attributes.value(QStringLiteral("versionMajor"));
            version = (major.isEmpty() ? attributes.value(QStringLiteral("majorVersion")) : major).toInt();
            known = version == 0 || (version >= 2 && version <= 5);
            continue;
        }
        if (name == QStringLiteral("BrickSet")) {
            const auto set = attributes.value(QStringLiteral("version")).split(QLatin1Char('.'));
            brickSetMajor = set.value(0).toInt();
            brickSetMinor = set.value(1).toInt();
            continue;
        }
        if (name == QStringLiteral("Scene") || name == QStringLiteral("Models")) {
            inScene = known && name == QStringLiteral("Scene");
            inModels = known && name == QStringLiteral("Models");
            groups.assign(1, turned(0, 1, 0, 0, 0, 0, 0));
            continue;
        }
        if ((inScene || inModels) && (name == QStringLiteral("Model") || name == QStringLiteral("Group"))) {
            if (groups.size() > kMaxGroupDepth) {
                out.error = Text::tr("This isn't an LDD model, or the file is damaged.");
                return out;
            }
            groups.push_back(groups.back() * (inScene ? readTurn(attributes) : readPivotTurn(attributes)));
            continue;
        }
        if (inScene) {
            if (name == QStringLiteral("Part")) placeScenePart(attributes);
            continue;
        }
        if (inModels) {
            if (name != QStringLiteral("Brick")) continue;
            const QString designID = attributes.value(QStringLiteral("brickID")).toString();
            int material = attributes.value(QStringLiteral("materialID")).toInt();
            const LddTransform at = groups.back() * readPivotTurn(attributes);
            while (!r.atEnd()) {
                const auto inner = r.readNext();
                if (inner == QXmlStreamReader::EndElement && r.name() == QStringLiteral("Brick")) break;
                if (inner == QXmlStreamReader::StartElement && r.name() == QStringLiteral("SubBrick") && material == 0
                    && r.attributes().value(QStringLiteral("surfaceID")).toInt() == 0)
                    material = r.attributes().value(QStringLiteral("materialID")).toInt();
            }
            place(designID, material, at);
            continue;
        }
        if (!known && (name == QStringLiteral("Part") || name == QStringLiteral("Brick"))) unreadable = true;
        if (name == QStringLiteral("Brick")) {
            const QString designID = attributes.value(QStringLiteral("designID")).toString();
            // Each Part with its material and FIRST Bone transform — enough
            // for top-down sprites since LDD rarely multi-bones a simple brick.
            struct LddPart {
                QString designID;
                int matId = 0;
                LddTransform xform;
            };
            QList<LddPart> brickParts;
            while (!r.atEnd()) {
                const auto inner = r.readNext();
                if (inner == QXmlStreamReader::EndElement
                    && r.name() == QStringLiteral("Brick")) break;
                if (inner != QXmlStreamReader::StartElement) continue;
                if (r.name() == QStringLiteral("Part")) {
                    LddPart part;
                    part.designID = r.attributes().value(QStringLiteral("designID")).toString();
                    part.matId = r.attributes().value(QStringLiteral("materials")).toString()
                                     .split(QLatin1Char(',')).value(0).toInt();
                    brickParts << part;
                }
                if (r.name() == QStringLiteral("Bone")) {
                    if (brickParts.isEmpty()) brickParts << LddPart{};  // a Bone outside any Part
                    if (!brickParts.last().xform.ok)
                        brickParts.last().xform = readBone(r.attributes());
                }
            }
            for (LddPart& p : brickParts) {
                const QString number = currentNumber(p.designID.isEmpty() ? designID : p.designID);
                for (const Version5Shift& s : kVersion5Shifts)
                    if (brickSetMajor > 0 && number == QLatin1String(s.designID)
                        && (brickSetMajor < s.lastSet || (brickSetMajor == s.lastSet && brickSetMinor == 0)))
                        p.xform = p.xform * turned(1, 0, 0, s.angle, 0, s.y, s.z);
            }
            // An assembly (a minifigure's torso with its arms and hands, legs
            // with hips): LDD has no shape for the assembly's own designID,
            // only for its parts, so each part is placed on its own. A plain
            // brick keeps its own designID, its first part's material and the
            // first transform.
            const bool assembly = brickParts.size() > 1
                && std::all_of(brickParts.cbegin(), brickParts.cend(),
                               [](const LddPart& p) { return !p.designID.isEmpty(); });
            if (!assembly && !brickParts.isEmpty()) {
                LddPart single = brickParts.first();
                single.designID = designID;
                for (const LddPart& p : std::as_const(brickParts))
                    if (p.xform.ok) { single.xform = p.xform; break; }
                brickParts = { single };
            }
            for (const LddPart& part : std::as_const(brickParts)) place(part.designID, part.matId, part.xform);
        }
    }

    out.ok = !r.hasError();
    if (!out.ok) {
        out.error = Text::tr("This isn't an LDD model, or the file is damaged.");
    } else if (unreadable && out.parts.empty()) {
        out.ok = false;
        out.error = Text::tr("This model is in version %1 of LEGO Digital Designer's format, which can't be read here (versions 2 to 5 can). "
                             "If LEGO Digital Designer 4.3 opens it, save it again there and import that file.").arg(version);
    }
    return out;
}

}  // namespace bld::import
