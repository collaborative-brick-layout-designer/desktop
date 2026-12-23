// An operating session on the desktop (Live Ops Phase 4; the web's
// opsSession.spec.ts walks the same): the Session tab starts the first
// session, a guest joins the crew, starting it locks the track with a banner
// saying who you are, the job board sends a job out, a car is dragged (and
// logged), a crew's move outside their reach is refused with why, a part
// moved meanwhile is put back, a pause unlocks, and ending it puts every car
// back; the past session shows its log and Next session copies the crew.

#include "core/LayerBrick.h"
#include "core/LayerText.h"
#include "core/Map.h"
#include "edit/EditCommands.h"
#include "edit/OpsCommands.h"
#include "edit/OpsSessionCommands.h"
#include "parts/PartsLibrary.h"
#include "rendering/SceneBuilder.h"
#include "saveload/BbmReader.h"
#include "track/Cuts.h"
#include "ui/ConfirmDialog.h"
#include "ui/LiveOpsPanel.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/TrainDialogs.h"
#include "ui/TrainsPanel.h"

#include <gtest/gtest.h>

#include <QAction>
#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QStatusBar>
#include <QTest>
#include <QTimer>
#include <QUndoStack>

#include <functional>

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
    ASSERT_TRUE(a.find<QPushButton>(QStringLiteral("opsSessionNew")));
    EXPECT_EQ(a.find<QPushButton>(QStringLiteral("opsSessionNew"))->text(), QStringLiteral("Start your first session"));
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
    // (With a session in the list below it, this isn't the first.)
    ASSERT_TRUE(a.find<QPushButton>(QStringLiteral("opsSessionNew")));
    EXPECT_EQ(a.find<QPushButton>(QStringLiteral("opsSessionNew"))->text(), QStringLiteral("New session"));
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

// A job marked done in one session is work again in the next: "Done" has no
// button on the board, so a job that kept it could never be sent out again.
TEST(OpsSessionUi, TheNextSessionStartsWithEveryJobWaiting) {
    App a;
    a.panel->showTab(ui::LiveOpsPanel::Tab::Jobs);
    a.click(QStringLiteral("opsNewJob"));
    const QString job = a.panel->openJobId();
    const QString send = QStringLiteral("opsBoardSend_") + job;
    const QString status = QStringLiteral("opsBoardStatus_") + job;
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    a.click(QStringLiteral("opsSessionNew"));
    a.click(QStringLiteral("opsSessionStart"));
    a.click(send);
    a.click(QStringLiteral("opsBoardDone_") + job);
    EXPECT_EQ(a.text(status), QStringLiteral("Done"));
    // Pausing and carrying on isn't a new session: what's done stays done.
    a.click(QStringLiteral("opsSessionPause"));
    a.click(QStringLiteral("opsSessionStart"));
    EXPECT_EQ(a.text(status), QStringLiteral("Done"));
    a.click(QStringLiteral("opsSessionEnd"));
    a.click(QStringLiteral("opsEndLeave"));

    a.click(QStringLiteral("opsSessionNext"));
    a.click(QStringLiteral("opsSessionStart"));
    EXPECT_EQ(a.text(status), QStringLiteral("Waiting"));
    a.click(send);
    EXPECT_EQ(a.text(status), QStringLiteral("Out"));
    // Marked done by mistake: out again.
    a.click(QStringLiteral("opsBoardDone_") + job);
    ASSERT_TRUE(a.find<QPushButton>(send));
    EXPECT_EQ(a.find<QPushButton>(send)->text(), QStringLiteral("Send out again"));
    a.click(send);
    EXPECT_EQ(a.text(status), QStringLiteral("Out"));
}

// A dispatcher who only views the layout moves cars in a session; a car's
// menu offers only what they can do (Load and Take off the track did nothing).
TEST(OpsSessionUi, AViewingDispatchersCarMenuHasOnlyWhatWorks) {
    App a;
    ASSERT_FALSE(a.ids.isEmpty());
    track::OpsReach reach;
    reach.all = true;
    reach.role = QStringLiteral("dispatcher");
    a.view->setOpsLock(ui::MapView::OpsLock{ reach, QStringLiteral("os-1"), QStringLiteral("dee"), QStringLiteral("Session 1") });
    // (Nor does one who edits it, as on the website: only the host does.)
    const QString car = a.ids.first();
    const auto offered = [&a, &car](const char* name) {
        std::unique_ptr<QMenu> menu(a.view->makeCarMenu(car));
        return menu && menu->findChild<QAction*>(QLatin1String(name)) != nullptr;
    };
    EXPECT_FALSE(offered("CarTakeOff"));
    EXPECT_FALSE(offered("CarLoad.loaded"));
    a.view->setRunReadOnly(true);
    EXPECT_FALSE(offered("CarTakeOff"));
    EXPECT_FALSE(offered("CarLoad.loaded"));
    EXPECT_TRUE(offered("CarOps"));
    a.view->setRunReadOnly(false);
    ui::MapView::OpsLock host = *a.view->opsLock();
    host.reach.role = QStringLiteral("host");
    a.view->setOpsLock(host);
    EXPECT_TRUE(offered("CarTakeOff"));
    EXPECT_TRUE(offered("CarLoad.loaded"));
}

namespace {
QAction* menuItem(App& a, const char* starts) {
    for (QAction* x : a.w.findChildren<QAction*>())
        if (x->isVisible() && !x->shortcut().isEmpty() && QString(x->text()).remove(QLatin1Char('&')).startsWith(QLatin1String(starts))) return x;
    return nullptr;
}
} // namespace

// Undo while a session runs (the web's sessions.test.tsx): the car goes
// back and that is logged as another move; the log is never undone, steps
// from before the session wait until it is over, and undo never takes the
// session away.
TEST(OpsSessionUi, UndoInASessionPutsTheCarBackAndLogsIt) {
    App a;
    QAction* undo = menuItem(a, "Undo");
    QAction* redo = menuItem(a, "Redo");
    ASSERT_TRUE(undo && redo);
    // Something from before the session.
    a.view->addTextAtScenePos(QStringLiteral("Station"), QPointF(0, 0));
    const auto texts = [&a] {
        size_t n = 0;
        for (const auto& l : a.map().layers())
            if (l->kind() == core::LayerKind::Text) n += static_cast<const core::LayerText&>(*l).textCells.size();
        return n;
    };
    const size_t before = texts();
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    a.click(QStringLiteral("opsSessionNew"));
    EXPECT_TRUE(undo->isEnabled());
    a.click(QStringLiteral("opsSessionStart"));
    EXPECT_FALSE(undo->isEnabled());
    a.view->undoStep();
    EXPECT_TRUE(a.view->opsLock());

    const QPointF was = a.middle(QStringLiteral("102"));
    a.drag(QStringLiteral("102"), 14);
    const QJsonArray logged = a.map().sidecar.opsLog;
    ASSERT_EQ(logged.size(), 2);
    ASSERT_TRUE(undo->isEnabled());
    undo->trigger();
    QApplication::processEvents();
    EXPECT_NEAR(a.middle(QStringLiteral("102")).y(), was.y(), 0.1);
    EXPECT_FALSE(undo->isEnabled());
    // What was logged is as it was, and the way back is logged too.
    const QJsonArray after = a.map().sidecar.opsLog;
    EXPECT_GT(after.size(), logged.size());
    for (const auto& e : logged) EXPECT_TRUE(after.contains(e));
    const auto st = edit::sessionState(a.map(), edit::kLocalUser, {}, true);
    ASSERT_TRUE(st.running && st.running->start);
    const QJsonObject at = track::replayLog(*st.running->start, st.log, st.running->id);
    for (const auto& t : a.map().sidecar.trains)
        if (!t.units.empty()) {
            EXPECT_EQ(at.value(t.id), st.running->start->trains.value(t.id).toObject().value(QStringLiteral("position")))
                << t.id.toStdString();
        }
    ASSERT_TRUE(redo->isEnabled());
    redo->trigger();
    QApplication::processEvents();
    EXPECT_NEAR(a.middle(QStringLiteral("102")).y() - was.y(), 14, 1);
    EXPECT_GT(a.map().sidecar.opsLog.size(), after.size());

    // Over: the move can be undone, then what was done before the session,
    // never the session itself; and nothing more is logged.
    a.click(QStringLiteral("opsSessionEnd"));
    a.click(QStringLiteral("opsEndLeave"));
    const qsizetype entries = a.map().sidecar.opsLog.size();
    undo->trigger();
    QApplication::processEvents();
    EXPECT_NEAR(a.middle(QStringLiteral("102")).y(), was.y(), 0.1);
    undo->trigger();
    EXPECT_EQ(texts(), before - 1);
    while (undo->isEnabled()) undo->trigger();
    ASSERT_EQ(a.map().sidecar.opsSessions.size(), 1);
    EXPECT_EQ(edit::sessionsOf(a.map()).front().status, QStringLiteral("ended"));
    EXPECT_EQ(a.map().sidecar.opsLog.size(), entries);
}

// "End the session" asks about the session it was pressed on: ended by
// someone else meanwhile, it isn't still open over the next one.
TEST(OpsSessionUi, TheEndQuestionGoesWithItsSession) {
    App a;
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    a.click(QStringLiteral("opsSessionNew"));
    a.click(QStringLiteral("opsSessionStart"));
    a.click(QStringLiteral("opsSessionEnd"));
    ASSERT_TRUE(a.find<QWidget>(QStringLiteral("opsEndDialog")));
    // Someone else ends it and sets up the next, before this panel is drawn again.
    QJsonObject first = a.map().sidecar.opsSessions.at(0).toObject();
    QJsonObject next = first;
    first.insert(QStringLiteral("status"), QStringLiteral("ended"));
    next.insert(QStringLiteral("id"), QStringLiteral("os-next"));
    a.map().sidecar.opsSessions = QJsonArray{ first, next };
    a.panel->setMap(&a.map());
    ASSERT_TRUE(a.find<QWidget>(QStringLiteral("opsSessionEnd")));
    EXPECT_FALSE(a.find<QWidget>(QStringLiteral("opsEndDialog")));
}

// Delivered to a place off the layout takes the car off the track: not
// offered for a car outside your role's reach in a running session.
TEST(OpsSessionUi, DeliveringOffTheLayoutIsOnlyForCarsYouReach) {
    App a;
    const QString car = a.ids.first();
    edit::OpsCommand(a.map(), edit::newWaybill(a.map(), QStringLiteral("w1"), car, { { QStringLiteral("yard"), {}, {}, {} } }), QString()).redo();
    a.map().sidecar.opsSessions = QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-1") },
                                                           { QStringLiteral("name"), QStringLiteral("Session 1") },
                                                           { QStringLiteral("status"), QStringLiteral("running") },
                                                           { QStringLiteral("host"), QStringLiteral("hana") },
                                                           { QStringLiteral("layout"), QStringLiteral("L1") },
                                                           { QStringLiteral("crew"), QJsonArray() } } };
    ui::LiveOpsPanel::SessionContext ctx;
    ctx.userId = QStringLiteral("ed");
    ctx.layoutId = QStringLiteral("L1");
    ctx.owner = false;
    a.panel->setSessionContext(ctx);
    a.panel->drawNow();  // (the panel opens on a running session the first time)
    a.panel->openWaybill(QStringLiteral("w1"));
    EXPECT_FALSE(a.find<QPushButton>(QStringLiteral("opsDelivered")));
    EXPECT_EQ(a.text(QStringLiteral("opsNotYours")), QStringLiteral("Taking it off the track is another role’s in this session."));
    a.panel->delivered(car);
    EXPECT_EQ(edit::pocketOf(a.map(), car), QStringLiteral("w1"));
    EXPECT_EQ(track::currentSlot(track::asWaybill(a.map().sidecar.waybills.at(0).toObject())), 1);
    ctx.userId = QStringLiteral("hana");
    a.panel->setSessionContext(ctx);
    EXPECT_TRUE(a.find<QPushButton>(QStringLiteral("opsDelivered")));
}

namespace {

// Answers the next question: Delete when `yes`, else Cancel; `body` is what it said.
void answerConfirm(bool yes, QString* body, const std::function<void()>& meanwhile = {}) {
    QTimer::singleShot(0, [yes, body, meanwhile] {
        auto* d = qobject_cast<ui::ConfirmDialog*>(QApplication::activeModalWidget());
        ASSERT_TRUE(d);
        *body = d->windowTitle() + QLatin1Char('\n') + d->bodyText();
        if (meanwhile) meanwhile();
        (yes ? d->confirmButton() : d->cancelButton())->click();
    });
}

} // namespace

// A past session is deleted from the list, once asked: with its log, for
// good (no undo step), and the steps around it stay.
TEST(OpsSessionUi, APastSessionIsDeletedOnceAsked) {
    App a;
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    a.click(QStringLiteral("opsSessionNew"));
    const QString first = edit::sessionsOf(a.map()).front().id;
    const QString del = QStringLiteral("opsPastDelete_") + first;
    a.click(QStringLiteral("opsSessionStart"));
    a.drag(QStringLiteral("102"), 14);
    EXPECT_FALSE(a.find<QPushButton>(del));
    a.click(QStringLiteral("opsSessionPause"));
    EXPECT_FALSE(a.find<QPushButton>(del));
    a.click(QStringLiteral("opsSessionEnd"));
    a.click(QStringLiteral("opsEndLeave"));
    const QPointF at = a.middle(QStringLiteral("102"));
    auto* button = a.find<QPushButton>(del);
    ASSERT_TRUE(button);
    EXPECT_TRUE(button->accessibleName().contains(edit::sessionsOf(a.map()).front().name));
    qsizetype moves = 0;
    for (const auto& e : a.map().sidecar.opsLog)
        if (e.toObject().value(QStringLiteral("kind")).toString() == QLatin1String("move")) ++moves;
    ASSERT_GT(moves, 1);
    const int steps = a.view->undoStack()->count(), index = a.view->undoStack()->index();

    QString body;
    answerConfirm(false, &body);
    a.click(del);
    EXPECT_TRUE(body.contains(edit::sessionsOf(a.map()).front().name)) << body.toStdString();
    EXPECT_TRUE(body.contains(QStringLiteral("The session and its log (%1 moves) go away for everyone on this layout.").arg(moves))) << body.toStdString();
    EXPECT_TRUE(body.contains(QStringLiteral("The cars, jobs and waybills stay where they are.")));
    EXPECT_TRUE(body.contains(QStringLiteral("This can’t be undone.")));
    ASSERT_EQ(a.map().sidecar.opsSessions.size(), 1);

    a.view->undoStack()->setClean();
    answerConfirm(true, &body);
    a.click(del);
    EXPECT_TRUE(a.map().sidecar.opsSessions.isEmpty());
    EXPECT_TRUE(a.map().sidecar.opsLog.isEmpty());
    EXPECT_FALSE(a.view->undoStack()->isClean()); // (to be saved)
    EXPECT_EQ(a.view->undoStack()->count(), steps);
    EXPECT_EQ(a.view->undoStack()->index(), index);
    EXPECT_EQ(a.middle(QStringLiteral("102")), at);
    EXPECT_FALSE(a.find<QWidget>(QStringLiteral("opsPast")));
    EXPECT_TRUE(a.saidSomething(QStringLiteral("Deleted “")));
    // Undo goes on with what was done before, and never brings it back.
    while (a.view->undoStack()->canUndo()) a.view->undoStack()->undo();
    EXPECT_TRUE(a.map().sidecar.opsSessions.isEmpty());
}

// With a full log the reason, and the past sessions with Delete, are right
// under the session that can't start; deleting one lets it start. One started
// by someone else while the question is open keeps every session.
TEST(OpsSessionUi, AFullLogPointsToThePastSessionsAndDeletingOneMakesRoom) {
    App a;
    const auto past = [](const QString& id, const QString& name, int startedAt) {
        return QJsonObject{ { QStringLiteral("id"), id }, { QStringLiteral("name"), name }, { QStringLiteral("status"), QStringLiteral("ended") }, { QStringLiteral("startedAt"), startedAt } };
    };
    a.map().sidecar.opsSessions = QJsonArray{ past(QStringLiteral("os-1"), QStringLiteral("Session 1 — Nov 1"), 1), past(QStringLiteral("os-2"), QStringLiteral("Session 2 — Nov 8"), 2) };
    QJsonArray log;
    for (int i = 0; i < track::kMaxLogEntries; ++i)
        log.append(QJsonObject{ { QStringLiteral("id"), QStringLiteral("log-%1").arg(i, 5, 10, QLatin1Char('0')) },
                                { QStringLiteral("session"), i < 5 ? QStringLiteral("os-1") : QStringLiteral("os-2") },
                                { QStringLiteral("kind"), QStringLiteral("move") } });
    a.map().sidecar.opsLog = log;
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    a.click(QStringLiteral("opsSessionNew"));
    a.click(QStringLiteral("opsSessionStart"));
    EXPECT_FALSE(a.view->opsLock());
    EXPECT_TRUE(a.saidSomething(QStringLiteral("The session log is full")));
    EXPECT_TRUE(a.text(QStringLiteral("opsLogFull")).contains(QStringLiteral("Delete a past session")));
    const auto above = [&a] {
        a.panel->drawNow();
        QApplication::processEvents();
        return a.panel->widget()->findChild<QWidget*>(QStringLiteral("opsPast"))->y() < a.panel->widget()->findChild<QWidget*>(QStringLiteral("opsCrew"))->y();
    };
    EXPECT_TRUE(above());

    QString body;
    const QJsonArray sessions = a.map().sidecar.opsSessions;
    answerConfirm(true, &body, [&a] {
        QJsonArray now = a.map().sidecar.opsSessions;
        for (qsizetype i = 0; i < now.size(); ++i) {
            QJsonObject o = now.at(i).toObject();
            if (o.value(QStringLiteral("status")).toString() == QLatin1String("setup")) o.insert(QStringLiteral("status"), QStringLiteral("paused"));
            now.replace(i, o);
        }
        a.map().sidecar.opsSessions = now;
    });
    a.click(QStringLiteral("opsPastDelete_os-1"));
    EXPECT_EQ(a.map().sidecar.opsSessions.size(), 3);
    EXPECT_TRUE(a.saidSomething(QStringLiteral("End it first")));
    a.map().sidecar.opsSessions = sessions;

    answerConfirm(true, &body);
    a.click(QStringLiteral("opsPastDelete_os-1"));
    EXPECT_TRUE(body.contains(QStringLiteral("(5 moves)"))) << body.toStdString();
    EXPECT_EQ(a.map().sidecar.opsLog.size(), track::kMaxLogEntries - 5);
    EXPECT_FALSE(a.find<QLabel>(QStringLiteral("opsLogFull")));
    EXPECT_TRUE(above()); // (the list doesn't jump away)
    a.click(QStringLiteral("opsSessionStart"));
    EXPECT_TRUE(a.view->opsLock());
}

// Someone who only views the layout isn't offered it.
TEST(OpsSessionUi, AViewerIsntOfferedToDeleteAPastSession) {
    App a;
    a.map().sidecar.opsSessions = QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-1") }, { QStringLiteral("name"), QStringLiteral("Session 1") }, { QStringLiteral("status"), QStringLiteral("ended") } } };
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    EXPECT_TRUE(a.find<QPushButton>(QStringLiteral("opsPastDelete_os-1")));
    ui::LiveOpsPanel::SessionContext viewer;
    viewer.live = true;
    viewer.owner = viewer.canEdit = false;
    a.panel->setSessionContext(viewer);
    EXPECT_TRUE(a.find<QWidget>(QStringLiteral("opsPast_os-1")));
    EXPECT_FALSE(a.find<QPushButton>(QStringLiteral("opsPastDelete_os-1")));
}
