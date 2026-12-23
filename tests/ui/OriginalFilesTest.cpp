// The files a layout's modules, parts and picture were made from: a layout,
// a part file and a server get their names; where they are stays with this
// computer (core/OriginalFiles.h), which goes on finding them.

#include "ui/FileBackups.h"
#include "ui/ImportPipeline.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/ModuleLibraryMenu.h"
#include "ui/UpdateCheck.h"
#include "core/LayerBrick.h"
#include "core/Map.h"
#include "core/OriginalFiles.h"
#include "core/PathPlace.h"
#include "import/LayoutFile.h"
#include "import/PartsZip.h"
#include "import/zip/SafeZip.h"
#include "import/zip/ZipWriter.h"
#include "parts/PartsLibrary.h"
#include "saveload/SidecarIO.h"

#include "DialogAnswers.h"

#include <gtest/gtest.h>

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

#include <memory>

using namespace bld;
namespace originals = core::originals;

namespace {

// The folder everything is in: found nowhere but on this computer.
const QString kFolder = QStringLiteral("Quillfolder");

class Win : public ui::MainWindow {
public:
    using ui::MainWindow::MainWindow;
    using ui::MainWindow::moduleLibraryInfo;
};

void write(const QString& path, const QByteArray& bytes) {
    ASSERT_TRUE(QDir().mkpath(QFileInfo(path).absolutePath()));
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

QByteArray read(const QString& path) {
    QFile f(path);
    EXPECT_TRUE(f.open(QIODevice::ReadOnly)) << path.toStdString();
    return f.readAll();
}

// A layout file's entries, unpacked, one after the other.
QByteArray unpacked(const QString& path) {
    const auto zip = import::SafeZip::open(path);
    EXPECT_TRUE(zip.has_value());
    QByteArray all;
    if (zip)
        for (const auto& e : zip->entries()) all += e.name.toUtf8() + '\n' + zip->read(e).value_or(QByteArray()) + '\n';
    return all;
}

class OriginalFiles : public ::testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        ui::UpdateCheck::setCheckAtStartupEnabled(false);
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
        QSettings().remove(QStringLiteral("files"));
        QSettings().remove(QStringLiteral("modules/libraryPath"));
        folder_ = dir_.filePath(kFolder);
        ASSERT_TRUE(QDir().mkpath(folder_));
        ASSERT_TRUE(QFile::copy(QStringLiteral(BLD_SOURCE_DIR "/fixtures/bbm-corpus/tight-corner.bbm"), in("yard.bbm")));
        QImage red(64, 64, QImage::Format_RGB32);
        red.fill(QColor(230, 20, 20));
        ASSERT_TRUE(red.save(in("hall.png")));
        start();
    }
    void TearDown() override {
        core::paths::openProbe() = nullptr;
        stop();
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation)).removeRecursively();
        QStandardPaths::setTestModeEnabled(false);
    }
    void start() {
        parts_ = std::make_unique<parts::PartsLibrary>();
        window_ = std::make_unique<Win>(*parts_);
        window_->resize(900, 600);
        window_->show();
        view_ = window_->findChild<ui::MapView*>();
        ASSERT_NE(view_, nullptr);
    }
    void stop() {
        if (view_) view_->undoStack()->setClean();
        window_.reset();
        parts_.reset();
        view_ = nullptr;
    }
    void restart() {
        stop();
        start();
    }
    QString in(const char* name) const { return folder_ + QLatin1Char('/') + QLatin1String(name); }
    core::Sidecar& sidecar() { return view_->currentMap()->sidecar; }

    // The layout with a module from yard.bbm over the picture hall.png.
    void fill() {
        core::Module yard;
        yard.id = QStringLiteral("yard");
        yard.name = QStringLiteral("Yard");
        yard.sourceFile = in("yard.bbm");
        for (const auto& l : view_->currentMap()->layers())
            if (l->kind() == core::LayerKind::Brick && yard.memberIds.isEmpty())
                for (const auto& b : static_cast<const core::LayerBrick&>(*l).bricks) yard.memberIds.insert(b.guid);
        sidecar().modules = { yard };
        sidecar().backgroundImagePath = in("hall.png");
        view_->undoStack()->push(new QUndoCommand(QStringLiteral("a change")));
    }
    void save() {
        Answers keep{ { click(QStringLiteral("Keep .bbm")) } };
        keep.during([&] { QMetaObject::invokeMethod(window_.get(), "onSave", Qt::DirectConnection); });
        EXPECT_TRUE(view_->undoStack()->isClean());
    }
    // A layout on disk as an older version wrote it: with paths.
    QString older(const QString& name, const QString& module, const QString& picture) {
        const QString bbm = dir_.filePath(name);
        QFile::remove(bbm);
        EXPECT_TRUE(QFile::copy(QStringLiteral(BLD_SOURCE_DIR "/fixtures/bbm-corpus/tight-corner.bbm"), bbm));
        core::Sidecar s;
        core::Module m;
        m.id = QStringLiteral("old-yard");
        m.name = QStringLiteral("Yard");
        s.modules = { m };
        QJsonObject o = saveload::sidecarToJson(s);
        QJsonObject record = o.value(QLatin1String("modules")).toArray()[0].toObject();
        record.insert(QStringLiteral("sourceFile"), module);
        o.insert(QStringLiteral("modules"), QJsonArray{ record });
        o.insert(QStringLiteral("backgroundImage"), QJsonObject{ { QStringLiteral("path"), picture }, { QStringLiteral("opacity"), 1.0 } });
        o.insert(QStringLiteral("bbmHashSha256"), QString::fromLatin1(saveload::sha256Hex(read(bbm))));
        write(saveload::sidecarPathFor(bbm), QJsonDocument(o).toJson());
        return bbm;
    }

    QTemporaryDir dir_;
    QString folder_;
    std::unique_ptr<parts::PartsLibrary> parts_;
    std::unique_ptr<Win> window_;
    ui::MapView* view_ = nullptr;
};

}  // namespace

TEST(OriginalFilesNames, ANameOfAnyPath) {
    for (const char* path : { "/home/kim/a/yard.bbm", "C:\\Users\\kim\\yard.bbm", "\\\\nas\\kim\\yard.bbm", "C:yard.bbm", "../kim/yard.bbm",
                              "file:///home/kim/yard.bbm", "/home/kim/yard.bbm/", "C:\\kim/yard.bbm" }) {
        EXPECT_EQ(originals::nameOf(QString::fromLatin1(path)), QStringLiteral("yard.bbm")) << path;
        EXPECT_TRUE(originals::isPath(QString::fromLatin1(path))) << path;
    }
    for (const char* name : { "", "yard.bbm", "Yard v1.5.bbm", "https://bricks.example/modules/m1" }) {
        EXPECT_EQ(originals::nameOf(QString::fromLatin1(name)), QString::fromLatin1(name));
        EXPECT_FALSE(originals::isPath(QString::fromLatin1(name))) << name;
    }
}

TEST_F(OriginalFiles, ALayoutFileHoldsNames) {
    const QString bbm = dir_.filePath(QStringLiteral("layout.bbm"));
    ASSERT_TRUE(QFile::copy(in("yard.bbm"), bbm));
    ASSERT_TRUE(window_->openFile(bbm));
    fill();
    // A part made from a model, as an older version wrote it.
    parts::PartsLibrary lib;
    const QString own = dir_.filePath(QStringLiteral("parts"));
    write(own + QStringLiteral("/MINE.1.xml"),
          "<part><ImportSource><SourcePath>" + in("station.io").toUtf8() + "</SourcePath></ImportSource></part>");
    QImage(16, 16, QImage::Format_ARGB32).save(own + QStringLiteral("/MINE.1.gif"), "PNG");
    lib.addSearchPath(own);
    lib.scan();
    core::Map& map = *view_->currentMap();
    for (auto& l : map.layers())
        if (l->kind() == core::LayerKind::Brick) static_cast<core::LayerBrick&>(*l).bricks.front().partNumber = QStringLiteral("MINE.1");
    const auto files = import::layoutPartFiles(map, lib, QString());
    ASSERT_TRUE(files.contains(QStringLiteral("MINE.1.xml")));

    const QString picture = map.sidecar.backgroundImagePath;
    for (const QString& background : { picture, in("gone.png"), in("yard.bbm") }) {
        map.sidecar.backgroundImagePath = background;
        const QString path = dir_.filePath(QStringLiteral("out.bld-layout"));
        QString error;
        QStringList warnings;
        ASSERT_TRUE(import::writeLayoutFile(map, path, &error, &warnings, files)) << error.toStdString();
        const QByteArray all = unpacked(path);
        EXPECT_FALSE(all.contains(kFolder.toUtf8())) << background.toStdString();
        EXPECT_TRUE(all.contains("yard.bbm"));
        EXPECT_TRUE(all.contains("<SourcePath>station.io</SourcePath>"));
        // Opened here again, the part is the one there is.
        const auto back = import::readLayoutFile(path, dir_.path());
        EXPECT_TRUE(import::installLayoutParts(back.partFiles, dir_.filePath(QStringLiteral("other")), lib).differing.isEmpty());
    }
    // What goes to a server with the layout.
    EXPECT_FALSE(QJsonDocument(saveload::sidecarToJson(map.sidecar)).toJson().contains(kFolder.toUtf8()));
    view_->undoStack()->setClean();
}

TEST_F(OriginalFiles, ABbmsFilesAreFoundAgainAlsoInACopyWithAnotherName) {
    const QString bbm = dir_.filePath(QStringLiteral("layout.bbm"));
    ASSERT_TRUE(QFile::copy(in("yard.bbm"), bbm));
    const QByteArray before = read(bbm);
    ASSERT_TRUE(window_->openFile(bbm));
    fill();
    save();
    EXPECT_FALSE(read(saveload::sidecarPathFor(bbm)).contains(kFolder.toUtf8()));
    EXPECT_FALSE(read(bbm).contains(kFolder.toUtf8()));
    EXPECT_EQ(read(bbm), before);

    const QString copy = dir_.filePath(QStringLiteral("spring show.bbm"));
    ASSERT_TRUE(QFile::copy(bbm, copy));
    ASSERT_TRUE(QFile::copy(saveload::sidecarPathFor(bbm), saveload::sidecarPathFor(copy)));
    for (const QString& path : { bbm, copy }) {
        restart();
        ASSERT_TRUE(window_->openFile(path));
        EXPECT_EQ(sidecar().backgroundImagePath, in("hall.png"));
        ASSERT_EQ(sidecar().modules.size(), 1u);
        EXPECT_EQ(sidecar().modules.front().sourceFile, in("yard.bbm"));
        QStringList actions;
        for (const auto& e : window_->moduleLibraryInfo(sidecar().modules.front()).entries) actions << e.action;
        EXPECT_TRUE(actions.contains(QStringLiteral("pull"))) << actions.join(QLatin1Char(' ')).toStdString();
        EXPECT_FALSE(actions.contains(QStringLiteral("choose-file")));
    }
    // The same names in someone else's layout are theirs.
    const QString theirs = older(QStringLiteral("theirs.bbm"), QStringLiteral("yard.bbm"), QStringLiteral("hall.png"));
    QFile map(theirs);
    ASSERT_TRUE(map.open(QIODevice::Append));
    map.write("\n");
    map.close();
    QByteArray side = read(saveload::sidecarPathFor(theirs));
    side.replace(saveload::sha256Hex(before), saveload::sha256Hex(read(theirs)));
    write(saveload::sidecarPathFor(theirs), side);
    ASSERT_TRUE(window_->openFile(theirs));
    EXPECT_EQ(sidecar().backgroundImagePath, QStringLiteral("hall.png"));
    EXPECT_EQ(sidecar().modules.front().sourceFile, QStringLiteral("yard.bbm"));
}

TEST_F(OriginalFiles, APathThatCameWithALayoutIsntOpened) {
    const QString bbm = older(QStringLiteral("club.bbm"), in("yard.bbm"), in("hall.png"));
    QStringList asked;
    core::paths::openProbe() = [&](const QString& path) { asked << path; };
    ASSERT_TRUE(window_->openFile(bbm));
    view_->grab();
    window_->moduleLibraryInfo(sidecar().modules.front());
    core::paths::openProbe() = nullptr;
    EXPECT_TRUE(asked.isEmpty()) << asked.join(QLatin1Char(' ')).toStdString();
    EXPECT_EQ(sidecar().backgroundImagePath, QStringLiteral("hall.png"));
    EXPECT_EQ(sidecar().modules.front().sourceFile, QStringLiteral("yard.bbm"));
    QStringList actions;
    for (const auto& e : window_->moduleLibraryInfo(sidecar().modules.front()).entries) actions << e.action;
    EXPECT_TRUE(actions.contains(QStringLiteral("choose-file")));
    // Opening changed nothing; the next save writes names.
    EXPECT_TRUE(read(saveload::sidecarPathFor(bbm)).contains(kFolder.toUtf8()));
    view_->undoStack()->push(new QUndoCommand(QStringLiteral("a change")));
    save();
    EXPECT_FALSE(read(saveload::sidecarPathFor(bbm)).contains(kFolder.toUtf8()));
}

TEST_F(OriginalFiles, AnOlderLayoutSavedHereKeepsItsFiles) {
    const QString bbm = older(QStringLiteral("mine.bbm"), in("yard.bbm"), in("hall.png"));
    // Saved over here before: there is an earlier save of it.
    ASSERT_TRUE(ui::FileBackups::keepBeforeSaving(bbm));
    ASSERT_TRUE(window_->openFile(bbm));
    EXPECT_EQ(sidecar().backgroundImagePath, in("hall.png"));
    EXPECT_EQ(sidecar().modules.front().sourceFile, in("yard.bbm"));
    view_->undoStack()->push(new QUndoCommand(QStringLiteral("a change")));
    save();
    EXPECT_FALSE(read(saveload::sidecarPathFor(bbm)).contains(kFolder.toUtf8()));
    restart();
    ASSERT_TRUE(window_->openFile(bbm));
    EXPECT_EQ(sidecar().backgroundImagePath, in("hall.png"));
    EXPECT_EQ(sidecar().modules.front().sourceFile, in("yard.bbm"));
    // Someone else's version of that file, put in its place: other paths.
    older(QStringLiteral("mine.bbm"), in("other.bbm"), in("other.png"));
    ASSERT_TRUE(window_->openFile(bbm));
    EXPECT_EQ(sidecar().backgroundImagePath, QStringLiteral("other.png"));
    EXPECT_EQ(sidecar().modules.front().sourceFile, QStringLiteral("other.bbm"));
}

TEST_F(OriginalFiles, AFileInYourModuleLibraryIsYours) {
    QSettings().setValue(QStringLiteral("modules/libraryPath"), folder_);
    ASSERT_TRUE(window_->openFile(older(QStringLiteral("older.bbm"), in("yard.bbm"), in("hall.png"))));
    EXPECT_EQ(sidecar().modules.front().sourceFile, in("yard.bbm"));
    EXPECT_EQ(sidecar().backgroundImagePath, QStringLiteral("hall.png"));
    QSettings().remove(QStringLiteral("modules/libraryPath"));
}

TEST_F(OriginalFiles, APartFindsItsModelAfterARestart) {
    const QString model = in("station.ldr");
    write(model, "0 Station\n");
    ui::PreparedPart p;
    p.source = model;
    p.sprite = QImage(32, 16, QImage::Format_ARGB32);
    p.sprite.fill(Qt::red);
    p.widthStuds = 4;
    p.heightStuds = 2;
    const QString own = dir_.filePath(QStringLiteral("parts"));
    QString error;
    const QString key = ui::writeImportedPart(p, QStringLiteral("Station"), own, {}, false, &error);
    ASSERT_FALSE(key.isEmpty()) << error.toStdString();
    const QByteArray xml = read(own + QLatin1Char('/') + key + QStringLiteral(".xml"));
    EXPECT_FALSE(xml.contains(kFolder.toUtf8()));
    EXPECT_TRUE(xml.contains("<SourcePath>station.ldr</SourcePath>"));
    const auto source = [&] {
        parts::PartsLibrary lib;
        lib.addSearchPath(own);
        lib.scan();
        const auto meta = lib.metadata(key);
        return meta && meta->importSource ? meta->importSource->path : QString();
    };
    EXPECT_EQ(source(), QStringLiteral("station.ldr"));
    originals::remember(originals::partKey(key, model, QFileInfo(model).lastModified()), model);
    EXPECT_EQ(source(), model);
}

TEST_F(OriginalFiles, PartsFromAZipHaveNames) {
    import::ZipWriter zip;
    zip.add(QStringLiteral("Pack/P.1.xml"), "<part><ImportSource><SourcePath>C:\\Quillfolder\\p.io</SourcePath></ImportSource></part>");
    zip.add(QStringLiteral("Pack/P.1.gif"), "GIF89a");
    const QString path = dir_.filePath(QStringLiteral("pack.zip"));
    write(path, zip.finish());
    const QString root = dir_.filePath(QStringLiteral("library"));
    const auto added = import::addPartsFromZip(path, root);
    ASSERT_TRUE(added.ok) << added.error.toStdString();
    EXPECT_TRUE(read(root + QStringLiteral("/Pack/P.1.xml")).contains("<SourcePath>p.io</SourcePath>"));
}

TEST_F(OriginalFiles, OnlySoManyAreKept) {
    for (int i = 0; i < originals::kMaxPictures + 20; ++i)
        originals::remember(originals::pictureKey(QStringLiteral("map:%1").arg(i, 5, 10, QLatin1Char('0')), in("hall.png")), in("hall.png"));
    originals::remember(originals::moduleKey(QStringLiteral("m"), in("yard.bbm")), in("yard.bbm"));
    int kept = 0;
    for (int i = 0; i < originals::kMaxPictures + 20; ++i)
        kept += originals::find(originals::pictureKey(QStringLiteral("map:%1").arg(i, 5, 10, QLatin1Char('0')), in("hall.png"))).isEmpty() ? 0 : 1;
    EXPECT_EQ(kept, originals::kMaxPictures);
    EXPECT_EQ(originals::find(originals::moduleKey(QStringLiteral("m"), QStringLiteral("yard.bbm"))), in("yard.bbm"));
}
