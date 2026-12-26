// "Stronger stud outlines" and "Shading for height" (src/import/look): what
// Tools › Import can add to a model's picture.
//   - off, the picture and the part file are what they always were;
//   - on, only the colors change: size, connection points and pick shape stay;
//   - the part file remembers them for Re-import, and an older app skips them;
//   - where a model can't have them, the dialog says why;
//   - the journey: tick them in the preview, see it change, save, and find
//     them on the map, at the next import, in Re-import and in Batch Import.
// BLD_LOOK_SHOTS=<dir>: pictures for review. BLD_LOOK_MODEL=<file> with
// BLD_LDRAW=<library>: the four pictures of a real model there too.

#include "core/Map.h"
#include "import/mesh/MeshRasterize.h"
#include "parts/PartsLibrary.h"
#include "ui/BackgroundTask.h"
#include "ui/ImportLookBox.h"
#include "ui/ImportPipeline.h"
#include "ui/ImportPreviewDialog.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/StockImportDialog.h"
#include "ui/UpdateCheck.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QTimer>
#include <QUndoStack>
#include <QtMath>

#include <array>
#include <cmath>
#include <cstdio>
#include <memory>

using namespace bld;

namespace {

void writeFile(const QString& path, const QByteArray& body) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(body);
}

QByteArray readFile(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

const ui::HeavyRunner kInline = [](const QString&, const std::function<void(ui::CancelToken&)>& work) {
    ui::CancelToken token;
    work(token);
    return true;
};

// An LDraw library with hill.dat: an 8 x 8 stud plate with a stud on each
// place of its left half, and on the right a block two bricks high.
struct Hill {
    QTemporaryDir ldraw, models;
    QString model;
    Hill() {
        QByteArray part = "0 Hill\n";
        const auto line = [&part](const QString& s) { part += s.toUtf8() + '\n'; };
        const auto flat = [&](double x0, double z0, double x1, double z1, double y) {
            line(QStringLiteral("4 16 %1 %5 %2 %3 %5 %2 %3 %5 %4 %1 %5 %4").arg(x0).arg(z0).arg(x1).arg(z1).arg(y));
        };
        flat(-80, -80, 80, 80, 0);
        for (int sx = 0; sx < 4; ++sx)
            for (int sz = 0; sz < 8; ++sz) {
                const double cx = -70 + 20 * sx, cz = -70 + 20 * sz;
                const auto rim = [&](int k) {
                    const double a = qDegreesToRadians(22.5 * k);
                    return QStringLiteral("%1 -4 %2").arg(cx + 6 * std::cos(a), 0, 'f', 4).arg(cz + 6 * std::sin(a), 0, 'f', 4);
                };
                for (int k = 0; k < 16; ++k) {
                    line(QStringLiteral("3 16 %1 -4 %2 %3 %4").arg(cx).arg(cz).arg(rim(k), rim(k + 1)));
                    line(QStringLiteral("2 24 %1 %2").arg(rim(k), rim(k + 1)));
                }
            }
        flat(10, -80, 80, 80, -48);
        writeFile(ldraw.filePath(QStringLiteral("LDConfig.ldr")), "0 !COLOUR Light_Bluish_Grey CODE 71 VALUE #969696 EDGE #333333\n");
        writeFile(ldraw.filePath(QStringLiteral("parts/hill.dat")), part);
        model = models.filePath(QStringLiteral("Hill.ldr"));
        writeFile(model, "0 Hill\n1 71 0 0 0 1 0 0 0 1 0 0 0 1 hill.dat\n");
    }
    ui::ImportSettings settings(import::ImportLook look = {}, bool change = false) const {
        ui::ImportSettings s;
        s.ldrawLibrary = ldraw.path();
        s.look = look;
        s.changeLook = change;
        return s;
    }
    ui::PreparedPart prepare(import::ImportLook look = {}, bool change = false) const {
        parts::PartsLibrary none;
        ui::PreparedPart p = ui::prepareImport(model, settings(look, change), none, kInline);
        EXPECT_TRUE(p.ok()) << p.error.toStdString();
        return p;
    }
};

// Where the two pictures differ, and whether their see-through parts do.
struct Difference {
    int colors = 0;
    int alpha = 0;
    Difference(const QImage& a, const QImage& b) {
        if (a.size() != b.size()) {
            alpha = -1;
            return;
        }
        for (int y = 0; y < a.height(); ++y)
            for (int x = 0; x < a.width(); ++x) {
                colors += a.pixel(x, y) != b.pixel(x, y);
                alpha += qAlpha(a.pixel(x, y)) != qAlpha(b.pixel(x, y));
            }
    }
};

// (Windows writes the part file with \r\n.)
QByteArray withoutLook(QByteArray xml) {
    xml.replace("\r\n", "\n");
    xml.replace("    <StudOutlines/>\n", "").replace("    <HeightShading/>\n", "");
    return xml;
}

QString written(const ui::PreparedPart& p, const QString& dir) {
    QString error;
    const QString key = ui::writeImportedPart(p, QStringLiteral("Hill"), dir, QStringLiteral("Sam"), true, &error);
    EXPECT_FALSE(key.isEmpty()) << error.toStdString();
    return QDir(dir).filePath(key);
}

void shot(QWidget& w, const char* name) {
    const QString dir = qEnvironmentVariable("BLD_LOOK_SHOTS");
    if (dir.isEmpty()) return;
    QDir().mkpath(dir);
    w.grab().save(dir + QLatin1Char('/') + QLatin1String(name) + QStringLiteral(".png"));
}

constexpr import::ImportLook kBoth{ true, true };

}  // namespace

TEST(ImportLook, OffThePictureIsTheRasterizersAndThePartFileSaysNothing) {
    const Hill hill;
    const ui::PreparedPart off = hill.prepare();
    EXPECT_EQ(off.look, import::ImportLook{});
    EXPECT_EQ(off.lookSource, nullptr);
    // Kept for a change of mind, and changed back: the very same picture.
    ui::PreparedPart back = hill.prepare({}, true);
    ASSERT_NE(back.lookSource, nullptr);
    EXPECT_EQ(back.sprite, off.sprite);
    ASSERT_TRUE(ui::setImportLook(back, kBoth, kInline));
    EXPECT_NE(back.sprite, off.sprite);
    ASSERT_TRUE(ui::setImportLook(back, {}, kInline));
    EXPECT_EQ(back.sprite, off.sprite);
    QTemporaryDir a, b;
    const QString pa = written(off, a.path()), pb = written(back, b.path());
    for (const char* ext : { ".png", ".gif", ".xml" })
        EXPECT_EQ(readFile(pa + QLatin1String(ext)), readFile(pb + QLatin1String(ext))) << ext;
    EXPECT_FALSE(readFile(pa + QStringLiteral(".xml")).contains("StudOutlines"));
    EXPECT_FALSE(readFile(pa + QStringLiteral(".xml")).contains("HeightShading"));
}

TEST(ImportLook, EachOneChangesTheColorsAndNothingElse) {
    const Hill hill;
    const ui::PreparedPart off = hill.prepare();
    QTemporaryDir plain;
    const QByteArray xml = readFile(written(off, plain.path()) + QStringLiteral(".xml"));
    ASSERT_TRUE(xml.contains("<PickShape>"));
    for (const import::ImportLook look : { import::ImportLook{ true, false }, import::ImportLook{ false, true }, kBoth }) {
        const ui::PreparedPart on = hill.prepare(look);
        EXPECT_EQ(on.look, look);
        const Difference d(off.sprite, on.sprite);
        EXPECT_GT(d.colors, 500);
        EXPECT_EQ(d.alpha, 0);
        EXPECT_EQ(on.sprite.format(), off.sprite.format());
        QTemporaryDir dir;
        const QByteArray now = readFile(written(on, dir.path()) + QStringLiteral(".xml"));
        EXPECT_EQ(now.contains("<StudOutlines/>"), look.studOutlines);
        EXPECT_EQ(now.contains("<HeightShading/>"), look.heightShading);
        EXPECT_EQ(withoutLook(now), withoutLook(xml));
    }
}

TEST(ImportLook, OutlinesRingTheStudsAndShadingDarkensTheFootOfTheDrop) {
    const Hill hill;
    const QImage off = hill.prepare().sprite;
    const QImage rings = hill.prepare({ true, false }).sprite, shaded = hill.prepare({ false, true }).sprite;
    const auto light = [](const QImage& i, int x, int y) { return qGray(i.pixel(x, y)); };
    // The stud at (0, 0) is centered at 16, 16 with its rim 9.6 px out.
    EXPECT_LT(light(rings, 16 + 9, 16), light(off, 16, 16) - 40);
    EXPECT_EQ(rings.pixel(16, 16), off.pixel(16, 16));
    // The block starts at 144 px: a shadow at its foot, a lighter top, and the plate far from it as it was.
    EXPECT_LT(light(shaded, 141, 128), light(off, 141, 128) - 10);
    EXPECT_GT(light(shaded, 200, 128), light(off, 200, 128));
    EXPECT_EQ(shaded.pixel(32, 128), off.pixel(32, 128));
}

TEST(ImportLook, ItTurnsWithThePart) {
    const Hill hill;
    ui::PreparedPart before = hill.prepare(kBoth, true);
    ui::rotatePart(before, 1);
    ui::PreparedPart after = hill.prepare({}, true);
    ui::rotatePart(after, 1);
    ASSERT_TRUE(ui::setImportLook(after, kBoth, kInline));
    EXPECT_EQ(after.sprite, before.sprite);
}

// A stud at the very edge, or one of glass: the ring stays inside the part.
TEST(ImportLook, NothingSticksOutOfThePart) {
    geom::Mesh mesh;
    const auto add = [&mesh](std::array<geom::Vec3, 3> v, QColor c) {
        geom::Triangle t;
        for (size_t i = 0; i < 3; ++i) {
            t.v[i] = v[i];
            t.n[i] = { 0, 1, 0 };
        }
        t.color = c;
        mesh.tris.push_back(t);
    };
    for (int s = 0; s < 2; ++s) {
        const QColor c = s ? QColor(200, 220, 255, 90) : QColor(200, 40, 40);
        const double cx = s * 20 - 10;
        for (int k = 0; k < 16; ++k) {
            const auto at = [&](int i) {
                const double a = qDegreesToRadians(22.5 * i);
                return geom::Vec3{ cx + 6 * std::cos(a), 4, 6 * std::sin(a) };
            };
            add({ geom::Vec3{ cx, 4, 0 }, at(k), at(k + 1) }, c);
            mesh.edges.push_back({ { at(k), at(k + 1) }, QColor(Qt::black) });
        }
    }
    const auto raster = import::rasterizeMeshTopDown(mesh, ui::geometryRasterOptions(32));
    const QImage on = import::withLook(raster.image, mesh, raster.spriteStuds, kBoth);
    const Difference d(raster.image, on);
    EXPECT_GT(d.colors, 50);
    EXPECT_EQ(d.alpha, 0);
}

TEST(ImportLook, AModelTooBigForShadingKeepsItsOutlinesAndSaysWhy) {
    EXPECT_TRUE(import::canShadeHeights(QSize(200 * 32, 200 * 32)));
    EXPECT_FALSE(import::canShadeHeights(QSize(201 * 32, 200 * 32)));
    const Hill hill;
    ui::PreparedPart p = hill.prepare({}, true);
    p.drawnSize = QSize(300 * 32, 200 * 32);
    ui::ImportLookBox box;
    box.showFor(p);
    EXPECT_TRUE(box.findChild<QCheckBox*>(QStringLiteral("studOutlines"))->isEnabled());
    EXPECT_FALSE(box.findChild<QCheckBox*>(QStringLiteral("heightShading"))->isEnabled());
    auto* why = box.findChild<QLabel*>(QStringLiteral("lookNote"));
    EXPECT_FALSE(why->isHidden());
    EXPECT_TRUE(why->text().contains(QStringLiteral("200 × 200"))) << why->text().toStdString();
    // Drawn all the same, on a big plate: outlines, no shading.
    const geom::Mesh plate = hill.prepare({}, true).lookSource->mesh;
    const QRectF canvas(-150, -100.5, 300, 201);
    QImage big(300 * 32, 201 * 32, QImage::Format_ARGB32_Premultiplied);
    big.fill(QColor(150, 150, 150));
    EXPECT_EQ(import::withLook(big, plate, canvas, { false, true }), big);
    // The stud at (-70, -70) LDU: its rim, 6 LDU to the right.
    const QPoint rim(int((-64.0 / 20 + 150) * 32), int((-70.0 / 20 + 100.5) * 32));
    const QImage outlined = import::withLook(big, plate, canvas, kBoth);
    EXPECT_LT(qGray(outlined.pixel(rim)), 130);
    EXPECT_EQ(outlined.pixel(rim + QPoint(-10, 0)), big.pixel(0, 0));
}

// The part file: read back, and what a reader that doesn't know the two makes of it.
TEST(ImportLook, ThePartFileRemembersIt) {
    const Hill hill;
    QTemporaryDir dir;
    ui::PreparedPart p = hill.prepare(kBoth);
    ui::rotatePart(p, 1);
    p = ui::alignPart(p, ui::ImportAlign::BoundingBox, { 0.25, 0 });
    const QString stem = written(p, dir.path());
    parts::PartsLibrary lib;
    lib.addSearchPath(dir.path());
    lib.scan();
    const auto meta = lib.metadata(QStringLiteral("Hill"));
    ASSERT_TRUE(meta && meta->importSource);
    EXPECT_TRUE(meta->importSource->studOutlines);
    EXPECT_TRUE(meta->importSource->heightShading);
    // Elements nobody knows, in the same place: everything else is still read.
    // (Apps before 2.1.27 read this block with the same loop.)
    QByteArray xml = readFile(stem + QStringLiteral(".xml"));
    xml.replace("<StudOutlines/>", "<SomethingNewer/>").replace("<HeightShading/>", "<Another x=\"1\"/>");
    writeFile(stem + QStringLiteral(".xml"), xml);
    parts::PartsLibrary older;
    older.addSearchPath(dir.path());
    older.scan();
    const auto read = older.metadata(QStringLiteral("Hill"));
    ASSERT_TRUE(read && read->importSource);
    EXPECT_FALSE(read->importSource->studOutlines);
    EXPECT_EQ(read->importSource->quarterTurns, 1);
    EXPECT_EQ(read->importSource->align, QStringLiteral("box"));
    EXPECT_EQ(read->importSource->nudgeStuds, QPointF(0.25, 0));
    EXPECT_EQ(read->importSource->path, meta->importSource->path);
    EXPECT_EQ(read->pickShape, meta->pickShape);
}

TEST(ImportLook, TheEngineAndCarImportHasItToo) {
    QStandardPaths::setTestModeEnabled(true);
    const Hill hill;
    const ui::PreparedPart part = hill.prepare({}, true);
    ui::StockImportDialog dlg(part, ui::stockGuessOf(part), false);
    const QImage before = dlg.part().sprite;
    dlg.findChild<QCheckBox*>(QStringLiteral("studOutlines"))->click();
    EXPECT_TRUE(dlg.part().look.studOutlines);
    EXPECT_NE(dlg.part().sprite, before);
    dlg.turnAround();
    dlg.findChild<QCheckBox*>(QStringLiteral("studOutlines"))->click();
    EXPECT_EQ(dlg.part().sprite.transformed(QTransform().rotate(180)), before);
    shot(dlg, "stock");
}

TEST(ImportLook, RealModel) {
    const QString model = qEnvironmentVariable("BLD_LOOK_MODEL"), out = qEnvironmentVariable("BLD_LOOK_SHOTS");
    if (model.isEmpty() || out.isEmpty()) GTEST_SKIP() << "BLD_LOOK_MODEL and BLD_LOOK_SHOTS";
    ui::ImportSettings s;
    s.ldrawLibrary = s.studioLibrary = qEnvironmentVariable("BLD_LDRAW");
    s.lddPath = qEnvironmentVariable("BLD_LDD_ROOT");
    s.changeLook = true;
    parts::PartsLibrary none;
    ui::PreparedPart p = ui::prepareImport(model, s, none, kInline);
    ASSERT_TRUE(p.ok()) << p.error.toStdString();
    ASSERT_NE(p.lookSource, nullptr);
    for (int i = 0; i < 4; ++i) {
        QElapsedTimer t;
        t.start();
        ASSERT_TRUE(ui::setImportLook(p, { (i & 1) != 0, (i & 2) != 0 }, kInline));
        std::printf("look %d: %lld ms, %d x %d px\n", i, static_cast<long long>(t.elapsed()), p.sprite.width(), p.sprite.height());
        ASSERT_TRUE(p.sprite.save(QStringLiteral("%1/%2-%3.png").arg(out, QFileInfo(model).completeBaseName()).arg(i)));
    }
}

namespace {

class Win : public ui::MainWindow {
public:
    using ui::MainWindow::MainWindow;
    using ui::MainWindow::askModelFiles;
    using ui::MainWindow::importModelFile;
    using ui::MainWindow::onReimportChangedParts;
    using ui::MainWindow::reimportPart;
};

class ImportLookJourney : public ::testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        ui::UpdateCheck::setCheckAtStartupEnabled(false);
        QSettings s;
        s.setValue(QStringLiteral("modules/libraryPath"), home_.path());
        s.setValue(QStringLiteral("import/ldrawLibraryPath"), hill_.ldraw.path());
        s.setValue(QStringLiteral("import/useStudioLibrary"), false);
        forget();
        window_ = std::make_unique<Win>(lib_);
        window_->resize(1200, 800);
        window_->ensureDocument();
        window_->show();
        view_ = window_->findChild<ui::MapView*>();
        ASSERT_NE(view_, nullptr);
    }
    void TearDown() override {
        view_->undoStack()->setClean();
        window_.reset();
        QSettings().remove(QStringLiteral("modules/libraryPath"));
        QSettings().remove(QStringLiteral("import/ldrawLibraryPath"));
        forget();
        QStandardPaths::setTestModeEnabled(false);
    }
    static void forget() {
        QSettings().remove(QStringLiteral("import/studOutlines"));
        QSettings().remove(QStringLiteral("import/heightShading"));
    }

    // Does `run`, and answers the dialogs it opens: `inPreview` in the import
    // preview, which is then saved; Batch Import's options after `inBatch`;
    // messages are kept and closed with OK or Yes.
    void during(const std::function<void()>& run, const std::function<void(ui::ImportPreviewDialog&)>& inPreview,
                const std::function<void(QDialog&)>& inBatch = {}) {
        QTimer timer;
        bool busy = false;
        QObject::connect(&timer, &QTimer::timeout, [&] {
            if (busy) return;
            busy = true;
            QWidget* w = QApplication::activeModalWidget();
            if (auto* preview = qobject_cast<ui::ImportPreviewDialog*>(w)) {
                ++previews_;
                if (inPreview) inPreview(*preview);
                preview->accept();
            } else if (auto* box = qobject_cast<QMessageBox*>(w)) {
                told_ << box->text() + QLatin1Char('\n') + box->informativeText() + QLatin1Char('\n') + box->detailedText();
                if (auto* yes = box->button(QMessageBox::Yes)) yes->click();
                else if (auto* ok = box->button(QMessageBox::Ok)) ok->click();
            } else if (w && w->objectName() == QStringLiteral("batchImportOptions")) {
                auto* options = qobject_cast<QDialog*>(w);
                if (inBatch) inBatch(*options);
                options->accept();
            }
            busy = false;
        });
        timer.start(20);
        run();
    }
    static QCheckBox* outlines(QWidget& w) { return w.findChild<QCheckBox*>(QStringLiteral("studOutlines")); }
    static QCheckBox* shading(QWidget& w) { return w.findChild<QCheckBox*>(QStringLiteral("heightShading")); }
    static QImage shown(ui::ImportPreviewDialog& d) {
        for (auto* v : d.findChildren<QGraphicsView*>())
            for (QGraphicsItem* i : v->scene()->items())
                if (auto* p = qgraphicsitem_cast<QGraphicsPixmapItem*>(i)) return p->pixmap().toImage();
        return {};
    }
    import::ImportLook saved(const QString& key) {
        const auto meta = lib_.metadata(key);
        if (!meta || !meta->importSource) {
            ADD_FAILURE() << "no imported part " << key.toStdString();
            return {};
        }
        return { meta->importSource->studOutlines, meta->importSource->heightShading };
    }

    Hill hill_;
    QTemporaryDir home_;
    parts::PartsLibrary lib_;
    std::unique_ptr<Win> window_;
    ui::MapView* view_ = nullptr;
    int previews_ = 0;
    QStringList told_;
};

}  // namespace

TEST_F(ImportLookJourney, TickSeeSaveAndFindItAgain) {
    // Both off to begin with; each shows in the preview as it's ticked.
    during([&] { window_->importModelFile(hill_.model); }, [&](ui::ImportPreviewDialog& d) {
        ASSERT_TRUE(outlines(d) && shading(d));
        EXPECT_FALSE(outlines(d)->isChecked() || shading(d)->isChecked());
        EXPECT_TRUE(outlines(d)->isEnabled() && shading(d)->isEnabled());
        shot(d, "1-off");
        const QImage plain = shown(d);
        QTest::mouseClick(outlines(d), Qt::LeftButton, {}, QPoint(8, outlines(d)->height() / 2));
        const QImage rings = shown(d);
        EXPECT_GT(Difference(plain, rings).colors, 500);
        QTest::mouseClick(shading(d), Qt::LeftButton, {}, QPoint(8, shading(d)->height() / 2));
        EXPECT_GT(Difference(rings, shown(d)).colors, 500);
        EXPECT_EQ(shown(d).size(), plain.size());
        shot(d, "2-both");
    });
    ASSERT_EQ(previews_, 1);
    EXPECT_EQ(saved(QStringLiteral("Hill")), kBoth);
    // The part on the map has that picture.
    EXPECT_EQ(lib_.pixmap(QStringLiteral("Hill")).toImage().convertToFormat(QImage::Format_ARGB32),
              hill_.prepare(kBoth).sprite.convertToFormat(QImage::Format_ARGB32));

    // The next import starts with the last choice; now only the outlines.
    during([&] { window_->importModelFile(hill_.model); }, [&](ui::ImportPreviewDialog& d) {
        EXPECT_TRUE(outlines(d)->isChecked() && shading(d)->isChecked());
        shading(d)->click();
        d.findChild<QLineEdit*>(QStringLiteral("partName"))->setText(QStringLiteral("Second"));
    });
    EXPECT_EQ(saved(QStringLiteral("Second")), (import::ImportLook{ true, false }));
    EXPECT_EQ(ui::ImportLookBox::remembered(), (import::ImportLook{ true, false }));

    // Re-import starts with what the part has, not with the last choice.
    during([&] { EXPECT_TRUE(window_->reimportPart(QStringLiteral("Hill"), true)); }, [&](ui::ImportPreviewDialog& d) {
        EXPECT_TRUE(outlines(d)->isChecked() && shading(d)->isChecked());
        EXPECT_TRUE(d.findChild<QLabel*>(QStringLiteral("lookNote"))->isHidden());
    });
    EXPECT_EQ(saved(QStringLiteral("Hill")), kBoth);
    // Without the dialog too (Re-import Changed Parts).
    EXPECT_TRUE(window_->reimportPart(QStringLiteral("Hill"), false));
    EXPECT_EQ(saved(QStringLiteral("Hill")), kBoth);
}

// Re-imported on a computer without the LDraw library, a part can't keep its
// look: said before it's saved, or after Re-import Changed Parts.
TEST_F(ImportLookJourney, SaysSoWhenALookCanNotBeKept) {
    // A part the parts library has too, so there is a picture without LDraw.
    QTemporaryDir known;
    QImage sprite(64, 64, QImage::Format_ARGB32);
    sprite.fill(Qt::darkGray);
    ASSERT_TRUE(sprite.save(known.filePath(QStringLiteral("HILL.71.png"))));
    writeFile(known.filePath(QStringLiteral("HILL.71.xml")), "<part></part>");
    lib_.addSearchPath(known.path());
    lib_.scan();
    during([&] { window_->importModelFile(hill_.model); }, [&](ui::ImportPreviewDialog& d) {
        outlines(d)->click();
        shading(d)->click();
        d.findChild<QLineEdit*>(QStringLiteral("partName"))->setText(QStringLiteral("Station"));
    });
    ASSERT_EQ(saved(QStringLiteral("Station")), kBoth);

    QSettings().remove(QStringLiteral("import/ldrawLibraryPath"));
    QString note;
    during([&] { window_->reimportPart(QStringLiteral("Station"), true); }, [&](ui::ImportPreviewDialog& d) {
        EXPECT_FALSE(outlines(d)->isEnabled() || shading(d)->isEnabled());
        EXPECT_FALSE(outlines(d)->isChecked() || shading(d)->isChecked());
        auto* label = d.findChild<QLabel*>(QStringLiteral("lookNote"));
        EXPECT_FALSE(label->isHidden());
        note = label->text();
        // The note takes room from the picture; the buttons don't slide over it.
        auto* view = d.findChild<QGraphicsView*>();
        for (auto* b : view->parentWidget()->findChildren<QPushButton*>())
            EXPECT_FALSE(b->geometry().intersects(view->geometry())) << b->text().toStdString();
        shot(d, "3-not-kept");
    });
    EXPECT_TRUE(note.contains(QStringLiteral("LDraw library"))) << note.toStdString();
    EXPECT_TRUE(note.contains(QStringLiteral("Stronger stud outlines, Shading for height"))) << note.toStdString();
    // The choice for new imports isn't touched by a model that can't have it.
    EXPECT_EQ(ui::ImportLookBox::remembered(), kBoth);

    // Again with the library, then Re-import Changed Parts without it.
    QSettings().setValue(QStringLiteral("import/ldrawLibraryPath"), hill_.ldraw.path());
    during([&] { window_->reimportPart(QStringLiteral("Station"), true); }, [&](ui::ImportPreviewDialog& d) {
        outlines(d)->click();
    });
    ASSERT_EQ(saved(QStringLiteral("Station")), (import::ImportLook{ true, false }));
    QSettings().remove(QStringLiteral("import/ldrawLibraryPath"));
    QFile model(hill_.model);
    ASSERT_TRUE(model.open(QIODevice::ReadWrite));
    ASSERT_TRUE(model.setFileTime(QDateTime::currentDateTime().addSecs(60), QFileDevice::FileModificationTime));
    model.close();
    told_.clear();
    during([&] { window_->onReimportChangedParts(); }, {});
    const QString said = told_.join(QLatin1Char('\n'));
    EXPECT_TRUE(said.contains(QStringLiteral("couldn’t keep the look"))) << said.toStdString();
    EXPECT_TRUE(said.contains(QStringLiteral("Stronger stud outlines"))) << said.toStdString();
}

TEST_F(ImportLookJourney, BatchImportHasTheSameTwo) {
    const QString other = hill_.models.filePath(QStringLiteral("Other.ldr"));
    ASSERT_TRUE(QFile::copy(hill_.model, other));
    window_->askModelFiles = [&](const QString&) { return QStringList{ hill_.model, other }; };
    QAction* batch = nullptr;
    for (QAction* a : window_->findChildren<QAction*>())
        if (a->text() == QStringLiteral("&Batch Import…")) batch = a;
    ASSERT_NE(batch, nullptr);
    during([&] { batch->trigger(); }, {}, [&](QDialog& d) {
        ASSERT_TRUE(outlines(d) && shading(d));
        EXPECT_FALSE(shading(d)->isChecked());
        shading(d)->click();
        shot(d, "4-batch");
    });
    for (const char* key : { "Hill", "Other" }) EXPECT_EQ(saved(QLatin1String(key)), (import::ImportLook{ false, true })) << key;
    EXPECT_EQ(ui::ImportLookBox::remembered(), (import::ImportLook{ false, true }));
}
