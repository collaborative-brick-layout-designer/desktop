// Words that say something is wrong (a broken route, a train stopped by
// another, a collision, a train whose track is gone) are readable in the
// light and the dark theme: their colors were picked for the light one, and
// were dark red on near-black in the dark one.

#include "core/LayerBrick.h"
#include "core/Map.h"
#include "core/Train.h"
#include "parts/PartsLibrary.h"
#include "track/Trains.h"
#include "ui/BudgetSession.h"
#include "ui/MapView.h"
#include "ui/PartUsagePanel.h"
#include "ui/RoutesPanel.h"
#include "ui/RunPanel.h"
#include "ui/TrainsPanel.h"
#include "ui/theme/AppPrefs.h"
#include "ui/theme/ColorTheme.h"
#include "ui/theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QHash>
#include <QImage>
#include <QLabel>
#include <QPixmap>
#include <QSettings>
#include <QTableWidget>

using namespace bld;
using namespace bld::ui::theme;

namespace {

// How well a label's words show on what is really behind them.
double drawnContrast(const QLabel& label) {
    const QImage img = label.window()->grab(QRect(label.mapTo(label.window(), QPoint()), label.size()))
                           .toImage()
                           .convertToFormat(QImage::Format_RGB32);
    QHash<QRgb, int> count;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x) ++count[img.pixel(x, y)];
    QRgb behind = 0;
    int most = 0;
    for (auto it = count.constBegin(); it != count.constEnd(); ++it)
        if (it.value() > most) {
            most = it.value();
            behind = it.key();
        }
    double best = 1;
    for (auto it = count.constBegin(); it != count.constEnd(); ++it)
        best = std::max(best, contrast(QColor(it.key()), QColor(behind)));
    return best;
}

class StateColors : public ::testing::TestWithParam<ThemeChoice> {
protected:
    void SetUp() override {
        QSettings().remove(kGroup);
        palette_ = QApplication::palette();
        font_ = QApplication::font();
        css_ = qApp->styleSheet();
        store_ = std::make_unique<PrefsStore>(QLatin1String(kGroup));
        manager_ = std::make_unique<ThemeManager>(*store_);
        AppPrefs p = store_->prefs();
        p.theme = GetParam();
        store_->update(p);
        manager_->apply();
    }
    void TearDown() override {
        manager_.reset();
        store_.reset();
        qApp->setStyleSheet(css_);
        QApplication::setPalette(palette_);
        QApplication::setFont(font_);
        QSettings().remove(kGroup);
    }
    static void readable(QWidget& panel, const QString& name, const QString& starts) {
        panel.resize(420, 700);
        panel.show();
        QApplication::processEvents();
        int seen = 0;
        for (auto* l : panel.findChildren<QLabel*>()) {
            if (!l->isVisible() || (!name.isEmpty() && l->objectName() != name) || !l->text().startsWith(starts)) continue;
            ++seen;
            EXPECT_GE(drawnContrast(*l), 4.5) << l->text().toStdString();
        }
        EXPECT_GT(seen, 0) << starts.toStdString();
    }
    static constexpr const char* kGroup = "test-state-colors";
    QPalette palette_;
    QFont font_;
    QString css_;
    std::unique_ptr<PrefsStore> store_;
    std::unique_ptr<ThemeManager> manager_;
    parts::PartsLibrary parts_;
};

core::Map oneTrain() {
    core::Map map;
    map.sidecar.rollingStock.push_back(core::simpleStock(QStringLiteral("car"), 32));
    core::Train t;
    t.id = QStringLiteral("t1");
    t.name = QStringLiteral("Express");
    t.units = { { QStringLiteral("car"), false } };
    core::TrainPosition p;
    p.brick = QStringLiteral("gone");
    p.to = 1;
    t.position = p;
    map.sidecar.trains.push_back(t);
    return map;
}

} // namespace

TEST_P(StateColors, ATrainWhoseTrackIsGone) {
    const core::Map map = oneTrain();
    ui::TrainsPanel panel(parts_);
    panel.setMap(&map);
    readable(panel, QStringLiteral("trainState"), QStringLiteral("Its track"));
}

TEST_P(StateColors, ABrokenRoute) {
    core::Map map;
    core::Route r;
    r.id = QStringLiteral("r1");
    r.name = QStringLiteral("Main line");
    r.from.brick = r.to.brick = QStringLiteral("gone");
    r.steps.push_back({});
    r.steps.back().brick = QStringLiteral("gone");
    map.sidecar.routes.push_back(r);
    ui::RoutesPanel panel(parts_);
    panel.setMap(&map);
    readable(panel, QStringLiteral("routeStatus"), QStringLiteral("Broken"));
}

TEST_P(StateColors, WhatHappenedWhileTrainsRan) {
    const core::Map map = oneTrain();
    ui::RunView view;
    view.hasRun = true;
    view.picks.insert(QStringLiteral("t1"), ui::RunPick{});
    view.states.insert(QStringLiteral("t1"), track::RunState::Blocked);
    track::RunNote note;
    note.train = note.other = QStringLiteral("t1");
    for (const auto kind : { track::RunNoteKind::Collision, track::RunNoteKind::PushedThrough, track::RunNoteKind::Arrived }) {
        note.kind = kind;
        view.notes.push_back({ static_cast<int>(view.notes.size()), note });
    }
    ui::RunPanel panel;
    panel.show(map, view);
    QWidget& shown = panel;
    readable(shown, QStringLiteral("RunState"), QStringLiteral("Stopped"));
    ASSERT_EQ(panel.noteRows().size(), 3);
    for (QWidget* row : panel.noteRows()) {
        QLabel* words = nullptr;
        for (auto* l : row->findChildren<QLabel*>())
            if (!words && !l->text().isEmpty()) words = l;
        ASSERT_TRUE(words);
        EXPECT_GE(drawnContrast(*words), 4.5) << words->text().toStdString();
    }
}

// The rows of parts over their budget are pink in both themes.
TEST_P(StateColors, PartsOverTheirBudget) {
    ui::MapView view(parts_);
    auto map = std::make_unique<core::Map>();
    auto layer = std::make_unique<core::LayerBrick>();
    for (const char* id : { "a", "b" }) {
        core::Brick b;
        b.guid = QLatin1String(id);
        b.partNumber = QStringLiteral("3001.1");
        b.displayArea = QRectF(0, 0, 4, 2);
        layer->bricks.push_back(b);
    }
    map->layers().push_back(std::move(layer));
    map->sidecar.budgetLimits = QMap<QString, int>{ { QStringLiteral("3001.1"), 1 } };
    view.loadMap(std::move(map));
    ui::BudgetSession budget(parts_);
    budget.attach(&view);
    ui::PartUsagePanel panel(parts_);
    panel.bindMapView(&view);
    panel.setBudget(&budget);
    auto* table = panel.findChild<QTableWidget*>();
    ASSERT_EQ(table->rowCount(), 1);
    for (int c = 0; c < table->columnCount(); ++c) {
        const auto* it = table->item(0, c);
        ASSERT_NE(it->background().style(), Qt::NoBrush) << c;
        // (Its own color, else the theme's.)
        const QColor words = it->foreground().style() == Qt::NoBrush ? table->palette().color(QPalette::Text)
                                                                     : it->foreground().color();
        EXPECT_GE(contrast(words, it->background().color()), 4.5) << "column " << c;
    }
}

INSTANTIATE_TEST_SUITE_P(Themes, StateColors, ::testing::Values(ThemeChoice::Light, ThemeChoice::Dark),
                         [](const auto& info) { return info.param == ThemeChoice::Dark ? "Dark" : "Light"; });
