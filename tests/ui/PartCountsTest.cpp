// The windows beside the map that count its parts (Budget > Edit Budget, Used
// Parts) follow the layout that is open, and Parts Folders shows new parts on
// the map at once.

#include "DialogAnswers.h"

#include "core/LayerBrick.h"
#include "core/LayerGrid.h"
#include "core/Map.h"
#include "edit/EditCommands.h"
#include "import/LayoutFile.h"
#include "parts/PartsLibrary.h"
#include "saveload/BbmWriter.h"
#include "ui/LayerPanel.h"
#include "ui/LibraryPathsDialog.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/ModuleLibraryPanel.h"
#include "ui/PartUsagePanel.h"
#include "ui/UpdateCheck.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QCheckBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QGraphicsPixmapItem>
#include <QGraphicsScene>
#include <QImage>
#include <QLabel>
#include <QListWidget>
#include <QRegularExpression>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QStatusBar>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTest>
#include <QUndoStack>

using namespace bld;

namespace {

// A layout of `n` parts of one kind, in rows.
std::unique_ptr<core::Map> layoutOf(const QString& part, int n) {
    auto map = std::make_unique<core::Map>();
    auto sheet = std::make_unique<core::LayerBrick>();
    sheet->guid = QStringLiteral("sheet");
    sheet->name = QStringLiteral("Bricks");
    for (int i = 0; i < n; ++i) {
        core::Brick b;
        b.guid = QStringLiteral("%1-%2").arg(part).arg(i);
        b.partNumber = part;
        b.displayArea = QRectF(5 * (i % 200), 3 * (i / 200), 4, 2);
        sheet->bricks.push_back(b);
    }
    map->layers().push_back(std::move(sheet));
    map->nbItems = n;
    return map;
}

class PartCounts : public ::testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        ui::UpdateCheck::setCheckAtStartupEnabled(false);
        window_ = std::make_unique<ui::MainWindow>(parts_);
        view_ = window_->findChild<ui::MapView*>();
    }
    void TearDown() override {
        if (view_) view_->undoStack()->setClean();
        window_.reset();
        QStandardPaths::setTestModeEnabled(false);
    }
    void open(const QString& part, int n) {
        const QString path = dir_.filePath(part + QStringLiteral(".bbm"));
        ASSERT_TRUE(saveload::writeBbm(*layoutOf(part, n), path).ok);
        view_->undoStack()->setClean();
        ASSERT_TRUE(window_->openFile(path));
    }
    QAction* named(const char* name) { return window_->findChild<QAction*>(QLatin1String(name)); }
    // The Budget window's row for a part: "used/limit".
    QString row(const QString& part) {
        auto* t = table();
        for (int i = 0; t && i < t->rowCount(); ++i)
            if (t->item(i, 0)->text().compare(part, Qt::CaseInsensitive) == 0)
                return t->item(i, 1)->text() + QLatin1Char('/') + t->item(i, 2)->text();
        return {};
    }
    QTableWidget* table() {
        for (auto* t : window_->findChildren<QTableWidget*>())
            if (t->accessibleName() == QStringLiteral("Part budgets")) return t;
        return nullptr;
    }
    void setLimit(const QString& part, const QString& typed) {
        auto* t = table();
        for (int i = 0; i < t->rowCount(); ++i)
            if (t->item(i, 0)->text().compare(part, Qt::CaseInsensitive) == 0) {
                t->item(i, 2)->setText(typed);
                return;
            }
        ADD_FAILURE() << "no row for " << part.toStdString();
    }

    QTemporaryDir dir_;
    parts::PartsLibrary parts_;
    std::unique_ptr<ui::MainWindow> window_;
    ui::MapView* view_ = nullptr;
};

} // namespace

// The Budget window stays open beside the map. It kept counting the layout
// that was open when it was opened, which is gone once another one opens.
TEST_F(PartCounts, TheBudgetWindowFollowsTheLayoutThatIsOpen) {
    open(QStringLiteral("AAA"), 3);
    named("act.budget.new")->trigger();
    named("act.budget.edit")->trigger();
    ASSERT_NE(table(), nullptr);
    EXPECT_EQ(row(QStringLiteral("AAA")), QStringLiteral("3/"));
    setLimit(QStringLiteral("AAA"), QStringLiteral("5"));
    EXPECT_EQ(row(QStringLiteral("AAA")), QStringLiteral("3/5"));

    // A part taken off the map: counted at once.
    const core::Brick first = static_cast<core::LayerBrick&>(*view_->currentMap()->layers()[0]).bricks[0];
    view_->undoStack()->push(new edit::DeleteBricksCommand(*view_->currentMap(), { { 0, 0, first } }));
    EXPECT_EQ(row(QStringLiteral("AAA")), QStringLiteral("2/5"));

    // Not a number: the limit there was stays, and shows.
    setLimit(QStringLiteral("AAA"), QStringLiteral("five"));
    EXPECT_EQ(row(QStringLiteral("AAA")), QStringLiteral("2/5"));

    // Another layout, with a budget of its own.
    const QString other = dir_.filePath(QStringLiteral("other.bld-layout"));
    {
        auto map = layoutOf(QStringLiteral("BBB"), 7);
        map->sidecar.budgetLimits = QMap<QString, int>{ { QStringLiteral("BBB"), 4 } };
        QString error;
        ASSERT_TRUE(import::writeLayoutFile(*map, other, &error)) << error.toStdString();
    }
    view_->undoStack()->setClean();
    ASSERT_TRUE(window_->openFile(other));
    ASSERT_NE(table(), nullptr);
    EXPECT_EQ(row(QStringLiteral("BBB")), QStringLiteral("7/4"));
    EXPECT_EQ(row(QStringLiteral("AAA")), QString());
}

// Used Parts > Select All of This Part looked every part up in the whole
// layout for every item: 9 seconds with 20,000 parts, under 2 now. (The limit
// is loose, for a slow computer: it only catches much worse than that.)
TEST_F(PartCounts, SelectAllOfAPartIsQuickInAVeryLargeLayout) {
    constexpr int kParts = 20000;
    open(QStringLiteral("AAA"), kParts);
    auto* panel = window_->findChild<ui::PartUsagePanel*>();
    ASSERT_NE(panel, nullptr);
    auto* t = panel->findChild<QTableWidget*>();
    ASSERT_EQ(t->rowCount(), 1);
    t->setCurrentCell(0, 0);
    QElapsedTimer clock;
    clock.start();
    for (QAction* a : t->actions()) a->trigger();
    const qint64 ms = clock.elapsed();
    RecordProperty("ms", static_cast<int>(ms));
    EXPECT_EQ(view_->scene()->selectedItems().size(), kParts);
    EXPECT_LT(ms, 20000);
}

// Tools > Parts > Parts Folders…: a folder with the parts a layout misses
// shows them on the map at once (it took opening the layout again).
TEST_F(PartCounts, AFolderAddedInPartsFoldersShowsItsPartsOnTheMap) {
    QSettings().remove(QString::fromLatin1(ui::LibraryPathsDialog::kSettingsGroup));
    open(QStringLiteral("CLUBPART"), 1);
    const auto shown = [&] {
        for (QGraphicsItem* it : view_->scene()->items())
            if (it->data(2).toString() == QStringLiteral("brick"))
                if (auto* pm = qgraphicsitem_cast<QGraphicsPixmapItem*>(it)) {
                    const QImage img = pm->pixmap().toImage();
                    if (!img.isNull() && img.pixelColor(img.width() / 2, img.height() / 2) == QColor(Qt::green)) return true;
                }
        return false;
    };
    EXPECT_FALSE(shown());
    const QString folder = dir_.filePath(QStringLiteral("club"));
    ASSERT_TRUE(QDir().mkpath(folder));
    QFile xml(folder + QStringLiteral("/CLUBPART.xml"));
    ASSERT_TRUE(xml.open(QIODevice::WriteOnly));
    xml.write("<part><Description><en>Club part</en></Description></part>");
    xml.close();
    QImage img(32, 16, QImage::Format_ARGB32);
    img.fill(Qt::green);
    ASSERT_TRUE(img.save(folder + QStringLiteral("/CLUBPART.png")));

    Answers folders{ { [&](QWidget* w) {
        auto* d = qobject_cast<ui::LibraryPathsDialog*>(w);
        ASSERT_NE(d, nullptr);
        d->findChild<QListWidget*>()->addItem(folder);
        d->accept();
    } } };
    folders.during([&] { named("act.parts.folders")->trigger(); });
    EXPECT_TRUE(QTest::qWaitFor(shown, 3000));
    QSettings().remove(QString::fromLatin1(ui::LibraryPathsDialog::kSettingsGroup));
}

// The size in the status bar is the open layout's.
TEST_F(PartCounts, TheSizeInTheStatusBarFollowsAnOpenedLayout) {
    QTest::qWait(20);  // (the start's own reading)
    open(QStringLiteral("AAA"), 10);
    QStringList said;
    const bool follows = QTest::qWaitFor([&] {
        said.clear();
        for (auto* l : window_->statusBar()->findChildren<QLabel*>()) said << l->text();
        return said.filter(QRegularExpression(QStringLiteral("^(49|50) × [23] studs"))).size() == 1;
    });
    EXPECT_TRUE(follows) << said.join(QStringLiteral(" | ")).toStdString();
}

// Settings > Parts: whether parts without a number are free counts at once in
// the windows that show it.
TEST_F(PartCounts, PartsWithNoNumberInTheBudgetFollowTheSettingAtOnce) {
    open(QStringLiteral("AAA"), 3);
    named("act.budget.new")->trigger();
    auto* panel = window_->findChild<ui::PartUsagePanel*>();
    auto* t = panel->findChild<QTableWidget*>();
    ASSERT_EQ(t->rowCount(), 1);
    EXPECT_EQ(t->item(0, 4)->text(), QString());
    bool seen = false;
    Answers settings{ { [&](QWidget* w) {
        auto* free = w->findChild<QCheckBox*>(QStringLiteral("budgetUnlimited"));
        ASSERT_NE(free, nullptr);
        ASSERT_TRUE(free->isChecked());
        free->setChecked(false);
        seen = true;
        EXPECT_EQ(t->item(0, 4)->text(), QStringLiteral("3"));
        free->setChecked(true);
        EXPECT_EQ(t->item(0, 4)->text(), QString());
        w->close();
    } } };
    settings.during([&] { named("action.settings")->trigger(); });
    EXPECT_TRUE(seen);
}

// Sheet options…: everything it sets is one undo step, and OK with nothing
// changed is none (Undo used to put back only the name and the opacity).
TEST_F(PartCounts, SheetOptionsAreOneUndoStep) {
    QMetaObject::invokeMethod(window_.get(), "onNew", Qt::DirectConnection);
    auto* sheets = window_->findChild<ui::LayerPanel*>();
    ASSERT_NE(sheets, nullptr);
    const auto grid = [&]() -> core::LayerGrid& { return static_cast<core::LayerGrid&>(*view_->currentMap()->layers()[0]); };
    ASSERT_EQ(grid().kind(), core::LayerKind::Grid);
    const int was = grid().gridSizeInStud;
    const auto options = [&](const std::function<void(QWidget*)>& change) {
        Answers a{ { clickIn(QStringLiteral("OK"), change) } };
        a.during([&] { emit sheets->layerOptionsRequested(0); });
    };
    options([](QWidget*) {});
    EXPECT_EQ(view_->undoStack()->count(), 0);
    EXPECT_TRUE(view_->undoStack()->isClean());
    options([&](QWidget* w) {
        for (auto* box : w->findChildren<QSpinBox*>())
            if (box->value() == was && box->suffix().contains(QStringLiteral("studs"))) box->setValue(48);
        for (auto* box : w->findChildren<QCheckBox*>())
            if (box->text() == QStringLiteral("Display cell index labels")) box->setChecked(true);
    });
    EXPECT_EQ(grid().gridSizeInStud, 48);
    EXPECT_TRUE(grid().displayCellIndex);
    ASSERT_EQ(view_->undoStack()->count(), 1);
    view_->undoStack()->undo();
    EXPECT_EQ(grid().gridSizeInStud, was);
    EXPECT_FALSE(grid().displayCellIndex);
    view_->undoStack()->redo();
    EXPECT_EQ(grid().gridSizeInStud, 48);
}

// A module file keeps its whole name: "Yard v1.2.bbm" came in as "Yard v1".
TEST_F(PartCounts, AModuleFromAFileKeepsItsWholeName) {
    open(QStringLiteral("AAA"), 1);
    const QString file = dir_.filePath(QStringLiteral("Yard v1.2.bbm"));
    auto module = layoutOf(QStringLiteral("BBB"), 2);
    ASSERT_TRUE(saveload::writeBbm(*module, file).ok);
    emit window_->findChild<ui::ModuleLibraryPanel*>()->moduleImportRequested(file);
    ASSERT_EQ(view_->currentMap()->sidecar.modules.size(), 1u);
    EXPECT_EQ(view_->currentMap()->sidecar.modules.front().name, QStringLiteral("Yard v1.2"));
}
