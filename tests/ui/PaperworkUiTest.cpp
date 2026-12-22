// Live Ops paperwork and the fast clock on the desktop (Live Ops phase 5; the
// web's paperwork.spec.ts walks the same): Print… in the Live Ops panel says
// why a choice is off and takes you to where you'd make some; car cards,
// waybills and switch lists are saved as PDFs (opened after) and printed,
// and the pages hold what the panel shows; the dialog follows a change made
// while it is open. The fast clock in the status bar runs with the session,
// stops when it is paused, and is set in the Session tab.

#include "core/Map.h"
#include "edit/venue/VenueUnits.h"
#include "parts/PartsLibrary.h"
#include "saveload/BbmReader.h"
#include "ui/LiveOpsPanel.h"
#include "ui/MainWindow.h"
#include "ui/MapView.h"
#include "ui/PrintPaperworkDialog.h"
#include "track/Paperwork.h"

#include <gtest/gtest.h>

#include <QApplication>
#include <QComboBox>
#include <QElapsedTimer>
#include <QFile>
#include <QLabel>
#include <QLineEdit>
#include <QPrinter>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QStatusBar>
#include <QTemporaryDir>
#include <QTimeEdit>
#include <QUndoStack>

#ifdef BLD_HAVE_QT_PDF
#include <QPdfDocument>
#endif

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

QJsonObject place(const char* id, const char* name, const char* brick, const QStringList& ships, const QStringList& accepts) {
    return { { QStringLiteral("id"), QLatin1String(id) },
             { QStringLiteral("name"), QLatin1String(name) },
             { QStringLiteral("kind"), QStringLiteral("industry") },
             { QStringLiteral("spots"), QJsonArray{ QJsonObject{ { QStringLiteral("id"), QStringLiteral("s1") }, { QStringLiteral("name"), QStringLiteral("Dock") },
                                                                 { QStringLiteral("track"), QJsonObject{ { QStringLiteral("brick"), QLatin1String(brick) }, { QStringLiteral("from"), 0 }, { QStringLiteral("to"), 1 } } },
                                                                 { QStringLiteral("capacity"), 2 } } } },
             { QStringLiteral("accepts"), QJsonArray::fromStringList(accepts) },
             { QStringLiteral("ships"), QJsonArray::fromStringList(ships) },
             { QStringLiteral("tags"), QJsonArray() },
             { QStringLiteral("notes"), QString() } };
}

// What a PDF says: its pages and their text (with Qt PDF), else its pages alone.
struct Pdf {
    int pages = 0;
    QStringList text;  // a page each
};
Pdf readPdf(const QString& path) {
    Pdf out;
#ifdef BLD_HAVE_QT_PDF
    QPdfDocument doc;
    if (doc.load(path) != QPdfDocument::Error::None) return out;
    out.pages = doc.pageCount();
    for (int i = 0; i < out.pages; ++i) out.text << doc.getAllText(i).text();
#else
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return out;
    const QString raw = QString::fromLatin1(f.readAll());
    static const QRegularExpression page(QStringLiteral("/Type\\s*/Page(?![a-zA-Z])"));
    out.pages = static_cast<int>(raw.count(page));
#endif
    return out;
}
bool says(const Pdf& pdf, int page, const QString& words) {
#ifdef BLD_HAVE_QT_PDF
    // (The text comes out with its lines broken where they were drawn, and
    // spaces where the letters are kerned apart, so spaces aren't compared.)
    static const QRegularExpression space(QStringLiteral("\\s+"));
    QString all = page < pdf.text.size() ? pdf.text[page] : QString();
    all.remove(space);
    QString want = words;
    want.remove(space);
    return all.contains(want);
#else
    Q_UNUSED(pdf);
    Q_UNUSED(page);
    Q_UNUSED(words);
    return true;  // (no Qt PDF here: the boxes are checked instead)
#endif
}

// The stub of 9V track in tight-corner.bbm: a cannery at its top, a mill at its bottom, a car at each.
struct App {
    ui::MainWindow w{ library() };
    ui::MapView* view = nullptr;
    ui::LiveOpsPanel* panel = nullptr;
    QTemporaryDir dir;
    QStringList opened;
    // What the status bar said: the autosave's own message can replace the one
    // under test, so the test listens instead of reading the bar back.
    QStringList said;
    bool saidSomething(const QString& part) const {
        for (const QString& m : said)
            if (m.contains(part)) return true;
        return false;
    }
    App() {
        QObject::connect(w.statusBar(), &QStatusBar::messageChanged, &w, [this](const QString& m) { said << m; });
        w.resize(1400, 900);
        w.show();
        view = w.findChild<ui::MapView*>();
        panel = w.findChild<ui::LiveOpsPanel*>();
        auto res = saveload::readBbm(QStringLiteral(BLD_SOURCE_DIR "/fixtures/bbm-corpus/tight-corner.bbm"));
        auto& sc = res.map->sidecar;
        sc.layoutPlaces = QJsonArray{ place("cannery", "Acme Cannery", "141", { QStringLiteral("boxcar") }, { QStringLiteral("tank") }),
                                      place("mill", "Mill", "322", { QStringLiteral("tank") }, { QStringLiteral("Boxcar") }) };
        for (const auto& [id, number, type, brick] : { std::tuple{ "c1", "101", "Boxcar", "1372" }, std::tuple{ "c2", "102", "Tank", "1339" } }) {
            core::RollingStock s = core::simpleStock(QLatin1String(id), 20);
            s.number = QLatin1String(number);
            s.type = QLatin1String(type);
            s.trucks = { { 5, 30 }, { -5, 30 } };
            s.opsCut = QStringLiteral("cut-") + QLatin1String(id);
            if (QLatin1String(id) == QLatin1String("c1")) {
                s.extras.insert(QStringLiteral("owner"), QStringLiteral("Sam"));
                s.extras.insert(QStringLiteral("tags"), QJsonArray{ QStringLiteral("food") });
                s.opsHome = QStringLiteral("mill");
            }
            sc.rollingStock.push_back(s);
            core::Train t;
            t.id = *s.opsCut;
            t.cut = true;
            t.units = { { s.id, false } };
            core::TrainPosition p;
            p.brick = QLatin1String(brick);
            p.to = 1;
            p.s = 8;
            t.position = p;
            sc.trains.push_back(t);
        }
        view->loadMap(std::move(res.map));
        panel->show();
        panel->setConfirm([](const QString&) { return true; });
        panel->setNow([] { return QDateTime(QDate(2026, 12, 21), QTime(19, 30)); });
        panel->drawNow();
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
    void pick(const QString& name, const QVariant& value) {
        auto* box = find<QComboBox>(name);
        ASSERT_TRUE(box) << name.toStdString();
        const int i = box->findData(value);
        ASSERT_GE(i, 0) << value.toString().toStdString();
        box->setCurrentIndex(i);
        emit box->activated(i);
    }
    void job(const QString& name, const QStringList& stops) {
        panel->showTab(ui::LiveOpsPanel::Tab::Jobs);
        click(QStringLiteral("opsNewJob"));
        auto* n = find<QLineEdit>(QStringLiteral("opsJobName"));
        ASSERT_TRUE(n);
        n->setText(name);
        emit n->editingFinished();
        for (const QString& s : stops) pick(QStringLiteral("opsAddStop"), s);
        panel->showTab(ui::LiveOpsPanel::Tab::Jobs);
    }
    ui::PrintPaperworkDialog* print() {
        click(QStringLiteral("opsPrint"));
        auto* d = panel->printDialog();
        if (d) {
            d->setOpen([this](const QString& path) { opened << path; });
            d->setAskPath([this](const QString& suggested) {
                return dir.filePath(QFileInfo(suggested).fileName());
            });
        }
        return d;
    }
    template <class T> T* inDialog(const QString& name) { return panel->printDialog()->findChild<T*>(name); }
};

}  // namespace

TEST(PaperworkUi, NothingToPrintSaysWhyAndGoesWhereYoudMakeIt) {
    App a;
    ui::PrintPaperworkDialog* d = a.print();
    ASSERT_TRUE(d);
    EXPECT_TRUE(d->isVisible());
    // Two cars, no waybills, no jobs: only car cards, with how many and on how many pages.
    EXPECT_TRUE(a.inDialog<QRadioButton>(QStringLiteral("opsPrintCards"))->isEnabled());
    EXPECT_TRUE(a.inDialog<QRadioButton>(QStringLiteral("opsPrintCards"))->isChecked());
    EXPECT_EQ(a.inDialog<QLabel>(QStringLiteral("opsPrintCardsWhat"))->text(), QStringLiteral("2 cars, 8 to a page: 1 page"));
    EXPECT_FALSE(a.inDialog<QRadioButton>(QStringLiteral("opsPrintWaybills"))->isEnabled());
    EXPECT_FALSE(a.inDialog<QRadioButton>(QStringLiteral("opsPrintLists"))->isEnabled());
    EXPECT_TRUE(a.inDialog<QWidget>(QStringLiteral("opsPrintNoWaybills"))->isVisible());
    EXPECT_EQ(a.inDialog<QLabel>(QStringLiteral("opsPrintNoJobsWhy"))->text(), QStringLiteral("No jobs yet."));
    EXPECT_FALSE(a.inDialog<QWidget>(QStringLiteral("opsPrintNoCards"))->isVisible());
    // Letter for feet and inches, else A4, and why; it can be changed.
    const bool feet = edit::venue::accountLengthUnit() == edit::venue::LengthUnit::FeetInches;
    EXPECT_EQ(d->paper(), feet ? QStringLiteral("letter") : QStringLiteral("a4"));
    EXPECT_TRUE(a.inDialog<QLabel>(QStringLiteral("opsPrintPaperWhy"))->text().startsWith(feet ? QStringLiteral("Letter, because") : QStringLiteral("A4, because")));
    EXPECT_TRUE(d->openAfter());
    // Its way to the Waybills tab.
    a.inDialog<QPushButton>(QStringLiteral("opsPrintNoWaybillsGo"))->click();
    QApplication::processEvents();
    EXPECT_FALSE(a.panel->printDialog());
    EXPECT_TRUE(a.find<QPushButton>(QStringLiteral("opsMake")));

    // Waybills made, and a job while the dialog is open: both come on.
    a.click(QStringLiteral("opsMake"));
    a.click(QStringLiteral("opsMakeAdd"));
    d = a.print();
    ASSERT_TRUE(d);
    EXPECT_TRUE(a.inDialog<QRadioButton>(QStringLiteral("opsPrintWaybills"))->isEnabled());
    EXPECT_FALSE(a.inDialog<QRadioButton>(QStringLiteral("opsPrintLists"))->isEnabled());
    a.job(QStringLiteral("Mill Turn"), { QStringLiteral("cannery"), QStringLiteral("mill") });
    a.panel->drawNow();
    ASSERT_TRUE(a.panel->printDialog());
    EXPECT_TRUE(a.inDialog<QRadioButton>(QStringLiteral("opsPrintLists"))->isEnabled());
    EXPECT_FALSE(a.inDialog<QWidget>(QStringLiteral("opsPrintNoJobs"))->isVisible());
    EXPECT_EQ(a.inDialog<QLabel>(QStringLiteral("opsPrintListsWhat"))->text(), QStringLiteral("1 job, a page or more each: 1 page"));
    a.inDialog<QPushButton>(QStringLiteral("opsPrintCancel"))->click();
    EXPECT_FALSE(a.panel->printDialog());
}

TEST(PaperworkUi, CarCardsWaybillsAndSwitchListsAsPdfsAndOnPaper) {
    App a;
    a.panel->showTab(ui::LiveOpsPanel::Tab::Waybills);
    a.click(QStringLiteral("opsMake"));
    a.click(QStringLiteral("opsMakeAdd"));
    ASSERT_EQ(a.map().sidecar.waybills.size(), 2);
    a.job(QStringLiteral("Mill Turn"), { QStringLiteral("cannery"), QStringLiteral("mill") });
    a.job(QStringLiteral("Cannery Turn"), { QStringLiteral("mill"), QStringLiteral("cannery") });
    namespace paper = track::paper;

    // Car cards: one page of two, with what the car's record says.
    ui::PrintPaperworkDialog* d = a.print();
    ASSERT_TRUE(d);
    d->setPaper(QStringLiteral("a4"));
    d->setKind(ui::Paperwork::Kind::CarCards);
    const auto cards = paper::carCards(d->source().input);
    ASSERT_EQ(cards.size(), 2u);
    EXPECT_EQ(cards[0].title, QStringLiteral("101"));
    EXPECT_EQ(cards[0].lines.mid(0, 5), (QStringList{ "C-1", "Type: Boxcar", "Owner: Sam", "Tags: food", "Home: Mill" }));
    EXPECT_TRUE(cards[0].lines.last().startsWith(QStringLiteral("Waybill: W-")));
    EXPECT_EQ(cards[1].lines.mid(0, 4), (QStringList{ "C-2", "Type: Tank", "Owner: —", "Home: none" }));
    a.inDialog<QPushButton>(QStringLiteral("opsPrintSave"))->click();
    QApplication::processEvents();
    EXPECT_FALSE(a.panel->printDialog());  // (done: it closes)
    ASSERT_EQ(a.opened.size(), 1);
    EXPECT_TRUE(a.opened.last().endsWith(QStringLiteral("Layout - Car cards.pdf")));
    Pdf pdf = readPdf(a.opened.last());
    EXPECT_EQ(pdf.pages, 1);
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("C-1")));
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("Type: Boxcar")));
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("Owner: Sam")));
    EXPECT_TRUE(a.saidSomething(QStringLiteral("Saved the paperwork to"))) << a.said.join(QStringLiteral(" | ")).toStdString();

    // Waybills: the leg each is on, marked Now.
    d = a.print();
    ASSERT_TRUE(d);
    d->setKind(ui::Paperwork::Kind::Waybills);
    d->setOpenAfter(false);
    const auto bills = paper::waybillCards(d->source().input);
    ASSERT_EQ(bills.size(), 2u);
    QStringList words;
    int now = 0;
    for (const auto& b : bills) {
        words << b.title << b.sub;
        for (const auto& l : b.legs) {
            words << l.head << l.lines;
            now += l.now;
        }
    }
    EXPECT_EQ(now, 2);
    EXPECT_TRUE(words.contains(QStringLiteral("W-1")));
    EXPECT_TRUE(words.contains(QStringLiteral("To: Mill")));
    EXPECT_TRUE(words.contains(QStringLiteral("For C-1 101")));
    EXPECT_TRUE(words.contains(QStringLiteral("Leg 1 · Now")));
    EXPECT_TRUE(d->savePdf());
    EXPECT_EQ(a.opened.size(), 1);  // (not opened this time)
    pdf = readPdf(a.dir.filePath(QStringLiteral("Layout - Waybills.pdf")));
    EXPECT_EQ(pdf.pages, 1);
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("W-1")));
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("To: Mill")));
    d->close();
    EXPECT_FALSE(a.panel->printDialog());

    // Switch lists: a page each job, its stops in order with the cars to set out and pick up.
    d = a.print();
    ASSERT_TRUE(d);
    d->setKind(ui::Paperwork::Kind::SwitchLists);
    d->setOpenAfter(false);
    const auto lists = paper::switchLists(d->source().input);
    ASSERT_EQ(lists.size(), 2u);
    EXPECT_EQ(lists[0].title, QStringLiteral("Mill Turn · Local"));
    ASSERT_EQ(lists[0].stops.size(), 2u);
    EXPECT_EQ(lists[0].stops[0].title, QStringLiteral("1. Acme Cannery"));
    ASSERT_EQ(lists[0].stops[0].rows.size(), 1u);
    EXPECT_EQ(lists[0].stops[0].rows[0].action, QStringLiteral("Pick up"));
    EXPECT_EQ(lists[0].stops[0].rows[0].shortId, QStringLiteral("C-1"));
    EXPECT_EQ(lists[0].stops[0].rows[0].from, QStringLiteral("Dock"));
    EXPECT_EQ(lists[0].stops[0].rows[0].to, QStringLiteral("Mill"));
    EXPECT_EQ(lists[0].stops[1].rows[0].action, QStringLiteral("Set out"));
    EXPECT_EQ(lists[0].trainEmpty, QStringLiteral("No train yet: give this job a train on the Jobs tab."));
    EXPECT_EQ(lists[1].title, QStringLiteral("Cannery Turn · Local"));
    // Its map: the places it stops at are on the track.
    EXPECT_FALSE(d->source().lines.value(QStringLiteral("cannery")).empty());
    EXPECT_TRUE(d->savePdf());
    pdf = readPdf(a.dir.filePath(QStringLiteral("Layout - Switch lists.pdf")));
    EXPECT_EQ(pdf.pages, 2);
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("Mill Turn · Local")));
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("1. Acme Cannery")));
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("Dock → Mill")));
    EXPECT_TRUE(says(pdf, 0, QStringLiteral("Printed 2026-12-21 19:30 · Layout · page 1 of 1")));
    EXPECT_TRUE(says(pdf, 1, QStringLiteral("Cannery Turn")));

    // On paper: the same pages, through the print dialog (here, a printer that writes a PDF).
    d = a.print();
    ASSERT_TRUE(d);
    d->setKind(ui::Paperwork::Kind::SwitchLists);
    const QString printed = a.dir.filePath(QStringLiteral("printed.pdf"));
    d->setAskPrinter([&printed](QPrinter& printer) {
        EXPECT_TRUE(printer.fullPage());
        printer.setOutputFormat(QPrinter::PdfFormat);
        printer.setOutputFileName(printed);
        return true;
    });
    a.inDialog<QPushButton>(QStringLiteral("opsPrintPrint"))->click();
    QApplication::processEvents();
    EXPECT_FALSE(a.panel->printDialog());
    EXPECT_EQ(readPdf(printed).pages, 2);
    EXPECT_TRUE(a.saidSomething(QStringLiteral("Sent 2 pages to the printer"))) << a.said.join(QStringLiteral(" | ")).toStdString();
}

// A PDF that couldn't be written isn't "saved", and the one that was there
// is left as it was.
TEST(PaperworkUi, APdfThatCannotBeWrittenIsSaidAndTheOldOneStays) {
    App a;
    ui::PrintPaperworkDialog* d = a.print();
    ASSERT_TRUE(d);
    QStringList saved;
    QObject::connect(d, &ui::PrintPaperworkDialog::saved, d, [&saved](const QString& path) { saved << path; });
    const auto refused = [&](const QString& path) {
        d->setAskPath([path](const QString&) { return path; });
        EXPECT_FALSE(d->savePdf()) << path.toStdString();
        auto* error = a.inDialog<QLabel>(QStringLiteral("opsPrintError"));
        EXPECT_TRUE(error->isVisible());
        EXPECT_FALSE(error->text().isEmpty());
    };
    refused(a.dir.filePath(QStringLiteral("no such folder/cards.pdf")));
#ifdef Q_OS_LINUX
    // A full disk: every write fails, though the file opens.
    const QString full = a.dir.filePath(QStringLiteral("full.pdf"));
    ASSERT_TRUE(QFile::link(QStringLiteral("/dev/full"), full));
    refused(full);
#endif
    EXPECT_TRUE(saved.isEmpty());
    EXPECT_TRUE(a.opened.isEmpty());
}

TEST(PaperworkUi, TheFastClockRunsWithTheSessionAndStopsWhenPaused) {
    App a;
    double now = 0;
    a.w.setOpsClockNow([&now] { return now; });
    auto* clock = a.w.findChild<QLabel*>(QStringLiteral("opsClock"));
    ASSERT_TRUE(clock);
    a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
    a.click(QStringLiteral("opsSessionNew"));
    // Off to start with; set in the Session tab, it starts at 06:00.
    ASSERT_TRUE(a.find<QComboBox>(QStringLiteral("opsClockFast")));
    EXPECT_EQ(a.find<QComboBox>(QStringLiteral("opsClockFast"))->currentText(), QStringLiteral("Off"));
    EXPECT_FALSE(a.find<QTimeEdit>(QStringLiteral("opsClockStart")));
    a.pick(QStringLiteral("opsClockFast"), 4);
    auto session = [&a] { return a.map().sidecar.opsSessions.at(0).toObject(); };
    EXPECT_EQ(session().value(QLatin1String("clockFast")).toInt(), 4);
    EXPECT_EQ(session().value(QLatin1String("clockStart")).toString(), QStringLiteral("06:00"));
    EXPECT_EQ(a.find<QComboBox>(QStringLiteral("opsClockFast"))->currentText(), QStringLiteral("×4 (4 minutes a minute)"));
    auto* start = a.find<QTimeEdit>(QStringLiteral("opsClockStart"));
    ASSERT_TRUE(start);
    start->setTime(QTime(7, 0));
    emit start->editingFinished();
    EXPECT_EQ(session().value(QLatin1String("clockStart")).toString(), QStringLiteral("07:00"));
    // Off, and back with undo.
    a.pick(QStringLiteral("opsClockFast"), 0);
    EXPECT_EQ(session().value(QLatin1String("clockFast")).toInt(), 0);
    EXPECT_FALSE(a.find<QTimeEdit>(QStringLiteral("opsClockStart")));
    a.view->undoStack()->undo();
    EXPECT_EQ(session().value(QLatin1String("clockFast")).toInt(), 4);
    EXPECT_FALSE(clock->isVisible());  // (being set up: no clock yet)

    a.click(QStringLiteral("opsSessionStart"));
    const double t0 = session().value(QLatin1String("startedAt")).toDouble();
    ASSERT_GT(t0, 0);
    now = t0 + 10 * 60000.0;
    a.w.setOpsClockNow([&now] { return now; });
    EXPECT_TRUE(clock->isVisible());
    EXPECT_EQ(clock->text(), QStringLiteral("Fast clock 07:40 (×4)"));
    // The Session tab shows it too, and no longer offers to set it.
    EXPECT_EQ(a.find<QLabel>(QStringLiteral("opsSessionClock"))->text(), QStringLiteral("Fast clock 07:40 (×4)"));
    EXPECT_FALSE(a.find<QComboBox>(QStringLiteral("opsClockFast")));

    // Paused: frozen where it was when paused (just after the start), however long it stands.
    a.click(QStringLiteral("opsSessionPause"));
    now = t0 + 90 * 60000.0;
    a.w.setOpsClockNow([&now] { return now; });
    EXPECT_EQ(clock->text(), QStringLiteral("Fast clock 07:00 (×4) · paused"));
    EXPECT_EQ(a.find<QLabel>(QStringLiteral("opsSessionClock"))->text(), QStringLiteral("Fast clock 07:00 (×4) · paused"));
}

// Closed while the clock ran and just after the panel was drawn again, the
// app crashed: the page it had let go of went on ticking without the panel.
TEST(PaperworkUi, TheFastClockStopsWithThePanel) {
    int asked = 0;
    {
        App a;
        a.panel->showTab(ui::LiveOpsPanel::Tab::Session);
        a.click(QStringLiteral("opsSessionNew"));
        a.pick(QStringLiteral("opsClockFast"), 4);
        a.click(QStringLiteral("opsSessionStart"));
        a.panel->setClockNow([&asked] {
            ++asked;
            return 0.0;
        });
        ASSERT_TRUE(a.find<QLabel>(QStringLiteral("opsSessionClock")));
        a.panel->drawNow();
    }
    asked = 0;
    QElapsedTimer t;
    t.start();
    while (t.elapsed() < 1300) QApplication::processEvents(QEventLoop::AllEvents, 20);
    EXPECT_EQ(asked, 0);
}
