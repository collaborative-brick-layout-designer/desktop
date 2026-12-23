// The welcome and the guided tours: the catalogue is the web app's
// tours.json (same ids, same words; with BLD_WEB_REPO set the copy is
// compared byte for byte), every editor and room step finds its control,
// and the tour card itself: Back / Next / Skip, Esc, Tab staying in the
// card, the outline round the control, and toursSeen remembering it.

#include "core/Map.h"
#include "core/Module.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/ModulesPanel.h"
#include "ui/SettingsDialog.h"
#include "ui/UpdateCheck.h"
#include "ui/theme/AppPrefs.h"
#include "ui/tours/Tours.h"
#include "ui/venue/VenueDesignerDialog.h"
#include "parts/PartsLibrary.h"

#include <gtest/gtest.h>

#include <QAbstractButton>
#include <QApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTest>
#include <QTimer>
#include <QTranslator>

using namespace bld;
using namespace bld::ui;
namespace ev = bld::edit::venue;

namespace {

constexpr const char* kGroup = "test-tours";

class Tours : public ::testing::Test {
protected:
    void SetUp() override { QSettings().remove(QString::fromLatin1(kGroup)); }
    void TearDown() override { QSettings().remove(QString::fromLatin1(kGroup)); }
};

QByteArray readAll(const QString& path) {
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

QPushButton* cardButton(tours::TourOverlay* o, const char* name) {
    return o->card()->findChild<QPushButton*>(QString::fromLatin1(name));
}

QString cardTitle(tours::TourOverlay* o) { return o->card()->findChild<QLabel*>(QStringLiteral("TourTitle"))->text(); }

// A window with a couple of tagged controls.
struct Host {
    QWidget window;
    QPushButton* parts = new QPushButton(QStringLiteral("Parts"), &window);
    QPushButton* sheets = new QPushButton(QStringLiteral("Sheets"), &window);
    QWidget* map = new QWidget(&window);
    Host() {
        window.resize(900, 600);
        parts->setGeometry(20, 20, 120, 40);
        sheets->setGeometry(600, 400, 100, 40);
        map->setGeometry(200, 100, 300, 200);
        tours::tag(parts, QStringLiteral("panel.parts"));
        tours::tag(sheets, QStringLiteral("panel.sheets"));
        tours::tag(map, QStringLiteral("map"));
        window.show();
        QApplication::processEvents();
    }
};

}  // namespace

TEST_F(Tours, TheCatalogueIsTheWebAppsFile) {
    const auto& c = tours::catalogue();
    EXPECT_EQ(c.welcome.id, QStringLiteral("welcome"));
    QStringList ids;
    for (const auto& t : c.tours) ids << t.id;
    // The web's "import" tour (its import dialog) has web steps only: not here. "history" is
    // Version History's own (its window starts it), so it isn't in Help or Settings.
    EXPECT_EQ(ids, (QStringList{ "editor", "rooms", "clubs", "modules", "routes", "ops", "trains", "view", "history" }));
    EXPECT_EQ(tours::findTour(QStringLiteral("import")), nullptr);
    // The venue tour keeps its id; people see "Venues".
    EXPECT_EQ(tours::findTour(QStringLiteral("rooms"))->title, QStringLiteral("Venues"));
    for (const auto& t : c.tours) {
        EXPECT_GE(t.steps.size(), 4) << t.id.toStdString();
        // Seven, but the Clubs tour has the desktop's two server steps, a Partner clubs stop and the bell: nine.
        EXPECT_LE(t.steps.size(), t.id == QLatin1String("clubs") ? 9 : 7) << t.id.toStdString();
        for (const auto& s : t.steps) {
            EXPECT_FALSE(s.title.isEmpty());
            EXPECT_LE(s.text.size(), 120) << s.text.toStdString();
        }
    }
    // The phone tour is the web's; the desktop offers the others.
    QStringList here;
    for (const auto* t : tours::desktopTours()) here << t->id;
    EXPECT_EQ(here, (QStringList{ "editor", "rooms", "clubs", "modules", "routes", "ops", "trains" }));
    EXPECT_EQ(tours::stepCount(2, 5), QStringLiteral("2 of 5"));
    // Version history: the list, keeping one, restoring and copying out (tagged in VersionHistoryDialog).
    QStringList targets;
    for (const auto& st : tours::findTour(QStringLiteral("history"))->steps) targets << st.target;
    EXPECT_EQ(targets, (QStringList{ "versionHistory.list", "versionHistory.keep", "versionHistory.restore", "versionHistory.copy" }));

    // The embedded copy is the file in the tree, and it says where its twin lives.
    const QByteArray embedded = readAll(QStringLiteral(":/bld/tours/tours.json"));
    EXPECT_EQ(embedded, readAll(QStringLiteral(BLD_SOURCE_DIR "/src/ui/tours/tours.json")));
    const QString about = QJsonDocument::fromJson(embedded).object().value(QStringLiteral("_about")).toString();
    EXPECT_TRUE(about.contains(QStringLiteral("apps/web/src/tours/tours.json")));
    // With the web repo beside it, the two files are identical.
    const QByteArray web = qgetenv("BLD_WEB_REPO");
    if (!web.isEmpty()) {
        EXPECT_EQ(embedded, readAll(QString::fromLocal8Bit(web) + QStringLiteral("/apps/web/src/tours/tours.json")));
    }
}

namespace {

// Stands in for a language: "Tours" text comes back in brackets.
class BracketTranslator : public QTranslator {
public:
    bool isEmpty() const override { return false; }
    QString translate(const char* context, const char* source, const char*, int) const override {
        if (qstrcmp(context, "Tours") != 0) return {};
        return QStringLiteral("[%1]").arg(QString::fromUtf8(source));
    }
};

// Every string people read in a tours.json, the way gen-tour-strings.py walks it.
QStringList readable(const QJsonObject& root) {
    QStringList out;
    const QJsonObject w = root.value(QLatin1String("welcome")).toObject();
    out << w.value(QLatin1String("title")).toString() << w.value(QLatin1String("text")).toString();
    const QJsonObject actions = w.value(QLatin1String("actions")).toObject();
    for (const char* k : { "layout", "club", "tour" }) {
        const QJsonObject a = actions.value(QLatin1String(k)).toObject();
        out << a.value(QLatin1String("label")).toString() << a.value(QLatin1String("text")).toString();
    }
    out << w.value(QLatin1String("dismiss")).toString();
    const QJsonObject b = root.value(QLatin1String("buttons")).toObject();
    for (const char* k : { "next", "back", "skip", "done", "of" }) out << b.value(QLatin1String(k)).toString();
    for (const auto& tv : root.value(QLatin1String("tours")).toArray()) {
        const QJsonObject t = tv.toObject();
        out << t.value(QLatin1String("title")).toString();
        for (const auto& sv : t.value(QLatin1String("steps")).toArray())
            out << sv.toObject().value(QLatin1String("title")).toString() << sv.toObject().value(QLatin1String("text")).toString();
    }
    out.removeDuplicates();
    return out;
}

}  // namespace

TEST_F(Tours, EveryStringInToursJsonIsMarkedForTranslation) {
    const QJsonObject root = QJsonDocument::fromJson(readAll(QStringLiteral(":/bld/tours/tours.json"))).object();
    EXPECT_EQ(tours::tourStrings(), readable(root))
        << "tours.json changed: run scripts/gen-tour-strings.py to update TourStrings.cpp";
}

TEST_F(Tours, TheTextIsReadInTheAppsLanguage) {
    BracketTranslator lang;
    QCoreApplication::installTranslator(&lang);
    const tours::Catalogue c = tours::translated(tours::parseCatalogue(readAll(QStringLiteral(":/bld/tours/tours.json"))));
    QCoreApplication::removeTranslator(&lang);
    const tours::Catalogue raw = tours::parseCatalogue(readAll(QStringLiteral(":/bld/tours/tours.json")));

    EXPECT_EQ(c.welcome.title, QStringLiteral("[%1]").arg(raw.welcome.title));
    EXPECT_EQ(c.welcome.layoutLabel, QStringLiteral("[%1]").arg(raw.welcome.layoutLabel));
    EXPECT_EQ(c.welcome.dismiss, QStringLiteral("[%1]").arg(raw.welcome.dismiss));
    EXPECT_EQ(c.buttons.of, QStringLiteral("[{n} of {total}]"));
    ASSERT_EQ(c.tours.size(), raw.tours.size());
    for (int i = 0; i < c.tours.size(); ++i) {
        EXPECT_EQ(c.tours[i].title, QStringLiteral("[%1]").arg(raw.tours[i].title));
        // Ids, devices and targets aren't words people read.
        EXPECT_EQ(c.tours[i].id, raw.tours[i].id);
        EXPECT_EQ(c.tours[i].devices, raw.tours[i].devices);
        ASSERT_EQ(c.tours[i].steps.size(), raw.tours[i].steps.size());
        for (int j = 0; j < c.tours[i].steps.size(); ++j) {
            EXPECT_EQ(c.tours[i].steps[j].target, raw.tours[i].steps[j].target);
            EXPECT_EQ(c.tours[i].steps[j].title, QStringLiteral("[%1]").arg(raw.tours[i].steps[j].title));
            EXPECT_EQ(c.tours[i].steps[j].text, QStringLiteral("[%1]").arg(raw.tours[i].steps[j].text));
        }
    }
    EXPECT_EQ(c.welcome.id, raw.welcome.id);
}

TEST_F(Tours, ParsingKeepsEveryField) {
    const auto c = tours::parseCatalogue(R"({"welcome":{"id":"w","title":"T","text":"X","dismiss":"No",
        "actions":{"layout":{"label":"L","text":"LT"},"club":{"label":"C","text":"CT"},"tour":{"label":"G","text":"GT"}}},
        "buttons":{"next":"N","back":"B","skip":"S","done":"D","of":"{n}/{total}"},
        "tours":[{"id":"a","title":"A","devices":"all","steps":[{"target":"t","title":"st","text":"sx"},
            {"target":"w","apps":["web"],"title":"wt","text":"wx"},{"target":"d","apps":["desktop"],"title":"dt","text":"dx"}]}]})");
    EXPECT_EQ(c.welcome.clubText, QStringLiteral("CT"));
    EXPECT_EQ(c.welcome.tourLabel, QStringLiteral("G"));
    EXPECT_EQ(c.welcome.dismiss, QStringLiteral("No"));
    EXPECT_EQ(c.buttons.done, QStringLiteral("D"));
    ASSERT_EQ(c.tours.size(), 1);
    EXPECT_EQ(c.tours[0].steps[0].target, QStringLiteral("t"));
    // A step for the web only is left out.
    ASSERT_EQ(c.tours[0].steps.size(), 2);
    EXPECT_EQ(c.tours[0].steps[1].target, QStringLiteral("d"));
    EXPECT_TRUE(tours::parseCatalogue("not json").tours.isEmpty());
}

TEST_F(Tours, EveryEditorStepFindsItsControl) {
    QStandardPaths::setTestModeEnabled(true);
    UpdateCheck::setCheckAtStartupEnabled(false);
    parts::PartsLibrary lib;
    {
        MainWindow w(lib);
        w.resize(1280, 800);
        w.show();
        QApplication::processEvents();
        for (const auto& s : tours::findTour(QStringLiteral("editor"))->steps)
            EXPECT_NE(tours::findTarget(&w, s.target), nullptr) << s.target.toStdString();
        // The clubs tour starts at the server status, a step for the desktop only.
        EXPECT_EQ(tours::findTour(QStringLiteral("clubs"))->steps.first().target,
                  QStringLiteral("servers.status"));
        EXPECT_NE(tours::findTarget(&w, QStringLiteral("servers.status")), nullptr);
        // A narrow window folds the toolbar's "?" away: the menu bar's Help stands in.
        w.resize(640, 700);
        QApplication::processEvents();
        EXPECT_NE(tours::findTarget(&w, QStringLiteral("help.menu")), nullptr);
        EXPECT_NE(tours::findTarget(&w, QStringLiteral("share.picture")), nullptr);
        // Help › Tour: … for each desktop tour.
        for (const auto* t : tours::desktopTours())
            EXPECT_NE(w.findChild<QAction*>(QStringLiteral("help.tour.") + t->id), nullptr) << t->id.toStdString();
    }
    QStandardPaths::setTestModeEnabled(false);
}

// The Modules tour: the panel, Make a module, a module's ⋯ and the
// layout's Tables and power, with a module in the layout.
TEST_F(Tours, EveryModulesStepFindsItsControl) {
    QStandardPaths::setTestModeEnabled(true);
    UpdateCheck::setCheckAtStartupEnabled(false);
    parts::PartsLibrary lib;
    {
        MainWindow w(lib);
        w.resize(1280, 800);
        w.ensureDocument();
        w.show();
        auto* view = w.findChild<MapView*>();
        auto* panel = w.findChild<ModulesPanel*>();
        ASSERT_TRUE(view && panel);
        core::Module m;
        m.id = QStringLiteral("m1");
        m.name = QStringLiteral("Depot");
        view->currentMap()->sidecar.modules.push_back(m);
        panel->setMap(view->currentMap());
        panel->show();
        panel->raise();
        QApplication::processEvents();
        for (const auto& s : tours::findTour(QStringLiteral("modules"))->steps)
            EXPECT_NE(tours::findTarget(&w, s.target), nullptr) << s.target.toStdString();
        view->currentMap()->sidecar.modules.clear();
    }
    QStandardPaths::setTestModeEnabled(false);
}

TEST_F(Tours, EveryRoomStepFindsItsControl) {
    VenueDesignerDialog dlg(ev::emptyVenue(QStringLiteral("Hall")), QStringLiteral("test"), QStringLiteral("Save"),
                            [](const core::Venue&) { return QString(); });
    dlg.resize(1200, 800);
    dlg.show();
    QApplication::processEvents();
    for (const auto& s : tours::findTour(QStringLiteral("rooms"))->steps)
        EXPECT_NE(tours::findTarget(&dlg, s.target), nullptr) << s.target.toStdString();
}

TEST_F(Tours, AFallbackStandsInOnlyWhileTheControlIsHidden) {
    QWidget window;
    window.resize(900, 600);
    // The fallback comes first, as the toolbar comes before its buttons.
    auto* bar = new QWidget(&window);
    bar->setGeometry(0, 500, 900, 40);
    tours::tag(bar, QStringLiteral("share.picture"), true);
    auto* button = new QPushButton(QStringLiteral("Picture"), &window);
    button->setGeometry(20, 20, 100, 40);
    tours::tag(button, QStringLiteral("share.picture"));
    window.show();
    QApplication::processEvents();
    EXPECT_EQ(tours::findTarget(&window, QStringLiteral("share.picture")), button);
    button->hide();
    EXPECT_EQ(tours::findTarget(&window, QStringLiteral("share.picture")), bar);
}

TEST_F(Tours, NextBackAndDoneRememberTheTour) {
    theme::PrefsStore store(QString::fromLatin1(kGroup));
    Host h;
    auto* o = tours::startTour(&h.window, QStringLiteral("editor"), store);
    ASSERT_NE(o, nullptr);
    // Only the steps this window has something for (parts, sheets and the map's two).
    const auto& steps = o->tour().steps;
    ASSERT_EQ(steps.size(), 4);
    EXPECT_EQ(cardTitle(o), steps[0].title);
    EXPECT_EQ(o->card()->findChild<QLabel*>(QStringLiteral("TourCount"))->text(),
              QStringLiteral("The editor · 1 of %1").arg(steps.size()));
    EXPECT_FALSE(cardButton(o, "TourBack")->isVisible());
    // The outline sits round the parts button, the card beside it.
    EXPECT_EQ(o->target(), h.parts);
    EXPECT_EQ(o->hole(), QRect(14, 14, 132, 52));
    EXPECT_FALSE(o->card()->geometry().intersects(o->hole()));

    cardButton(o, "TourNext")->click();
    EXPECT_EQ(o->step(), 1);
    EXPECT_EQ(o->target(), h.sheets);
    EXPECT_TRUE(cardButton(o, "TourBack")->isVisible());
    cardButton(o, "TourBack")->click();
    EXPECT_EQ(o->step(), 0);

    // A control gone while the tour runs: no outline, the card in the middle.
    h.sheets->hide();
    cardButton(o, "TourNext")->click();
    EXPECT_EQ(o->target(), nullptr);
    EXPECT_TRUE(o->hole().isEmpty());
    EXPECT_NEAR(o->card()->geometry().center().x(), o->rect().center().x(), 2);

    while (o->step() < steps.size() - 1) cardButton(o, "TourNext")->click();
    EXPECT_FALSE(cardButton(o, "TourSkip")->isVisible());
    EXPECT_EQ(cardButton(o, "TourNext")->text(), QStringLiteral("Done"));
    bool ended = false;
    QObject::connect(o, &tours::TourOverlay::finished, [&ended] { ended = true; });
    cardButton(o, "TourNext")->click();
    QApplication::processEvents();
    EXPECT_TRUE(ended);
    EXPECT_TRUE(store.prefs().toursSeen.contains(QStringLiteral("editor")));
    QApplication::processEvents();
    EXPECT_TRUE(h.window.findChildren<tours::TourOverlay*>().isEmpty());
}

TEST_F(Tours, FollowsTheControlWhenItMoves) {
    theme::PrefsStore store(QString::fromLatin1(kGroup));
    // The control sits inside a panel, so moving it tells the window nothing:
    // the overlay keeps looking on its own.
    QWidget window;
    window.resize(900, 600);
    auto* panel = new QWidget(&window);
    panel->setGeometry(0, 0, 900, 600);
    auto* parts = new QPushButton(QStringLiteral("Parts"), panel);
    parts->setGeometry(20, 20, 120, 40);
    tours::tag(parts, QStringLiteral("panel.parts"));
    auto* sheets = new QPushButton(QStringLiteral("Sheets"), panel);
    sheets->setGeometry(600, 400, 100, 40);
    tours::tag(sheets, QStringLiteral("panel.sheets"));
    window.show();
    QApplication::processEvents();
    auto* o = tours::startTour(&window, QStringLiteral("editor"), store);
    EXPECT_EQ(o->hole(), QRect(14, 14, 132, 52));
    parts->setGeometry(200, 100, 120, 40);
    EXPECT_TRUE(QTest::qWaitFor([&] { return o->hole() == QRect(194, 94, 132, 52); }));

    // A control that shows up a moment after the step starts (a panel still opening) is found.
    parts->hide();
    o->next();
    o->back();
    EXPECT_TRUE(o->hole().isEmpty());
    QTimer::singleShot(100, parts, [parts] { parts->show(); });
    EXPECT_TRUE(QTest::qWaitFor([&] { return o->target() == parts && o->hole() == QRect(194, 94, 132, 52); }));

    // A control that goes away is let go at once.
    delete parts;
    EXPECT_EQ(o->target(), nullptr);
    EXPECT_TRUE(QTest::qWaitFor([&] { return o->hole().isEmpty(); }));
}

TEST_F(Tours, TheKeyboardStaysInTheCardAndEscCloses) {
    theme::PrefsStore store(QString::fromLatin1(kGroup));
    Host h;
    h.window.activateWindow();
    h.sheets->setFocus();
    auto* o = tours::startTour(&h.window, QStringLiteral("editor"), store);
    cardButton(o, "TourNext")->click();
    QApplication::processEvents();
    auto* next = cardButton(o, "TourNext");
    EXPECT_EQ(QApplication::focusWidget(), next);
    // Next → (wraps) Skip → Back → Next.
    QTest::keyClick(next, Qt::Key_Tab);
    EXPECT_EQ(QApplication::focusWidget(), cardButton(o, "TourSkip"));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Tab);
    EXPECT_EQ(QApplication::focusWidget(), cardButton(o, "TourBack"));
    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Backtab);
    EXPECT_EQ(QApplication::focusWidget(), cardButton(o, "TourSkip"));

    QTest::keyClick(QApplication::focusWidget(), Qt::Key_Escape);
    QApplication::processEvents();
    QApplication::processEvents();
    EXPECT_TRUE(h.window.findChildren<tours::TourOverlay*>().isEmpty());
    EXPECT_TRUE(store.prefs().toursSeen.contains(QStringLiteral("editor")));
    // The focus goes back where it was.
    EXPECT_EQ(QApplication::focusWidget(), h.sheets);
}

TEST_F(Tours, SkipRemembersItAndClicksDontReachTheWindow) {
    theme::PrefsStore store(QString::fromLatin1(kGroup));
    Host h;
    int clicked = 0;
    QObject::connect(h.parts, &QPushButton::clicked, [&clicked] { ++clicked; });
    auto* o = tours::startTour(&h.window, QStringLiteral("rooms"), store);
    h.parts->setFocus();
    QTest::mouseClick(o, Qt::LeftButton, {}, h.parts->geometry().center());
    EXPECT_EQ(clicked, 0);
    // A click on the dimmed page puts the focus back in the card.
    EXPECT_EQ(QApplication::focusWidget(), cardButton(o, "TourNext"));
    cardButton(o, "TourSkip")->click();
    QApplication::processEvents();
    EXPECT_EQ(store.prefs().toursSeen, QStringList{ QStringLiteral("rooms") });
}

TEST_F(Tours, TheWelcomeOffersThreeWaysIn) {
    const auto& w = tours::catalogue().welcome;
    tours::WelcomeDialog dlg;
    auto* tour = dlg.findChild<QAbstractButton*>(QStringLiteral("WelcomeTour"));
    ASSERT_NE(tour, nullptr);
    EXPECT_EQ(tour->accessibleName(), w.tourLabel);
    EXPECT_EQ(dlg.findChild<QAbstractButton*>(QStringLiteral("WelcomeLayout"))->accessibleName(), w.layoutLabel);
    EXPECT_EQ(dlg.findChild<QAbstractButton*>(QStringLiteral("WelcomeClub"))->accessibleName(), w.clubLabel);
    EXPECT_EQ(dlg.findChild<QPushButton*>(QStringLiteral("WelcomeDismiss"))->text(), w.dismiss);
    tour->click();
    EXPECT_EQ(dlg.choice(), tours::WelcomeDialog::Choice::Tour);
    EXPECT_EQ(dlg.result(), QDialog::Accepted);

    tours::WelcomeDialog other;
    other.findChild<QPushButton*>(QStringLiteral("WelcomeDismiss"))->click();
    EXPECT_EQ(other.choice(), tours::WelcomeDialog::Choice::None);
}

TEST_F(Tours, TheWelcomeOffersAServerWhileThereIsNone) {
    tours::WelcomeDialog dlg;
    dlg.show();
    auto* card = dlg.findChild<QAbstractButton*>(QStringLiteral("WelcomeConnect"));
    ASSERT_NE(card, nullptr);
    EXPECT_FALSE(card->isVisible());  // only when asked
    dlg.setServerCardVisible(true);
    EXPECT_TRUE(card->isVisible());
    EXPECT_EQ(card->accessibleName(), QStringLiteral("Connect to a server"));
    card->click();
    EXPECT_EQ(dlg.choice(), tours::WelcomeDialog::Choice::Server);
    EXPECT_EQ(dlg.result(), QDialog::Accepted);
}

TEST_F(Tours, StartOrOpenOffersANewLayoutAFileOrAServer) {
    const struct {
        const char* button;
        tours::WelcomeDialog::Choice choice;
    } ways[] = {
        { "WelcomeNewLayout", tours::WelcomeDialog::Choice::NewLayout },
        { "WelcomeOpenFile", tours::WelcomeDialog::Choice::OpenFile },
        { "WelcomeServer", tours::WelcomeDialog::Choice::Server },
    };
    for (const auto& way : ways) {
        tours::WelcomeDialog dlg;
        dlg.show();
        auto* layout = dlg.findChild<QAbstractButton*>(QStringLiteral("WelcomeLayout"));
        auto* panel = dlg.findChild<QWidget*>(QStringLiteral("WelcomeLayoutWays"));
        ASSERT_NE(panel, nullptr);
        EXPECT_FALSE(panel->isVisible()) << "the three ways wait for the tile";
        layout->click();
        // Picking the tile opens out its ways and leaves the welcome up.
        EXPECT_TRUE(dlg.isVisible());
        EXPECT_EQ(dlg.choice(), tours::WelcomeDialog::Choice::None);
        EXPECT_TRUE(panel->isVisible());
        EXPECT_EQ(dlg.focusWidget(), dlg.findChild<QPushButton*>(QStringLiteral("WelcomeNewLayout")));
        auto* b = dlg.findChild<QPushButton*>(QString::fromLatin1(way.button));
        ASSERT_NE(b, nullptr) << way.button;
        b->click();
        EXPECT_EQ(dlg.choice(), way.choice) << way.button;
        EXPECT_EQ(dlg.result(), QDialog::Accepted);
    }
}

TEST_F(Tours, TheWelcomeComesOnceOnFirstLaunch) {
    QStandardPaths::setTestModeEnabled(true);
    UpdateCheck::setCheckAtStartupEnabled(false);
    auto& store = theme::PrefsStore::instance();
    const theme::AppPrefs before = store.prefs();
    theme::AppPrefs fresh = before;
    fresh.toursSeen.clear();
    store.update(fresh);
    parts::PartsLibrary lib;
    {
        MainWindow w(lib);
        int shown = 0;
        // Answer the welcome when it opens.
        QTimer poke;
        QObject::connect(&poke, &QTimer::timeout, [&shown] {
            for (auto* top : QApplication::topLevelWidgets())
                if (auto* d = qobject_cast<tours::WelcomeDialog*>(top); d && d->isVisible()) {
                    ++shown;
                    d->findChild<QPushButton*>(QStringLiteral("WelcomeDismiss"))->click();
                }
        });
        poke.start(20);
        w.showWelcomeIfNew();
        EXPECT_EQ(shown, 1);
        EXPECT_TRUE(store.prefs().toursSeen.contains(QStringLiteral("welcome")));
        w.showWelcomeIfNew();  // seen: returns at once
        EXPECT_EQ(shown, 1);
    }
    store.update(before);
    QStandardPaths::setTestModeEnabled(false);
}

TEST_F(Tours, SettingsStartsToursAndShowsThemAgain) {
    theme::PrefsStore store(QString::fromLatin1(kGroup));
    theme::AppPrefs p;
    p.toursSeen = { QStringLiteral("welcome"), QStringLiteral("editor") };
    store.update(p);
    QString started;
    SettingsDialog dlg(store, QString(), {}, nullptr, [&started](const QString& id) { started = id; });
    auto* again = dlg.findChild<QPushButton*>(QStringLiteral("showToursAgain"));
    ASSERT_NE(again, nullptr);
    EXPECT_TRUE(again->isEnabled());
    again->click();
    EXPECT_TRUE(store.prefs().toursSeen.isEmpty());
    EXPECT_FALSE(again->isEnabled());
    dlg.findChild<QPushButton*>(QStringLiteral("tour.clubs"))->click();
    EXPECT_EQ(started, QStringLiteral("clubs"));
    EXPECT_EQ(dlg.result(), QDialog::Accepted);
    // Without a way to start one, no tour buttons.
    SettingsDialog plain(store, QString());
    EXPECT_EQ(plain.findChild<QPushButton*>(QStringLiteral("tour.clubs")), nullptr);
}

// A window still getting its lists from a server isn't toured until it is
// ready (or three seconds have gone by): a step about a control that only
// comes with the server's answer would be left out.
TEST_F(Tours, ATourWaitsForAWindowThatIsStillLoadingButNotForever) {
    QStandardPaths::setTestModeEnabled(true);
    auto& store = theme::PrefsStore::instance();
    const auto overlayOf = [](QWidget& w) { return w.findChild<tours::TourOverlay*>(QString(), Qt::FindDirectChildrenOnly); };
    {
        QWidget host;
        host.resize(600, 400);
        auto* late = new QPushButton(QStringLiteral("Members"), &host);
        tours::tag(late, QStringLiteral("clubs.page"));
        late->hide();
        auto* always = new QPushButton(QStringLiteral("Servers"), &host);
        tours::tag(always, QStringLiteral("servers.status"));
        host.show();
        bool ready = false;
        tours::startTourWhenReady(&host, QStringLiteral("clubs"), store, [&ready] { return ready; });
        QTest::qWait(400);
        EXPECT_EQ(overlayOf(host), nullptr);
        // The server answers: the control shows, and the tour starts with its step.
        late->show();
        ready = true;
        QTRY_VERIFY_WITH_TIMEOUT(overlayOf(host) != nullptr, 2000);
        QStringList targets;
        for (const auto& st : overlayOf(host)->tour().steps) targets << st.target;
        EXPECT_EQ(targets, (QStringList{ QStringLiteral("servers.status"), QStringLiteral("clubs.page") }));
        overlayOf(host)->finish();
    }
    {
        // Never ready (a server that doesn't answer): it starts anyway, with what is there.
        QWidget host;
        host.resize(600, 400);
        auto* always = new QPushButton(QStringLiteral("Servers"), &host);
        tours::tag(always, QStringLiteral("servers.status"));
        host.show();
        QElapsedTimer waited;
        waited.start();
        tours::startTourWhenReady(&host, QStringLiteral("clubs"), store, [] { return false; });
        EXPECT_EQ(overlayOf(host), nullptr);
        QTRY_VERIFY_WITH_TIMEOUT(overlayOf(host) != nullptr, 10000);
        EXPECT_GE(waited.elapsed(), 3000);
        overlayOf(host)->finish();
    }
    {
        // Nothing to wait for: at once.
        QWidget host;
        host.resize(600, 400);
        auto* always = new QPushButton(QStringLiteral("Servers"), &host);
        tours::tag(always, QStringLiteral("servers.status"));
        host.show();
        tours::startTourWhenReady(&host, QStringLiteral("clubs"), store);
        EXPECT_NE(overlayOf(host), nullptr);
        if (auto* o = overlayOf(host)) o->finish();
    }
    QStandardPaths::setTestModeEnabled(false);
}
