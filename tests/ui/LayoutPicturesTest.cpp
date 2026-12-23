// Pictures, PDFs and prints of the layout (File > Export as Image, Export as
// PDF, Print): what shows on the map and nothing else, whole on the page, and
// never said to be saved when it isn't.

#include "DialogAnswers.h"

#include "core/LayerBrick.h"
#include "core/Map.h"
#include "parts/PartsLibrary.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/UpdateCheck.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QCheckBox>
#include <QFile>
#include <QGraphicsScene>
#include <QImage>
#include <QPageLayout>
#include <QPageSize>
#include <QPrinter>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QUndoStack>
#ifdef BLD_HAVE_QT_PDF
#include <QPdfDocument>
#endif

using namespace bld;

namespace {

class Win : public ui::MainWindow {
public:
    using ui::MainWindow::MainWindow;
    using ui::MainWindow::printOn;
};

class LayoutPictures : public ::testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        ui::UpdateCheck::setCheckAtStartupEnabled(false);
        window_ = std::make_unique<Win>(parts_);
        ASSERT_TRUE(window_->openFile(QStringLiteral(BLD_BBM_CORPUS_DIR "/tight-corner.bbm")));
        view_ = window_->findChild<ui::MapView*>();
    }
    void TearDown() override {
        if (view_) view_->undoStack()->setClean();
        window_.reset();
        QStandardPaths::setTestModeEnabled(false);
    }
    QAction* action(const QString& text) {
        for (QAction* a : window_->findChildren<QAction*>())
            if (QString(a->text()).remove(QLatin1Char('&')) == text) return a;
        ADD_FAILURE() << "no action " << text.toStdString();
        return nullptr;
    }
    QImage exportImage(const QString& name) {
        const QString path = dir_.filePath(name);
        Answers answer{ { clickIn(QStringLiteral("OK"), [&](QWidget* w) {
            w->findChild<QLineEdit*>(QStringLiteral("exportImagePath"))->setText(path);
        }) } };
        answer.during([&] { action(QStringLiteral("Export as Image…"))->trigger(); });
        EXPECT_EQ(answer.unexpected, 0);
        return QImage(path);
    }
    // A red picture under the whole layout and well beyond it.
    void redBackground() {
        const QString path = dir_.filePath(QStringLiteral("floor.png"));
        QImage red(64, 64, QImage::Format_RGB32);
        red.fill(Qt::red);
        ASSERT_TRUE(red.save(path));
        core::Sidecar& s = view_->currentMap()->sidecar;
        s.backgroundImagePath = path;
        s.backgroundImageOpacity = 1.0;
        s.backgroundImageRectStuds = QRectF(-20000, -20000, 40000, 40000);
    }
#ifdef BLD_HAVE_QT_PDF
    // Where the red is on a page, as fractions of the page.
    static QRectF redOn(const QString& pdf, int page, int pages) {
        QPdfDocument doc;
        EXPECT_EQ(doc.load(pdf), QPdfDocument::Error::None);
        EXPECT_EQ(doc.pageCount(), pages);
        const QSizeF pt = doc.pagePointSize(page);
        const QImage img = doc.render(page, pt.toSize());
        QRect box;
        for (int y = 0; y < img.height(); ++y)
            for (int x = 0; x < img.width(); ++x) {
                const QColor c = img.pixelColor(x, y);
                if (c.alpha() > 200 && c.red() > 200 && c.green() < 60 && c.blue() < 60) box |= QRect(x, y, 1, 1);
            }
        return { static_cast<double>(box.x()) / img.width(), static_cast<double>(box.y()) / img.height(), static_cast<double>(box.width()) / img.width(),
                 static_cast<double>(box.height()) / img.height() };
    }
#endif

    QTemporaryDir dir_;
    parts::PartsLibrary parts_;
    std::unique_ptr<Win> window_;
    ui::MapView* view_ = nullptr;
};

} // namespace

// The background image shows on the map and in Share Picture; it was missing
// from Export as Image, the PDF and the print.
TEST_F(LayoutPictures, TheBackgroundImageIsInTheExportedPicture) {
    redBackground();
    const QImage img = exportImage(QStringLiteral("whole.png"));
    ASSERT_FALSE(img.isNull());
    EXPECT_EQ(img.pixelColor(2, 2), QColor(Qt::red));
    EXPECT_EQ(img.pixelColor(img.width() - 3, img.height() - 3), QColor(Qt::red));
}

TEST_F(LayoutPictures, ThePdfHasTheBackgroundImageInsideThePagesMargins) {
    redBackground();
    const QString path = dir_.filePath(QStringLiteral("layout.pdf"));
    Answers save{ { chooseFile(path) } };
    save.during([&] { action(QStringLiteral("Export as PDF…"))->trigger(); });
    EXPECT_EQ(save.unexpected, 0);
    ASSERT_TRUE(QFile::exists(path));
    EXPECT_TRUE(window_->statusBar()->currentMessage().contains(QStringLiteral("layout.pdf")));
#ifdef BLD_HAVE_QT_PDF
    // 12 mm of an A3 page on the left and the top, not twice that: the last
    // strip of the layout was pushed into the margin.
    const QRectF red = redOn(path, 0, 1);
    EXPECT_NEAR(red.left() * 420, 12, 1.5);
    EXPECT_NEAR(red.top() * 297, 12, 1.5);
    EXPECT_GT(red.width(), 0.3);
#endif
}

// Each page of a print is filled from margin to margin: the pages are laid
// edge to edge, so a strip missing on each left gaps in the layout.
TEST_F(LayoutPictures, APrintFillsEachPageFromMarginToMargin) {
    redBackground();
    const QString path = dir_.filePath(QStringLiteral("print.pdf"));
    QPrinter printer(QPrinter::HighResolution);
    printer.setOutputFormat(QPrinter::PdfFormat);
    printer.setOutputFileName(path);
    printer.setPageLayout(QPageLayout(QPageSize(QPageSize::A4), QPageLayout::Portrait, QMarginsF(15, 15, 15, 15), QPageLayout::Millimeter));
    const int pages = window_->printOn(printer);
    ASSERT_GT(pages, 1);
#ifdef BLD_HAVE_QT_PDF
    const QRectF red = redOn(path, 0, pages);
    EXPECT_NEAR(red.left() * 210, 15, 1.5);
    EXPECT_NEAR(red.right() * 210, 195, 1.5);
    EXPECT_NEAR(red.top() * 297, 15, 1.5);
    EXPECT_NEAR(red.bottom() * 297, 282, 1.5);
#endif
}

// "Transparent background" saved the layout's color all the same.
TEST_F(LayoutPictures, ATransparentPictureIsSeeThrough) {
    const QString path = dir_.filePath(QStringLiteral("clear.png"));
    Answers answer{ { clickIn(QStringLiteral("OK"), [&](QWidget* w) {
        w->findChild<QLineEdit*>(QStringLiteral("exportImagePath"))->setText(path);
        for (auto* box : w->findChildren<QCheckBox*>())
            if (box->text() == QStringLiteral("Transparent background")) box->setChecked(true);
    }) } };
    answer.during([&] { action(QStringLiteral("Export as Image…"))->trigger(); });
    QSettings().remove(QStringLiteral("export"));
    const QImage img(path);
    ASSERT_FALSE(img.isNull());
    EXPECT_EQ(img.pixelColor(2, 2).alpha(), 0);
    // The map itself keeps its color.
    EXPECT_NE(view_->scene()->backgroundBrush().style(), Qt::NoBrush);
}

// A part far away on a hidden sheet made the picture mostly empty space.
TEST_F(LayoutPictures, AHiddenSheetLeavesNoEmptySpace) {
    const QSize before = exportImage(QStringLiteral("before.png")).size();
    ASSERT_FALSE(before.isEmpty());
    auto sheet = std::make_unique<core::LayerBrick>();
    sheet->guid = QStringLiteral("spare");
    sheet->name = QStringLiteral("Spare parts");
    sheet->visible = false;
    core::Brick b;
    b.guid = QStringLiteral("far");
    b.partNumber = QStringLiteral("3001.1");
    b.displayArea = QRectF(9000, 0, 4, 2);
    sheet->bricks.push_back(b);
    view_->currentMap()->layers().push_back(std::move(sheet));
    view_->rebuildScene();
    EXPECT_EQ(exportImage(QStringLiteral("after.png")).size(), before);
}

#ifdef Q_OS_LINUX
// A full disk: every write fails, though the file opens. It said "Exported".
TEST_F(LayoutPictures, APdfThatCannotBeWrittenIsSaid) {
    const QString full = dir_.filePath(QStringLiteral("full.pdf"));
    ASSERT_TRUE(QFile::link(QStringLiteral("/dev/full"), full));
    QString said;
    // (The file dialog asks before replacing a file, while it is still open.)
    QTimer yes;
    QObject::connect(&yes, &QTimer::timeout, [] {
        if (auto* box = qobject_cast<QMessageBox*>(QApplication::activeModalWidget()))
            if (auto* b = box->button(QMessageBox::Yes)) b->click();
    });
    yes.start(10);
    Answers save{ { chooseFile(full),
                    [&](QWidget* w) {
                        if (auto* box = qobject_cast<QMessageBox*>(w)) said = box->text();
                        w->close();
                    } } };
    save.during([&] { action(QStringLiteral("Export as PDF…"))->trigger(); });
    EXPECT_TRUE(said.contains(QStringLiteral("Could not write"))) << said.toStdString();
    EXPECT_FALSE(window_->statusBar()->currentMessage().contains(QStringLiteral("Exported")));
}
#endif

// Nothing on the map: it says so instead of asking where to save an empty page.
TEST_F(LayoutPictures, AnEmptyLayoutSaysSo) {
    QMetaObject::invokeMethod(window_.get(), "onNew", Qt::DirectConnection);
    for (const char* name : { "Export as PDF…", "Export as Image…", "Print…" }) {
        QString said;
        Answers told{ { [&](QWidget* w) {
            if (auto* box = qobject_cast<QMessageBox*>(w)) said = box->text();
            w->close();
        } } };
        told.during([&] { action(QString::fromUtf8(name))->trigger(); });
        EXPECT_EQ(said, QStringLiteral("The map is empty.")) << name;
    }
}
