// An operating session on the desktop (Live Ops Phase 4; the web's
// opsSession.spec.ts walks the same): the Session tab starts the first
// session, a guest joins the crew, starting it locks the track with a banner
// saying who you are, the job board sends a job out, a car is dragged (and
// logged), a crew's move outside their reach is refused with why, a part
// moved meanwhile is put back, a pause unlocks, and ending it puts every car
// back; the past session shows its log and Next session copies the crew.

#include "core/LayerBrick.h"
#include "core/Map.h"
#include "edit/EditCommands.h"
#include "edit/OpsSessionCommands.h"
#include "parts/PartsLibrary.h"
#include "rendering/SceneBuilder.h"
#include "saveload/BbmReader.h"
#include "track/Cuts.h"
#include "ui/LiveOpsPanel.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/TrainDialogs.h"
#include "ui/TrainsPanel.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStatusBar>
#include <QTest>
#include <QUndoStack>

using namespace bld;

namespace {

parts::PartsLibrary& library() {
    static parts::PartsLibrary* lib = [] {
        auto* l = new parts::PartsLibrary;
        l->addSearchPath(QStringLiteral(BLD_PARTS_LIBRARY_ROOT));
        l->scan();
        return l;
    }();
    return *lib;
}

// The stub of 9V track in tight-corner.bbm: 96 studs from (456, 144) down.
constexpr double kX = 456;
constexpr double kTop = 144;

struct App {
    ui::MainWindow w{ library() };
    ui::MapView* view = nullptr;
    ui::LiveOpsPanel* panel = nullptr;
    ui::TrainsPanel* trains = nullptr;
    QMap<QString, QString> ids; // number -> id
    App() {
        w.resize(1400, 900);
        w.show();
        listen();
        view = w.findChild<ui::MapView*>();
        panel = w.findChild<ui::LiveOpsPanel*>();
        trains = w.findChild<ui::TrainsPanel*>();
        auto res = saveload::readBbm(QStringLiteral(BLD_SOURCE_DIR "/fixtures/bbm-corpus/tight-corner.bbm"));
        res.map->sidecar.layoutPlaces =
            QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("yard") },
                                     { QStringLiteral("name"), QStringLiteral("East Yard") },
                                     { QStringLiteral("kind"), QStringLiteral("yard") },
                                     { QStringLiteral("spots"), QJsonArray() } } };
        view->loadMap(std::move(res.map));
        int n = 0;
        trains->setEditStock([&n](const core::RollingStock& s, bool) -> std::optional<core::RollingStock> {
            core::RollingStock c = ui::withLength(s, 20);
            c.number = QString::number(101 + n++);
            return c;
        });
        trains->setConfirm([](const QString&) { return true; });
        for (int i = 0; i < 2; ++i) trains->newStock();
        for (const auto& s : map().sidecar.rollingStock) ids.insert(s.number, s.id);
        for (const QString& id : ids) trains->setTicked(id, true);
        trains->findChild<QPushButton*>(QStringLiteral("carsPlace"))->click();
        view->trainPlaceClick(QPointF(kX, kTop + 10));
        view->showSpot(QPointF(kX, kTop + 48));
        QApplication::processEvents();
        panel->show();
        panel->setConfirm([](const QString&) { return true; });
    }
    core::Map& map() { return *view->currentMap(); }
    template <class T> T* find(const QString& name) {
        panel->drawNow();
        return panel->widget()->findChild<T*>(name);
    }
    void click(const QString& name) {
        auto* b = find<QPushButton>(name);
        ASSERT_TRUE(b) << name.toStdString();
        ASSERT_TRUE(b->isEnabled()) << name.toStdString();
        b->click();
        QApplication::processEvents();
    }
    QString text(const QString& name) {
        auto* l = find<QLabel>(name);
        return l ? l->text() : QString();
    }
    QPointF middle(const QString& number) const {
        for (double y = kTop; y < kTop + 96; y += 0.5)
            if (const auto c = view->carAt(QPointF(kX, y)); c && c->stock == ids[number]) return c->middle;
        return {};
    }
    QPoint onScreen(QPointF studs) const {
        return view->mapFromScene(studs * rendering::SceneBuilder::kPixelsPerStud);
    }
    void drag(const QString& number, double dy) const {
        const QPointF at = middle(number);
        QTest::mousePress(view->viewport(), Qt::LeftButton, {}, onScreen(at));
        QTest::mouseMove(view->viewport(), onScreen(at + QPointF(0, dy / 2)));
        QTest::mouseMove(view->viewport(), onScreen(at + QPointF(0, dy)));
        QTest::mouseRelease(view->viewport(), Qt::LeftButton, {}, onScreen(at + QPointF(0, dy)));
        QApplication::processEvents();
    }
    // What the status bar said since the last forget(): the bar shows one line,
    // and the autosave's own message can replace the one under test (it did, on
    // a slow sanitizer run), so the test listens instead of reading it back.
    QStringList said;
    void listen() { QObject::connect(w.statusBar(), &QStatusBar::messageChanged, &w, [this](const QString& m) { said << m; }); }
    bool saidSomething(const QString& part) const {
        for (const QString& m : said)
            if (m.contains(part)) return true;
        return false;
    }
};

} // namespace

TEST(OpsSessionUi, StartLockMoveRefuseEndAndTheNextSession) {
    App a;
    ASSERT_FALSE(a.ids.isEmpty());
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    // No session yet: what one is, and the way to start.
    ASSERT_TRUE(a.find<QWidget>(QStringLiteral("opsSessionNone")));
    a.click(QStringLiteral("opsSessionNew"));
    ASSERT_EQ(a.map().sidecar.opsSessions.size(), 1);
    EXPECT_EQ(a.text(QStringLiteral("opsSessionStatus")),
              QStringLiteral("Being set up: give people their roles, then start."));

    // A guest joins the crew, as the yard's yardmaster.
    auto* pick = a.find<QComboBox>(QStringLiteral("opsCrewPick"));
    ASSERT_TRUE(pick);
    pick->setCurrentIndex(pick->findData(QStringLiteral("guest")));
    // (Add, beside the pick, comes on once someone is picked.)
    auto* add = a.panel->widget()->findChild<QPushButton*>(QStringLiteral("opsCrewAdd"));
    ASSERT_TRUE(add && add->isEnabled());
    add->click();
    auto crew = edit::sessionsOf(a.map()).front().crew;
    ASSERT_EQ(crew.size(), 1u);
    EXPECT_TRUE(crew.front().userId.isEmpty());
    auto* role = a.find<QComboBox>(QStringLiteral("opsCrewRole"));
    ASSERT_TRUE(role);
    role->setCurrentIndex(role->findData(QStringLiteral("yardmaster")));
    emit role->activated(role->currentIndex());
    auto* yard = a.find<QComboBox>(QStringLiteral("opsCrewYard"));
    ASSERT_TRUE(yard);
    yard->setCurrentIndex(yard->findData(QStringLiteral("yard")));
    emit yard->activated(yard->currentIndex());
    crew = edit::sessionsOf(a.map()).front().crew;
    EXPECT_EQ(crew.front().role, QStringLiteral("yardmaster"));
    EXPECT_EQ(crew.front().places, QStringList{ QStringLiteral("yard") });

    // A job on the board waits until the session starts.
    a.panel->showTab(ui::LiveOpsPanel::Tab::Jobs);
    a.click(QStringLiteral("opsNewJob"));
    const QString job = a.panel->openJobId();
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    EXPECT_FALSE(a.find<QPushButton>(QStringLiteral("opsBoardSend_") + job));

    // Started: the track is locked, and the banner says who you are.
    a.click(QStringLiteral("opsSessionStart"));
    ASSERT_TRUE(a.view->opsLock());
    ASSERT_TRUE(a.view->opsBanner() && a.view->opsBanner()->isVisible());
    const QString banner =
        a.view->opsBanner()->findChild<QLabel*>(QStringLiteral("OpsSessionBarText"))->text();
    EXPECT_TRUE(banner.contains(QStringLiteral("running · you’re the Host"))) << banner.toStdString();
    EXPECT_TRUE(banner.contains(QStringLiteral("The track is locked while it runs.")))
        << banner.toStdString();
    EXPECT_FALSE(a.view->isInteractive());

    // The job goes out, logged.
    a.click(QStringLiteral("opsBoardSend_") + job);
    EXPECT_EQ(a.text(QStringLiteral("opsBoardStatus_") + job), QStringLiteral("Out"));
    ASSERT_EQ(a.map().sidecar.opsLog.size(), 1);

    // The host drags a car off its cut: it moves, and both cuts' moves are logged.
    const QPointF was = a.middle(QStringLiteral("102"));
    a.drag(QStringLiteral("102"), 14);
    EXPECT_NEAR(a.middle(QStringLiteral("102")).y() - was.y(), 14, 1);
    const auto log = edit::logOf(a.map());
    ASSERT_EQ(log.size(), 3u);
    EXPECT_EQ(log.back().kind, QStringLiteral("move"));
    EXPECT_EQ(log.back().by, edit::kLocalUser);

    // A part moved meanwhile (from a menu, say) is put back, and why is said.
    core::Map& m = a.map();
    int layer = -1;
    QString guid;
    for (size_t i = 0; i < m.layers().size() && guid.isEmpty(); ++i)
        if (m.layers()[i]->kind() == core::LayerKind::Brick) {
            layer = static_cast<int>(i);
            guid = static_cast<const core::LayerBrick&>(*m.layers()[i]).bricks.front().guid;
        }
    const auto brickTopLeft = [&] {
        for (const auto& b :
             static_cast<const core::LayerBrick&>(*a.map().layers()[static_cast<size_t>(layer)]).bricks)
            if (b.guid == guid) return b.displayArea.topLeft();
        return QPointF();
    };
    const QPointF from = brickTopLeft();
    a.said.clear();
    a.view->undoStack()->push(
        new edit::MoveBricksCommand(m, { { { layer, guid }, from, from + QPointF(8, 0) } }));
    QApplication::processEvents();
    EXPECT_EQ(brickTopLeft(), from);
    EXPECT_TRUE(a.saidSomething(QStringLiteral("the track is locked"))) << a.said.join(QStringLiteral(" | ")).toStdString();

    // Someone whose role doesn't reach that car: the drag is refused, with why.
    ui::MapView::OpsLock crewLock = *a.view->opsLock();
    crewLock.reach = track::OpsReach{};
    crewLock.reach.role = QStringLiteral("crew");
    crewLock.reach.trains.insert(QStringLiteral("another-train"));
    a.view->setOpsLock(crewLock);
    const QPointF still = a.middle(QStringLiteral("101"));
    const qsizetype entries = a.map().sidecar.opsLog.size();
    a.said.clear();
    a.drag(QStringLiteral("101"), 14);
    EXPECT_NEAR(a.middle(QStringLiteral("101")).y(), still.y(), 0.1);
    EXPECT_EQ(a.map().sidecar.opsLog.size(), entries);
    EXPECT_TRUE(a.saidSomething(QStringLiteral("That car is outside your role’s reach in this session.")))
        << a.said.join(QStringLiteral(" | ")).toStdString();
    a.panel->drawNow(); // (the window sets the host's lock again on the next change)

    // Paused: the track can be changed; carried on: locked again.
    a.click(QStringLiteral("opsSessionPause"));
    EXPECT_FALSE(a.view->opsLock());
    EXPECT_FALSE(a.view->opsBanner()->isVisible());
    EXPECT_TRUE(a.view->isInteractive());
    EXPECT_EQ(a.text(QStringLiteral("opsSessionStatus")),
              QStringLiteral("Paused: the track can be changed. Carry on when you’re ready."));
    a.click(QStringLiteral("opsSessionStart"));
    ASSERT_TRUE(a.view->opsLock());

    // Ended, every car put back where the session started.
    a.click(QStringLiteral("opsSessionEnd"));
    EXPECT_TRUE(
        a.text(QStringLiteral("opsEndSummary")).startsWith(QStringLiteral("2 moves made, 2 cuts moved")));
    a.click(QStringLiteral("opsEndBack"));
    EXPECT_FALSE(a.view->opsLock());
    EXPECT_NEAR(a.middle(QStringLiteral("102")).y(), was.y(), 0.5);
    EXPECT_EQ(edit::sessionsOf(a.map()).front().status, QStringLiteral("ended"));

    // The past session shows its log, and the next one keeps the crew.
    const QString past = edit::sessionsOf(a.map()).front().id;
    a.click(QStringLiteral("opsPast_") + past);
    EXPECT_TRUE(a.text(QStringLiteral("opsPastLog")).contains(QStringLiteral("moved")))
        << a.text(QStringLiteral("opsPastLog")).toStdString();
    a.click(QStringLiteral("opsSessionNext"));
    ASSERT_EQ(a.map().sidecar.opsSessions.size(), 2);
    const auto next = edit::sessionState(a.map(), edit::kLocalUser, {}, true).current;
    ASSERT_TRUE(next);
    EXPECT_EQ(next->status, QStringLiteral("setup"));
    ASSERT_EQ(next->crew.size(), 1u);
    EXPECT_EQ(next->crew.front().role, QStringLiteral("yardmaster"));
}

// A yard on loose track is all of its track, as far as the first switch or
// crossing (the web's opsSession.spec.ts walks the same): its yardmaster
// drags a car standing some pieces of track away from the yard's spot; with
// the spot on the other loop, which this one meets only at the crossover,
// the car isn't theirs.
TEST(OpsSessionUi, AYardmasterWorksAllOfALooseYardsTrackToTheCrossover) {
    App a;
    ASSERT_FALSE(a.ids.isEmpty());
    const auto yardOn = [&a](const char* brick) {
        QJsonObject yard = a.map().sidecar.layoutPlaces.at(0).toObject();
        yard.insert(QStringLiteral("spots"),
                    QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("s1") },
                                             { QStringLiteral("name"), QStringLiteral("Track 1") },
                                             { QStringLiteral("track"),
                                               QJsonObject{ { QStringLiteral("brick"), QLatin1String(brick) },
                                                            { QStringLiteral("from"), 0 },
                                                            { QStringLiteral("to"), 1 } } } } });
        a.map().sidecar.layoutPlaces = QJsonArray{ yard };
    };
    track::CrewMember yan =
        edit::crewMember(QStringLiteral("yan"), QStringLiteral("Yan"), QStringLiteral("yardmaster"));
    yan.places = QStringList{ QStringLiteral("yard") };
    a.map().sidecar.opsSessions =
        QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-1") },
                                 { QStringLiteral("name"), QStringLiteral("Session 1") },
                                 { QStringLiteral("status"), QStringLiteral("running") },
                                 { QStringLiteral("layout"), QString() },
                                 { QStringLiteral("host"), edit::kLocalUser },
                                 { QStringLiteral("crew"), edit::crewJson({ yan }) } } };
    // What Yan may do in the layout as it is, as his own computer works it out.
    const auto asYan = [&a] {
        const auto st = edit::sessionState(a.map(), QStringLiteral("yan"), {}, false);
        ASSERT_TRUE(st.running);
        ASSERT_EQ(st.reach.role, QStringLiteral("yardmaster"));
        a.view->setOpsLock(
            ui::MapView::OpsLock{ st.reach, st.running->id, QStringLiteral("yan"), QStringLiteral("Session 1") });
        a.said.clear();
    };

    // The spot is on 1339, further down the track than the pieces the car stands on and is dragged to.
    yardOn("1339");
    asYan();
    ASSERT_FALSE(HasFatalFailure());
    const QPointF was = a.middle(QStringLiteral("102"));
    ASSERT_LT(was.y(), kTop + 48) << "the car has to stand away from the yard's spot";
    a.drag(QStringLiteral("102"), 14);
    EXPECT_NEAR(a.middle(QStringLiteral("102")).y() - was.y(), 14, 1)
        << a.said.join(QStringLiteral(" | ")).toStdString();
    EXPECT_FALSE(a.saidSomething(QStringLiteral("outside your role’s reach")));

    // On the other loop (1336, beside it): past the crossover, so refused, with why.
    yardOn("1336");
    asYan();
    ASSERT_FALSE(HasFatalFailure());
    const QPointF still = a.middle(QStringLiteral("102"));
    a.drag(QStringLiteral("102"), 14);
    EXPECT_NEAR(a.middle(QStringLiteral("102")).y(), still.y(), 0.1);
    EXPECT_TRUE(a.saidSomething(QStringLiteral("That car is outside your role’s reach in this session.")))
        << a.said.join(QStringLiteral(" | ")).toStdString();
}
