// HD packs: sharper pictures for the parts of a library, which never change
// a part's size, its connections or anything saved.
//   - which parts get one (PartsLibrary::hdLevels);
//   - a downloaded pack is checked before it's installed (HdPackStore);
//   - the Download Center's "HD pictures": hidden while there is nothing,
//     install, update, on and off, credits, remove, a pack without its parts;
//   - the journey: get a pack, the open map, prints and pictures show it,
//     and the .bbm is the same to the byte.
// BLD_HD_SHOTS=<dir>: pictures for review. BLD_HD_BENCH=<folder with packs
// from make_packs.py> BLD_PARTS=<library>: memory and drawing times.

#include "../sync/FakeHttp.h"
#include "DialogAnswers.h"

#include "core/LayerBrick.h"
#include "core/Map.h"
#include "import/GifWriter.h"
#include "import/zip/SafeZip.h"
#include "import/zip/ZipWriter.h"
#include "parts/PartsLibrary.h"
#include "saveload/BbmReader.h"
#include "saveload/BbmWriter.h"
#include "ui/ConfirmDialog.h"
#include "ui/DownloadCenterDialog.h"
#include "ui/HdPackStore.h"
#include "ui/HdPacksSection.h"
#include "ui/LibraryPathsDialog.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/ModuleThumbnail.h"
#include "ui/SavedViews.h"
#include "ui/UpdateCheck.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QBuffer>
#include <QCheckBox>
#include <QCryptographicHash>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGraphicsScene>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QProxyStyle>
#include <QScopeGuard>
#include <QTest>
#include <QTextBrowser>
#include <QTranslator>

#include <cstdio>

using namespace bld;

namespace {

const QColor kOwn(0, 0, 255), kHd(0, 200, 0);
const QSize kSize(136, 64);  // a straight track's .gif

void put(const QString& path, const QByteArray& bytes) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(bytes);
}

QByteArray get(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QByteArray sha(const QByteArray& bytes) { return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex(); }

QByteArray png(QSize size, const QColor& color) {
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    QByteArray bytes;
    QBuffer b(&bytes);
    b.open(QIODevice::WriteOnly);
    image.save(&b, "PNG");
    return bytes;
}

// A part as BlueBrick's packages have it: a .gif at 8 px a stud.
void putPart(const QString& dir, const QString& stem, QSize size = kSize, const QByteArray& more = {},
             const QColor& color = kOwn) {
    put(dir + QLatin1Char('/') + stem + QStringLiteral(".xml"),
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n<part>\n<Author>A</Author>\n" + more + "</part>\n");
    QImage image(size, QImage::Format_RGB32);
    image.fill(color);
    ASSERT_TRUE(import::writeGif(image, dir + QLatin1Char('/') + stem + QStringLiteral(".gif")));
}

void putPackage(const QString& root, const QString& name) {
    put(root + QLatin1Char('/') + name + QStringLiteral("/config/About.txt"), "version=99.0\n");  // newer than the bundled one, if there is one
}

QJsonObject packJson(const QString& parent, const QString& version, const QHash<QString, QByteArray>& of) {
    QJsonObject pictures;
    for (auto it = of.cbegin(); it != of.cend(); ++it)
        pictures.insert(it.key(), QJsonObject{ { "credits", QJsonArray{ 0 } }, { "of", QString::fromLatin1(it.value()) } });
    return { { "format", 1 },
             { "kind", "hd-pictures" },
             { "id", QStringLiteral("hd-") + parent.toLower() },
             { "name", parent + QStringLiteral(" HD") },
             { "parent", parent },
             { "version", version },
             { "credits", QJsonArray{ QJsonObject{ { "author", "Ann Author" },
                                                   { "license", "CC BY 4.0" },
                                                   { "source", "https://example.com/ann" },
                                                   { "changes", "Drawn from above" } } } },
             { "pictures", pictures } };
}

QByteArray bytesOf(const QJsonObject& o) { return QJsonDocument(o).toJson(); }

QByteArray zipOf(const QJsonObject& info, const QList<std::pair<QString, QByteArray>>& files) {
    import::ZipWriter zip;
    zip.add(QStringLiteral("pack.json"), bytesOf(info));
    for (const auto& [name, bytes] : files) zip.add(name, bytes);
    return zip.finish();
}

ui::HdPackOffer offerFor(const QJsonObject& info, const QByteArray& zip) {
    ui::HdPackOffer o;
    o.id = info["id"].toString();
    o.name = info["name"].toString();
    o.parent = info["parent"].toString();
    o.version = info["version"].toString();
    o.size = zip.size();
    o.sha256 = QString::fromLatin1(sha(zip));
    return o;
}

int count(const QImage& image, const QColor& color) {
    int n = 0;
    for (int y = 0; y < image.height(); ++y)
        for (int x = 0; x < image.width(); ++x) {
            const QColor c = image.pixelColor(x, y);
            n += std::abs(c.red() - color.red()) < 3 && std::abs(c.green() - color.green()) < 3
                 && std::abs(c.blue() - color.blue()) < 3;
        }
    return n;
}

// A library with Track/2865.8, and a pack for it installed in store_.
class HdPictures : public ::testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        QSettings().remove(QStringLiteral("hdPacks/off"));
        library_ = dir_.filePath(QStringLiteral("library"));
        putPackage(library_, QStringLiteral("Track"));
        putPart(library_ + QStringLiteral("/Track"), QStringLiteral("2865.8"));
        gif_ = get(library_ + QStringLiteral("/Track/2865.8.gif"));
        info_ = packJson(QStringLiteral("Track"), QStringLiteral("1.0"), { { QStringLiteral("2865.8"), sha(gif_) } });
        zip_ = zipOf(info_, { { QStringLiteral("2865.8.png"), png(kSize * 4, kHd) } });
    }
    void TearDown() override { QStandardPaths::setTestModeEnabled(false); }

    // The library with the pack on, read again.
    void read(parts::PartsLibrary& lib, const QStringList& own = {}) {
        lib.setSearchPaths({ library_ });
        lib.scan();
        lib.setHdPacks(store_.shown(), own);
    }
    bool hasHd(const QString& key, const QStringList& own = {}) {
        parts::PartsLibrary lib;
        read(lib, own);
        return bool(lib.hdLevels(key));
    }

    QTemporaryDir dir_;
    QString library_;
    QByteArray gif_, zip_;
    QJsonObject info_;
    ui::HdPackStore store_{ dir_.filePath(QStringLiteral("hd-packs")) };
};

}  // namespace

TEST_F(HdPictures, APartShowsItsHdPictureAtEverySize) {
    QString error;
    ASSERT_TRUE(store_.install(zip_, offerFor(info_, zip_), &error)) << error.toStdString();
    parts::PartsLibrary lib;
    read(lib);
    const auto hd = lib.hdLevels(QStringLiteral("2865.8"));
    ASSERT_TRUE(hd);
    // Never more than twice the pixels drawn, however far out.
    EXPECT_EQ(lib.hdPixmap(*hd, 2).size(), kSize / 4);
    EXPECT_EQ(lib.hdPixmap(*hd, 3).size(), kSize / 2);
    EXPECT_EQ(lib.hdPixmap(*hd, 0.16).size(), QSize(4, 2));
    EXPECT_EQ(lib.hdPixmap(*hd, 0).size(), QSize(2, 1));
    EXPECT_EQ(lib.hdPixmap(*hd, 5).size(), kSize);
    EXPECT_EQ(lib.hdPixmap(*hd, 8).size(), kSize);
    EXPECT_EQ(lib.hdPixmap(*hd, 12).size(), kSize * 2);
    EXPECT_EQ(lib.hdPixmap(*hd, 32).size(), kSize * 4);
    EXPECT_EQ(lib.hdPixmap(*hd, 100).size(), kSize * 4);
    EXPECT_EQ(lib.picture(QStringLiteral("2865.8"), 100).toImage().pixelColor(5, 5), kHd);
    const parts::PartsLibrary::WithoutHd own(lib);
    EXPECT_FALSE(lib.hdLevels(QStringLiteral("2865.8")));
    EXPECT_EQ(lib.picture(QStringLiteral("2865.8"), 100).toImage().pixelColor(5, 5), kOwn);
}

// A part's size, its hull and outline and where it is drawn come from its own
// picture, so nothing that is saved can change.
TEST_F(HdPictures, NothingMeasuredOnAPartChanges) {
    const QString hull = QStringLiteral("2866.8");
    putPart(library_ + QStringLiteral("/Track"), hull, QSize(40, 24),
            "<hull><point><x>3</x><y>2</y></point><point><x>30</x><y>4</y></point><point><x>12</x><y>20</y></point></hull>\n");
    const QJsonObject info = packJson(QStringLiteral("Track"), QStringLiteral("1.0"),
                                      { { QStringLiteral("2865.8"), sha(gif_) },
                                        { hull, sha(get(library_ + QStringLiteral("/Track/2866.8.gif"))) } });
    const QByteArray zip = zipOf(info, { { QStringLiteral("2865.8.png"), png(kSize * 4, kHd) },
                                         { QStringLiteral("2866.8.png"), png(QSize(160, 96), kHd) } });
    ASSERT_TRUE(store_.install(zip, offerFor(info, zip), nullptr));
    parts::PartsLibrary with, without;
    read(with);
    without.setSearchPaths({ library_ });
    without.scan();
    for (const QString& key : { QStringLiteral("2865.8"), hull }) {
        ASSERT_TRUE(with.hdLevels(key)) << key.toStdString();
        EXPECT_EQ(with.pixmap(key).toImage(), without.pixmap(key).toImage());
        EXPECT_EQ(with.metadata(key)->pxPerStud, 8);
        EXPECT_EQ(with.hullPolygonStuds(key), without.hullPolygonStuds(key));
        EXPECT_EQ(with.outlineStuds(key), without.outlineStuds(key));
        for (const double angle : { 0.0, 22.5, 90.0, 211.0 }) {
            const auto a = with.footprint(key, angle), b = without.footprint(key, angle);
            ASSERT_TRUE(a && b);
            EXPECT_EQ(a->size, b->size);
            EXPECT_EQ(a->imageOffset, b->imageOffset);
            EXPECT_EQ(a->imageCorner, b->imageCorner);
        }
    }
}

// Only the very picture the HD one was drawn from is replaced.
TEST_F(HdPictures, PartsPeopleMadeOrChangedKeepTheirPictures) {
    ASSERT_TRUE(store_.install(zip_, offerFor(info_, zip_), nullptr));
    const QString track = library_ + QStringLiteral("/Track");
    ASSERT_TRUE(hasHd(QStringLiteral("2865.8")));
    // In a folder of your own (imports, a server's uploaded parts), with the same name, folder and picture.
    EXPECT_FALSE(hasHd(QStringLiteral("2865.8"), { library_ }));
    // Changed by hand, or by a newer library, at the same size.
    putPart(track, QStringLiteral("2865.8"), kSize, {}, QColor(1, 2, 200));
    EXPECT_FALSE(hasHd(QStringLiteral("2865.8")));
    // Made by Import.
    putPart(track, QStringLiteral("2865.8"), kSize, "<ImportedFrom file=\"yard.ldr\" format=\"ldraw\"/>\n");
    EXPECT_FALSE(hasHd(QStringLiteral("2865.8")));
    putPart(track, QStringLiteral("2865.8"));
    EXPECT_TRUE(hasHd(QStringLiteral("2865.8")));
    // Not in a package, or in another one.
    ASSERT_TRUE(QFile::remove(track + QStringLiteral("/config/About.txt")));
    EXPECT_FALSE(hasHd(QStringLiteral("2865.8")));
    ASSERT_TRUE(QDir().rename(track, library_ + QStringLiteral("/Road")));
    putPackage(library_, QStringLiteral("Road"));
    EXPECT_FALSE(hasHd(QStringLiteral("2865.8")));
}

TEST_F(HdPictures, APictureOfAnotherSizeIsNotUsed) {
    const QByteArray zip = zipOf(info_, { { QStringLiteral("2865.8.png"), png(kSize * 4 + QSize(1, 0), kHd) } });
    ASSERT_TRUE(store_.install(zip, offerFor(info_, zip), nullptr));
    EXPECT_FALSE(hasHd(QStringLiteral("2865.8")));
}

// Importing or deleting one part doesn't make every other one read its
// picture again (that would happen while the map is drawn).
TEST_F(HdPictures, ForgettingAPartKeepsTheOthersPictures) {
    const QString track = library_ + QStringLiteral("/Track"), other = QStringLiteral("2866.8");
    putPart(track, other, kSize, "<OldNameList><OldName>OLD.8</OldName></OldNameList>\n");
    const QJsonObject info = packJson(QStringLiteral("Track"), QStringLiteral("1.0"),
                                      { { QStringLiteral("2865.8"), sha(gif_) }, { other, sha(gif_) } });
    const QByteArray zip = zipOf(info, { { QStringLiteral("2865.8.png"), png(kSize * 4, kHd) },
                                         { QStringLiteral("2866.8.png"), png(kSize * 4, kHd) } });
    ASSERT_TRUE(store_.install(zip, offerFor(info, zip), nullptr));
    parts::PartsLibrary lib;
    read(lib);
    const auto kept = lib.hdLevels(QStringLiteral("2865.8"));
    ASSERT_TRUE(kept && lib.hdLevels(other) && lib.hdLevels(QStringLiteral("OLD.8")));
    EXPECT_FALSE(lib.hdLevels(QStringLiteral("NEW.8")));
    const int generation = lib.hdGeneration();
    lib.forget(other);
    EXPECT_NE(lib.hdGeneration(), generation);
    EXPECT_TRUE(lib.hdTried(QStringLiteral("2865.8")));
    EXPECT_EQ(lib.hdLevels(QStringLiteral("2865.8")), kept);
    EXPECT_FALSE(lib.hdTried(other));
    EXPECT_FALSE(lib.hdTried(QStringLiteral("OLD.8")));
    // Read again with another picture: it shows that one, by either number.
    putPart(track, other, kSize, "<OldNameList><OldName>OLD.8</OldName></OldNameList>\n", QColor(9, 9, 9));
    ASSERT_FALSE(lib.scanFile(track + QStringLiteral("/2866.8.xml")).isEmpty());
    EXPECT_FALSE(lib.hdLevels(other));
    EXPECT_FALSE(lib.hdLevels(QStringLiteral("OLD.8")));
    // A part added after it was looked for.
    putPart(track, QStringLiteral("NEW.8"));
    ASSERT_FALSE(lib.scanFile(track + QStringLiteral("/NEW.8.xml")).isEmpty());
    EXPECT_FALSE(lib.hdTried(QStringLiteral("NEW.8")));
}

// Another library of its own (TrixBrix, BrickTracks, Plarail) works the same.
TEST_F(HdPictures, APackCanBelongToAnotherLibrary) {
    putPackage(library_, QStringLiteral("TrixBrix"));
    putPart(library_ + QStringLiteral("/TrixBrix"), QStringLiteral("TB_CURVE R40.8"));
    const QJsonObject info = packJson(QStringLiteral("TrixBrix"), QStringLiteral("1.0"), { { QStringLiteral("TB_CURVE R40.8"), sha(gif_) } });
    const QByteArray zip = zipOf(info, { { QStringLiteral("TB_CURVE R40.8.png"), png(kSize * 4, kHd) } });
    QString error;
    ASSERT_TRUE(store_.install(zip, offerFor(info, zip), &error)) << error.toStdString();
    EXPECT_TRUE(hasHd(QStringLiteral("TB_CURVE R40.8")));
    EXPECT_FALSE(hasHd(QStringLiteral("2865.8")));
}

// The zip comes from a network: anything but what pack.json names, and
// nothing is installed.
TEST_F(HdPictures, ABadPackInstallsNothing) {
    const QByteArray good = png(kSize * 4, kHd);
    const auto refused = [&](const QJsonObject& info, const QByteArray& zip, const char* what) {
        QString error;
        EXPECT_FALSE(store_.install(zip, offerFor(info_, zip), &error)) << what;
        EXPECT_FALSE(error.isEmpty()) << what;
        EXPECT_TRUE(QDir(store_.root()).entryList(QDir::AllEntries | QDir::Hidden | QDir::NoDotAndDotDot).isEmpty()) << what;
        Q_UNUSED(info);
    };
    const QString name = QStringLiteral("2865.8.png");
    refused(info_, zipOf(info_, { { name, good }, { QStringLiteral("run.exe"), "MZ" } }), "another file");
    refused(info_, zipOf(info_, { { QStringLiteral("../2865.8.png"), good } }), "a path upwards");
    refused(info_, zipOf(info_, { { QStringLiteral("Track/2865.8.png"), good } }), "a folder");
    refused(info_, zipOf(info_, { { name, good }, { name, good } }), "a picture twice");
    refused(info_, zipOf(info_, {}), "a picture missing");
    refused(info_, zipOf(info_, { { name, "GIF89a not a png" } }), "not a PNG");
    refused(info_, zipOf(info_, { { name, png(QSize(16500, 1), kHd) } }), "too wide");
    refused(info_, zipOf(info_, { { name, QByteArray(9 * 1024 * 1024, 'x') } }), "too big a file");
    refused(info_, zip_.left(zip_.size() / 2), "half a zip");
    QJsonObject other = info_;
    other["id"] = "hd-other";
    refused(other, zipOf(other, { { name, good } }), "another pack than the list says");
    QJsonObject noCredit = info_;
    noCredit["credits"] = QJsonArray();
    refused(noCredit, zipOf(noCredit, { { name, good } }), "no credit");
    // Not what the list promised.
    ui::HdPackOffer offer = offerFor(info_, zip_);
    offer.sha256 = QString(64, QLatin1Char('0'));
    QString error;
    EXPECT_FALSE(store_.install(zip_, offer, &error));
    EXPECT_TRUE(error.contains(QStringLiteral("damaged"))) << error.toStdString();
}

TEST_F(HdPictures, AnUpdateReplacesThePackAndKeepsItsSwitch) {
    ASSERT_TRUE(store_.install(zip_, offerFor(info_, zip_), nullptr));
    EXPECT_TRUE(ui::HdPackStore::isOn(QStringLiteral("hd-track")));
    ui::HdPackStore::setOn(QStringLiteral("hd-track"), false);
    EXPECT_TRUE(store_.shown().isEmpty());
    QJsonObject newer = info_;
    newer["version"] = "1.1";
    const QByteArray zip = zipOf(newer, { { QStringLiteral("2865.8.png"), png(kSize * 4, Qt::yellow) } });
    ASSERT_TRUE(store_.install(zip, offerFor(newer, zip), nullptr));
    ASSERT_EQ(store_.installed().size(), 1);
    EXPECT_EQ(store_.installed().first().version, QStringLiteral("1.1"));
    EXPECT_FALSE(ui::HdPackStore::isOn(QStringLiteral("hd-track")));
    // A bad update leaves the old one.
    EXPECT_FALSE(store_.install("PK", offerFor(newer, "PK"), nullptr));
    EXPECT_EQ(store_.installed().size(), 1);
    // Removed and installed again: it starts on.
    ASSERT_TRUE(store_.remove(QStringLiteral("hd-track")));
    ASSERT_TRUE(store_.install(zip_, offerFor(info_, zip_), nullptr));
    EXPECT_TRUE(ui::HdPackStore::isOn(QStringLiteral("hd-track")));
}

TEST(HdPackList, LeavesOutWhatItCannotRead) {
    const auto entry = [](const QString& id, const QString& file) {
        return QJsonObject{ { "id", id }, { "name", "N" }, { "parent", "Track" }, { "version", "1.0" }, { "pictures", 1 },
                            { "file", file }, { "size", 10 }, { "sha256", QString(64, QLatin1Char('a')) } };
    };
    const QUrl base(QStringLiteral("https://example.com/hd/"));
    const auto list = ui::HdPackStore::parseList(
        bytesOf({ { "format", 1 },
                  { "packs", QJsonArray{ entry("hd-a", "hd-a-1.0.zip"), entry("../x", "x.zip"), entry("hd-b", "../../b.zip"),
                                         entry("hd-c", "https://evil.example/c.zip"), entry("hd-a", "again.zip") } } }),
        base);
    ASSERT_TRUE(list);
    ASSERT_EQ(list->size(), 1);
    EXPECT_EQ(list->first().url, QUrl(QStringLiteral("https://example.com/hd/hd-a-1.0.zip")));
    EXPECT_FALSE(ui::HdPackStore::parseList("<html>", base));
}

TEST(HdPackList, IsInTheNewestReleaseOnGitHub) {
    const QByteArray tests = qgetenv("BLD_HD_PACKS_URL");
    qunsetenv("BLD_HD_PACKS_URL");
    EXPECT_EQ(ui::HdPackStore::listAddress().resolved(QUrl(QStringLiteral("hd-packs.json"))),
              QUrl(QStringLiteral("https://github.com/collaborative-brick-layout-designer/hd-packs/releases/latest/download/hd-packs.json")));
    for (const char* none : { "none", "ftp://example.com/hd" }) {
        qputenv("BLD_HD_PACKS_URL", none);
        EXPECT_TRUE(ui::HdPackStore::listAddress().isEmpty()) << none;
    }
    qputenv("BLD_HD_PACKS_URL", tests);
}

namespace {

// The app with that library, a layout with straight track open, and a
// server with a list of HD packs and one of parts packages.
class HdJourney : public HdPictures {
protected:
    void SetUp() override {
        HdPictures::SetUp();
        ui::UpdateCheck::setCheckAtStartupEnabled(false);
        QDir(ui::HdPackStore().root()).removeRecursively();
        parts_.setSearchPaths({ library_ });
        qputenv("BLD_HD_PACKS_URL", (http_.base().toString() + QStringLiteral("/hd/")).toUtf8());
        window_ = std::make_unique<ui::MainWindow>(parts_);
        window_->resize(1000, 700);
        window_->show();
        ASSERT_TRUE(window_->openFile(QStringLiteral(BLD_BBM_CORPUS_DIR "/tight-corner.bbm")));
        view_ = window_->findChild<ui::MapView*>();
        ASSERT_NE(view_, nullptr);
        for (int i = 0; i < 6; ++i) serve(QStringLiteral("1.0"), zip_, info_);
    }
    void TearDown() override {
        qputenv("BLD_HD_PACKS_URL", "none");
        view_->undoStack()->setClean();
        window_.reset();
        QDir(ui::HdPackStore().root()).removeRecursively();
        HdPictures::TearDown();
    }
    // The list with this pack, once.
    void serve(const QString& version, const QByteArray& zip, const QJsonObject& info) {
        const QString file = QStringLiteral("%1-%2.zip").arg(info["id"].toString(), version);
        http_.reply("/hd/hd-packs.json", 200,
                    { { "format", 1 },
                      { "packs", QJsonArray{ QJsonObject{ { "id", info["id"] }, { "name", info["name"] },
                                                          { "parent", info["parent"] }, { "version", version },
                                                          { "pictures", 1 }, { "file", file }, { "size", zip.size() },
                                                          { "sha256", QString::fromLatin1(sha(zip)) } } } } });
        http_.replyRaw("/hd/" + file.toUtf8(), 200, zip, "application/zip");
    }
    // Opens Get More Parts… and runs `steps` in it.
    void inDownloadCenter(const std::function<void(ui::DownloadCenterDialog&)>& steps,
                          const std::vector<std::function<void(QWidget*)>>& more = {}) {
        Answers answers;
        answers.steps.push_back([&](QWidget* w) {
            auto* dialog = qobject_cast<ui::DownloadCenterDialog*>(w);
            ASSERT_NE(dialog, nullptr);
            for (auto* b : dialog->findChildren<QCheckBox*>())  // not the real site
                if (!b->objectName().startsWith(QStringLiteral("hd"))) b->setChecked(false);
            steps(*dialog);
            dialog->reject();
        });
        for (const auto& s : more) answers.steps.push_back(s);
        answers.during([&] { window_->findChild<QAction*>(QStringLiteral("act.parts.getMore"))->trigger(); });
        EXPECT_EQ(answers.unexpected, 0);
    }
    template <class T> static T* wait(QWidget& w, const QString& name) {
        T* found = nullptr;
        EXPECT_TRUE(QTest::qWaitFor([&] { return (found = w.findChild<T*>(name)) && found->isVisible(); }, 5000))
            << name.toStdString();
        return found;
    }
    static QString said(ui::DownloadCenterDialog& d) { return d.findChild<QLabel*>(QStringLiteral("hdStatus"))->text(); }
    QImage map() { return view_->grab().toImage(); }
    QByteArray saved() {
        QBuffer b;
        b.open(QIODevice::WriteOnly);
        EXPECT_TRUE(saveload::writeBbm(*view_->currentMap(), b).ok);
        return b.data();
    }

    parts::PartsLibrary parts_;
    synctest::FakeHttp http_;
    std::unique_ptr<ui::MainWindow> window_;
    ui::MapView* view_ = nullptr;
};

void shot(QWidget& w, const char* name) {
    const QString dir = qEnvironmentVariable("BLD_HD_SHOTS");
    if (dir.isEmpty()) return;
    QDir().mkpath(dir);
    w.grab().save(dir + QLatin1Char('/') + QLatin1String(name) + QStringLiteral(".png"));
}

}  // namespace

TEST_F(HdJourney, TurningAPackOnShowsItEverywhereAndSavesTheSameFile) {
    // A part placed before, so that there is something to save and to undo.
    view_->addPartAtScenePos(QStringLiteral("2865.8"), QPointF(5000, 5000));
    const int undoSteps = view_->undoStack()->index();
    const QByteArray before = saved();
    const QImage moduleBefore = ui::renderModuleThumbnail(*view_->currentMap(), parts_);
    view_->scale(0.7, 0.7);
    EXPECT_GT(count(map(), kOwn), 100);
    EXPECT_EQ(count(map(), kHd), 0);

    inDownloadCenter([&](ui::DownloadCenterDialog& d) {
        auto* get = wait<QPushButton>(d, QStringLiteral("hdGet.hd-track"));
        ASSERT_NE(get, nullptr);
        EXPECT_EQ(get->text(), QStringLiteral("Install"));
        shot(d, "1-offer");
        get->click();
        auto* on = wait<QCheckBox>(d, QStringLiteral("hdOn.hd-track"));
        ASSERT_NE(on, nullptr);
        EXPECT_TRUE(on->isChecked());
        EXPECT_EQ(said(d), QStringLiteral("Track HD is installed."));
        shot(d, "2-installed");
        // On the open map at once, with the dialog still open.
        EXPECT_GT(count(map(), kHd), 100);
        EXPECT_EQ(count(map(), kOwn), 0);
        on->setChecked(false);
        EXPECT_EQ(count(map(), kHd), 0);
        EXPECT_GT(count(map(), kOwn), 100);
        on->setChecked(true);
        EXPECT_GT(count(map(), kHd), 100);
    });

    // Printing, Export as Image and Share Picture draw it too, sharp or small.
    QGraphicsScene* scene = view_->scene();
    for (const double scale : { 0.25, 1.0, 4.0 }) {
        const QRectF area(5000 - 60, 5000 - 25, 120, 50);
        QImage page((area.size() * scale).toSize(), QImage::Format_RGB32);
        page.fill(Qt::white);
        QPainter p(&page);
        scene->render(&p, QRectF(page.rect()), area);
        p.end();
        // The sheet is a little see-through: green with what is under it.
        const QColor c = page.pixelColor(page.rect().center());
        EXPECT_TRUE(c.green() > 150 && c.red() < 120 && c.blue() < 120) << scale << ' ' << c.name().toStdString();
    }
    ui::views::PictureRenderer share(*view_->currentMap(), parts_);
    const auto whole = ui::views::viewPicture(ui::views::wholeLayout(), *view_->currentMap(), &share.builder());
    ASSERT_TRUE(whole);
    const QImage picture = share.render(*whole, ui::views::pictureSize(whole->region, ui::views::scaleForSide(whole->region, 2000)));
    EXPECT_GT(count(picture, kHd), 100);
    EXPECT_EQ(count(picture, kOwn), 0);

    // What is saved is the same to the byte: the layout, a part placed now
    // like before, and a module's picture. Undo still goes back.
    EXPECT_EQ(saved(), before);
    EXPECT_EQ(view_->undoStack()->index(), undoSteps);
    EXPECT_EQ(ui::renderModuleThumbnail(*view_->currentMap(), parts_), moduleBefore);
    view_->addPartAtScenePos(QStringLiteral("2865.8"), QPointF(6000, 6000));
    const auto newest = [&] {
        for (const auto& l : view_->currentMap()->layers())
            if (auto* b = dynamic_cast<core::LayerBrick*>(l.get()))
                for (const auto& brick : b->bricks)
                    if (brick.displayArea.center().x() > 700) return brick.displayArea;
        return QRectF();
    };
    const QRectF placed = newest();
    view_->undoStack()->undo();
    EXPECT_EQ(saved(), before);
    ui::HdPackStore::setOn(QStringLiteral("hd-track"), false);
    parts_.setHdPacks({}, {});
    view_->addPartAtScenePos(QStringLiteral("2865.8"), QPointF(6000, 6000));
    EXPECT_EQ(newest(), placed);
}

// The licenses ask to name who made what the pictures were drawn from.
TEST_F(HdJourney, DetailsNameWhoMadeThePictures) {
    ASSERT_TRUE(ui::HdPackStore().install(zip_, offerFor(info_, zip_), nullptr));
    QString text;
    inDownloadCenter([&](ui::DownloadCenterDialog& d) {
        QTimer::singleShot(200, &d, [&] {
            auto* credits = QApplication::activeModalWidget()->findChild<QTextBrowser*>(QStringLiteral("hdCredits"));
            ASSERT_NE(credits, nullptr);
            text = credits->toPlainText() + credits->toHtml();
            shot(*QApplication::activeModalWidget(), "3-details");
            QApplication::activeModalWidget()->close();
        });
        wait<QPushButton>(d, QStringLiteral("hdDetails.hd-track"))->click();
    });
    for (const char* s : { "Ann Author", "License: CC BY 4.0", "Changes: Drawn from above", "2865.8", "https://example.com/ann" })
        EXPECT_TRUE(text.contains(QLatin1String(s))) << s;
}

TEST_F(HdJourney, AnUpdateAndRemovingThePack) {
    ASSERT_TRUE(ui::HdPackStore().install(zip_, offerFor(info_, zip_), nullptr));
    window_->findChild<QAction*>(QStringLiteral("act.parts.reload"))->trigger();
    view_->scale(0.7, 0.7);
    EXPECT_GT(count(map(), kHd), 100);
    http_.clear("/hd/hd-packs.json");
    QJsonObject newer = info_;
    newer["version"] = "1.1";
    const QByteArray zip = zipOf(newer, { { QStringLiteral("2865.8.png"), png(kSize * 4, Qt::yellow) } });
    serve(QStringLiteral("1.1"), zip, newer);
    inDownloadCenter([&](ui::DownloadCenterDialog& d) {
        auto* update = wait<QPushButton>(d, QStringLiteral("hdGet.hd-track"));
        ASSERT_NE(update, nullptr);
        EXPECT_EQ(update->text(), QStringLiteral("Update"));
        EXPECT_EQ(d.findChild<QLabel*>(QStringLiteral("hdNote.hd-track"))->text(), QStringLiteral("Update 1.0 → 1.1"));
        shot(d, "4-update");
        update->click();
        EXPECT_TRUE(QTest::qWaitFor([&] { return said(d).contains(QStringLiteral("installed")); }, 5000));
        EXPECT_GT(count(map(), Qt::yellow), 100);
        QTimer::singleShot(200, &d, [&] {
            auto* ask = qobject_cast<ui::ConfirmDialog*>(QApplication::activeModalWidget());
            ASSERT_NE(ask, nullptr);
            ask->accept();
        });
        wait<QPushButton>(d, QStringLiteral("hdRemove.hd-track"))->click();
        EXPECT_TRUE(QTest::qWaitFor([&] { return said(d).contains(QStringLiteral("removed")); }, 5000));
        EXPECT_GT(count(map(), kOwn), 100);
        EXPECT_EQ(count(map(), Qt::yellow), 0);
        // Still on offer.
        EXPECT_NE(wait<QPushButton>(d, QStringLiteral("hdGet.hd-track")), nullptr);
    });
    EXPECT_TRUE(ui::HdPackStore().installed().isEmpty());
}

// While nothing is published, nobody sees a trace of it.
TEST_F(HdJourney, NothingShowsWhileThereIsNothing) {
    const auto hidden = [&] {
        inDownloadCenter([&](ui::DownloadCenterDialog& d) {
            QTest::qWait(300);
            EXPECT_FALSE(d.findChild<ui::HdPacksSection*>()->isVisible());
        });
    };
    qputenv("BLD_HD_PACKS_URL", "none");
    hidden();
    http_.clear("/hd/hd-packs.json");
    http_.reply("/hd/hd-packs.json", 200, { { "format", 1 }, { "packs", QJsonArray() } });
    qputenv("BLD_HD_PACKS_URL", (http_.base().toString() + QStringLiteral("/hd/")).toUtf8());
    hidden();
}

TEST_F(HdJourney, AListThatDoesNotComeCanBeAskedForAgain) {
    http_.clear("/hd/hd-packs.json");
    inDownloadCenter([&](ui::DownloadCenterDialog& d) {
        EXPECT_TRUE(QTest::qWaitFor([&] { return said(d).startsWith(QStringLiteral("Couldn't look")); }, 5000));
        serve(QStringLiteral("1.0"), zip_, info_);
        for (auto* b : d.findChild<ui::HdPacksSection*>()->findChildren<QPushButton*>())
            if (b->text() == QStringLiteral("Try again")) b->click();
        EXPECT_NE(wait<QPushButton>(d, QStringLiteral("hdGet.hd-track")), nullptr);
        EXPECT_TRUE(said(d).isEmpty());
    });
}

// GitHub answers a release's file with a redirect to the release's own
// address, and that with one to another host.
TEST_F(HdJourney, InstallsThroughRedirectsToAnotherHost) {
    synctest::FakeHttp host;
    const QByteArray zipPath = "/hd/hd-track-1.0.zip";
    http_.clear("/hd/hd-packs.json");
    http_.clear(zipPath);
    const auto redirect = [](synctest::FakeHttp& from, const QByteArray& path, const QUrl& to) {
        from.replyRaw(path, 302, "<html>moved</html>", "text/html", "\r\nLocation: " + to.toEncoded());
    };
    const QJsonObject entry{ { "id", "hd-track" }, { "name", "Track HD" }, { "parent", "Track" }, { "version", "1.0" },
                             { "pictures", 1 }, { "file", "hd-track-1.0.zip" }, { "size", zip_.size() },
                             { "sha256", QString::fromLatin1(sha(zip_)) } };
    redirect(http_, "/hd/hd-packs.json", http_.base().resolved(QUrl(QStringLiteral("/v1/hd-packs.json"))));
    redirect(http_, "/v1/hd-packs.json", host.base().resolved(QUrl(QStringLiteral("/stored/1?sig=a%2Bb"))));
    host.reply("/stored/1?sig=a%2Bb", 200, { { "format", 1 }, { "packs", QJsonArray{ entry } } });
    redirect(http_, zipPath, http_.base().resolved(QUrl(QStringLiteral("/v1/hd-track-1.0.zip"))));
    redirect(http_, "/v1/hd-track-1.0.zip", host.base().resolved(QUrl(QStringLiteral("/stored/2?sig=c%2Fd"))));
    host.replyRaw("/stored/2?sig=c%2Fd", 200, zip_, "application/octet-stream");
    inDownloadCenter([&](ui::DownloadCenterDialog& d) {
        auto* get = wait<QPushButton>(d, QStringLiteral("hdGet.hd-track"));
        ASSERT_NE(get, nullptr);
        get->click();
        EXPECT_NE(wait<QCheckBox>(d, QStringLiteral("hdOn.hd-track")), nullptr) << said(d).toStdString();
    });
    EXPECT_EQ(ui::HdPackStore().installed().size(), 1);
}

// A pack without its parts: they come first, from the places ticked.
// (Harbor: a package the bundled library doesn't have, which the app finds here too.)
TEST_F(HdJourney, APackWhosePartsAreMissingGetsThemToo) {
    const QJsonObject info = packJson(QStringLiteral("Harbor"), QStringLiteral("1.0"), { { QStringLiteral("PIER.8"), sha(gif_) } });
    const QByteArray zip = zipOf(info, { { QStringLiteral("PIER.8.png"), png(kSize * 4, kHd) } });
    http_.clear("/hd/hd-packs.json");
    serve(QStringLiteral("1.0"), zip, info);
    putPart(dir_.filePath(QStringLiteral("made")), QStringLiteral("PIER.8"));
    import::ZipWriter parts;
    parts.add(QStringLiteral("Harbor/config/About.txt"), "version=1.0\n");
    for (const char* e : { ".xml", ".gif" })
        parts.add(QStringLiteral("Harbor/PIER.8") + QLatin1String(e), get(dir_.filePath(QStringLiteral("made/PIER.8")) + QLatin1String(e)));
    http_.replyRaw("/packs/", 200, "<a href=\"Harbor.1.0.zip\">Harbor.1.0.zip</a>", "text/html");
    http_.replyRaw("/packs/Harbor.1.0.zip", 200, parts.finish(), "application/zip");
    inDownloadCenter([&](ui::DownloadCenterDialog& d) {
        auto* get = wait<QPushButton>(d, QStringLiteral("hdGet.hd-harbor"));
        ASSERT_NE(get, nullptr);
        EXPECT_EQ(get->text(), QStringLiteral("Get both"));
        // All of the button can be seen.
        EXPECT_EQ(get->visibleRegion().boundingRect(), get->rect());
        shot(d, "5-parent-missing");
        // Nowhere to get them from: it says so.
        get->click();
        EXPECT_TRUE(QTest::qWaitFor([&] { return said(d).contains(QStringLiteral("aren't in the places ticked")); }, 5000));
        EXPECT_TRUE(ui::HdPackStore().installed().isEmpty());
        for (auto* b : d.findChildren<QCheckBox*>())
            if (b->text().startsWith(QStringLiteral("Unofficial"))) b->setChecked(true);
        d.findChild<QLineEdit*>()->setText(http_.base().toString() + QStringLiteral("/packs/"));
        wait<QPushButton>(d, QStringLiteral("hdGet.hd-harbor"))->click();
        EXPECT_NE(wait<QCheckBox>(d, QStringLiteral("hdOn.hd-harbor")), nullptr);
    });
    EXPECT_TRUE(parts_.hdLevels(QStringLiteral("PIER.8")));
    // Those parts were installed for the test.
    QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/parts/Harbor")).removeRecursively();
    QSettings().remove(QStringLiteral("%1/%2").arg(QLatin1String(ui::LibraryPathsDialog::kSettingsGroup),
                                                   QLatin1String(ui::LibraryPathsDialog::kSettingsKey)));
}

// Wider letters (a Mac's, a bigger font) and longer words: the window grows,
// and no button is cut off, also after the list changes.
TEST_F(HdJourney, NoButtonIsCutOffWithWideLettersOrLongWords) {
    struct Font {
        QFont was = QApplication::font();
        ~Font() { QApplication::setFont(was); }
    } font;
    const auto allSeen = [](ui::DownloadCenterDialog& d, const char* when) {
        QList<QAbstractButton*> buttons;
        for (auto* b : d.findChild<ui::HdPacksSection*>()->findChildren<QAbstractButton*>())
            if (b->objectName().startsWith(QStringLiteral("hd")) && b->isVisible()) buttons << b;
        EXPECT_FALSE(buttons.isEmpty()) << when;
        const auto whole = [](const QAbstractButton* b) {
            return b->visibleRegion().boundingRect().width() == b->width() && b->width() + 2 >= b->sizeHint().width();
        };
        // At once: a moment later the layout has settled, and hides what was cut off.
        for (const auto* b : std::as_const(buttons))
            EXPECT_TRUE(whole(b))
                << when << ": " << b->text().toStdString() << ", " << b->visibleRegion().boundingRect().width() << " of " << b->width() << " px";
    };
    QTranslator german;
    const bool translated = german.load(QStringLiteral("bld_de"), QStringLiteral(BLD_BINARY_DIR));
    // Also where a scroll bar is wider than the style says without one, as on a
    // Mac. For a moment the list has a bar it doesn't need, over the rows' edge.
    struct WideBar : QProxyStyle {
        WideBar() : QProxyStyle(QStringLiteral("fusion")) {}
        int pixelMetric(PixelMetric m, const QStyleOption* o, const QWidget* w) const override {
            return QProxyStyle::pixelMetric(m, o, w) + (m == PM_ScrollBarExtent && w ? 4 : 0);
        }
    };
    const QString style = QApplication::style()->objectName();
    const auto putBack = qScopeGuard([&] { QApplication::setStyle(style); });
    for (const auto& [wideBar, inGerman] : { std::pair{ false, false }, std::pair{ false, true }, std::pair{ true, false }, std::pair{ true, true } }) {
        if (inGerman && !translated) continue;
        if (wideBar) QApplication::setStyle(new WideBar);
        if (inGerman) QCoreApplication::installTranslator(&german);
        for (const double times : { 1.0, 1.4, 2.0 }) {
            const std::string when = (wideBar ? "wide scroll bar, " : "") + std::string(inGerman ? "German" : "English") + std::string(", letters x") + std::to_string(times);
            QFont wide = font.was;
            wide.setPointSizeF(font.was.pointSizeF() * times);
            QApplication::setFont(wide);
            ui::HdPackStore().remove(QStringLiteral("hd-track"));
            http_.clear("/hd/hd-packs.json");
            QJsonObject info = info_;
            info["name"] = "Straight and curved track, switches and crossings in HD";
            info["version"] = "1.1";
            serve(QStringLiteral("1.1"), zip_, info);
            inDownloadCenter([&](ui::DownloadCenterDialog& d) {
                ASSERT_NE(wait<QPushButton>(d, QStringLiteral("hdGet.hd-track")), nullptr);
                allSeen(d, (when + ", on offer").c_str());
                // Installed in an older version: a switch and three buttons, the widest row.
                QJsonObject old = info;
                old["version"] = "1.0";
                const QByteArray zip = zipOf(old, { { QStringLiteral("2865.8.png"), png(kSize * 4, kHd) } });
                ASSERT_TRUE(ui::HdPackStore().install(zip, offerFor(old, zip), nullptr));
                d.findChild<ui::HdPacksSection*>()->refresh();
                ASSERT_NE(wait<QPushButton>(d, QStringLiteral("hdRemove.hd-track")), nullptr);
                allSeen(d, (when + ", with an update").c_str());
                if (inGerman && times == 1.0) shot(d, "7-german");
            });
        }
        if (inGerman) QCoreApplication::removeTranslator(&german);
    }
}

// Taking a folder of parts out takes its HD pack too, and asks first.
TEST_F(HdJourney, APackGoesWithItsPartsFolder) {
    const QString folder = dir_.filePath(QStringLiteral("more"));
    putPackage(folder, QStringLiteral("Harbor"));
    putPart(folder + QStringLiteral("/Harbor"), QStringLiteral("PIER.8"));
    const QJsonObject info = packJson(QStringLiteral("Harbor"), QStringLiteral("1.0"), { { QStringLiteral("PIER.8"), sha(gif_) } });
    const QByteArray zip = zipOf(info, { { QStringLiteral("PIER.8.png"), png(kSize * 4, kHd) } });
    ASSERT_TRUE(ui::HdPackStore().install(zip, offerFor(info, zip), nullptr));
    ASSERT_TRUE(ui::HdPackStore().install(zip_, offerFor(info_, zip_), nullptr));
    const auto folders = [&](const std::function<void(QListWidget*, QWidget*)>& change) {
        return [change](QWidget* w) {
            change(w->findChild<QListWidget*>(), w);
            clickIn(QStringLiteral("OK"))(w);
        };
    };
    const auto run = [&](std::vector<std::function<void(QWidget*)>> steps) {
        Answers a{ std::move(steps) };
        a.during([&] { window_->findChild<QAction*>(QStringLiteral("act.parts.folders"))->trigger(); });
        EXPECT_EQ(a.unexpected, 0);
    };
    run({ folders([&](QListWidget* list, QWidget*) { list->addItem(folder); }) });
    ASSERT_TRUE(parts_.hdLevels(QStringLiteral("PIER.8")));
    const auto takeOut = folders([&](QListWidget* list, QWidget* w) {
        for (int i = 0; i < list->count(); ++i)
            if (list->item(i)->text() == folder) list->setCurrentRow(i);
        clickIn(QStringLiteral("Remove"))(w);
    });
    QString asked;
    run({ takeOut, [&](QWidget* w) {
             for (auto* l : w->findChildren<QLabel*>()) asked += l->text();
             shot(*w, "6-folder-taken-out");
             qobject_cast<QDialog*>(w)->reject();
         } });
    EXPECT_TRUE(asked.contains(QStringLiteral("Harbor HD"))) << asked.toStdString();
    EXPECT_TRUE(parts_.metadata(QStringLiteral("PIER.8")));
    EXPECT_EQ(ui::HdPackStore().installed().size(), 2);
    run({ takeOut, [](QWidget* w) { qobject_cast<QDialog*>(w)->accept(); } });
    EXPECT_FALSE(parts_.metadata(QStringLiteral("PIER.8")));
    // The other pack's parts are still there.
    ASSERT_EQ(ui::HdPackStore().installed().size(), 1);
    EXPECT_EQ(ui::HdPackStore().installed().first().id, QStringLiteral("hd-track"));
}

// Not a check: prints memory and drawing times for a big layout.
TEST(HdBench, BigLayout) {
    const QString packs = qEnvironmentVariable("BLD_HD_BENCH"), library = qEnvironmentVariable("BLD_PARTS");
    if (packs.isEmpty() || library.isEmpty()) GTEST_SKIP() << "BLD_HD_BENCH / BLD_PARTS not set";
    QStandardPaths::setTestModeEnabled(true);
    QTemporaryDir dir;
    ui::HdPackStore store(dir.filePath(QStringLiteral("hd-packs")));
    for (const QFileInfo& z : QDir(packs).entryInfoList({ QStringLiteral("*.zip") })) {
        const QByteArray zip = get(z.absoluteFilePath());
        const import::SafeZip read(zip);
        const auto info = parts::hd::parse(*read.read(*read.find(QStringLiteral("pack.json"))));
        ui::HdPackOffer o;
        o.id = info->id;
        o.parent = info->parent;
        o.version = info->version;
        o.sha256 = QString::fromLatin1(sha(zip));
        QString error;
        ASSERT_TRUE(store.install(zip, o, &error)) << z.fileName().toStdString() << error.toStdString();
        ui::HdPackStore::setOn(info->id, true);
    }
    const auto rss = [] {
        const QByteArray s = get(QStringLiteral("/proc/self/status"));
        return s.mid(s.indexOf("VmRSS:") + 6, 12).trimmed().split(' ').first().toInt() / 1024;
    };
    // Four copies of a real club layout, side by side.
    auto map = saveload::readBbm(QStringLiteral(BLD_BBM_CORPUS_DIR "/fordyce-2026.bbm")).map;
    int bricks = 0;
    for (const auto& l : map->layers())
        if (auto* b = dynamic_cast<core::LayerBrick*>(l.get())) {
            const auto one = b->bricks;
            for (int i = 1; i < 4; ++i)
                for (auto brick : one) {
                    brick.guid += QString::number(i);
                    brick.displayArea.translate(0, 700.0 * i);
                    b->bricks.push_back(brick);
                }
            bricks += int(b->bricks.size());
        }
    for (const bool on : { false, true }) {
        parts::PartsLibrary lib;
        lib.setSearchPaths({ library });
        lib.scan();
        if (on) lib.setHdPacks(store.shown(), {});
        const int before = rss();
        ui::MapView view(lib);
        view.resize(1600, 1000);
        view.show();
        QElapsedTimer t;
        t.start();
        view.loadMap(std::move(saveload::readBbm(QStringLiteral(BLD_BBM_CORPUS_DIR "/fordyce-2026.bbm")).map));
        auto& layers = view.currentMap()->layers();
        for (std::size_t i = 0; i < layers.size(); ++i)
            if (auto* b = dynamic_cast<core::LayerBrick*>(layers[i].get()))
                b->bricks = static_cast<core::LayerBrick&>(*map->layers()[i]).bricks;
        view.reloadPictures();
        std::printf("HD %s: %d parts, ready in %lld ms, memory +%d MB\n", on ? "on " : "off", bricks, static_cast<long long>(t.elapsed()), rss() - before);
        QImage screen(1600, 1000, QImage::Format_ARGB32_Premultiplied);
        screen.fill(Qt::black);
        // Up close: on a table full of track, not on the empty middle.
        QPointF busy;
        for (const auto& l : view.currentMap()->layers())
            if (const auto* b = dynamic_cast<const core::LayerBrick*>(l.get()))
                for (const auto& brick : b->bricks)
                    if (busy.isNull() && brick.partNumber.startsWith(QStringLiteral("2865")))
                        busy = brick.displayArea.center() * 8;
        const QRectF all = view.scene()->itemsBoundingRect();
        for (const double zoom : { 1600 / all.width(), 1.0, 2.0, 4.0 }) {
            const QSizeF part(1600 / zoom, 1000 / zoom);
            const QRectF area = zoom < 0.5 ? all : QRectF(busy - QPointF(part.width() / 2, part.height() / 2), part);
            double best = 1e9;
            t.start();
            for (int i = 0; i < 8; ++i) {
                QElapsedTimer one;
                one.start();
                QPainter p(&screen);
                view.scene()->render(&p, QRectF(screen.rect()), area);
                p.end();
                best = std::min(best, one.nsecsElapsed() / 1e6);
            }
            const QString shots = qEnvironmentVariable("BLD_HD_SHOTS");
            if (!shots.isEmpty())
                screen.save(QStringLiteral("%1/bench-%2-%3.png").arg(shots, on ? QStringLiteral("hd") : QStringLiteral("own")).arg(qRound(zoom * 100)));
            std::printf("  zoom %4.0f %%: %.1f ms a frame, memory +%d MB\n", zoom * 100, best, rss() - before);
        }
    }
    QStandardPaths::setTestModeEnabled(false);
}
