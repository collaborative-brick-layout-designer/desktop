// Where a layout's background picture and a module's file are: on this
// computer they are used as they are; on another one only once you chose a
// file on that share here (core/PathPlace.h).

#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/ModuleLibraryMenu.h"
#include "ui/NoticeArea.h"
#include "ui/UpdateCheck.h"
#include "core/Map.h"
#include "core/OriginalFiles.h"
#include "core/PathPlace.h"
#include "import/LayoutFile.h"
#include "import/zip/SafeZip.h"
#include "parts/PartsLibrary.h"

#include "DialogAnswers.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

#include <algorithm>
#include <memory>

using namespace bld;
namespace paths = core::paths;

namespace {

const QString kThere = QStringLiteral("\\\\Clubhouse.invalid\\Plans\\hall.png");
const QString kNotice = QStringLiteral("background-elsewhere");

class Win : public ui::MainWindow {
public:
    using ui::MainWindow::askModuleFile;
    using ui::MainWindow::MainWindow;
    using ui::MainWindow::moduleLibraryInfo;
    using ui::MainWindow::notices;
    using ui::MainWindow::onModuleLibraryAction;
};

class BackgroundPicture : public ::testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        ui::UpdateCheck::setCheckAtStartupEnabled(false);
        QSettings().remove(QStringLiteral("files"));
        // The disk is never asked about a path on another computer.
        paths::openProbe() = [this](const QString& path) {
            asked_ << path;
            EXPECT_FALSE(paths::elsewhere(path)) << path.toStdString();
        };
        window_ = std::make_unique<Win>(parts_);
        window_->resize(1000, 700);
        window_->show();
        view_ = window_->findChild<ui::MapView*>();
        ASSERT_NE(view_, nullptr);
    }
    void TearDown() override {
        paths::openProbe() = nullptr;
        view_->undoStack()->setClean();
        window_.reset();
        QSettings().remove(QStringLiteral("files"));
        QStandardPaths::setTestModeEnabled(false);
    }

    // A layout file with that background path, opened and drawn.
    void openWith(const QString& picture) {
        core::Map map;
        map.sidecar.backgroundImagePath = picture;
        map.sidecar.backgroundImageOpacity = 1.0;
        map.sidecar.backgroundImageRectStuds = QRectF(0, 0, 40, 40);
        core::Module yard;
        yard.id = QStringLiteral("yard");
        yard.name = QStringLiteral("Yard");
        yard.sourceFile = QStringLiteral("//clubhouse.invalid/Modules/yard.bbm");
        map.sidecar.modules.push_back(yard);
        const QString path = dir_.filePath(QStringLiteral("shared.bld-layout"));
        QFile::remove(path);
        QString error;
        ASSERT_TRUE(import::writeLayoutFile(map, path, &error)) << error.toStdString();
        // Saved on this computer: it knows where the files are.
        const auto read = import::readLayoutFile(path, dir_.path());
        core::originals::rememberFrom(map.sidecar, core::originals::pictureScopeOfMap(read.mapSha256));
        ASSERT_TRUE(window_->openFile(path));
        settle();
    }
    void settle() {
        view_->grab();
        QTest::qWait(50);
    }
    // The map's middle color with the picture under it.
    bool showsPicture() {
        view_->centerOn(20 * 8, 20 * 8);
        const QImage shot = view_->viewport()->grab().toImage();
        const QColor c = shot.pixelColor(shot.width() / 2 + 3, shot.height() / 2 + 3);
        return c.red() > 180 && c.green() < 90;
    }
    QString picture(const QString& name) {
        QImage img(64, 64, QImage::Format_RGB32);
        img.fill(QColor(230, 20, 20));
        const QString path = dir_.filePath(name);
        EXPECT_TRUE(img.save(path));
        return path;
    }

    QTemporaryDir dir_;
    parts::PartsLibrary parts_;
    std::unique_ptr<Win> window_;
    ui::MapView* view_ = nullptr;
    QStringList asked_;
};

}  // namespace

TEST(PathPlace, SaysWhatIsOnAnotherComputer) {
    for (const char* path : { "", "plan.png", "../plan.png", "/home/me/plan.png", "C:\\Plans\\plan.png", "Z:/plan.png", "z:\\",
                              "/home/me/a\\\\b.png" })
        EXPECT_FALSE(paths::elsewhere(QString::fromLatin1(path))) << path;
    const auto share = [](const char* path) {
        const auto there = paths::elsewhere(QString::fromLatin1(path));
        return there ? there->share : QStringLiteral("(here)");
    };
    for (const char* path : { "\\\\NAS\\Plans\\hall.png", "//nas/plans/hall.png", "\\/nas/plans", "/\\nas\\plans\\hall.png",
                              "  //nas/plans/hall.png", "///nas//plans/hall.png", "\\\\?\\UNC\\nas\\plans\\hall.png", "//?/unc/NAS/plans/x" })
        EXPECT_EQ(share(path), QStringLiteral("nas/plans")) << path;
    // Never opened, whatever was chosen.
    for (const char* path : { "\\\\.\\pipe\\x", "\\\\?\\C:\\plan.png", "\\\\?\\GLOBALROOT\\x", "//nas", "//nas/../x", "//",
                              "file:///home/me/plan.png", "file://nas/plans/hall.png", "https://nas.invalid/plans/hall.png", "smb://nas/plans" }) {
        EXPECT_EQ(share(path), QString()) << path;
        EXPECT_FALSE(paths::mayOpen(QString::fromLatin1(path))) << path;
    }
    EXPECT_EQ(paths::elsewhere(QStringLiteral("\\\\NAS\\Plans\\hall.png"))->name, QStringLiteral("NAS"));
    EXPECT_EQ(paths::fileNameOf(QStringLiteral("\\\\NAS\\Plans\\hall.png")), QStringLiteral("hall.png"));
}

TEST(PathPlace, AShareIsRememberedOnceChosenHere) {
    QStandardPaths::setTestModeEnabled(true);
    QSettings().remove(QStringLiteral("files"));
    EXPECT_FALSE(paths::mayOpen(kThere));
    paths::rememberChosen(QStringLiteral("//clubhouse.invalid/PLANS/other/kitchen.png"));
    paths::rememberChosen(QStringLiteral("/home/me/plan.png"));  // (on this computer: nothing to keep)
    EXPECT_TRUE(paths::mayOpen(kThere));
    EXPECT_FALSE(paths::mayOpen(QStringLiteral("//clubhouse.invalid/Photos/hall.png")));
    EXPECT_FALSE(paths::mayOpen(QStringLiteral("//elsewhere.invalid/Plans/hall.png")));
    // Kept in the app's settings, so it holds after a restart.
    QSettings().sync();
    EXPECT_EQ(QSettings().value(QStringLiteral("files/chosenShares")).toStringList(),
              QStringList{ QStringLiteral("clubhouse.invalid/plans") });
    QSettings().remove(QStringLiteral("files"));
    QStandardPaths::setTestModeEnabled(false);
}

TEST_F(BackgroundPicture, APictureOnThisComputerShowsAsItDid) {
    const QString path = picture(QStringLiteral("hall.png"));
    openWith(path);
    EXPECT_TRUE(showsPicture());
    EXPECT_FALSE(window_->notices()->isShown(kNotice));
}

TEST_F(BackgroundPicture, OneOnAnotherComputerSaysHowToShowIt) {
    openWith(kThere);
    EXPECT_FALSE(showsPicture());
    ASSERT_TRUE(window_->notices()->isShown(kNotice));
    QFrame* card = window_->notices()->card(kNotice);
    QString said;
    for (const QLabel* l : card->findChildren<QLabel*>()) said += l->text() + QLatin1Char('\n');
    EXPECT_TRUE(said.contains(QStringLiteral("on another computer (Clubhouse.invalid). To show it, choose it again."))) << said.toStdString();

    // Its button opens Background Image…; the picture chosen there shows.
    const QString mine = picture(QStringLiteral("mine.png"));
    QPushButton* choose = nullptr;
    for (auto* b : card->findChildren<QPushButton*>())
        if (b->text() == QStringLiteral("Choose the Picture…")) choose = b;
    ASSERT_NE(choose, nullptr);
    Answers dialog{ { clickIn(QStringLiteral("OK"), [&](QWidget* w) {
        auto* path = w->findChild<QLineEdit*>(QStringLiteral("backgroundPath"));
        ASSERT_NE(path, nullptr);
        EXPECT_EQ(path->text(), kThere);
        path->setText(mine);
    }) } };
    // (The button's action runs after its click.)
    dialog.during([&] {
        choose->click();
        EXPECT_TRUE(QTest::qWaitFor([&] { return view_->currentMap()->sidecar.backgroundImagePath == mine; }, 10000));
    });
    settle();
    EXPECT_EQ(view_->currentMap()->sidecar.backgroundImagePath, mine);
    EXPECT_TRUE(showsPicture());
    EXPECT_FALSE(window_->notices()->isShown(kNotice));
}

TEST_F(BackgroundPicture, TheNoticeComesOnce) {
    openWith(kThere);
    ASSERT_TRUE(window_->notices()->isShown(kNotice));
    window_->notices()->hideNotice(kNotice);
    settle();
    view_->undoStack()->push(new QUndoCommand(QStringLiteral("a change")));
    settle();
    EXPECT_FALSE(window_->notices()->isShown(kNotice));
    // Saving keeps the picture's name and asks nothing.
    Answers none;
    none.during([&] { QMetaObject::invokeMethod(window_.get(), "onSave", Qt::DirectConnection); });
    EXPECT_EQ(none.unexpected, 0);
    const auto back = import::readLayoutFile(dir_.filePath(QStringLiteral("shared.bld-layout")), dir_.path());
    ASSERT_TRUE(back.ok());
    EXPECT_EQ(back.map->sidecar.backgroundImagePath, QStringLiteral("hall.png"));
    EXPECT_EQ(view_->currentMap()->sidecar.backgroundImagePath, kThere);
}

TEST_F(BackgroundPicture, SavingNamesThePictureThatGoesAlong) {
    openWith({});
    view_->currentMap()->sidecar.backgroundImagePath = picture(QStringLiteral("hall.png"));
    view_->undoStack()->push(new QUndoCommand(QStringLiteral("a change")));
    Answers none;
    none.during([&] { QMetaObject::invokeMethod(window_.get(), "onSave", Qt::DirectConnection); });
    EXPECT_EQ(none.unexpected, 0);
    const QString said = window_->statusBar()->currentMessage();
    EXPECT_TRUE(said.contains(QStringLiteral("hall.png"))) << said.toStdString();
    EXPECT_TRUE(said.contains(QFileInfo(dir_.path()).fileName())) << said.toStdString();
}

TEST_F(BackgroundPicture, AModulesFileOnAnotherComputerIsChosenAgain) {
    openWith({});
    const auto module = [&] { return view_->currentMap()->sidecar.modules.front(); };
    const auto actions = [&] {
        QStringList out;
        for (const auto& e : window_->moduleLibraryInfo(module()).entries) out << e.action;
        return out;
    };
    EXPECT_TRUE(actions().contains(QStringLiteral("choose-file")));
    EXPECT_FALSE(actions().contains(QStringLiteral("pull")));
    EXPECT_EQ(window_->moduleLibraryInfo(module()).note, QStringLiteral("from yard.bbm"));
    const QString file = dir_.filePath(QStringLiteral("yard.bbm"));
    ASSERT_TRUE(QFile::copy(QStringLiteral(BLD_SOURCE_DIR "/fixtures/bbm-corpus/tight-corner.bbm"), file));
    window_->askModuleFile = [&](const QString&) { return file; };
    window_->onModuleLibraryAction(QStringLiteral("yard"), QStringLiteral("choose-file"));
    EXPECT_EQ(module().sourceFile, file);
    EXPECT_FALSE(actions().contains(QStringLiteral("choose-file")));
    EXPECT_TRUE(actions().contains(QStringLiteral("pull")));
}
