// Tests for LDDReader. Exercises both `.lxfml` (raw XML) and `.lxf`
// (LXFML inside a ZIP) paths.

#include "import/ldd/LDDReader.h"

#include <gtest/gtest.h>

#include <QByteArray>
#include <QFile>
#include <QString>
#include <QTemporaryDir>

#include <cmath>

#include <private/qzipwriter_p.h>

using namespace bld;

namespace {

QString writeLxfml(QTemporaryDir& dir, const QString& name, const QByteArray& body) {
    const QString path = dir.filePath(name);
    QFile f(path);
    [&]{ ASSERT_TRUE(f.open(QIODevice::WriteOnly)); }();
    f.write(body);
    return path;
}

QString writeLxf(QTemporaryDir& dir, const QString& name, const QByteArray& lxfmlBody) {
    const QString path = dir.filePath(name);
    {
        QZipWriter zw(path);
        zw.setCompressionPolicy(QZipWriter::AlwaysCompress);
        // LDD stores the XML document at the archive root with the bare
        // filename "LXFML" (no extension).
        zw.addFile(QStringLiteral("LXFML"), lxfmlBody);
    }
    return path;
}

// Minimal valid LXFML carrying one brick + one bone transformation.
QByteArray makeMinimalLxfml(const QString& designID = "3001",
                            const QString& material = "4",
                            // Identity rotation, translation 40,0,0.
                            const QString& transformation =
                                "1,0,0,0,1,0,0,0,1,40,0,0") {
    return QString(R"xml(<?xml version="1.0" encoding="UTF-8"?>
<LXFML name="test model">
  <Bricks>
    <Brick designID="%1">
      <Part materials="%2">
        <Bone transformation="%3"/>
      </Part>
    </Brick>
  </Bricks>
</LXFML>
)xml").arg(designID, material, transformation).toUtf8();
}

}  // namespace

TEST(LDDReader, ParsesRawLxfml) {
    QTemporaryDir dir;
    const QString path = writeLxfml(dir, "model.lxfml", makeMinimalLxfml());
    auto r = import::readLDD(path);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.title, QStringLiteral("test model"));
    ASSERT_EQ(r.parts.size(), 1u);
    EXPECT_EQ(r.parts[0].colorCode, 4);
    EXPECT_EQ(r.parts[0].filename, QStringLiteral("3001.4.dat"));
}

TEST(LDDReader, ParsesLxfZip) {
    QTemporaryDir dir;
    const QString path = writeLxf(dir, "model.lxf", makeMinimalLxfml());
    auto r = import::readLDD(path);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.title, QStringLiteral("test model"));
    ASSERT_EQ(r.parts.size(), 1u);
}

TEST(LDDReader, MultipleBricks) {
    const QByteArray body = QByteArray(R"xml(<?xml version="1.0" encoding="UTF-8"?>
<LXFML name="multi">
  <Bricks>
    <Brick designID="3001">
      <Part materials="4"><Bone transformation="1,0,0,0,1,0,0,0,1,0,0,0"/></Part>
    </Brick>
    <Brick designID="3002">
      <Part materials="7"><Bone transformation="1,0,0,0,1,0,0,0,1,32,0,0"/></Part>
    </Brick>
    <Brick designID="3003">
      <Part materials="1"><Bone transformation="1,0,0,0,1,0,0,0,1,0,0,32"/></Part>
    </Brick>
  </Bricks>
</LXFML>
)xml");
    QTemporaryDir dir;
    const QString path = writeLxfml(dir, "multi.lxfml", body);
    auto r = import::readLDD(path);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    ASSERT_EQ(r.parts.size(), 3u);
    EXPECT_EQ(r.parts[0].filename, QStringLiteral("3001.4.dat"));
    EXPECT_EQ(r.parts[1].filename, QStringLiteral("3002.7.dat"));
    EXPECT_EQ(r.parts[2].filename, QStringLiteral("3003.1.dat"));
}

TEST(LDDReader, BrickWithoutTransformIsSkipped) {
    // A <Brick> with no <Bone transformation="..."> shouldn't add a
    // phantom part at the origin — silently drop it and carry on.
    const QByteArray body = QByteArray(R"xml(<?xml version="1.0" encoding="UTF-8"?>
<LXFML name="skip-me">
  <Bricks>
    <Brick designID="3001">
      <Part materials="4"/>
    </Brick>
  </Bricks>
</LXFML>
)xml");
    QTemporaryDir dir;
    const QString path = writeLxfml(dir, "no-bone.lxfml", body);
    auto r = import::readLDD(path);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    EXPECT_EQ(r.parts.size(), 0u);
}

TEST(LDDReader, EmptyMaterialFallsBackToDesignId) {
    const QByteArray body = QByteArray(R"xml(<?xml version="1.0" encoding="UTF-8"?>
<LXFML name="no-mat">
  <Bricks>
    <Brick designID="3001">
      <Part><Bone transformation="1,0,0,0,1,0,0,0,1,0,0,0"/></Part>
    </Brick>
  </Bricks>
</LXFML>
)xml");
    QTemporaryDir dir;
    const QString path = writeLxfml(dir, "no-mat.lxfml", body);
    auto r = import::readLDD(path);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    ASSERT_EQ(r.parts.size(), 1u);
    EXPECT_EQ(r.parts[0].filename, QStringLiteral("3001.dat"));
}

TEST(LDDReader, RejectsWrongExtension) {
    QTemporaryDir dir;
    const QString path = writeLxfml(dir, "model.ldr", makeMinimalLxfml());
    auto r = import::readLDD(path);
    EXPECT_FALSE(r.ok);
    EXPECT_FALSE(r.error.isEmpty());
}

TEST(LDDReader, MissingLxfmlEntryFails) {
    QTemporaryDir dir;
    const QString path = dir.filePath("no-lxfml.lxf");
    {
        QZipWriter zw(path);
        zw.addFile(QStringLiteral("other.txt"), QByteArray("not lxfml"));
    }
    auto r = import::readLDD(path);
    EXPECT_FALSE(r.ok);
}

TEST(LDDReader, AssembliesArePlacedPartByPart) {
    // A minifigure torso (76382) is an assembly: LDD has shapes for its
    // torso, arms and hands, not for 76382 itself.
    const QByteArray body = QByteArray(R"xml(<?xml version="1.0" encoding="UTF-8"?>
<LXFML name="fig">
  <Bricks>
    <Brick designID="76382">
      <Part designID="3814" materials="102,0,0"><Bone transformation="1,0,0,0,1,0,0,0,1,1,2,3"/></Part>
      <Part designID="3818" materials="102"><Bone transformation="1,0,0,0,1,0,0,0,1,4,5,6"/></Part>
      <Part designID="3820" materials="24"><Bone transformation="1,0,0,0,1,0,0,0,1,7,8,9"/></Part>
    </Brick>
    <Brick designID="3001">
      <Part designID="3001" materials="21"><Bone transformation="1,0,0,0,1,0,0,0,1,0,0,0"/></Part>
    </Brick>
  </Bricks>
</LXFML>
)xml");
    QTemporaryDir dir;
    const QString path = writeLxfml(dir, "fig.lxfml", body);
    auto r = import::readLDD(path);
    ASSERT_TRUE(r.ok) << r.error.toStdString();
    ASSERT_EQ(r.parts.size(), 4u);
    EXPECT_EQ(r.parts[0].filename, QStringLiteral("3814.102.dat"));
    EXPECT_EQ(r.parts[1].filename, QStringLiteral("3818.102.dat"));
    EXPECT_EQ(r.parts[2].filename, QStringLiteral("3820.24.dat"));
    EXPECT_DOUBLE_EQ(r.parts[1].x, 4 * 25.0);
    EXPECT_DOUBLE_EQ(r.parts[2].z, 9 * 25.0);
    EXPECT_EQ(r.parts[3].filename, QStringLiteral("3001.21.dat"));
}

// The old formats, written by hand. The website's ldd.test.ts reads the same
// files and expects the same parts.
namespace {

QByteArray scene(const char* version, const QByteArray& body, const QByteArray& brickSet = {}) {
    return QByteArray("<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"no\" ?>\n<LXFML versionMajor=\"") + version
         + "\" versionMinor=\"0\" name=\"Old hut\">\n"
           "  <Meta><Application name=\"LEGO Digital Designer\" versionMajor=\"3\" versionMinor=\"0\"/>"
         + (brickSet.isEmpty() ? QByteArray() : "<BrickSet version=\"" + brickSet + "\"/>")
         + "</Meta>\n  <Scene cameraRefID=\"0\"><Model>" + body + "</Model></Scene>\n</LXFML>";
}

QByteArray part(const QByteArray& designID, const QByteArray& more = {}) {
    return "<Part refID=\"0\" designID=\"" + designID + "\" materialID=\"21\" " + more + "/>";
}

QByteArray group(const QByteArray& parts) { return "<Group>" + parts + "</Group>"; }

// Each part's file and place in LDD units, rounded, and where its own +X
// points: "3001.21.dat 1 2 3, 1 0 0".
QStringList placed(const QByteArray& xml) {
    QTemporaryDir dir;
    const auto r = import::readLDD(writeLxfml(dir, QStringLiteral("old.lxfml"), xml));
    EXPECT_TRUE(r.ok) << r.error.toStdString();
    const auto n = [](double v) { return QString::number(std::round(v * 1000.0) / 1000.0 + 0.0); };
    QStringList out;
    for (const auto& p : r.parts)
        out << QStringLiteral("%1 %2 %3 %4, %5 %6 %7")
                   .arg(p.filename, n(p.x / 25), n(p.y / 25), n(p.z / 25), n(p.m[0]), n(p.m[3]), n(p.m[6]));
    return out;
}

void expectParts(const QStringList& got, const QStringList& want) {
    EXPECT_EQ(got, want) << "got:\n" << got.join(QLatin1Char('\n')).toStdString();
}

}  // namespace

// A part is turned about its axis and moved, in its group.
TEST(LDDReader, ReadsVersion4) {
    const QByteArray xml = scene("4", R"(<Group refID="0" angle="90" ax="0" ay="1" az="0" tx="10" ty="0" tz="0">
        <Part refID="0" designID="3001" materialID="23" angle="0" ax="0" ay="1" az="0" tx="1" ty="2" tz="3"><SubMaterial surfaceID="1" materialID="24"/><Decoration surfaceID="1" decorationID="55660"/></Part>
        <Part refID="1" designID="3022" materialID="21" angle="90" ax="0" ay="1" az="0" tx="0" ty="0" tz="0"/>
        <Joint type="hinge"><GroupRef groupRef="0"/></Joint>
      </Group>
      <Group refID="1"><Part refID="2" designID="3814" materialID="1" assemblyRefID="0" assemblyID="76382"/><Part refID="3" designID="3818" materialID="1" assemblyRefID="0" assemblyID="76382" angle="180" ax="0" ay="0" az="2" tx="-0.22"/></Group>)");
    const QStringList want{
        QStringLiteral("3001.23.dat 13 2 -1, 0 0 -1"),
        QStringLiteral("3022.21.dat 10 0 0, -1 0 0"),
        QStringLiteral("3814.1.dat 0 0 0, 1 0 0"),
        QStringLiteral("3818.1.dat -0.22 0 0, -1 0 0"),
    };
    expectParts(placed(xml), want);

    QTemporaryDir dir;
    const auto lxf = import::readLDD(writeLxf(dir, QStringLiteral("old.lxf"), xml));
    EXPECT_TRUE(lxf.ok);
    EXPECT_EQ(lxf.title, QStringLiteral("Old hut"));
    EXPECT_EQ(lxf.parts.size(), 4u);

    // The same model as version 5 has it.
    expectParts(placed(R"(<LXFML versionMajor="5" versionMinor="0"><Bricks>
      <Brick designID="3001"><Part designID="3001" materials="23,24"><Bone transformation="0,0,-1,0,1,0,1,0,0,13,2,-1"/></Part></Brick>
      <Brick designID="3022"><Part designID="3022" materials="21"><Bone transformation="-1,0,0,0,1,0,0,0,-1,10,0,0"/></Part></Brick>
      <Brick designID="76382"><Part designID="3814" materials="1"><Bone transformation="1,0,0,0,1,0,0,0,1,0,0,0"/></Part><Part designID="3818" materials="1"><Bone transformation="-1,0,0,0,-1,0,0,0,1,-0.22,0,0"/></Part></Brick>
    </Bricks></LXFML>)"), want);
}

// A flexible part is listed once for each point along it, and some parts'
// zero moved with the brick set.
TEST(LDDReader, Version4FlexiblePartsAndOldBrickSets) {
    QByteArray flex;
    for (const char* i : { "0", "1", "2" })
        flex += part("76279", QByteArray("flexRefID=\"5\" controlPoint=\"") + i + "\" tx=\"" + i + "\"");
    expectParts(placed(scene("4", group(flex))), { QStringLiteral("76279.21.dat 0 0 0, 1 0 0") });

    const QByteArray moved = group(part("30499", R"(angle="180" ax="0" ay="1" az="0" tx="4")") + part("2460") + part("3788"));
    const auto xs = [&](const QByteArray& set) {
        QStringList out;
        for (const QString& p : placed(scene("4", moved, set))) out << p.section(QLatin1Char(' '), 1, 1);
        return out.join(QLatin1Char(' '));
    };
    EXPECT_EQ(xs("37"), QStringLiteral("4.8 -0.8 -0.8"));
    EXPECT_EQ(xs("38.2"), QStringLiteral("4 -0.8 -0.8"));
    EXPECT_EQ(xs("38.11.2"), QStringLiteral("4 0 -0.8"));
    EXPECT_EQ(xs("39"), QStringLiteral("4 0 0"));
    EXPECT_EQ(xs(""), QStringLiteral("4 0 0"));
}

TEST(LDDReader, ARenumberedPartIsKnownByItsNewNumber) {
    expectParts(placed(scene("4", group(part("88513")))), { QStringLiteral("53451.21.dat 0 0 0, 1 0 0") });
    expectParts(placed(makeMinimalLxfml(QStringLiteral("46212"))), { QStringLiteral("2454.4.dat 40 0 0, 1 0 0") });
}

// Version 5 may give a bone as an angle and an axis instead of a matrix.
TEST(LDDReader, ABoneWithAnAngleAndAnAxis) {
    const auto at = [](const QByteArray& bone) {
        return QByteArray(R"(<Brick designID="3001"><Part designID="3001" materials="21"><Bone refID="0" )") + bone + "/></Part></Brick>";
    };
    expectParts(placed(R"(<LXFML versionMajor="5" versionMinor="0"><Bricks>)"
                       + at(R"(angle="90" ax="0" ay="1" az="0" tx="1" ty="2" tz="3")")
                       + at(R"(transformation="0,0,-1,0,1,0,1,0,0,1,2,3")")
                       + at(R"(angle="90" ax="0" ay="0" az="0" tx="4" ty="0" tz="0")") + at({}) + "</Bricks></LXFML>"),
                { QStringLiteral("3001.21.dat 1 2 3, 0 0 -1"),
                  QStringLiteral("3001.21.dat 1 2 3, 0 0 -1"),     // the same place, as a matrix
                  QStringLiteral("3001.21.dat 4 0 0, 1 0 0") });  // no axis: no turn
}

// Version 5: parts whose zero moved since the file's brick set, in their own
// frame.
TEST(LDDReader, Version5PartsWhoseZeroMoved) {
    const QByteArray identity = "1,0,0,0,1,0,0,0,1,0,0,0";
    const auto partAt = [](const QByteArray& id, const QByteArray& at) {
        return QByteArray("<Part designID=\"") + id + "\" materials=\"1\"><Bone transformation=\"" + at + "\"/></Part>";
    };
    const auto file = [](const QByteArray& set, const QByteArray& bricks) {
        return QByteArray("<LXFML versionMajor=\"5\" versionMinor=\"0\"><Meta>")
             + (set.isEmpty() ? QByteArray() : "<BrickSet version=\"" + set + "\"/>") + "</Meta><Bricks>" + bricks + "</Bricks></LXFML>";
    };
    const QStringList moved{
        QStringLiteral("32059 0 -0.4"),
        QStringLiteral("30249 0 -0.4"),
        QStringLiteral("3896 0.96 0"),
        QStringLiteral("6088 0.105 0"),
        QStringLiteral("6131 0.367 0.097"),
        QStringLiteral("30105 -0.11 0"),
        QStringLiteral("30114 0.174 0"),
        QStringLiteral("30124 0.129 0"),
        QStringLiteral("30138 0.204 0"),
        QStringLiteral("30167 0.239 0"),
        QStringLiteral("30172 0.193 0.05"),
        QStringLiteral("30273 0.96 0"),
        QStringLiteral("30325 0.263 0"),
        QStringLiteral("30408 0.27 0"),
        QStringLiteral("40238 0.17 0"),
        QStringLiteral("71966 0.128 0"),
        QStringLiteral("85945 0.14 0.002"),
        QStringLiteral("87556 -0.054 0"),
    };
    QStringList still;
    QByteArray bricks;
    for (const QString& m : moved) {
        const QString id = m.section(QLatin1Char(' '), 0, 0);
        still << id + QStringLiteral(" 0 0");
        bricks += "<Brick designID=\"" + id.toLatin1() + "\">" + partAt(id.toLatin1(), identity) + "</Brick>";
    }
    const auto yz = [&](const char* set) {
        QStringList out;
        for (const QString& p : placed(file(set, bricks)))
            out << p.section(QLatin1Char('.'), 0, 0) + QLatin1Char(' ')
                       + p.section(QLatin1Char(','), 0, 0).section(QLatin1Char(' '), 2, 3);
        return out;
    };
    expectParts(yz("68"), moved);
    for (const char* set : { "68.1", "69", "279", "279.0" }) expectParts(yz(set), still.mid(0, 2) + moved.mid(2));
    for (const char* set : { "", "0", "279.1", "280", "2670" }) expectParts(yz(set), still);
    // Turned half around: the move turns along. An assembly's part moves too.
    expectParts(placed(file("60", "<Brick designID=\"32059\">" + partAt("32059", "-1,0,0,0,1,0,0,0,-1,5,0,5") + "</Brick>")),
                { QStringLiteral("32059.1.dat 5 0 5.4, -1 0 0") });
    expectParts(placed(file("228", "<Brick designID=\"1\">" + partAt("3001", identity) + partAt("30124", identity) + "</Brick>")),
                { QStringLiteral("3001.1.dat 0 0 0, 1 0 0"), QStringLiteral("30124.1.dat 0 0.129 0, 1 0 0") });
    // These two lean about their own X: +Y (up) goes towards +Z.
    QTemporaryDir dir;
    const auto lean = import::readLDD(writeLxfml(dir, QStringLiteral("lean.lxfml"),
        file("279", "<Brick designID=\"6131\">" + partAt("6131", identity) + "</Brick><Brick designID=\"30172\">" + partAt("30172", identity) + "</Brick>")));
    ASSERT_EQ(lean.parts.size(), 2u);
    EXPECT_NEAR(std::atan2(lean.parts[0].m[7], lean.parts[0].m[4]) * 180.0 / 3.14159265358979, 15.0, 1e-6);
    EXPECT_NEAR(std::atan2(lean.parts[1].m[7], lean.parts[1].m[4]) * 180.0 / 3.14159265358979, 9.0, 1e-6);
}

// Version 3: today's numbers, the track that came with a curve or a point,
// and whole figures.
TEST(LDDReader, ReadsVersion3) {
    expectParts(placed(scene("3", group(part("3001") + part("2865", R"(tx="100")") + part("2867") + part("75541", R"(tz="100")")
                                        + part("75542", R"(tz="200")")
                                        + R"(<Part refID="1" designID="3819" materialID="1" assemblyID="76382" assemblyRefID="0" tx="50"/>
                                             <Part refID="2" designID="3814" materialID="1" assemblyID="76382" assemblyRefID="0"/>)"))),
                { QStringLiteral("3001.21.dat 0 0 0, 1 0 0"),
                  QStringLiteral("74746.21.dat 100 0 0, 1 0 0"),
                  QStringLiteral("74747.21.dat 0 0 0, 1 0 0"),
                  QStringLiteral("74747.21.dat 2.802 0 -13.287, 0.924 0 0.383"),
                  QStringLiteral("75541.21.dat 0 0 100, 1 0 0"),
                  QStringLiteral("74747.21.dat 18.4 0 62.4, -1 0 0"),
                  QStringLiteral("74746.21.dat 0 0 74.4, 1 0 0"),
                  QStringLiteral("75542.21.dat 0 0 200, 1 0 0"),
                  QStringLiteral("74747.21.dat -10.304 0 174.948, 0.924 0 -0.383"),
                  QStringLiteral("74746.21.dat 0 0 174.4, 1 0 0"),
                  QStringLiteral("3814.1.dat 50 0 0, 1 0 0"),
                  QStringLiteral("3818.1.dat 49.78 0.91 0, 0.983 -0.182 0"),
                  QStringLiteral("3819.1.dat 51.02 0.91 0, 0.983 0.182 0"),
                  QStringLiteral("3820.199.dat 49.522 0.67 0.683, 0.985 -0.174 0"),
                  QStringLiteral("3820.199.dat 51.278 0.67 0.683, 0.985 0.174 0") });
}

// The parts of a version 3 assembly LDD can't convert stay where the file has
// them: none goes missing.
TEST(LDDReader, Version3KeepsThePartsOfOtherAssemblies) {
    const auto inAssembly = [](const char* designID, const char* ref, const char* id, const char* tx) {
        return QByteArray("<Part refID=\"1\" designID=\"") + designID + "\" materialID=\"21\" assemblyID=\"" + id
             + "\" assemblyRefID=\"" + ref + "\" tx=\"" + tx + "\"/>";
    };
    expectParts(placed(scene("3", R"(<Group tx="1">)" + inAssembly("3022", "0", "73983", "2") + inAssembly("99999", "0", "73983", "3")
                                      + inAssembly("3829", "1", "73081", "4") + inAssembly("3828", "1", "73081", "5")
                                      + inAssembly("3001", "1", "73081", "6") + inAssembly("3829", "2", "73081", "7") + "</Group>")),
                { QStringLiteral("3829.21.dat 6 0 0, 1 0 0"),  // 3828 stood for the whole steering wheel ...
                  QStringLiteral("3828.26.dat 6.4 1.216 -0.23, 1 0 0"),
                  QStringLiteral("3022.21.dat 3 0 0, 1 0 0"),
                  QStringLiteral("99999.21.dat 4 0 0, 1 0 0"),
                  QStringLiteral("3001.21.dat 7 0 0, 1 0 0"),     // ... but not for a part it doesn't have
                  QStringLiteral("3829.21.dat 8 0 0, 1 0 0") });  // another assembly, without a 3828
}

// Version 2, and version 2.1 with its groups in groups, turned about their
// pivots.
TEST(LDDReader, ReadsVersion2) {
    expectParts(placed(scene("2", R"(<Group tx="1">)" + part("2867", R"(tz="2")") + "</Group>")),
                { QStringLiteral("2867.21.dat 1 0 2, 1 0 0") });
    expectParts(placed(R"(<LXFML majorVersion="2" minorVersion="1"><Models><Model angle="0" ax="0" ay="0" az="1" x="100" y="0" z="0">
      <Brick brickID="3001" materialID="23" angle="180" ax="0" ay="1" az="0" x="1" y="2" z="3"><SubBrick surfaceID="0" materialID="24"/></Brick>
      <Group angle="90" ax="0" ay="1" az="0" x="10" y="0" z="0" rotPivW="1" rotPivX="1" rotPivY="0" rotPivZ="0">
        <Group angle="90" ax="0" ay="1" az="0" x="0" y="5" z="0"><Brick brickID="3022" angle="0" x="1" y="0" z="0"><SubBrick surfaceID="1" materialID="5"/><SubBrick surfaceID="0" materialID="26"/></Brick></Group>
        <Brick brickID="3022" materialID="1" x="1" y="0" z="0"/>
      </Group>
    </Model></Models></LXFML>)"),
                { QStringLiteral("3001.23.dat 101 2 3, -1 0 0"),
                  QStringLiteral("3022.26.dat 110 5 1, -1 0 0"),
                  QStringLiteral("3022.1.dat 111 0 0, 0 0 -1") });  // on the pivot: it only turns
}

TEST(LDDReader, SaysWhichVersionItCantReadAndOnlyThen) {
    QTemporaryDir dir;
    for (const char* v : { "1", "6" }) {
        const auto r = import::readLDD(writeLxfml(dir, QStringLiteral("odd.lxfml"), scene(v, group(part("3001")))));
        EXPECT_FALSE(r.ok);
        EXPECT_TRUE(r.parts.empty());
        EXPECT_EQ(r.error, QStringLiteral("This model is in version %1 of LEGO Digital Designer's format, which can't be read here (versions 2 to 5 can). "
                                          "If LEGO Digital Designer 4.3 opens it, save it again there and import that file.").arg(QLatin1String(v)));
    }
    // Nothing in it: empty, whatever its version. Bricks as today's: read.
    for (const char* v : { "1", "4" }) expectParts(placed(scene(v, "<Group/>")), {});
    for (const char* v : { "1", "4", "6" }) {
        QByteArray bricks = makeMinimalLxfml();
        bricks.replace("<LXFML ", QByteArray("<LXFML versionMajor=\"") + v + "\" ");
        EXPECT_EQ(placed(bricks).size(), 1);
    }
}

// An answer for every cut, every odd number and groups without end.
TEST(LDDReader, DamagedOldFiles) {
    const QString damaged = QStringLiteral("This isn't an LDD model, or the file is damaged.");
    QTemporaryDir dir;
    const QByteArray xml = scene("4", R"(<Group tx="1">)" + part("3001", R"(angle="90" tx="2")") + "</Group>", "114");
    for (qsizetype n = 0; n < xml.size(); ++n) {
        const auto r = import::readLDD(writeLxfml(dir, QStringLiteral("cut.lxfml"), xml.first(n)));
        EXPECT_FALSE(r.ok) << n;
        EXPECT_EQ(r.error, damaged) << n;
    }
    expectParts(placed(scene("4", R"(<Group tx="nan">)" + part("3001", R"(angle="1e999" ax="x" tx="inf" ty="-1e999" tz="2")") + "</Group>")),
                { QStringLiteral("3001.21.dat 0 0 2, 1 0 0") });
    const auto deep = [&](int n) {
        return import::readLDD(writeLxfml(dir, QStringLiteral("deep.lxfml"),
            scene("4", QByteArray(R"(<Group tx="1">)").repeated(n) + part("3001") + QByteArray("</Group>").repeated(n))));
    };
    ASSERT_EQ(deep(100).parts.size(), 1u);
    EXPECT_NEAR(deep(100).parts[0].x, 2500.0, 1e-6);
    EXPECT_EQ(deep(100'000).error, damaged);
}
