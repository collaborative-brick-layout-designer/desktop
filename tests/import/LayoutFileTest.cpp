// The native layout file (.bld-layout) and the ZIP writer under it.

#include "import/LayoutFile.h"
#include "import/zip/SafeZip.h"
#include "import/zip/ZipWriter.h"

#include "core/LayerBrick.h"
#include "core/Map.h"
#include "parts/PartsLibrary.h"
#include "saveload/BbmReader.h"
#include "saveload/BbmWriter.h"
#include "saveload/SidecarIO.h"
#include "saveload/VenueIO.h"

#include <gtest/gtest.h>

#include <QBuffer>
#include <QColor>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include <vector>

using namespace bld;
using namespace bld::import;

namespace {

const QString kSource = QStringLiteral(BLD_SOURCE_DIR);

std::unique_ptr<core::Map> fixtureMap() {
    auto r = saveload::readBbm(kSource + QStringLiteral("/fixtures/bbm-corpus/tight-corner.bbm"));
    EXPECT_TRUE(r.ok()) << r.error.toStdString();
    return std::move(r.map);
}

QByteArray bbmOf(const core::Map& map) {
    QBuffer b;
    b.open(QIODevice::WriteOnly);
    EXPECT_TRUE(saveload::writeBbm(map, b).ok);
    return b.data();
}

QByteArray sidecarOf(const core::Map& map) {
    QJsonObject o = saveload::sidecarToJson(map.sidecar);
    o.remove(QStringLiteral("bbmHashSha256"));
    QJsonObject bg = o.value(QLatin1String("backgroundImage")).toObject();
    bg.remove(QStringLiteral("path"));
    o[QStringLiteral("backgroundImage")] = bg;
    return QJsonDocument(o).toJson(QJsonDocument::Compact);
}

// Labels, a module, the Grand Lobby venue and a background image.
void addEverything(core::Map& map, const QString& imagePath) {
    auto& s = map.sidecar;
    core::AnchoredLabel label;
    label.id = QStringLiteral("L1");
    label.text = QStringLiteral("Grand Lobby — north end");
    label.targetId = QStringLiteral("brick-1");
    s.anchoredLabels.push_back(label);
    core::Module module;
    module.id = QStringLiteral("M1");
    module.name = QStringLiteral("Corner");
    module.memberIds.insert(QStringLiteral("brick-1"));
    s.modules.push_back(module);
    s.venue = saveload::readVenueFile(kSource + QStringLiteral("/fixtures/venues/grand-lobby.bld-venue"));
    EXPECT_TRUE(s.venue.has_value());
    s.backgroundImagePath = imagePath;
    s.backgroundImageOpacity = 0.3;
    s.backgroundImageRectStuds = QRectF(-10, -20, 300, 200);
}

QString writeImage(const QTemporaryDir& dir, const QByteArray& bytes) {
    const QString path = dir.filePath(QStringLiteral("floor.png"));
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
    return path;
}

QByteArray pictureBytes(const char* format) {
    QImage img(4, 4, QImage::Format_RGB32);
    img.fill(QColor(200, 180, 90));
    QBuffer b;
    b.open(QIODevice::WriteOnly);
    EXPECT_TRUE(img.save(&b, format));
    return b.data();
}

}  // namespace

TEST(ZipWriter, SafeZipReadsWhatItWrites) {
    ZipWriter w;
    const QByteArray text = QByteArray("<Brick id=\"1\" />\n").repeated(200);
    const QByteArray noise = [] {
        QByteArray b;
        quint32 x = 12345;
        for (int i = 0; i < 4096; ++i) b.append(static_cast<char>((x = x * 1103515245u + 12345u) >> 24));
        return b;
    }();
    w.add(QStringLiteral("text.xml"), text);
    w.add(QStringLiteral("noise.bin"), noise);
    w.add(QStringLiteral("stored.txt"), text, ZipWriter::Method::Stored);
    w.add(QStringLiteral("empty"), {});
    w.add(QStringLiteral("dossier/été.txt"), QByteArray("é"));
    const SafeZip zip(w.finish());
    ASSERT_TRUE(zip.isValid());
    ASSERT_EQ(zip.entries().size(), 5);
    EXPECT_EQ(zip.entries()[0].method, 8);  // text shrinks
    EXPECT_LT(zip.entries()[0].compressedSize, text.size() / 10);
    EXPECT_EQ(zip.entries()[1].method, 0);  // noise doesn't, so it's stored
    EXPECT_EQ(zip.entries()[2].method, 0);
    EXPECT_EQ(zip.read(zip.entries()[0]).value_or(QByteArray()), text);
    EXPECT_EQ(zip.read(zip.entries()[1]).value_or(QByteArray()), noise);
    EXPECT_EQ(zip.read(zip.entries()[2]).value_or(QByteArray()), text);
    EXPECT_EQ(zip.read(zip.entries()[3]).value_or(QByteArray("x")), QByteArray());
    const auto* utf8 = zip.find(QStringLiteral("dossier/été.txt"));
    ASSERT_NE(utf8, nullptr);
    EXPECT_EQ(zip.read(*utf8).value_or(QByteArray()), QByteArray("é"));
}

TEST(LayoutFile, KeepsTheWholeLayoutInOneFile) {
    QTemporaryDir dir;
    auto map = fixtureMap();
    ASSERT_TRUE(map);
    const QByteArray png = pictureBytes("PNG");
    addEverything(*map, writeImage(dir, png));

    const QString path = dir.filePath(QStringLiteral("layout.bld-layout"));
    QString error;
    QStringList warnings;
    ASSERT_TRUE(writeLayoutFile(*map, path, &error, &warnings)) << error.toStdString();
    EXPECT_TRUE(warnings.isEmpty());
    // One file: no sidecar beside it.
    EXPECT_FALSE(QFile::exists(saveload::sidecarPathFor(path)));

    const QByteArray original = layoutFileBytes(*map, &error);
    // The image moves away: the file must carry it, not point at it.
    QFile::remove(map->sidecar.backgroundImagePath);
    const QString assets = dir.filePath(QStringLiteral("assets"));
    const auto read = readLayoutFile(path, assets);
    ASSERT_TRUE(read.ok()) << read.error.toStdString();
    EXPECT_TRUE(read.warnings.isEmpty()) << read.warnings.join(QStringLiteral("; ")).toStdString();
    EXPECT_EQ(bbmOf(*read.map), bbmOf(*map));
    EXPECT_EQ(sidecarOf(*read.map), sidecarOf(*map));
    const QString image = read.map->sidecar.backgroundImagePath;
    EXPECT_TRUE(image.startsWith(assets)) << image.toStdString();
    EXPECT_TRUE(image.endsWith(QStringLiteral(".png")));
    QFile f(image);
    ASSERT_TRUE(f.open(QIODevice::ReadOnly));
    EXPECT_EQ(f.readAll(), png);

    // Saving what was read gives the same bytes.
    EXPECT_EQ(layoutFileBytes(*read.map, &error), original);
}

TEST(LayoutFile, EntriesAreTheDocumentedOnes) {
    QTemporaryDir dir;
    auto map = fixtureMap();
    ASSERT_TRUE(map);
    QString error;
    // Without labels, modules, venue or background: no sidecar.json.
    SafeZip plain(layoutFileBytes(*map, &error));
    ASSERT_TRUE(plain.isValid());
    ASSERT_EQ(plain.entries().size(), 2);
    EXPECT_EQ(plain.entries()[0].name, QStringLiteral("manifest.json"));
    EXPECT_EQ(plain.entries()[0].method, 0);
    EXPECT_EQ(plain.entries()[1].name, QStringLiteral("layout.bbm"));
    const QJsonObject manifest = QJsonDocument::fromJson(*plain.read(plain.entries()[0])).object();
    EXPECT_EQ(manifest.value(QLatin1String("format")).toString(), QStringLiteral("bld-layout"));
    EXPECT_EQ(manifest.value(QLatin1String("version")).toInt(), 1);
    EXPECT_EQ(*plain.read(plain.entries()[1]), bbmOf(*map));

    addEverything(*map, writeImage(dir, pictureBytes("PNG")));
    SafeZip full(layoutFileBytes(*map, &error));
    ASSERT_NE(full.find(QStringLiteral("sidecar.json")), nullptr);
    ASSERT_NE(full.find(QStringLiteral("background.png")), nullptr);
    const QJsonObject sidecar =
        QJsonDocument::fromJson(*full.read(*full.find(QStringLiteral("sidecar.json")))).object();
    const QJsonObject bg = sidecar.value(QLatin1String("backgroundImage")).toObject();
    EXPECT_EQ(bg.value(QLatin1String("file")).toString(), QStringLiteral("background.png"));
    EXPECT_FALSE(bg.contains(QLatin1String("path")));  // no path from this machine
    EXPECT_FALSE(sidecar.contains(QLatin1String("bbmHashSha256")));
}

TEST(LayoutFile, AMissingBackgroundImageKeepsItsPathAndWarns) {
    QTemporaryDir dir;
    auto map = fixtureMap();
    ASSERT_TRUE(map);
    map->sidecar.backgroundImagePath = dir.filePath(QStringLiteral("gone.png"));
    QString error;
    QStringList warnings;
    const QByteArray bytes = layoutFileBytes(*map, &error, &warnings);
    ASSERT_FALSE(bytes.isEmpty());
    EXPECT_EQ(warnings.size(), 1);
    const auto read = readLayoutFileBytes(bytes, dir.filePath(QStringLiteral("assets")));
    ASSERT_TRUE(read.ok());
    EXPECT_EQ(read.map->sidecar.backgroundImagePath, map->sidecar.backgroundImagePath);
}

// The background goes into the file when it is a picture, whatever its name
// ends in; the caller is told which one went in.
TEST(LayoutFile, OnlyAPictureIsPackedAsTheBackground) {
    QTemporaryDir dir;
    auto map = fixtureMap();
    ASSERT_TRUE(map);
    const auto pack = [&](const QString& path, QStringList* warnings, QString* picture) {
        map->sidecar.backgroundImagePath = path;
        QString error;
        SafeZip zip(layoutFileBytes(*map, &error, warnings, {}, {}, picture));
        QStringList names;
        for (const auto& e : zip.entries()) names << e.name;
        return names;
    };
    const auto put = [&](const QString& name, const QByteArray& bytes) {
        QFile f(dir.filePath(name));
        EXPECT_TRUE(f.open(QIODevice::WriteOnly));
        f.write(bytes);
        return f.fileName();
    };
    const QString jpegCalledPng = put(QStringLiteral("hall.png"), pictureBytes("JPG"));
    const QString unnamed = put(QStringLiteral("hall"), pictureBytes("PNG"));
    for (const QString& path : { jpegCalledPng, unnamed }) {
        QStringList warnings;
        QString picture;
        const QStringList names = pack(path, &warnings, &picture);
        EXPECT_EQ(names.filter(QStringLiteral("background.")).size(), 1) << path.toStdString();
        EXPECT_EQ(picture, path);
        EXPECT_TRUE(warnings.isEmpty());
    }
    QDir(dir.path()).mkdir(QStringLiteral("folder.png"));
    for (const QString& path : { put(QStringLiteral("notes.txt"), "Setup starts at nine.\n"),
                                 put(QStringLiteral("notes.png"), "Setup starts at nine.\n"),
                                 put(QStringLiteral("empty.png"), ""),
                                 put(QStringLiteral("half.png"), pictureBytes("PNG").left(20)),
                                 put(QStringLiteral("drawing.svg"), "<svg xmlns=\"http://www.w3.org/2000/svg\" width=\"9\" height=\"9\"/>"),
                                 dir.filePath(QStringLiteral("folder.png")) }) {
        QStringList warnings;
        QString picture;
        const QStringList names = pack(path, &warnings, &picture);
        EXPECT_TRUE(names.filter(QStringLiteral("background")).isEmpty()) << path.toStdString();
        EXPECT_TRUE(picture.isEmpty());
        ASSERT_EQ(warnings.size(), 1) << path.toStdString();
        EXPECT_TRUE(warnings.front().contains(path));
    }
}

TEST(LayoutFile, RefusesWhatIsNotALayoutFile) {
    QTemporaryDir dir;
    const QString assets = dir.filePath(QStringLiteral("assets"));
    QFile bbm(kSource + QStringLiteral("/fixtures/bbm-corpus/tight-corner.bbm"));
    ASSERT_TRUE(bbm.open(QIODevice::ReadOnly));
    EXPECT_FALSE(readLayoutFileBytes(bbm.readAll(), assets).ok());

    ZipWriter other;  // a zip, but not ours
    other.add(QStringLiteral("manifest.json"), R"({"format":"something-else","version":1})");
    other.add(QStringLiteral("layout.bbm"), QByteArray("<Map/>"));
    const auto r = readLayoutFileBytes(other.finish(), assets);
    EXPECT_FALSE(r.ok());
    EXPECT_FALSE(r.error.isEmpty());

    ZipWriter empty;  // ours, with no layout in it
    empty.add(QStringLiteral("manifest.json"), R"({"format":"bld-layout","version":1})");
    EXPECT_FALSE(readLayoutFileBytes(empty.finish(), assets).ok());
}

TEST(LayoutFile, ANewerVersionOpensWithAWarning) {
    QTemporaryDir dir;
    auto map = fixtureMap();
    ASSERT_TRUE(map);
    ZipWriter w;
    w.add(QStringLiteral("manifest.json"), R"({"format":"bld-layout","version":2})");
    w.add(QStringLiteral("layout.bbm"), bbmOf(*map));
    w.add(QStringLiteral("parts/new-thing.xml"), QByteArray("<part/>"));
    const auto r = readLayoutFileBytes(w.finish(), dir.path());
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.warnings.size(), 1);
}

TEST(LayoutFile, RecognisesItsExtension) {
    EXPECT_TRUE(isLayoutFile(QStringLiteral("/x/Fordyce 2026.bld-layout")));
    EXPECT_TRUE(isLayoutFile(QStringLiteral("a.BLD-LAYOUT")));
    EXPECT_FALSE(isLayoutFile(QStringLiteral("a.bbm")));
    EXPECT_FALSE(isLayoutFile(QStringLiteral("a.bbm.bld")));
    EXPECT_FALSE(isLayoutFile(QStringLiteral("a.bld-venue")));
}

// fixtures/layouts/corner-lobby.bld-layout, which the web app reads too:
// tight-corner.bbm with a label, a module, the Grand Lobby venue and a 4x4
// background image. BLD_UPDATE_FIXTURES=1 writes it again.
TEST(LayoutFile, ReadsTheSharedFixture) {
    const QString fixture = kSource + QStringLiteral("/fixtures/layouts/corner-lobby.bld-layout");
    auto map = fixtureMap();
    ASSERT_TRUE(map);
    QTemporaryDir dir;
    if (qEnvironmentVariableIsSet("BLD_UPDATE_FIXTURES")) {
        QImage image(4, 4, QImage::Format_RGB32);
        image.fill(QColor(0x33, 0x66, 0x99));
        const QString png = dir.filePath(QStringLiteral("floor.png"));
        ASSERT_TRUE(image.save(png));
        QFile f(png);
        ASSERT_TRUE(f.open(QIODevice::ReadOnly));
        addEverything(*map, writeImage(dir, f.readAll()));
        QString error;
        ASSERT_TRUE(writeLayoutFile(*map, fixture, &error)) << error.toStdString();
    }
    const auto read = readLayoutFile(fixture, dir.filePath(QStringLiteral("assets")));
    ASSERT_TRUE(read.ok()) << read.error.toStdString();
    EXPECT_TRUE(read.warnings.isEmpty());
    EXPECT_EQ(bbmOf(*read.map), bbmOf(*map));
    const auto& s = read.map->sidecar;
    ASSERT_EQ(s.anchoredLabels.size(), 1u);
    EXPECT_EQ(s.anchoredLabels[0].text, QStringLiteral("Grand Lobby — north end"));
    ASSERT_EQ(s.modules.size(), 1u);
    EXPECT_EQ(s.modules[0].name, QStringLiteral("Corner"));
    ASSERT_TRUE(s.venue.has_value());
    EXPECT_EQ(s.venue->name, saveload::readVenueFile(kSource + QStringLiteral("/fixtures/venues/grand-lobby.bld-venue"))->name);
    EXPECT_DOUBLE_EQ(s.backgroundImageOpacity, 0.3);
    EXPECT_EQ(s.backgroundImageRectStuds, QRectF(-10, -20, 300, 200));
    EXPECT_EQ(QImage(s.backgroundImagePath).size(), QSize(4, 4));
}

// fixtures/layouts/web-made.bld-layout: corner-lobby.bld-layout opened by
// the web app and downloaded again (its apps/web/scripts/make-web-made-layout.ts).
// The web writes its own sidecar JSON; the layout must come back the same.
TEST(LayoutFile, ReadsTheWebMadeFixture) {
    QTemporaryDir dir;
    const QString fixtures = kSource + QStringLiteral("/fixtures/layouts/");
    const auto web = readLayoutFile(fixtures + QStringLiteral("web-made.bld-layout"), dir.filePath(QStringLiteral("web")));
    const auto desktop =
        readLayoutFile(fixtures + QStringLiteral("corner-lobby.bld-layout"), dir.filePath(QStringLiteral("desktop")));
    ASSERT_TRUE(web.ok()) << web.error.toStdString();
    ASSERT_TRUE(desktop.ok());
    EXPECT_TRUE(web.warnings.isEmpty()) << web.warnings.join(QStringLiteral("; ")).toStdString();
    EXPECT_EQ(bbmOf(*web.map), bbmOf(*desktop.map));
    EXPECT_EQ(sidecarOf(*web.map), sidecarOf(*desktop.map));
    QFile a(web.map->sidecar.backgroundImagePath), b(desktop.map->sidecar.backgroundImagePath);
    ASSERT_TRUE(a.open(QIODevice::ReadOnly));
    ASSERT_TRUE(b.open(QIODevice::ReadOnly));
    EXPECT_EQ(a.readAll(), b.readAll());
}

namespace {

void writeFile(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(data);
}

QByteArray leafXml(const char* author) {
    return QByteArray("<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<part>\n\t<Author>") + author
         + "</Author>\n\t<Description>\n\t\t<en>Test part</en>\n\t</Description>\n</part>\n";
}

QByteArray setXml(const QStringList& parts) {
    QByteArray x = "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<group>\n\t<Author>Me</Author>\n\t<SubPartList>\n";
    for (const auto& p : parts)
        x += "\t\t<SubPart id=\"" + p.toUtf8()
           + "\">\n\t\t\t<position>\n\t\t\t\t<x>0</x>\n\t\t\t\t<y>0</y>\n\t\t\t</position>\n\t\t\t<angle>0</angle>\n\t\t</SubPart>\n";
    return x + "\t</SubPartList>\n</group>\n";
}

// A bundled library (std) with STD.1 and a user library (mine) with MINE.1
// (a .png and a .gif), SUB.1 and the set KIT.1 (KIT.1.set.xml) of STD.1 and SUB.1.
struct TwoLibraries {
    QTemporaryDir dir;
    QString std = dir.filePath(QStringLiteral("std"));
    QString mine = dir.filePath(QStringLiteral("mine"));
    parts::PartsLibrary library;
    TwoLibraries() {
        writeFile(std + QStringLiteral("/Track/STD.1.xml"), leafXml("Bundled"));
        writeFile(std + QStringLiteral("/Track/STD.1.gif"), QByteArray("GIF89a-std"));
        writeFile(mine + QStringLiteral("/MINE.1.xml"), leafXml("Me"));
        writeFile(mine + QStringLiteral("/MINE.1.png"), QByteArray("\x89PNG-mine"));
        writeFile(mine + QStringLiteral("/MINE.1.gif"), QByteArray("GIF89a-mine"));
        writeFile(mine + QStringLiteral("/sub/SUB.1.xml"), leafXml("Me"));
        writeFile(mine + QStringLiteral("/sub/SUB.1.gif"), QByteArray("GIF89a-sub"));
        writeFile(mine + QStringLiteral("/KIT.1.set.xml"), setXml({ QStringLiteral("STD.1"), QStringLiteral("SUB.1") }));
        library.addSearchPath(std);
        library.addSearchPath(mine);
        library.scan();
    }
};

std::unique_ptr<core::Map> mapUsing(const QStringList& bricks, const QString& group = {}) {
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    for (const auto& p : bricks) {
        core::Brick b;
        b.partNumber = p;
        layer->bricks.push_back(b);
    }
    if (!group.isEmpty()) {
        core::Group g;
        g.partNumber = group;
        layer->groups.push_back(g);
    }
    map->layers().push_back(std::move(layer));
    return map;
}

}  // namespace

TEST(LayoutFile, CarriesThePartsOutsideTheBundledLibrary) {
    TwoLibraries libs;
    ASSERT_TRUE(libs.library.metadata(QStringLiteral("KIT.1")).has_value());
    const auto map = mapUsing({ QStringLiteral("STD.1"), QStringLiteral("MINE.1"), QStringLiteral("MINE.1") },
                              QStringLiteral("KIT.1"));
    const auto files = layoutPartFiles(*map, libs.library, libs.std);
    EXPECT_EQ(files.keys(), (QStringList{ QStringLiteral("KIT.1.set.xml"), QStringLiteral("MINE.1.gif"),
                                          QStringLiteral("MINE.1.png"), QStringLiteral("MINE.1.xml"),
                                          QStringLiteral("SUB.1.gif"), QStringLiteral("SUB.1.xml") }));
    EXPECT_EQ(files.value(QStringLiteral("MINE.1.png")), QByteArray("\x89PNG-mine"));

    QString error;
    const QByteArray bytes = layoutFileBytes(*map, &error, nullptr, files);
    const SafeZip zip(bytes);
    ASSERT_NE(zip.find(QStringLiteral("parts/MINE.1.xml")), nullptr);
    EXPECT_EQ(zip.find(QStringLiteral("parts/MINE.1.png"))->method, 0);  // images stored
    const auto read = readLayoutFileBytes(bytes, libs.dir.filePath(QStringLiteral("assets")));
    ASSERT_TRUE(read.ok());
    EXPECT_EQ(read.partFiles, files);
}

TEST(LayoutFile, OpeningTakesInOnlyThePartsTheLibraryLacks) {
    TwoLibraries source;
    const auto map = mapUsing({ QStringLiteral("MINE.1") }, QStringLiteral("KIT.1"));
    auto files = layoutPartFiles(*map, source.library, source.std);

    // Another machine: the bundled part, and its own SUB.1 that differs.
    QTemporaryDir other;
    writeFile(other.filePath(QStringLiteral("std/STD.1.xml")), leafXml("Bundled"));
    writeFile(other.filePath(QStringLiteral("own/SUB.1.xml")), leafXml("Someone else"));
    parts::PartsLibrary library;
    library.addSearchPath(other.filePath(QStringLiteral("std")));
    library.addSearchPath(other.filePath(QStringLiteral("own")));
    library.scan();

    const QString dir = other.filePath(QStringLiteral("layout-parts"));
    const auto installed = installLayoutParts(files, dir, library);
    EXPECT_EQ(installed.newParts, (QStringList{ dir + QStringLiteral("/KIT.1.set.xml"), dir + QStringLiteral("/MINE.1.xml") }));
    EXPECT_EQ(installed.differing, QStringList{ QStringLiteral("SUB.1") });
    EXPECT_TRUE(installed.failed.isEmpty());
    EXPECT_TRUE(QFile::exists(dir + QStringLiteral("/MINE.1.png")));
    EXPECT_TRUE(QFile::exists(dir + QStringLiteral("/MINE.1.gif")));
    EXPECT_FALSE(QFile::exists(dir + QStringLiteral("/SUB.1.xml")));  // theirs is kept

    // Taken in, the parts are the library's: opening again adds nothing.
    for (const auto& xml : installed.newParts) library.scanFile(xml);
    ASSERT_TRUE(library.metadata(QStringLiteral("MINE.1")).has_value());
    EXPECT_FALSE(library.metadata(QStringLiteral("MINE.1"))->gifFilePath.isEmpty());
    const auto again = installLayoutParts(files, dir, library);
    EXPECT_TRUE(again.newParts.isEmpty());
    EXPECT_EQ(again.differing, QStringList{ QStringLiteral("SUB.1") });
}

TEST(LayoutFile, PartFileNamesStayInTheirFolder) {
    for (const char* ok : { "MINE.1.xml", "3001.1.gif", "KIT.set.xml", "Track 18 #2.8.png", "x.JPEG" })
        EXPECT_TRUE(isLayoutPartFileName(QString::fromUtf8(ok))) << ok;
    for (const char* bad : { "../evil.xml", "sub/MINE.1.xml", "sub\\MINE.1.xml", ".hidden.xml", "C:evil.xml",
                             "MINE.1.exe", "MINE.1.xml.sh", "" })
        EXPECT_FALSE(isLayoutPartFileName(QString::fromUtf8(bad))) << bad;

    // A file carrying such a name: read without it, with a warning; nothing written.
    QTemporaryDir dir;
    auto map = mapUsing({});
    QBuffer bbm;
    bbm.open(QIODevice::WriteOnly);
    ASSERT_TRUE(saveload::writeBbm(*map, bbm).ok);
    ZipWriter w;
    w.add(QStringLiteral("manifest.json"), R"({"format":"bld-layout","version":1})");
    w.add(QStringLiteral("layout.bbm"), bbm.data());
    w.add(QStringLiteral("parts/../../evil.xml"), leafXml("x"));
    w.add(QStringLiteral("parts/GOOD.1.xml"), leafXml("x"));
    const auto r = readLayoutFileBytes(w.finish(), dir.path());
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.partFiles.keys(), QStringList{ QStringLiteral("GOOD.1.xml") });
    EXPECT_EQ(r.warnings.size(), 1);
}

// A part file far bigger than any real one (it packs down to almost
// nothing) is left out with a warning instead of being unpacked.
TEST(LayoutFile, LimitsHowBigAPartFileMayUnpack) {
    QTemporaryDir dir;
    auto map = mapUsing({});
    QBuffer bbm;
    bbm.open(QIODevice::WriteOnly);
    ASSERT_TRUE(saveload::writeBbm(*map, bbm).ok);
    ZipWriter w;
    w.add(QStringLiteral("manifest.json"), R"({"format":"bld-layout","version":1})");
    w.add(QStringLiteral("layout.bbm"), bbm.data());
    w.add(QStringLiteral("parts/HUGE.1.png"), QByteArray(65 << 20, '\0'));
    w.add(QStringLiteral("parts/GOOD.1.xml"), leafXml("x"));
    const QByteArray file = w.finish();
    EXPECT_LT(file.size(), 1 << 20);
    const auto r = readLayoutFileBytes(file, dir.path());
    ASSERT_TRUE(r.ok());
    EXPECT_EQ(r.partFiles.keys(), QStringList{ QStringLiteral("GOOD.1.xml") });
    EXPECT_EQ(r.warnings.size(), 1);
}

// fixtures/layouts/with-parts.bld-layout, which the web app opens too: one
// brick of CLDTEST.1, a part of the user's own that the file carries.
// BLD_UPDATE_FIXTURES=1 writes it again.
TEST(LayoutFile, ReadsTheSharedFixtureWithParts) {
    const QString fixture = kSource + QStringLiteral("/fixtures/layouts/with-parts.bld-layout");
    QTemporaryDir dir;
    const QString mine = dir.filePath(QStringLiteral("mine"));
    QImage sprite(32, 16, QImage::Format_ARGB32);
    sprite.fill(QColor(0xcc, 0x33, 0x33));
    writeFile(mine + QStringLiteral("/CLDTEST.1.xml"), leafXml("Brick Layout Designer tests"));
    ASSERT_TRUE(sprite.save(mine + QStringLiteral("/CLDTEST.1.png")));
    parts::PartsLibrary library;
    library.addSearchPath(mine);
    library.scan();
    const auto map = mapUsing({ QStringLiteral("CLDTEST.1") });
    auto& layer = static_cast<core::LayerBrick&>(*map->layers().front());
    layer.guid = QStringLiteral("11111111-1111-1111-1111-111111111111");
    layer.name = QStringLiteral("Layer 1");
    layer.bricks.front().guid = QStringLiteral("22222222-2222-2222-2222-222222222222");
    layer.bricks.front().displayArea = QRectF(0, 0, 4, 2);
    map->nbItems = 1;
    if (qEnvironmentVariableIsSet("BLD_UPDATE_FIXTURES")) {
        QString error;
        ASSERT_TRUE(writeLayoutFile(*map, fixture, &error, nullptr, layoutPartFiles(*map, library, {})))
            << error.toStdString();
    }
    const auto read = readLayoutFile(fixture, dir.filePath(QStringLiteral("assets")));
    ASSERT_TRUE(read.ok()) << read.error.toStdString();
    ASSERT_EQ(read.map->layers().size(), 1u);
    const auto& bricks = static_cast<const core::LayerBrick&>(*read.map->layers().front()).bricks;
    ASSERT_EQ(bricks.size(), 1u);
    EXPECT_EQ(bricks.front().partNumber, QStringLiteral("CLDTEST.1"));
    EXPECT_EQ(read.partFiles.keys(), (QStringList{ QStringLiteral("CLDTEST.1.png"), QStringLiteral("CLDTEST.1.xml") }));
    EXPECT_EQ(read.partFiles.value(QStringLiteral("CLDTEST.1.xml")), leafXml("Brick Layout Designer tests"));
    EXPECT_EQ(QImage::fromData(read.partFiles.value(QStringLiteral("CLDTEST.1.png"))).size(), QSize(32, 16));
}

namespace {

QByteArray fileBytes(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

}  // namespace

TEST(LayoutFile, UsingTheLayoutsPartBacksUpMineFirst) {
    TwoLibraries libs;
    // The layout's MINE.1: other XML and only a .png.
    const QMap<QString, QByteArray> files{ { QStringLiteral("MINE.1.xml"), leafXml("Someone else") },
                                           { QStringLiteral("MINE.1.png"), QByteArray("\x89PNG-theirs") },
                                           { QStringLiteral("OTHER.1.xml"), leafXml("x") } };
    const auto theirs = filesOfPart(files, QStringLiteral("MINE.1"));
    EXPECT_EQ(theirs.keys(), (QStringList{ QStringLiteral("MINE.1.png"), QStringLiteral("MINE.1.xml") }));

    const QString backup = libs.dir.filePath(QStringLiteral("replaced/20260930-120000"));
    QString error;
    ASSERT_TRUE(replaceLocalPart(libs.mine + QStringLiteral("/MINE.1.xml"), theirs, backup, &error))
        << error.toStdString();
    EXPECT_EQ(fileBytes(backup + QStringLiteral("/MINE.1.xml")), leafXml("Me"));
    EXPECT_EQ(fileBytes(backup + QStringLiteral("/MINE.1.png")), QByteArray("\x89PNG-mine"));
    EXPECT_EQ(fileBytes(backup + QStringLiteral("/MINE.1.gif")), QByteArray("GIF89a-mine"));
    EXPECT_EQ(fileBytes(libs.mine + QStringLiteral("/MINE.1.xml")), leafXml("Someone else"));
    EXPECT_EQ(fileBytes(libs.mine + QStringLiteral("/MINE.1.png")), QByteArray("\x89PNG-theirs"));
    // Their part has no .gif, so mine goes rather than mixing the two.
    EXPECT_FALSE(QFile::exists(libs.mine + QStringLiteral("/MINE.1.gif")));
    EXPECT_FALSE(QFile::exists(libs.mine + QStringLiteral("/OTHER.1.xml")));
    // Other parts are left alone.
    EXPECT_EQ(fileBytes(libs.mine + QStringLiteral("/sub/SUB.1.xml")), leafXml("Me"));
    EXPECT_FALSE(QFile::exists(backup + QStringLiteral("/SUB.1.xml")));
}

TEST(LayoutFile, KeepingBothAddsTheLayoutsPartUnderTheNextFreeNumber) {
    TwoLibraries libs;
    EXPECT_EQ(unusedPartKey(QStringLiteral("MINE.1"), libs.library), QStringLiteral("MINE-2.1"));
    writeFile(libs.mine + QStringLiteral("/MINE-2.1.xml"), leafXml("Me"));
    libs.library.scanFile(libs.mine + QStringLiteral("/MINE-2.1.xml"));
    EXPECT_EQ(unusedPartKey(QStringLiteral("MINE.1"), libs.library), QStringLiteral("MINE-3.1"));
    EXPECT_EQ(unusedPartKey(QStringLiteral("KIT.1"), libs.library), QStringLiteral("KIT-2.1"));

    const QMap<QString, QByteArray> files{ { QStringLiteral("MINE.1.xml"), leafXml("Someone else") },
                                           { QStringLiteral("MINE.1.png"), QByteArray("\x89PNG-theirs") },
                                           { QStringLiteral("KIT.1.set.xml"), setXml({ QStringLiteral("STD.1") }) },
                                           { QStringLiteral("SUB.1.xml"), leafXml("x") } };
    const QString dir = libs.dir.filePath(QStringLiteral("layout-parts"));
    EXPECT_EQ(installPartAs(files, QStringLiteral("MINE.1"), QStringLiteral("MINE-3.1"), dir),
              dir + QStringLiteral("/MINE-3.1.xml"));
    EXPECT_EQ(fileBytes(dir + QStringLiteral("/MINE-3.1.xml")), leafXml("Someone else"));
    EXPECT_EQ(fileBytes(dir + QStringLiteral("/MINE-3.1.png")), QByteArray("\x89PNG-theirs"));
    EXPECT_EQ(installPartAs(files, QStringLiteral("KIT.1.set"), QStringLiteral("KIT-2.1.set"), dir),
              dir + QStringLiteral("/KIT-2.1.set.xml"));
    EXPECT_EQ(QDir(dir).entryList(QDir::Files),
              (QStringList{ QStringLiteral("KIT-2.1.set.xml"), QStringLiteral("MINE-3.1.png"),
                            QStringLiteral("MINE-3.1.xml") }));
    // Taken in, the set is a part of its own.
    EXPECT_EQ(libs.library.scanFile(dir + QStringLiteral("/KIT-2.1.set.xml")).toUpper(), QStringLiteral("KIT-2.1"));
    EXPECT_TRUE(libs.library.metadata(QStringLiteral("KIT.1")).has_value());
}

TEST(LayoutFile, RenamingAPartTouchesOnlyThatPart) {
    auto map = mapUsing({ QStringLiteral("MINE.1"), QStringLiteral("STD.1"), QStringLiteral("mine.1") },
                        QStringLiteral("MINE.1"));
    auto& layer = static_cast<core::LayerBrick&>(*map->layers().front());
    core::Group user;  // a group of the user's own has no part number
    layer.groups.push_back(user);
    core::Group kit;
    kit.partNumber = QStringLiteral("KIT.1");
    layer.groups.push_back(kit);

    EXPECT_EQ(renamePartInMap(*map, QStringLiteral("MINE.1"), QStringLiteral("MINE-2.1")), 3);
    EXPECT_EQ(layer.bricks[0].partNumber, QStringLiteral("MINE-2.1"));
    EXPECT_EQ(layer.bricks[1].partNumber, QStringLiteral("STD.1"));
    EXPECT_EQ(layer.bricks[2].partNumber, QStringLiteral("MINE-2.1"));
    EXPECT_EQ(layer.groups[0].partNumber, QStringLiteral("MINE-2.1"));
    EXPECT_TRUE(layer.groups[1].partNumber.isEmpty());
    EXPECT_EQ(layer.groups[2].partNumber, QStringLiteral("KIT.1"));
    EXPECT_EQ(renamePartInMap(*map, QStringLiteral("NONE.1"), QStringLiteral("X.1")), 0);
}

// fixtures/layouts/views.bld-layout, copied from the web repo's
// packages/bbm/tests/fixtures (made by its viewsFixture.test.ts): two
// sheets, a label and two saved views, one fitting the whole layout and one
// keeping an area of one sheet.
static std::vector<core::SavedView> fixtureViews(const QString& town = QStringLiteral("sheet-town")) {
    core::SavedView whole;
    whole.id = QStringLiteral("view-whole");
    whole.name = QStringLiteral("Whole layout");
    whole.grid = true;
    core::SavedView station;
    station.id = QStringLiteral("view-station");
    station.name = QStringLiteral("Station");
    station.fit = false;
    station.rect = QRectF(90, 40, 40, 30);
    station.sheets = QStringList{ town };
    station.grid = false;
    station.labels = false;
    return { whole, station };
}

TEST(LayoutFile, ReadsTheWebsSavedViewsFixture) {
    QTemporaryDir dir;
    const auto read = readLayoutFile(kSource + QStringLiteral("/fixtures/layouts/views.bld-layout"), dir.path());
    ASSERT_TRUE(read.ok()) << read.error.toStdString();
    EXPECT_TRUE(read.warnings.isEmpty()) << read.warnings.join(QLatin1Char('\n')).toStdString();
    ASSERT_EQ(read.map->layers().size(), 2u);
    EXPECT_EQ(read.map->layers()[0]->name, QStringLiteral("Track"));
    EXPECT_EQ(read.map->layers()[1]->name, QStringLiteral("Town"));
    // The web's "sheet-town" isn't a BlueBrick id: it's renumbered on
    // reading, and the view's sheet follows it.
    const QString town = read.map->layers()[1]->guid;
    EXPECT_NE(town, QStringLiteral("sheet-town"));
    EXPECT_EQ(read.map->sidecar.views, fixtureViews(town));
    ASSERT_EQ(read.map->sidecar.anchoredLabels.size(), 1u);
}

// Written again (as Save does) and read back: the same views, unknown
// fields included.
TEST(LayoutFile, KeepsSavedViewsThroughASave) {
    QTemporaryDir dir;
    auto read = readLayoutFile(kSource + QStringLiteral("/fixtures/layouts/views.bld-layout"), dir.path());
    ASSERT_TRUE(read.ok());
    auto views = fixtureViews(read.map->layers()[1]->guid);
    views[1].extras.insert(QStringLiteral("fromANewerBuild"), true);
    read.map->sidecar.views = views;
    const QString path = dir.filePath(QStringLiteral("again.bld-layout"));
    QString error;
    ASSERT_TRUE(writeLayoutFile(*read.map, path, &error)) << error.toStdString();
    const auto again = readLayoutFile(path, dir.path());
    ASSERT_TRUE(again.ok());
    EXPECT_EQ(again.map->sidecar.views, views);

    // A layout whose only fork data is a view still writes sidecar.json.
    read.map->sidecar.anchoredLabels.clear();
    ASSERT_TRUE(writeLayoutFile(*read.map, path, &error));
    EXPECT_EQ(readLayoutFile(path, dir.path()).map->sidecar.views, views);
}

// ---- Where a layout file came from (manifest "source") ----------------------
//
// fixtures/layouts/{web,desktop}-made-source.bld-layout: tight-corner.bbm
// saved by each app as server layout L-42 on collab.example.org, with a
// field this version doesn't know ("futureField"). The web repo has the
// same two files (packages/bbm/tests/fixtures/) and reads both too.

namespace {

LayoutSource sharedSource() {
    return { QStringLiteral("https://collab.example.org"), QStringLiteral("L-42"), QStringLiteral("Show 2026"),
             QStringLiteral("2026-10-01T12:00:00.000Z") };
}

QJsonObject manifestOf(const QByteArray& bytes) {
    const SafeZip zip(bytes);
    const auto* e = zip.find(QStringLiteral("manifest.json"));
    if (!e) return {};
    return QJsonDocument::fromJson(zip.read(*e).value_or(QByteArray())).object();
}

QByteArray readAll(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

}  // namespace

// With BLD_UPDATE_FIXTURES=1, writes the desktop's fixture again.
TEST(LayoutFile, WritesTheDesktopMadeSourceFixtureWhenAsked) {
    if (!qEnvironmentVariableIsSet("BLD_UPDATE_FIXTURES")) GTEST_SKIP() << "set BLD_UPDATE_FIXTURES=1 to write it";
    auto map = fixtureMap();
    LayoutManifestExtras extras{ QJsonObject{ { QStringLiteral("futureField"), QJsonObject{ { QStringLiteral("kept"), true } } } },
                                 sharedSource() };
    QString error;
    ASSERT_TRUE(writeLayoutFile(*map, kSource + QStringLiteral("/fixtures/layouts/desktop-made-source.bld-layout"), &error,
                                nullptr, {}, extras))
        << error.toStdString();
}

TEST(LayoutFile, WritesASourceOnlyForAServerLayout) {
    auto map = fixtureMap();
    QString error;
    const QJsonObject local = manifestOf(layoutFileBytes(*map, &error));
    EXPECT_FALSE(local.contains(QStringLiteral("source")));
    const QJsonObject server = manifestOf(layoutFileBytes(*map, &error, nullptr, {}, { {}, sharedSource() }));
    EXPECT_EQ(server.value(QStringLiteral("source")).toObject(), sharedSource().toJson());
    EXPECT_EQ(server.value(QStringLiteral("format")).toString(), QStringLiteral("bld-layout"));
}

TEST(LayoutFile, ReadsTheSourceFromTheWebAndTheDesktopFixturesAlike) {
    QTemporaryDir dir;
    const QString fixtures = kSource + QStringLiteral("/fixtures/layouts/");
    const auto expected = bbmOf(*fixtureMap());
    for (const char* name : { "web-made-source.bld-layout", "desktop-made-source.bld-layout" }) {
        const auto r = readLayoutFile(fixtures + QLatin1String(name), dir.path());
        ASSERT_TRUE(r.ok()) << name << ": " << r.error.toStdString();
        EXPECT_TRUE(r.warnings.isEmpty()) << name;
        ASSERT_TRUE(r.source) << name;
        EXPECT_EQ(*r.source, sharedSource()) << name;
        EXPECT_EQ(r.manifest.value(QStringLiteral("futureField")).toObject().value(QStringLiteral("kept")), QJsonValue(true))
            << name;
        EXPECT_EQ(bbmOf(*r.map), expected) << name;
    }
}

TEST(LayoutFile, KeepsTheSourceAndUnknownFieldsWhenSavedAgain) {
    QTemporaryDir dir;
    const auto r = readLayoutFile(kSource + QStringLiteral("/fixtures/layouts/web-made-source.bld-layout"), dir.path());
    ASSERT_TRUE(r.ok());
    QJsonObject keep = r.manifest;
    keep[QStringLiteral("version")] = 99;  // its own fields are always this version's
    QString error;
    const QByteArray again = layoutFileBytes(*r.map, &error, nullptr, {}, { keep, r.source });
    const QJsonObject m = manifestOf(again);
    EXPECT_EQ(m.value(QStringLiteral("futureField")).toObject().value(QStringLiteral("kept")), QJsonValue(true));
    EXPECT_EQ(m.value(QStringLiteral("version")).toInt(), kLayoutFileVersion);
    EXPECT_TRUE(m.value(QStringLiteral("generator")).toString().contains(QStringLiteral("(desktop)")));
    const auto back = readLayoutFileBytes(again, dir.path());
    ASSERT_TRUE(back.source);
    EXPECT_EQ(*back.source, sharedSource());
    // A kept manifest's stale source never outlives a save without one.
    const QJsonObject local = manifestOf(layoutFileBytes(*r.map, &error, nullptr, {}, { keep, std::nullopt }));
    EXPECT_FALSE(local.contains(QStringLiteral("source")));
    EXPECT_TRUE(local.contains(QStringLiteral("futureField")));
}

// A reader that doesn't know "source" sees the same layout as one that does.
TEST(LayoutFile, OpensTheSameWithTheSourceStripped) {
    QTemporaryDir dir;
    const QByteArray bytes = readAll(kSource + QStringLiteral("/fixtures/layouts/desktop-made-source.bld-layout"));
    ASSERT_FALSE(bytes.isEmpty());
    const SafeZip zip(bytes);
    ZipWriter stripped;
    for (const auto& e : zip.entries()) {
        QByteArray data = zip.read(e).value_or(QByteArray());
        if (e.name == QLatin1String("manifest.json")) {
            QJsonObject m = QJsonDocument::fromJson(data).object();
            m.remove(QStringLiteral("source"));
            data = QJsonDocument(m).toJson(QJsonDocument::Compact);
        }
        stripped.add(e.name, data);
    }
    const auto a = readLayoutFileBytes(bytes, dir.filePath(QStringLiteral("a")));
    const auto b = readLayoutFileBytes(stripped.finish(), dir.filePath(QStringLiteral("b")));
    ASSERT_TRUE(a.ok() && b.ok());
    EXPECT_FALSE(b.source);
    EXPECT_EQ(bbmOf(*b.map), bbmOf(*a.map));
    EXPECT_EQ(b.warnings, a.warnings);
}

TEST(LayoutFile, IgnoresASourceThatIsntWholeOrSensible) {
    const auto parse = [](const QJsonValue& v) { return LayoutSource::fromJson(v); };
    EXPECT_FALSE(parse(QJsonValue()));
    EXPECT_FALSE(parse(QStringLiteral("https://x.org")));
    EXPECT_FALSE(parse(QJsonObject{ { QStringLiteral("server"), QStringLiteral("javascript:alert(1)") },
                                    { QStringLiteral("layoutId"), QStringLiteral("L") } }));
    EXPECT_FALSE(parse(QJsonObject{ { QStringLiteral("server"), QStringLiteral("ftp://x.org") },
                                    { QStringLiteral("layoutId"), QStringLiteral("L") } }));
    EXPECT_FALSE(parse(QJsonObject{ { QStringLiteral("server"), QStringLiteral("https://x.org") } }));
    EXPECT_FALSE(parse(QJsonObject{ { QStringLiteral("server"), QStringLiteral("https://x.org") },
                                    { QStringLiteral("layoutId"), QStringLiteral("  ") } }));
    const auto s = parse(QJsonObject{ { QStringLiteral("server"), QStringLiteral("HTTPS://X.org:8443/some/page/") },
                                      { QStringLiteral("layoutId"), QStringLiteral("L") },
                                      { QStringLiteral("title"), 5 } });
    ASSERT_TRUE(s);
    EXPECT_EQ(s->server, QStringLiteral("https://x.org:8443"));
    EXPECT_EQ(s->title, QString());
}

// Saving twice with no edit gives the same bytes, for every fixture: a
// layout file used to change on every save (a module's members were written
// in the order of a set, which differs from one reading to the next).
TEST(LayoutFile, SavingTwiceGivesTheSameBytes) {
    QStringList fixtures;
    for (const char* dir : { "/fixtures/layouts", "/fixtures/bbm-corpus", "/fixtures/bluebrick-oracle" })
        for (const QFileInfo& f :
             QDir(kSource + QLatin1String(dir))
                 .entryInfoList({ QStringLiteral("*.bld-layout"), QStringLiteral("*.bbm") }, QDir::Files))
            fixtures << f.absoluteFilePath();
    ASSERT_GE(fixtures.size(), 20);
    QTemporaryDir dir;
    const QString assets = dir.filePath(QStringLiteral("assets"));
    for (const QString& fixture : fixtures) {
        SCOPED_TRACE(fixture.toStdString());
        std::unique_ptr<core::Map> map;
        if (isLayoutFile(fixture)) {
            auto r = readLayoutFile(fixture, assets);
            ASSERT_TRUE(r.ok()) << r.error.toStdString();
            map = std::move(r.map);
        } else {
            auto r = saveload::readBbm(fixture);
            ASSERT_TRUE(r.ok()) << r.error.toStdString();
            map = std::move(r.map);
        }
        QString error;
        const QByteArray first = layoutFileBytes(*map, &error, nullptr, {}, {});
        ASSERT_FALSE(first.isEmpty()) << error.toStdString();
        // Read back and saved again, as the next Save after opening it does.
        auto again = readLayoutFileBytes(first, assets);
        ASSERT_TRUE(again.ok()) << again.error.toStdString();
        const QByteArray second = layoutFileBytes(*again.map, &error, nullptr, {}, {});
        EXPECT_TRUE(first == second) << "the second save differs";
        // A .bbm the same way.
        QBuffer a, b;
        a.open(QIODevice::WriteOnly);
        b.open(QIODevice::WriteOnly);
        ASSERT_TRUE(saveload::writeBbm(*map, a).ok);
        ASSERT_TRUE(saveload::writeBbm(*again.map, b).ok);
        EXPECT_TRUE(a.data() == b.data()) << "the .bbm differs";
    }
}

// The members of a module in a file are in order, numbers by value.
TEST(LayoutFile, ModuleMembersAreWrittenInOrder) {
    core::Sidecar sidecar;
    core::Module m;
    m.id = QStringLiteral("m1");
    for (const char* id : { "30", "4", "100", "12", "7" }) m.memberIds.insert(QString::fromLatin1(id));
    sidecar.modules.push_back(m);
    const QJsonObject json = saveload::sidecarToJson(sidecar);
    QStringList members;
    for (const auto& v : json.value(QStringLiteral("modules"))
                             .toArray()[0]
                             .toObject()
                             .value(QStringLiteral("members"))
                             .toArray())
        members << v.toString();
    EXPECT_EQ(members, (QStringList{ QStringLiteral("4"), QStringLiteral("7"), QStringLiteral("12"),
                                     QStringLiteral("30"), QStringLiteral("100") }));
}

// Switch settings (trains design Phase 1) travel in the file's sidecar.json
// and come back when it opens; the .bbm inside is untouched by them.
TEST(LayoutFile, KeepsTheSwitchSettings) {
    QTemporaryDir dir;
    auto map = fixtureMap();
    ASSERT_TRUE(map);
    const QByteArray bbmBefore = bbmOf(*map);
    map->sidecar.switchStates = { { QStringLiteral("17/0"), 2 }, { QStringLiteral("23/1"), 0 } };
    const QString path = dir.filePath(QStringLiteral("switches.bld-layout"));
    QString error;
    ASSERT_TRUE(writeLayoutFile(*map, path, &error)) << error.toStdString();
    const auto read = readLayoutFile(path, dir.filePath(QStringLiteral("assets")));
    ASSERT_TRUE(read.ok()) << read.error.toStdString();
    EXPECT_EQ(read.map->sidecar.switchStates, map->sidecar.switchStates);
    EXPECT_EQ(bbmOf(*read.map), bbmBefore);
}
