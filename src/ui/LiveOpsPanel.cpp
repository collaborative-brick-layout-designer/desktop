#include "LiveOpsPanel.h"
#include "FlowLayout.h"

#include "ConfirmDialog.h"
#include "OpsText.h"
#include "PanelFocus.h"
#include "PrintPaperworkDialog.h"
#include "TrainDialogs.h"

#include "../core/Ids.h"
#include "../core/Map.h"
#include "../edit/venue/VenueUnits.h"
#include "../saveload/SidecarIO.h"
#include "help/HelpButton.h"

#include <QApplication>
#include <QButtonGroup>
#include <QCheckBox>
#include <QCollator>
#include <QComboBox>
#include <QDateTime>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMessageBox>
#include <QPushButton>
#include <QRadioButton>
#include <QRandomGenerator>
#include <QScrollArea>
#include <QScrollBar>
#include <QTimeEdit>
#include <QTimer>
#include <QVBoxLayout>

#include <algorithm>

namespace bld::ui {

namespace {

QLabel* note(const QString& text, QWidget* parent, const QString& name = {}) {
    auto* l = new QLabel(text, parent);
    l->setWordWrap(true);
    l->setTextFormat(Qt::PlainText);
    if (!name.isEmpty()) l->setObjectName(name);
    return l;
}

QLabel* bold(const QString& text, QWidget* parent) {
    QLabel* l = note(text, parent);
    l->setStyleSheet(QStringLiteral("font-weight: 600;"));
    return l;
}

QPushButton* button(const QString& text, const QString& name, QWidget* parent) {
    auto* b = new QPushButton(text, parent);
    b->setObjectName(name);
    return b;
}

QFrame* card(const QString& name, QWidget* parent) {
    auto* f = new QFrame(parent);
    f->setObjectName(name);
    f->setFrameShape(QFrame::StyledPanel);
    auto* v = new QVBoxLayout(f);
    v->setContentsMargins(8, 6, 8, 6);
    return f;
}

QVBoxLayout* columnOf(QFrame* f) { return static_cast<QVBoxLayout*>(f->layout()); }

// A list of places to pick from; `value` stays listed when its place is gone.
QComboBox* placeBox(const track::OpsView& view, const QString& value, const QString& none, const QString& name, QWidget* parent, bool offOnly = false) {
    auto* box = new QComboBox(parent);
    box->setObjectName(name);
    box->addItem(none, QString());
    if (!value.isEmpty() && !view.place(value)) box->addItem(OpsText::gonePlace(), value);
    for (const auto& p : view.places)
        if (p.id == value || !offOnly || p.place.value(QLatin1String("spots")).toArray().isEmpty()) box->addItem(p.name, p.id);
    box->setCurrentIndex(std::max(0, box->findData(value)));
    box->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    return box;
}

int moves(const std::vector<track::ListStop>* list) {
    int n = 0;
    if (list)
        for (const auto& s : *list) n += static_cast<int>(s.setOut.size() + s.pickUp.size());
    return n;
}

QString fieldOf(const char* name, int slot) { return QLatin1String(name) + QString::number(slot); }

}  // namespace

// The print boxes (open, or closed and waiting to be deleted) go first, while
// this panel is whole: their destroyed signal reaches forget() above.
LiveOpsPanel::~LiveOpsPanel() {
    const auto boxes = findChildren<PrintPaperworkDialog*>(Qt::FindDirectChildrenOnly);
    for (PrintPaperworkDialog* d : boxes) delete d;
}

LiveOpsPanel::LiveOpsPanel(parts::PartsLibrary& parts, QWidget* parent) : QDockWidget(tr("Live Ops"), parent), parts_(parts) {
    setObjectName(QStringLiteral("dock.liveops"));
    scroll_ = new QScrollArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    setWidget(scroll_);
    confirm_ = [this](const QString& question) { return QMessageBox::question(this, tr("Delete"), question) == QMessageBox::Yes; };
    rebuild();
}

void LiveOpsPanel::setMap(const core::Map* map) {
    if (map != map_) {
        waybill_.clear();
        job_.clear();
        making_ = false;
    }
    map_ = map;
    later();
}

void LiveOpsPanel::setReadOnly(bool readOnly) {
    if (readOnly_ == readOnly) return;
    readOnly_ = readOnly;
    later();
}

void LiveOpsPanel::showTab(Tab tab) {
    tab_ = tab;
    waybill_.clear();
    job_.clear();
    making_ = false;
    later();
}

void LiveOpsPanel::openWaybill(const QString& id) {
    tab_ = Tab::Waybills;
    waybill_ = id;
    later();
}

void LiveOpsPanel::openJob(const QString& id) {
    tab_ = Tab::Jobs;
    job_ = id;
    later();
}

void LiveOpsPanel::showEvent(QShowEvent* e) {
    QDockWidget::showEvent(e);
    later();
}

// Not while a field's own signal is being handled: it would be deleted under it.
void LiveOpsPanel::later() {
    if (waiting_) return;
    waiting_ = true;
    drawSoon(0);
}

void LiveOpsPanel::drawSoon(int ms) {
    QTimer::singleShot(ms, this, [this] {
        if (!waiting_) return;
        // Someone is picking from one of its lists: a change from someone
        // else would shut it under them, so it waits.
        // (A list opens in a window of its own, so isAncestorOf doesn't see it.)
        const QWidget* open = QApplication::activePopupWidget();
        while (open && open != this) open = open->parentWidget();
        if (open) {
            drawSoon(200);
            return;
        }
        // (Worked out while it shows.)
        if (isVisible()) rebuild();
        waiting_ = false;
    });
}

void LiveOpsPanel::drawNow() { rebuild(); }

void LiveOpsPanel::change(const edit::OpsChange& c, const QString& what) {
    if (!map_ || readOnly_ || c.isEmpty()) return;
    emit changed(c, what);
}

void LiveOpsPanel::editCar(const QString& car, const std::function<void(edit::CarOps&)>& f, const QString& what) {
    if (!map_) return;
    for (const auto& s : map_->sidecar.rollingStock)
        if (s.id == car) {
            edit::CarOps ops = edit::carOps(s);
            f(ops);
            change(edit::changedCar(*map_, car, ops), what);
            return;
        }
}

void LiveOpsPanel::addWaybill(const QString& car) {
    if (!map_ || readOnly_) return;
    const QString id = core::newBbmId();
    const auto c = edit::newWaybill(*map_, id, car);
    if (c.isEmpty()) return;
    openWaybill(id);
    change(c, tr("New waybill"));
}

void LiveOpsPanel::startMaking() {
    if (readOnly_) return;
    tab_ = Tab::Waybills;
    waybill_.clear();
    making_ = true;
    seed_ = QRandomGenerator::global()->generate();
    later();
}

void LiveOpsPanel::shuffle() {
    seed_ = QRandomGenerator::global()->generate();
    later();
}

void LiveOpsPanel::addMade() {
    if (!map_) return;
    making_ = false;
    change(edit::madeWaybills(*map_, track::previewWaybills(view_, seed_)), tr("Make waybills"));
    later();
}

bool LiveOpsPanel::leavesLayout(const QString& car) const {
    const auto to = view_.to.constFind(car);
    const auto* p = to == view_.to.constEnd() ? nullptr : view_.place(to->place);
    return p && p->place.value(QLatin1String("spots")).toArray().isEmpty();
}

bool LiveOpsPanel::mayDeliver(const QString& car) const {
    if (!session_.running || !leavesLayout(car)) return true;
    const core::Train* at = track::standingIn(car, view_.trains);
    return !at || track::mayMove(session_.reach, at->id, saveload::trainToJson(*at).value(QLatin1String("position")));
}

void LiveOpsPanel::delivered(const QString& car) {
    if (!map_ || readOnly_ || !mayDeliver(car)) return;
    const bool leaves = leavesLayout(car);
    const auto c = edit::turnedCar(*map_, car, leaves ? view_.to.value(car).place : QString());
    if (c.isEmpty()) return;
    if (leaves) emit carLeaves(car, c, tr("Delivered"));
    else change(c, tr("Delivered"));
}

QString LiveOpsPanel::anotherRoles() { return tr("Taking it off the track is another role’s in this session."); }

void LiveOpsPanel::addJob() {
    if (!map_ || readOnly_) return;
    const QString id = core::newBbmId();
    const auto c = edit::newJob(*map_, id, tr("Job %1"));
    if (c.isEmpty()) return;
    openJob(id);
    change(c, tr("New job"));
}

void LiveOpsPanel::removeOpen() {
    if (!map_ || readOnly_) return;
    if (tab_ == Tab::Waybills && !waybill_.isEmpty()) {
        if (!confirm_(tr("Delete this waybill? The car stays where it is. You can undo this."))) return;
        const QString id = std::exchange(waybill_, QString());
        change(edit::removedWaybill(*map_, id), tr("Delete waybill"));
    } else if (tab_ == Tab::Jobs && !job_.isEmpty()) {
        const track::Job* j = view_.job(job_);
        if (!confirm_(tr("Delete the job “%1”? Its cars and their waybills stay; another job takes them, or they’re listed under Can’t route. You can undo this.")
                          .arg(j ? j->name : QString())))
            return;
        const QString id = std::exchange(job_, QString());
        change(edit::removedJob(id), tr("Delete job"));
    }
    later();
}

void LiveOpsPanel::rebuild() {
    waiting_ = false;
    if (map_) {
        const track::TrackNetwork net = track::trackNetworkOf(*map_, parts_);
        view_ = track::opsView(*map_, net, track::trackRuns(net), tr("Module"), tr("(no name)"));
    } else view_ = {};
    session_ =
        map_ ? edit::sessionState(*map_, ctx_.userId, ctx_.layoutId, ctx_.owner) : edit::SessionState{};
    // A session that runs: the panel opens on it (the first time it's seen here).
    if (session_.running && !sessionSeen_) {
        sessionSeen_ = true;
        tab_ = Tab::Session;
    }
    // (Someone else may end it while the question is open: it isn't about the next one.)
    if (!session_.current || session_.current->id != ending_) ending_.clear();
    if (print_) print_->setSource(paperSource());
    // The field being typed in: kept, with what's typed, when it is still there.
    const PanelFocus focus(scroll_->widget());
    QString typed;
    bool typedIn = false;
    int cursor = 0;
    if (QWidget* had = scroll_->widget())
        if (auto* line = qobject_cast<QLineEdit*>(QApplication::focusWidget()); line && had->isAncestorOf(line)) {
            typed = line->text();
            typedIn = line->isModified();
            cursor = line->cursorPosition();
        }
    const int at = scroll_->verticalScrollBar()->value();
    auto* page = new QWidget;
    auto* v = new QVBoxLayout(page);
    v->setContentsMargins(8, 8, 8, 8);
    build(v);
    v->addStretch(1);
    if (QWidget* old = scroll_->takeWidget()) {
        old->blockSignals(true);
        for (QWidget* w : old->findChildren<QWidget*>()) w->blockSignals(true);
        old->deleteLater();
    }
    scroll_->setWidget(page);
    scroll_->verticalScrollBar()->setValue(at);
    // What was used last keeps the focus; when it isn't on this page, the
    // way back, or the tab, so the keyboard stays in the panel.
    QWidget* now = focus.restore(page);
    if (!now && !focus.name().isEmpty()) {
        now = page->findChild<QWidget*>(QStringLiteral("opsBack"));
        for (auto* b : page->findChildren<QPushButton*>())
            if (!now && b->isChecked()) now = b;
        if (now) now->setFocus(Qt::OtherFocusReason);
    }
    if (auto* line = typedIn && now && now->objectName() == focus.name() ? qobject_cast<QLineEdit*>(now) : nullptr) {
        line->setText(typed);
        line->setModified(true);
        line->setCursorPosition(cursor);
    }
}

void LiveOpsPanel::build(QVBoxLayout* v) {
    QWidget* page = v->parentWidget();
    auto* tabs = new FlowLayout;
    for (const auto& [t, text, name] : { std::tuple{ Tab::Session, tr("Session"), "opsTabSession" },
                                         std::tuple{ Tab::Cars, tr("Cars"), "opsTabCars" },
                                         std::tuple{ Tab::Waybills, tr("Waybills"), "opsTabWaybills" },
                                         std::tuple{ Tab::Jobs, tr("Jobs"), "opsTabJobs" } }) {
        auto* b = button(text, QLatin1String(name), page);
        b->setCheckable(true);
        b->setChecked(tab_ == t);
        connect(b, &QPushButton::clicked, this, [this, t = t] { showTab(t); });
        tabs->addWidget(b);
    }
    v->addLayout(tabs);
    if (map_) {
        auto* print = button(tr("Print…"), QStringLiteral("opsPrint"), page);
        print->setToolTip(tr("Car cards, waybills and switch lists, as a PDF or on paper"));
        connect(print, &QPushButton::clicked, this, &LiveOpsPanel::openPrint);
        auto* row = new QHBoxLayout;
        row->addWidget(help::withHelp(print, QStringLiteral("ops.print"), page));
        row->addStretch(1);
        v->addLayout(row);
    }
    if (tab_ == Tab::Session) {
        buildSession(v);
        return;
    }
    const bool anyCars = std::any_of(view_.stock.begin(), view_.stock.end(), [](const core::RollingStock& s) { return !track::isEngine(s); });
    if (view_.places.empty()) {
        v->addWidget(note(tr("Cars go to places: industries, yards, staging and interchanges. There are none on this layout yet."), page, QStringLiteral("opsNothing")));
        if (!readOnly_) {
            auto* b = button(tr("Open Places"), QStringLiteral("opsOpenPlaces"), page);
            connect(b, &QPushButton::clicked, this, &LiveOpsPanel::openPlacesRequested);
            v->addWidget(b);
        }
        return;
    }
    if (!anyCars) {
        v->addWidget(note(tr("There are no cars on this layout yet."), page, QStringLiteral("opsNothing")));
        if (!readOnly_) {
            auto* b = button(tr("Open Trains"), QStringLiteral("opsOpenTrains"), page);
            connect(b, &QPushButton::clicked, this, &LiveOpsPanel::openTrainsRequested);
            v->addWidget(b);
        }
        return;
    }
    buildCant(v);
    if (tab_ == Tab::Cars) buildCars(v);
    else if (tab_ == Tab::Waybills) {
        const auto w = view_.waybills.constFind(waybill_);
        if (w != view_.waybills.constEnd()) buildWaybill(v, *w);
        else buildWaybills(v);
    } else if (const track::Job* j = view_.job(job_)) buildJob(v, *j);
    else buildJobs(v);
}

void LiveOpsPanel::buildCant(QVBoxLayout* v) {
    const auto& list = view_.routing.cantRoute;
    if (list.empty()) return;
    auto* box = card(QStringLiteral("opsCant"), v->parentWidget());
    auto* col = columnOf(box);
    auto* title = bold(tr("Can’t route (%1)").arg(list.size()), box);
    title->setObjectName(QStringLiteral("opsCantTitle"));
    col->addWidget(help::withHelp(title, QStringLiteral("ops.cantRoute"), box));
    for (const auto& c : list) {
        auto* row = new QHBoxLayout;
        row->addWidget(note(QStringLiteral("%1: %2").arg(OpsText::carName(view_, c.car), OpsText::cant(view_, c)), box, QStringLiteral("cant_") + c.car), 1);
        if (view_.points.contains(c.car)) {
            auto* b = button(tr("Show me"), QStringLiteral("cantShow"), box);
            connect(b, &QPushButton::clicked, this, [this, at = view_.points.value(c.car)] { emit showSpotRequested(at); });
            row->addWidget(b);
        }
        if (view_.pockets.contains(c.car)) {
            auto* b = button(tr("Waybill"), QStringLiteral("cantWaybill"), box);
            connect(b, &QPushButton::clicked, this, [this, id = view_.pockets.value(c.car)] { openWaybill(id); });
            row->addWidget(b);
        }
        col->addLayout(row);
    }
    v->addWidget(box);
}

void LiveOpsPanel::buildCars(QVBoxLayout* v) {
    QWidget* page = v->parentWidget();
    std::vector<core::RollingStock> cars;
    for (const auto& s : std::as_const(view_.stock))
        if (!track::isEngine(s)) cars.push_back(s);
    QCollator order;
    order.setNumericMode(true);
    std::stable_sort(cars.begin(), cars.end(), [&](const auto& a, const auto& b) { return order.compare(stockLabel(a), stockLabel(b)) < 0; });
    const bool anyOff = std::any_of(view_.places.begin(), view_.places.end(), [](const track::NamedPlace& p) { return p.place.value(QLatin1String("spots")).toArray().isEmpty(); });
    v->addWidget(help::withHelp(bold(tr("Cars"), page), QStringLiteral("ops.hold"), page));
    for (const auto& s : cars) {
        auto* row = card(QStringLiteral("opsCar_") + s.id, page);
        auto* col = columnOf(row);
        auto* head = new QHBoxLayout;
        head->addWidget(bold(stockLabel(s), row), 1);
        if (!s.type.isEmpty()) head->addWidget(note(s.type, row));
        if (view_.points.contains(s.id)) {
            auto* b = button(tr("Show me"), QStringLiteral("opsShow"), row);
            connect(b, &QPushButton::clicked, this, [this, at = view_.points.value(s.id)] { emit showSpotRequested(at); });
            head->addWidget(b);
        }
        col->addLayout(head);
        const bool stands = view_.onTrack.contains(s.id);
        const auto at = view_.at.constFind(s.id);
        col->addWidget(note(at != view_.at.constEnd() ? tr("At %1").arg(OpsText::spotName(view_, at->place, at->spot)) : stands ? tr("On the track, at no place") : tr("Not on the track"), row,
                            QStringLiteral("opsCarAt")));
        col->addWidget(note(OpsText::next(view_, s.id), row, QStringLiteral("opsCarNext")));
        auto* actions = new QHBoxLayout;
        if (!readOnly_ && view_.routing.arrived.contains(s.id) && view_.pockets.contains(s.id)) {
            if (mayDeliver(s.id)) {
                auto* b = button(tr("Delivered"), QStringLiteral("opsDelivered"), row);
                connect(b, &QPushButton::clicked, this, [this, id = s.id] { delivered(id); });
                actions->addWidget(b);
            } else col->addWidget(note(anotherRoles(), row, QStringLiteral("opsNotYours")));
        }
        if (view_.pockets.contains(s.id)) {
            auto* b = button(tr("Waybill"), QStringLiteral("opsCarWaybill"), row);
            connect(b, &QPushButton::clicked, this, [this, id = view_.pockets.value(s.id)] { openWaybill(id); });
            actions->addWidget(b);
        } else if (!readOnly_) {
            auto* b = button(tr("New waybill"), QStringLiteral("opsCarWaybill"), row);
            connect(b, &QPushButton::clicked, this, [this, id = s.id] { addWaybill(id); });
            actions->addWidget(b);
        }
        auto* hold = new QCheckBox(tr("Set aside"), row);
        hold->setObjectName(QStringLiteral("opsHold"));
        hold->setChecked(s.opsHold.value_or(false));
        hold->setEnabled(!readOnly_);
        connect(hold, &QCheckBox::clicked, this, [this, id = s.id](bool on) { editCar(id, [on](edit::CarOps& o) { o.hold = on; }, tr("Set a car aside")); });
        actions->addWidget(hold);
        actions->addStretch(1);
        col->addLayout(actions);
        auto* grid = new QGridLayout;
        grid->addWidget(note(tr("Home"), row), 0, 0);
        auto* home = placeBox(view_, s.opsHome.value_or(QString()), tr("None"), QStringLiteral("opsHome"), row);
        home->setEnabled(!readOnly_);
        home->setAccessibleName(tr("Home"));
        connect(home, &QComboBox::activated, this, [this, home, id = s.id] { editCar(id, [to = home->currentData().toString()](edit::CarOps& o) { o.home = to; }, tr("Change a car’s home")); });
        grid->addWidget(home, 0, 1);
        if (!stands && (anyOff || !s.opsAt.value_or(QString()).isEmpty())) {
            grid->addWidget(note(tr("Where it is"), row), 1, 0);
            auto* where = placeBox(view_, s.opsAt.value_or(QString()), tr("Nowhere"), QStringLiteral("opsAt"), row, true);
            where->setEnabled(!readOnly_);
            where->setAccessibleName(tr("Where it is"));
            connect(where, &QComboBox::activated, this, [this, where, id = s.id] { editCar(id, [to = where->currentData().toString()](edit::CarOps& o) { o.at = to; }, tr("Change where a car is")); });
            grid->addWidget(where, 1, 1);
        }
        grid->setColumnStretch(1, 1);
        col->addLayout(grid);
        v->addWidget(row);
    }
}

void LiveOpsPanel::buildWaybills(QVBoxLayout* v) {
    QWidget* page = v->parentWidget();
    const bool full = view_.waybills.size() >= track::kMaxWaybills;
    if (!readOnly_) {
        auto* row = new QHBoxLayout;
        auto* make = button(tr("Make waybills…"), QStringLiteral("opsMake"), page);
        make->setEnabled(!full && !making_);
        connect(make, &QPushButton::clicked, this, &LiveOpsPanel::startMaking);
        row->addWidget(make);
        auto* fresh = button(tr("New waybill"), QStringLiteral("opsNewWaybill"), page);
        fresh->setEnabled(!full);
        connect(fresh, &QPushButton::clicked, this, [this] { addWaybill(QString()); });
        row->addWidget(fresh);
        row->addStretch(1);
        v->addLayout(row);
    }
    v->addWidget(help::withHelp(bold(tr("Waybills"), page), QStringLiteral("ops.waybill"), page));
    if (making_ && !readOnly_) buildMaking(v);
    if (view_.waybills.isEmpty() && !making_)
        v->addWidget(note(tr("No waybills yet. A waybill says where a car goes next: make one for every car at once, or write one."), page, QStringLiteral("opsNoWaybills")));
    QMap<QString, QString> holder;
    for (auto it = view_.pockets.constBegin(); it != view_.pockets.constEnd(); ++it) holder.insert(it.value(), it.key());
    std::vector<track::Waybill> list(view_.waybills.begin(), view_.waybills.end());
    QCollator order;
    order.setNumericMode(true);
    std::stable_sort(list.begin(), list.end(), [&](const auto& a, const auto& b) {
        const bool ha = holder.contains(a.id);
        const bool hb = holder.contains(b.id);
        if (ha != hb) return ha;
        return ha && order.compare(OpsText::carName(view_, holder.value(a.id)), OpsText::carName(view_, holder.value(b.id))) < 0;
    });
    for (const auto& w : list) {
        auto* row = card(QStringLiteral("opsWaybill_") + w.id, page);
        const QString car = holder.value(w.id);
        auto* open = button(car.isEmpty() ? tr("Waiting for a car") : OpsText::carName(view_, car), QStringLiteral("opsOpenWaybill"), row);
        connect(open, &QPushButton::clicked, this, [this, id = w.id] { openWaybill(id); });
        columnOf(row)->addWidget(open);
        const auto leg = track::currentLeg(w);
        const bool any = std::any_of(w.legs.begin(), w.legs.end(), [](const auto& l) { return l.has_value(); });
        columnOf(row)->addWidget(note(leg ? (car.isEmpty() ? OpsText::leg(view_, *leg) : OpsText::next(view_, car)) : any ? tr("Finished") : tr("No legs yet"), row, QStringLiteral("opsWaybillState")));
        v->addWidget(row);
    }
}

void LiveOpsPanel::buildMaking(QVBoxLayout* v) {
    auto* box = card(QStringLiteral("opsMaking"), v->parentWidget());
    auto* col = columnOf(box);
    col->addWidget(help::withHelp(bold(tr("Make waybills"), box), QStringLiteral("ops.make"), box));
    const auto made = track::previewWaybills(view_, seed_);
    const auto without = [&](const char* why) {
        return static_cast<int>(std::count_if(made.skipped.begin(), made.skipped.end(), [&](const auto& s) { return s.second == QLatin1String(why); }));
    };
    const auto cars = [](int n) { return n == 1 ? tr("1 car") : tr("%1 cars").arg(n); };
    if (made.made.empty()) {
        const bool held = std::any_of(view_.stock.begin(), view_.stock.end(), [](const core::RollingStock& s) { return s.opsHold.value_or(false); });
        col->addWidget(note(!made.skipped.empty() ? tr("No car can get one:") : held ? tr("Every car that isn’t set aside has a waybill.") : tr("Every car has a waybill."), box, QStringLiteral("opsMadeNone")));
    }
    for (const auto& m : made.made) {
        QStringList legs;
        for (const auto& l : m.legs) legs << OpsText::leg(view_, l);
        col->addWidget(note(QStringLiteral("%1: %2").arg(OpsText::carName(view_, m.car), legs.join(tr(", then "))), box, QStringLiteral("opsMade")));
    }
    if (!made.skipped.empty() && !made.made.empty()) col->addWidget(note(tr("Left without:"), box));
    if (const int n = without("noType")) col->addWidget(note(tr("%1 without a type (set it in Trains).").arg(cars(n)), box));
    if (const int n = without("noPlaces")) col->addWidget(note(tr("%1 no two places send out and take in (set what each place sends out and takes in).").arg(cars(n)), box));
    if (const int n = without("full")) col->addWidget(note(tr("%1 with no room left at the places they’d go to.").arg(cars(n)), box));
    auto* row = new QHBoxLayout;
    auto* add = button(made.made.size() == 1 ? tr("Add 1 waybill") : tr("Add %1 waybills").arg(made.made.size()), QStringLiteral("opsMakeAdd"), box);
    add->setEnabled(!made.made.empty());
    connect(add, &QPushButton::clicked, this, &LiveOpsPanel::addMade);
    row->addWidget(add);
    auto* again = button(tr("Shuffle"), QStringLiteral("opsShuffle"), box);
    again->setEnabled(!made.made.empty());
    connect(again, &QPushButton::clicked, this, &LiveOpsPanel::shuffle);
    row->addWidget(again);
    if (without("noPlaces") > 0) {
        auto* places = button(tr("Open Places"), QStringLiteral("opsOpenPlaces"), box);
        connect(places, &QPushButton::clicked, this, &LiveOpsPanel::openPlacesRequested);
        row->addWidget(places);
    }
    auto* cancel = button(tr("Cancel"), QStringLiteral("opsMakeCancel"), box);
    connect(cancel, &QPushButton::clicked, this, [this] {
        making_ = false;
        later();
    });
    row->addWidget(cancel);
    col->addLayout(row);
    v->addWidget(box);
}

void LiveOpsPanel::buildWaybill(QVBoxLayout* v, const track::Waybill& w) {
    QWidget* page = v->parentWidget();
    const QString id = w.id;
    const QString car = view_.pockets.key(id);
    const int slot = track::currentSlot(w);
    const auto save = [this, id](const QJsonObject& fields) {
        if (map_) change(edit::changedWaybill(*map_, id, fields), tr("Change waybill"));
    };
    auto* back = button(tr("← All waybills"), QStringLiteral("opsBack"), page);
    connect(back, &QPushButton::clicked, this, [this] {
        waybill_.clear();
        later();
    });
    v->addWidget(help::withHelp(back, QStringLiteral("ops.waybill"), page));
    auto* grid = new QGridLayout;
    grid->setColumnStretch(1, 1);
    grid->addWidget(note(tr("Car"), page), 0, 0);
    auto* carBox = new QComboBox(page);
    carBox->setObjectName(QStringLiteral("opsWaybillCar"));
    carBox->setAccessibleName(tr("Car"));
    carBox->addItem(tr("Waiting for a car"), QString());
    for (const auto& s : std::as_const(view_.stock))
        if (!track::isEngine(s)) carBox->addItem(view_.pockets.contains(s.id) && s.id != car ? tr("%1 (has a waybill)").arg(stockLabel(s)) : stockLabel(s), s.id);
    carBox->setCurrentIndex(std::max(0, carBox->findData(car)));
    carBox->setEnabled(!readOnly_);
    connect(carBox, &QComboBox::activated, this, [this, carBox, id] {
        if (map_) change(edit::givenWaybill(*map_, id, carBox->currentData().toString()), tr("Give a waybill to a car"));
    });
    grid->addWidget(carBox, 0, 1);
    grid->addWidget(note(tr("From"), page), 1, 0);
    auto* from = placeBox(view_, w.from, tr("Not said"), QStringLiteral("opsWaybillFrom"), page);
    from->setEnabled(!readOnly_);
    from->setAccessibleName(tr("From"));
    connect(from, &QComboBox::activated, this, [from, save] { save({ { QStringLiteral("from"), from->currentData().toString() } }); });
    grid->addWidget(from, 1, 1);
    v->addLayout(grid);
    auto* group = new QButtonGroup(page);
    for (int k = 1; k <= track::kWaybillSlots; ++k) {
        const auto& l = w.legs[static_cast<size_t>(k - 1)];
        auto* box = card(QStringLiteral("opsLeg%1").arg(k), page);
        auto* col = columnOf(box);
        auto* now = new QRadioButton(slot == k ? tr("Leg %1 · now").arg(k) : tr("Leg %1").arg(k), box);
        now->setObjectName(QStringLiteral("opsLegNow"));
        now->setChecked(slot == k);
        now->setEnabled(!readOnly_ && l.has_value());
        group->addButton(now);
        connect(now, &QRadioButton::clicked, this, [save, k] { save({ { QStringLiteral("leg"), k } }); });
        col->addWidget(now);
        auto* to = placeBox(view_, l ? l->to : QString(), tr("Not used"), QStringLiteral("opsLegTo"), box);
        to->setAccessibleName(tr("Leg %1 goes to").arg(k));
        to->setEnabled(!readOnly_);
        connect(to, &QComboBox::activated, this, [to, save, k] { save({ { fieldOf("to", k), to->currentData().toString() }, { fieldOf("spot", k), QString() } }); });
        col->addWidget(to);
        if (l) {
            auto* g = new QGridLayout;
            g->setColumnStretch(1, 1);
            g->addWidget(note(tr("Spot"), box), 0, 0);
            auto* spot = new QComboBox(box);
            spot->setObjectName(QStringLiteral("opsLegSpot"));
            spot->setAccessibleName(tr("Spot"));
            spot->addItem(tr("Any"), QString());
            if (const auto* p = view_.place(l->to))
                for (const auto& s : p->place.value(QLatin1String("spots")).toArray()) {
                    const QString name = s.toObject().value(QLatin1String("name")).toString();
                    spot->addItem(name.isEmpty() ? tr("A spot") : name, s.toObject().value(QLatin1String("id")).toString());
                }
            if (!l->spot.isEmpty() && spot->findData(l->spot) < 0) spot->addItem(tr("One that was deleted (any)"), l->spot);
            spot->setCurrentIndex(std::max(0, spot->findData(l->spot)));
            spot->setEnabled(!readOnly_);
            connect(spot, &QComboBox::activated, this, [spot, save, k] { save({ { fieldOf("spot", k), spot->currentData().toString() } }); });
            g->addWidget(spot, 0, 1);
            g->addWidget(note(tr("Load"), box), 1, 0);
            auto* load = new QComboBox(box);
            load->setObjectName(QStringLiteral("opsLegLoad"));
            load->setAccessibleName(tr("Load"));
            for (const char* key : { "", "empty", "loaded" }) load->addItem(OpsText::load(QLatin1String(key)), QString::fromLatin1(key));
            load->setCurrentIndex(std::max(0, load->findData(l->load)));
            load->setEnabled(!readOnly_);
            connect(load, &QComboBox::activated, this, [load, save, k] { save({ { fieldOf("load", k), load->currentData().toString() } }); });
            g->addWidget(load, 1, 1);
            g->addWidget(note(tr("Note"), box), 2, 0);
            auto* text = new QLineEdit(l->note, box);
            text->setObjectName(QStringLiteral("opsLegNote%1").arg(k));
            text->setAccessibleName(tr("Note"));
            text->setMaxLength(track::kMaxLegNote);
            text->setReadOnly(readOnly_);
            connect(text, &QLineEdit::editingFinished, this, [text, save, k, was = l->note] {
                const QString t = text->text().trimmed();
                if (t != was) save({ { fieldOf("note", k), t } });
            });
            g->addWidget(text, 2, 1);
            col->addLayout(g);
        }
        v->addWidget(box);
    }
    if (readOnly_) return;
    auto* row = new QHBoxLayout;
    if (!car.isEmpty() && slot > 0 && !mayDeliver(car)) v->addWidget(note(anotherRoles(), page, QStringLiteral("opsNotYours")));
    else if (!car.isEmpty() && slot > 0) {
        const bool leaves = leavesLayout(car) && !view_.routing.arrived.contains(car);
        auto* b = button(leaves ? tr("It has left the layout") : tr("Delivered"), QStringLiteral("opsDelivered"), page);
        b->setToolTip(tr("The waybill turns to its next leg, and the load with it."));
        connect(b, &QPushButton::clicked, this, [this, car] { delivered(car); });
        row->addWidget(b);
    }
    if (slot == 0 && std::any_of(w.legs.begin(), w.legs.end(), [](const auto& l) { return l.has_value(); })) {
        auto* b = button(tr("Start it again"), QStringLiteral("opsRestart"), page);
        connect(b, &QPushButton::clicked, this, [this, id] {
            if (map_) change(edit::restartedWaybill(*map_, id), tr("Start a waybill again"));
        });
        row->addWidget(b);
    }
    auto* del = button(tr("Delete this waybill"), QStringLiteral("opsWaybillDelete"), page);
    connect(del, &QPushButton::clicked, this, &LiveOpsPanel::removeOpen);
    row->addWidget(del);
    v->addLayout(row);
}

void LiveOpsPanel::buildJobs(QVBoxLayout* v) {
    QWidget* page = v->parentWidget();
    if (!readOnly_) {
        auto* fresh = button(tr("New job"), QStringLiteral("opsNewJob"), page);
        fresh->setEnabled(view_.jobs.size() < track::kMaxJobs);
        connect(fresh, &QPushButton::clicked, this, &LiveOpsPanel::addJob);
        v->addWidget(fresh);
    }
    v->addWidget(help::withHelp(bold(tr("Jobs"), page), QStringLiteral("ops.job"), page));
    if (view_.jobs.empty())
        v->addWidget(note(tr("No jobs yet. A job is one crew’s work: the places it stops at, in order. Cars with a waybill are given to the first job that can take them."), page, QStringLiteral("opsNoJobs")));
    for (size_t i = 0; i < view_.jobs.size(); ++i) {
        const auto& j = view_.jobs[i];
        auto* row = card(QStringLiteral("opsJob_") + j.id, page);
        auto* head = new QHBoxLayout;
        auto* open = button(j.name.isEmpty() ? tr("A job") : j.name, QStringLiteral("opsOpenJob"), row);
        connect(open, &QPushButton::clicked, this, [this, id = j.id] { openJob(id); });
        head->addWidget(open, 1);
        if (!readOnly_)
            for (const int d : { -1, 1 }) {
                auto* b = button(d < 0 ? QStringLiteral("↑") : QStringLiteral("↓"), d < 0 ? QStringLiteral("opsUp") : QStringLiteral("opsDown"), row);
                b->setAccessibleName((d < 0 ? tr("Move %1 up") : tr("Move %1 down")).arg(j.name));
                b->setEnabled(d < 0 ? i > 0 : i + 1 < view_.jobs.size());
                connect(b, &QPushButton::clicked, this, [this, id = j.id, d] {
                    if (map_) change(edit::movedJob(*map_, id, d), tr("Move job"));
                });
                head->addWidget(b);
            }
        columnOf(row)->addLayout(head);
        columnOf(row)->addWidget(note(QStringLiteral("%1 · %2 · %3").arg(OpsText::jobKind(j.kind), OpsText::stops(static_cast<int>(j.stops.size())), OpsText::movesText(moves(view_.routing.listOf(j.id)))), row,
                                      QStringLiteral("opsJobMoves")));
        v->addWidget(row);
    }
}

void LiveOpsPanel::buildJob(QVBoxLayout* v, const track::Job& j) {
    QWidget* page = v->parentWidget();
    const QString id = j.id;
    const auto save = [this, id](const QJsonObject& fields) {
        if (map_) change(edit::changedJob(*map_, id, fields), tr("Change job"));
    };
    auto* back = button(tr("← All jobs"), QStringLiteral("opsBack"), page);
    connect(back, &QPushButton::clicked, this, [this] {
        job_.clear();
        later();
    });
    v->addWidget(help::withHelp(back, QStringLiteral("ops.job"), page));
    auto* grid = new QGridLayout;
    grid->setColumnStretch(1, 1);
    grid->addWidget(note(tr("Name"), page), 0, 0);
    auto* name = new QLineEdit(j.name, page);
    name->setObjectName(QStringLiteral("opsJobName"));
    name->setAccessibleName(tr("Name"));
    name->setMaxLength(track::kMaxJobName);
    name->setReadOnly(readOnly_);
    connect(name, &QLineEdit::editingFinished, this, [name, save, was = j.name] {
        const QString t = name->text().trimmed();
        if (!t.isEmpty() && t != was) save({ { QStringLiteral("name"), t } });
    });
    grid->addWidget(name, 0, 1);
    grid->addWidget(note(tr("Kind"), page), 1, 0);
    auto* kind = new QComboBox(page);
    kind->setObjectName(QStringLiteral("opsJobKind"));
    kind->setAccessibleName(tr("Kind"));
    for (const QString& k : track::jobKinds()) kind->addItem(OpsText::jobKind(k), k);
    if (kind->findData(j.kind) < 0) kind->addItem(j.kind, j.kind);
    kind->setCurrentIndex(kind->findData(j.kind));
    kind->setEnabled(!readOnly_);
    connect(kind, &QComboBox::activated, this, [kind, save] { save({ { QStringLiteral("kind"), kind->currentData().toString() } }); });
    grid->addWidget(kind, 1, 1);
    grid->addWidget(note(tr("Train"), page), 2, 0);
    auto* train = new QComboBox(page);
    train->setObjectName(QStringLiteral("opsJobTrain"));
    train->setAccessibleName(tr("Train"));
    train->addItem(tr("None yet"), QString());
    for (const auto& t : view_.trains)
        if (!t.cut) train->addItem(t.name.isEmpty() ? tr("Train") : t.name, t.id);
    if (!j.train.isEmpty() && train->findData(j.train) < 0) train->addItem(tr("A train that was deleted"), j.train);
    train->setCurrentIndex(std::max(0, train->findData(j.train)));
    train->setEnabled(!readOnly_);
    connect(train, &QComboBox::activated, this, [train, save] { save({ { QStringLiteral("train"), train->currentData().toString() } }); });
    grid->addWidget(train, 2, 1);
    v->addLayout(grid);
    if (const QString hint = OpsText::jobKindHint(j.kind); !hint.isEmpty()) v->addWidget(note(hint, page));

    v->addWidget(bold(tr("Stops"), page));
    QStringList places;
    for (const auto& s : j.stops) places << s.place;
    const auto broken = track::brokenStops(places, view_.opsPlaces);
    for (int i = 0; i < static_cast<int>(j.stops.size()); ++i) {
        const auto& s = j.stops[static_cast<size_t>(i)];
        const QString where = OpsText::placeName(view_, s.place);
        auto* row = new QHBoxLayout;
        row->addWidget(note(QStringLiteral("%1. %2").arg(i + 1).arg(where), page, QStringLiteral("opsStop")), 1);
        if (!readOnly_) {
            for (const int d : { -1, 1 }) {
                auto* b = button(d < 0 ? QStringLiteral("↑") : QStringLiteral("↓"), d < 0 ? QStringLiteral("opsUp") : QStringLiteral("opsDown"), page);
                b->setAccessibleName((d < 0 ? tr("Move %1 up") : tr("Move %1 down")).arg(where));
                b->setEnabled(d < 0 ? i > 0 : i + 1 < static_cast<int>(j.stops.size()));
                connect(b, &QPushButton::clicked, this, [this, id, stop = s.id, d] {
                    if (map_) change(edit::movedStop(*map_, id, stop, d), tr("Move stop"));
                });
                row->addWidget(b);
            }
            auto* gone = button(QStringLiteral("×"), QStringLiteral("opsStopRemove"), page);
            gone->setAccessibleName(tr("Remove %1").arg(where));
            connect(gone, &QPushButton::clicked, this, [this, id, stop = s.id] {
                if (map_) change(edit::removedStop(*map_, id, stop), tr("Remove stop"));
            });
            row->addWidget(gone);
        }
        v->addLayout(row);
        if (broken.contains(i)) v->addWidget(note(tr("No track joins the stop before to %1.").arg(where), page, QStringLiteral("opsStopBroken")));
    }
    if (!readOnly_ && j.stops.size() < track::kMaxStops) {
        auto* add = placeBox(view_, QString(), j.stops.empty() ? tr("Add its first stop…") : tr("Add a stop…"), QStringLiteral("opsAddStop"), page);
        add->setAccessibleName(tr("Add a stop"));
        connect(add, &QComboBox::activated, this, [this, add, id] {
            const QString place = add->currentData().toString();
            if (map_ && !place.isEmpty()) change(edit::addedStop(*map_, id, place), tr("Add stop"));
        });
        v->addWidget(add);
    }

    auto* box = card(QStringLiteral("opsSwitchList"), page);
    auto* col = columnOf(box);
    col->addWidget(help::withHelp(bold(tr("Switch list"), box), QStringLiteral("ops.switchList"), box));
    const auto* list = view_.routing.listOf(id);
    if (moves(list) == 0) {
        col->addWidget(note(j.stops.empty() ? tr("Add the places it stops at.") : tr("Nothing to do: no car goes by this job now."), box, QStringLiteral("opsListEmpty")));
    } else {
        const auto line = [&](const QString& car, const QString& text) {
            auto* row = new QHBoxLayout;
            row->setContentsMargins(12, 0, 0, 0);
            row->addWidget(note(text, box, QStringLiteral("opsListLine")), 1);
            if (view_.points.contains(car)) {
                auto* b = button(tr("Show me"), QStringLiteral("opsShow"), box);
                b->setFlat(true);
                connect(b, &QPushButton::clicked, this, [this, at = view_.points.value(car)] { emit showSpotRequested(at); });
                row->addWidget(b);
            }
            col->addLayout(row);
        };
        for (int i = 0; i < static_cast<int>(list->size()); ++i) {
            const auto& s = (*list)[static_cast<size_t>(i)];
            if (s.setOut.empty() && s.pickUp.empty()) continue;
            col->addWidget(bold(QStringLiteral("%1. %2").arg(i + 1).arg(OpsText::placeName(view_, s.place)), box));
            for (const auto& m : s.setOut) {
                QString spot;
                if (const auto* p = view_.place(s.place))
                    for (const auto& x : p->place.value(QLatin1String("spots")).toArray())
                        if (!m.spot.isEmpty() && x.toObject().value(QLatin1String("id")).toString() == m.spot) {
                            spot = x.toObject().value(QLatin1String("name")).toString();
                            if (spot.isEmpty()) spot = tr("a spot");
                        }
                const QString car = OpsText::carName(view_, m.car);
                line(m.car, spot.isEmpty() ? tr("Set out %1").arg(car) : tr("Set out %1 at %2").arg(car, spot));
            }
            for (const auto& m : s.pickUp) line(m.car, tr("Pick up %1 for %2").arg(OpsText::carName(view_, m.car), OpsText::placeName(view_, m.to)));
        }
    }
    v->addWidget(box);
    if (!readOnly_) {
        auto* del = button(tr("Delete this job"), QStringLiteral("opsJobDelete"), page);
        connect(del, &QPushButton::clicked, this, &LiveOpsPanel::removeOpen);
        v->addWidget(del);
    }
}

// ---- The Session tab (Live Ops design 4; the web's OpsSessionTab.tsx)

void LiveOpsPanel::setSessionContext(const SessionContext& c) {
    if (c == ctx_) return;
    ctx_ = c;
    people_.clear();
    peopleAsked_ = false;
    later();
}

void LiveOpsPanel::setPeople(const QList<QPair<QString, QString>>& people) {
    people_ = people;
    later();
}

std::optional<track::OpsSession> LiveOpsPanel::currentSession() const {
    return session_.current;
}

namespace {
double nowMs() {
    return static_cast<double>(QDateTime::currentMSecsSinceEpoch());
}
} // namespace

void LiveOpsPanel::newSession() {
    if (!map_ || readOnly_ || !ctx_.canEdit) return;
    const QString name = tr("Session %1 — %2")
                             .arg(edit::nextSessionNumber(*map_))
                             .arg(QLocale().toString(QDate::currentDate(), QStringLiteral("MMM d")));
    tab_ = Tab::Session;
    change(edit::newSession(*map_, name, nowMs()), tr("New session"));
}

void LiveOpsPanel::startSession() {
    const auto s = currentSession();
    if (!map_ || !s || readOnly_ || !ctx_.canEdit || (ctx_.live && ctx_.userId.isEmpty())) return;
    const edit::SessionStep step = edit::startSession(*map_, s->id, ctx_.userId, ctx_.layoutId, nowMs());
    if (!step.why.isEmpty()) {
        emit told(OpsText::why(step.why));
        return;
    }
    change(step.ops,
           s->status == QLatin1String("paused") ? tr("Carry on the session") : tr("Start the session"));
}

void LiveOpsPanel::pauseSession() {
    const auto s = currentSession();
    if (!map_ || !s || readOnly_ || s->status != QLatin1String("running")) return;
    change(edit::pauseSession(*map_, s->id, ctx_.userId, nowMs()), tr("Pause the session"));
}

void LiveOpsPanel::askEnd() {
    if (const auto s = currentSession()) ending_ = s->id;
    later();
}

void LiveOpsPanel::endSession(bool carsBack) {
    const auto s = currentSession();
    ending_.clear();
    if (!map_ || !s || readOnly_) return;
    const edit::SessionStep step = edit::endSession(*map_, s->id, ctx_.userId, carsBack, nowMs());
    if (step.ops.isEmpty()) return;
    const QString what = tr("End the session");
    if (step.cars.isEmpty()) change(step.ops, what);
    else emit sessionStep(step.ops, step.cars, what);
    later();
}

void LiveOpsPanel::sendJob(const QString& job, const QString& status) {
    const auto s = currentSession();
    if (!map_ || !s || readOnly_ || !ctx_.canEdit) return;
    change(edit::setJobStatus(*map_, job, status, s->status == QLatin1String("running") ? s->id : QString(),
                              ctx_.userId, nowMs()),
           status == QLatin1String("out") ? tr("Send a job out") : tr("Mark a job done"));
}

void LiveOpsPanel::addCrew(const QString& userId) {
    const auto s = currentSession();
    if (!map_ || !s || readOnly_ || userId.isEmpty()) return;
    std::vector<track::CrewMember> crew = s->crew;
    if (static_cast<int>(crew.size()) >= track::kMaxCrew) return;
    if (userId == QLatin1String("guest")) {
        const auto guests = std::count_if(crew.begin(), crew.end(),
                                          [](const track::CrewMember& c) { return c.userId.isEmpty(); });
        crew.push_back(edit::crewMember(QString(), tr("Guest %1").arg(guests + 1), QStringLiteral("crew")));
    } else {
        if (std::any_of(crew.begin(), crew.end(),
                        [&](const track::CrewMember& c) { return c.userId == userId; }))
            return;
        QString name = tr("Someone");
        for (const auto& [id, n] : people_)
            if (id == userId) name = n;
        crew.push_back(edit::crewMember(userId, name, QStringLiteral("crew")));
    }
    change(edit::setSession(*map_, s->id, { { QStringLiteral("crew"), edit::crewJson(crew) } }),
           tr("Add to the crew"));
}

void LiveOpsPanel::setCrew(int index, const track::CrewMember& member) {
    const auto s = currentSession();
    if (!map_ || !s || readOnly_ || index < 0 || index >= static_cast<int>(s->crew.size())) return;
    std::vector<track::CrewMember> crew = s->crew;
    crew[static_cast<size_t>(index)] = member;
    change(edit::setSession(*map_, s->id, { { QStringLiteral("crew"), edit::crewJson(crew) } }),
           tr("Change the crew"));
}

void LiveOpsPanel::removeCrew(int index) {
    const auto s = currentSession();
    if (!map_ || !s || readOnly_ || index < 0 || index >= static_cast<int>(s->crew.size())) return;
    const track::CrewMember who = s->crew[static_cast<size_t>(index)];
    const QString name = who.name;
    if (!confirm_(
            tr("Take %1 off this session’s crew? They keep their access to the layout. You can undo this.")
                .arg(name.isEmpty() ? tr("this person") : name)))
        return;
    // (As it is now: someone may have changed it while the question was open.)
    std::vector<track::CrewMember> crew;
    for (const auto& x : edit::sessionsOf(*map_))
        if (x.id == s->id) crew = x.crew;
    const QJsonArray gone = edit::crewJson({ who });
    const auto at = std::find_if(crew.begin(), crew.end(), [&](const track::CrewMember& c) { return edit::crewJson({ c }) == gone; });
    if (at == crew.end()) return;
    crew.erase(at);
    change(edit::setSession(*map_, s->id, { { QStringLiteral("crew"), edit::crewJson(crew) } }),
           tr("Change the crew"));
}

void LiveOpsPanel::nextSession() {
    if (!map_ || readOnly_ || !ctx_.canEdit || session_.past.empty() || session_.running) return;
    const track::OpsSession& from = session_.past.front();
    const QString name = tr("Session %1 — %2")
                             .arg(edit::nextSessionNumber(*map_))
                             .arg(QLocale().toString(QDate::currentDate(), QStringLiteral("MMM d")));
    change(edit::newSession(*map_, name, nowMs(), &from), tr("Next session"));
}

void LiveOpsPanel::togglePast(const QString& id) {
    openPast_ = openPast_ == id ? QString() : id;
    later();
}

void LiveOpsPanel::deletePast(const QString& id) {
    const auto find = [&]() -> const track::OpsSession* {
        for (const auto& p : session_.past)
            if (p.id == id) return &p;
        return nullptr;
    };
    const track::OpsSession* p = find();
    if (!map_ || !p || readOnly_ || !ctx_.canEdit || !edit::mayDeleteSessions(map_->sidecar)) return;
    const QString name = p->name;
    const auto moves = std::count_if(session_.log.begin(), session_.log.end(), [&](const track::LogEntry& e) {
        return e.session == id && e.kind == QLatin1String("move");
    });
    DeleteWording w;
    w.removes = tr("The session and its log (%1) go away for everyone on this layout.")
                    .arg(moves == 1 ? tr("1 move") : tr("%1 moves").arg(moves));
    w.keeps = tr("The cars, jobs and waybills stay where they are.");
    if (!ConfirmDialog::confirmDelete(this, name, w)) return;
    emit sessionDeleted(id, name);
    later();
}

QWidget* LiveOpsPanel::logFullNote(const QString& status, QWidget* parent) {
    auto* text = note(OpsText::why(edit::logFullText(status)), parent, QStringLiteral("opsLogFull"));
    text->setStyleSheet(QStringLiteral("font-weight: 600;"));
    return text;
}

void LiveOpsPanel::buildSession(QVBoxLayout* v) {
    QWidget* page = v->parentWidget();
    const bool canEdit = ctx_.canEdit && !readOnly_;
    const auto cur = session_.current;
    const bool full = canEdit && !session_.running && edit::logIsFull(session_);
    if (!cur) {
        auto* box = new QWidget(page);
        box->setObjectName(QStringLiteral("opsSessionNone"));
        auto* col = new QVBoxLayout(box);
        col->setContentsMargins(0, 0, 0, 0);
        col->addWidget(note(tr("A session is one evening of operating: people get roles (dispatcher, "
                               "yardmaster, crews), jobs go out, and each person moves the cars their role "
                               "allows. While it runs, the track is locked."),
                            box));
        if (view_.places.empty()) {
            col->addWidget(note(tr("Tag a place first (an industry or a yard) so cars have somewhere to go."),
                                box, QStringLiteral("opsSessionNoPlaces")));
            if (canEdit) {
                auto* b = button(tr("Open Places"), QStringLiteral("opsOpenPlaces"), box);
                connect(b, &QPushButton::clicked, this, &LiveOpsPanel::openPlacesRequested);
                col->addWidget(b);
            }
        }
        if (canEdit) {
            auto* b = button(session_.past.empty() ? tr("Start your first session") : tr("New session"),
                             QStringLiteral("opsSessionNew"), box);
            b->setDefault(true);
            connect(b, &QPushButton::clicked, this, &LiveOpsPanel::newSession);
            col->addWidget(help::withHelp(b, QStringLiteral("ops.session"), box));
        } else col->addWidget(note(tr("The layout’s owner or an editor sets up sessions."), box));
        if (full) col->addWidget(logFullNote({}, box));
        v->addWidget(box);
        buildPast(v, canEdit); // (the next session, from the last one: its crew and clock)
        return;
    }
    const track::OpsSession& s = *cur;
    const bool running = s.status == QLatin1String("running");
    const bool host = session_.reach.role == QLatin1String("host");
    const bool hostish = host || (canEdit && !session_.running);
    const bool board = host || session_.reach.role == QLatin1String("dispatcher");

    auto* head = card(QStringLiteral("opsSession"), page);
    auto* col = columnOf(head);
    auto* name = new QLineEdit(s.name, head);
    name->setObjectName(QStringLiteral("opsSessionName"));
    name->setAccessibleName(tr("Session name"));
    name->setMaxLength(80);
    name->setReadOnly(!canEdit || running);
    connect(name, &QLineEdit::editingFinished, this, [this, name, id = s.id, was = s.name] {
        const QString t = name->text().trimmed();
        if (map_ && !t.isEmpty() && t != was)
            change(edit::setSession(*map_, id, { { QStringLiteral("name"), t } }), tr("Rename the session"));
    });
    col->addWidget(help::withHelp(name, QStringLiteral("ops.session"), head));
    const QString status = running ? OpsText::banner(s.name, session_.reach.role)
                           : s.status == QLatin1String("paused")
                               ? tr("Paused: the track can be changed. Carry on when you’re ready.")
                               : tr("Being set up: give people their roles, then start.");
    col->addWidget(note(status, head, QStringLiteral("opsSessionStatus")));
    if (running && !session_.reach.why.isEmpty())
        col->addWidget(note(OpsText::why(session_.reach.why), head, QStringLiteral("opsSessionWhy")));
    buildClock(col, head, s, canEdit && hostish);
    if (canEdit) {
        auto* row = new QHBoxLayout;
        if (!running) {
            auto* b = button(s.status == QLatin1String("paused") ? tr("Carry on") : tr("Start the session"),
                             QStringLiteral("opsSessionStart"), head);
            b->setDefault(true);
            // (Live: not before the server has said who you are; you host it.)
            b->setEnabled(!ctx_.live || !ctx_.userId.isEmpty());
            connect(b, &QPushButton::clicked, this, &LiveOpsPanel::startSession);
            row->addWidget(b);
        }
        if (running && host) {
            auto* b = button(tr("Pause (to change the track)"), QStringLiteral("opsSessionPause"), head);
            connect(b, &QPushButton::clicked, this, &LiveOpsPanel::pauseSession);
            row->addWidget(b);
        }
        if ((!running || host) && s.status != QLatin1String("setup")) {
            auto* b = button(tr("End the session"), QStringLiteral("opsSessionEnd"), head);
            connect(b, &QPushButton::clicked, this, &LiveOpsPanel::askEnd);
            row->addWidget(b);
        }
        row->addStretch(1);
        col->addLayout(row);
    }
    if (full) col->addWidget(logFullNote(s.status, head));
    if (ending_ == s.id && canEdit) {
        auto* end = card(QStringLiteral("opsEndDialog"), head);
        auto* ec = columnOf(end);
        ec->addWidget(bold(tr("End “%1”?").arg(s.name), end));
        const track::SessionSummary sum =
            track::sessionSummary(s.id, session_.log, edit::jobsWithStatus(*map_));
        const QString moves = sum.moves == 1 ? tr("1 move") : tr("%1 moves").arg(sum.moves);
        const QString cuts = sum.cuts == 1 ? tr("1 cut moved") : tr("%1 cuts moved").arg(sum.cuts);
        const QString jobs =
            sum.jobsLeft.isEmpty() ? tr("every job done") : tr("%1 jobs not done").arg(sum.jobsLeft.size());
        ec->addWidget(
            note(tr("%1 made, %2, %3.").arg(moves, cuts, jobs), end, QStringLiteral("opsEndSummary")));
        auto* leave = button(tr("Leave the cars where they are"), QStringLiteral("opsEndLeave"), end);
        leave->setDefault(true);
        connect(leave, &QPushButton::clicked, this, [this] { endSession(false); });
        ec->addWidget(leave);
        auto* back =
            button(tr("Put every car back where this session started"), QStringLiteral("opsEndBack"), end);
        back->setEnabled(s.start.has_value());
        connect(back, &QPushButton::clicked, this, [this] { endSession(true); });
        ec->addWidget(back);
        auto* cancel = button(tr("Cancel"), QStringLiteral("opsEndCancel"), end);
        connect(cancel, &QPushButton::clicked, this, [this] {
            ending_.clear();
            later();
        });
        ec->addWidget(cancel);
        col->addWidget(end);
    }
    v->addWidget(head);
    // (They stay there until it starts: the list doesn't jump away once one is deleted.)
    const bool setup = s.status == QLatin1String("setup");
    if (full && setup) pastFirst_ = s.id;
    const bool pastUp = setup && pastFirst_ == s.id;
    if (pastUp) buildPast(v, false);
    buildCrew(v, s, canEdit && hostish && !running);
    buildBoard(v, s, board);
    if (!pastUp) buildPast(v, canEdit && !session_.running && s.status == QLatin1String("ended"));
}

void LiveOpsPanel::buildCrew(QVBoxLayout* v, const track::OpsSession& s, bool canEdit) {
    QWidget* page = v->parentWidget();
    auto* box = card(QStringLiteral("opsCrew"), page);
    auto* col = columnOf(box);
    auto* title = new QHBoxLayout;
    title->addWidget(help::withHelp(bold(tr("Crew"), box), QStringLiteral("ops.crew"), box));
    title->addWidget(help::withHelp(new QLabel(box), QStringLiteral("ops.roles"), box));
    title->addStretch(1);
    col->addLayout(title);
    if (s.crew.empty())
        col->addWidget(note(tr("Nobody has a role yet. People who only view the layout can still be crew: "
                               "they move just what their role allows."),
                            box, QStringLiteral("opsCrewEmpty")));
    std::vector<const track::NamedPlace*> yards;
    for (const auto& p : view_.places)
        if (p.place.value(QLatin1String("kind")).toString() == QLatin1String("yard")) yards.push_back(&p);
    for (size_t i = 0; i < s.crew.size(); ++i) {
        const track::CrewMember c = s.crew[i];
        const int at = static_cast<int>(i);
        auto* row = new QHBoxLayout;
        auto* who = note(c.name.isEmpty() ? tr("Someone") : c.name, box, QStringLiteral("opsCrewName"));
        if (c.userId.isEmpty()) who->setText(tr("%1 (on this device)").arg(who->text()));
        row->addWidget(who, 1);
        auto* role = new QComboBox(box);
        role->setObjectName(QStringLiteral("opsCrewRole"));
        role->setAccessibleName(tr("%1’s role").arg(c.name));
        for (const char* r : { "dispatcher", "yardmaster", "crew" })
            role->addItem(OpsText::roleName(QLatin1String(r)), QLatin1String(r));
        role->setCurrentIndex(std::max(0, role->findData(c.role)));
        role->setToolTip(OpsText::roleHint(c.role));
        role->setEnabled(canEdit);
        connect(role, &QComboBox::activated, this, [this, role, at, c] {
            track::CrewMember m = c;
            m.role = role->currentData().toString();
            setCrew(at, m);
        });
        row->addWidget(role);
        if (c.role == QLatin1String("crew")) {
            auto* job = new QComboBox(box);
            job->setObjectName(QStringLiteral("opsCrewJob"));
            job->setAccessibleName(tr("%1’s job").arg(c.name));
            job->addItem(tr("No job yet"), QString());
            for (const auto& j : view_.jobs) job->addItem(j.name.isEmpty() ? tr("A job") : j.name, j.id);
            job->setCurrentIndex(std::max(0, job->findData(c.job)));
            job->setEnabled(canEdit);
            connect(job, &QComboBox::activated, this, [this, job, at, c] {
                track::CrewMember m = c;
                m.job = job->currentData().toString();
                setCrew(at, m);
            });
            row->addWidget(job);
        }
        if (c.role == QLatin1String("yardmaster")) {
            auto* yard = new QComboBox(box);
            yard->setObjectName(QStringLiteral("opsCrewYard"));
            yard->setAccessibleName(tr("%1’s yard").arg(c.name));
            yard->addItem(tr("No yard yet"), QString());
            for (const auto* y : yards) yard->addItem(y->name, y->id);
            yard->setCurrentIndex(
                std::max(0, yard->findData(c.places.isEmpty() ? QString() : c.places.front())));
            yard->setEnabled(canEdit);
            connect(yard, &QComboBox::activated, this, [this, yard, at, c] {
                track::CrewMember m = c;
                const QString id = yard->currentData().toString();
                m.places = id.isEmpty() ? QStringList() : QStringList{ id };
                setCrew(at, m);
            });
            row->addWidget(yard);
        }
        if (canEdit) {
            auto* remove = button(tr("Remove"), QStringLiteral("opsCrewRemove"), box);
            remove->setAccessibleName(tr("Take %1 off the crew").arg(c.name));
            connect(remove, &QPushButton::clicked, this, [this, at] { removeCrew(at); });
            row->addWidget(remove);
        }
        col->addLayout(row);
    }
    if (canEdit) {
        // The people the layout is shared with (asked for once).
        if (ctx_.live && !peopleAsked_) {
            peopleAsked_ = true;
            QTimer::singleShot(0, this, &LiveOpsPanel::peopleWanted);
        }
        auto* row = new QHBoxLayout;
        auto* pick = new QComboBox(box);
        pick->setObjectName(QStringLiteral("opsCrewPick"));
        pick->setAccessibleName(tr("Add someone to the crew"));
        pick->addItem(tr("Add someone…"), QString());
        for (const auto& [id, n] : people_)
            if (std::none_of(s.crew.begin(), s.crew.end(),
                             [&](const track::CrewMember& c) { return c.userId == id; }))
                pick->addItem(n, id);
        pick->addItem(tr("A guest on this device"), QStringLiteral("guest"));
        row->addWidget(pick, 1);
        auto* add = button(tr("Add"), QStringLiteral("opsCrewAdd"), box);
        add->setEnabled(false);
        connect(pick, &QComboBox::currentIndexChanged, add,
                [add, pick] { add->setEnabled(!pick->currentData().toString().isEmpty()); });
        connect(add, &QPushButton::clicked, this, [this, pick] { addCrew(pick->currentData().toString()); });
        row->addWidget(add);
        col->addLayout(row);
        if (!ctx_.live)
            col->addWidget(
                note(tr("On a layout from a server, the people it’s shared with are listed here too."), box,
                     QStringLiteral("opsCrewLocal")));
    }
    v->addWidget(box);
}

void LiveOpsPanel::buildBoard(QVBoxLayout* v, const track::OpsSession& s, bool board) {
    QWidget* page = v->parentWidget();
    const bool canEdit = ctx_.canEdit && !readOnly_;
    const bool running = s.status == QLatin1String("running");
    auto* box = card(QStringLiteral("opsBoard"), page);
    auto* col = columnOf(box);
    col->addWidget(help::withHelp(bold(tr("Job board"), box), QStringLiteral("ops.job"), box));
    if (view_.jobs.empty()) {
        col->addWidget(
            note(tr("No jobs yet: make them on the Jobs tab."), box, QStringLiteral("opsBoardEmpty")));
        auto* b = button(tr("Open Jobs"), QStringLiteral("opsBoardJobs"), box);
        connect(b, &QPushButton::clicked, this, [this] { showTab(Tab::Jobs); });
        col->addWidget(b);
    }
    QHash<QString, QString> statusOf;
    for (const auto& [j, st] : edit::jobsWithStatus(*map_)) statusOf.insert(j.id, st);
    for (const auto& j : view_.jobs) {
        const QString st = statusOf.value(j.id, QStringLiteral("waiting"));
        auto* row = new QHBoxLayout;
        row->addWidget(
            note(j.name.isEmpty() ? tr("A job") : j.name, box, QStringLiteral("opsBoardJob_") + j.id), 1);
        row->addWidget(note(OpsText::jobStatus(st), box, QStringLiteral("opsBoardStatus_") + j.id));
        if (board && canEdit && running && st != QLatin1String("out")) {
            auto* b = button(st == QLatin1String("done") ? tr("Send out again") : tr("Send out"),
                             QStringLiteral("opsBoardSend_") + j.id, box);
            connect(b, &QPushButton::clicked, this,
                    [this, id = j.id] { sendJob(id, QStringLiteral("out")); });
            row->addWidget(b);
        }
        if (board && canEdit && running && st == QLatin1String("out")) {
            auto* b = button(tr("Done"), QStringLiteral("opsBoardDone_") + j.id, box);
            connect(b, &QPushButton::clicked, this,
                    [this, id = j.id] { sendJob(id, QStringLiteral("done")); });
            row->addWidget(b);
        }
        col->addLayout(row);
    }
    if (board && !canEdit)
        col->addWidget(note(tr("Ask the host to send jobs out: a dispatcher who views the layout sets "
                               "switches and moves cars, but jobs are the host’s."),
                            box, QStringLiteral("opsBoardViewer")));
    v->addWidget(box);
}

void LiveOpsPanel::buildPast(QVBoxLayout* v, bool canNext) {
    if (session_.past.empty()) return;
    // Once every session is over: one that runs or is paused is never disturbed.
    const bool canDelete = map_ && ctx_.canEdit && !readOnly_ && edit::mayDeleteSessions(map_->sidecar);
    QWidget* page = v->parentWidget();
    auto* box = card(QStringLiteral("opsPast"), page);
    auto* col = columnOf(box);
    col->addWidget(bold(tr("Past sessions"), box));
    for (size_t i = 0; i < session_.past.size(); ++i) {
        const track::OpsSession& p = session_.past[i];
        std::vector<track::LogEntry> log;
        for (const auto& e : session_.log)
            if (e.session == p.id) log.push_back(e);
        const int moves =
            static_cast<int>(std::count_if(log.begin(), log.end(), [](const track::LogEntry& e) {
                return e.kind == QLatin1String("move");
            }));
        auto* row = new QHBoxLayout;
        auto* open = button(
            QStringLiteral("%1 · %2").arg(p.name, moves == 1 ? tr("1 move") : tr("%1 moves").arg(moves)),
            QStringLiteral("opsPast_") + p.id, box);
        open->setCheckable(true);
        open->setChecked(openPast_ == p.id);
        open->setToolTip(tr("Show its log"));
        connect(open, &QPushButton::clicked, this, [this, id = p.id] { togglePast(id); });
        row->addWidget(open, 1);
        if (canNext && i == 0) {
            auto* next = button(tr("Next session"), QStringLiteral("opsSessionNext"), box);
            connect(next, &QPushButton::clicked, this, &LiveOpsPanel::nextSession);
            row->addWidget(next);
        }
        if (canDelete) {
            auto* gone = button(tr("Delete"), QStringLiteral("opsPastDelete_") + p.id, box);
            gone->setAccessibleName(tr("Delete %1").arg(p.name));
            connect(gone, &QPushButton::clicked, this, [this, id = p.id] {
                // (A copy: this button may be drawn anew while the question is open.)
                deletePast(QString(id));
            });
            row->addWidget(gone);
        }
        col->addLayout(row);
        if (openPast_ == p.id) {
            QStringList lines;
            for (const auto& e : log) lines << logLine(p, e);
            col->addWidget(note(lines.isEmpty() ? tr("Nothing was moved.") : lines.join(QLatin1Char('\n')),
                                box, QStringLiteral("opsPastLog")));
        }
    }
    v->addWidget(box);
}

QString LiveOpsPanel::logLine(const track::OpsSession& s, const track::LogEntry& e) const {
    QString who;
    for (const auto& c : s.crew)
        if (!c.userId.isEmpty() && c.userId == e.by) who = c.name;
    if (who.isEmpty()) who = e.by == s.host ? tr("The host") : tr("Someone");
    const QString when = QLocale().toString(QDateTime::fromMSecsSinceEpoch(static_cast<qint64>(e.at)).time(),
                                            QLocale::ShortFormat);
    if (e.kind == QLatin1String("move")) {
        QString cut = tr("a cut");
        for (const auto& t : view_.trains)
            if (t.id == e.what && !t.name.isEmpty()) cut = t.name;
        return tr("%1 %2 moved %3").arg(when, who, cut);
    }
    if (e.kind == QLatin1String("switch")) return tr("%1 %2 set a switch").arg(when, who);
    if (e.kind == QLatin1String("job")) {
        QString job = tr("a job");
        if (const track::Job* j = view_.job(e.what); j && !j->name.isEmpty()) job = j->name;
        return tr("%1 %2: %3 %4").arg(when, who, job, OpsText::jobStatus(e.to.toString()).toLower());
    }
    const QString to = e.to.toString();
    const QString state = to == QLatin1String("running")  ? tr("carried on")
                          : to == QLatin1String("paused") ? tr("paused")
                                                          : tr("ended");
    return tr("%1 %2: the session %3").arg(when, who, state);
}

// ---- The fast clock (phase 5 spec 4) and Print… (spec 1)

void LiveOpsPanel::setClock(int fast, const QString& start) {
    const auto s = currentSession();
    if (!map_ || !s || readOnly_ || !ctx_.canEdit || s->status != QLatin1String("setup")) return;
    fast = std::clamp(fast, 0, track::kMaxClockFast);
    QJsonObject fields;
    if (fast != s->clockFast) fields.insert(QStringLiteral("clockFast"), fast);
    // (A clock turned on with no start begins at 06:00, as most sessions do.)
    QString from = start;
    if (from.isEmpty() && fast > 0 && !track::paper::parseClock(s->clockStart)) from = QStringLiteral("06:00");
    if (!from.isEmpty() && from != s->clockStart) fields.insert(QStringLiteral("clockStart"), from);
    if (fields.isEmpty()) return;
    change(edit::setSession(*map_, s->id, fields), tr("Set the fast clock"));
}

namespace {
// The fast clock's speeds to pick from (the web's CLOCK_SPEEDS).
constexpr int kClockSpeeds[] = { 2, 3, 4, 6, 8, 10, 12 };
}  // namespace

void LiveOpsPanel::buildClock(QVBoxLayout* col, QWidget* head, const track::OpsSession& s, bool canEdit) {
    // While it runs or is paused, the clock's time shows (and ticks) instead.
    if (s.status == QLatin1String("running") || s.status == QLatin1String("paused")) {
        if (s.clockFast <= 0) return;
        auto* now = note(QString(), head, QStringLiteral("opsSessionClock"));
        now->setStyleSheet(QStringLiteral("font-weight: 600;"));
        const auto tick = [this, now, id = s.id] {
            const auto cur = currentSession();
            if (!cur || cur->id != id) return;
            now->setText(track::paper::fastClockText(*cur, session_.log, clockNow_ ? clockNow_() : nowMs()));
        };
        tick();
        if (s.status == QLatin1String("running")) {
            auto* timer = new QTimer(now);
            timer->setInterval(1000);
            // (The panel's own: a page it has let go of can outlive it for a
            // moment, and would tick on without it.)
            connect(timer, &QTimer::timeout, this, tick);
            timer->start();
        }
        col->addWidget(now);
        return;
    }
    if (s.status != QLatin1String("setup") || (!canEdit && s.clockFast <= 0)) return;
    auto* row = new QHBoxLayout;
    row->addWidget(note(tr("Fast clock"), head));
    auto* fast = new QComboBox(head);
    fast->setObjectName(QStringLiteral("opsClockFast"));
    fast->setAccessibleName(tr("Fast clock"));
    fast->addItem(tr("Off"), 0);
    bool listed = s.clockFast <= 0;
    for (const int n : kClockSpeeds) listed = listed || n == s.clockFast;
    if (!listed) fast->addItem(QStringLiteral("×%1").arg(s.clockFast), s.clockFast);
    for (const int n : kClockSpeeds) fast->addItem(tr("×%1 (%1 minutes a minute)").arg(n), n);
    fast->setCurrentIndex(std::max(0, fast->findData(s.clockFast)));
    fast->setEnabled(canEdit);
    connect(fast, &QComboBox::activated, this, [this, fast] { setClock(fast->currentData().toInt(), QString()); });
    row->addWidget(fast);
    if (s.clockFast > 0) {
        row->addWidget(note(tr("starts at"), head));
        auto* start = new QTimeEdit(head);
        start->setObjectName(QStringLiteral("opsClockStart"));
        start->setAccessibleName(tr("Fast clock starts at"));
        start->setDisplayFormat(QStringLiteral("HH:mm"));
        if (const auto at = track::paper::parseClock(s.clockStart)) start->setTime(QTime(*at / 60, *at % 60));
        start->setReadOnly(!canEdit);
        connect(start, &QTimeEdit::editingFinished, this, [this, start, was = s.clockStart, n = s.clockFast] {
            const QString t = start->time().toString(QStringLiteral("HH:mm"));
            if (t != was) setClock(n, t);
        });
        row->addWidget(start);
    }
    row->addWidget(new help::HelpButton(QStringLiteral("ops.clock"), head, fast));
    row->addStretch(1);
    col->addLayout(row);
    if (!canEdit) col->addWidget(note(tr("The layout’s owner or an editor sets the clock."), head, QStringLiteral("opsClockWhy")));
}

Paperwork::Source LiveOpsPanel::paperSource() const {
    if (!map_) return {};
    const track::TrackNetwork net = track::trackNetworkOf(*map_, parts_);
    Paperwork::Source src = Paperwork::source(*map_, view_, net, track::trackRuns(net), session_.current);
    src.title = layoutTitle_ ? layoutTitle_() : QString();
    src.printed = now_ ? now_() : QDateTime::currentDateTime();
    return src;
}

void LiveOpsPanel::openPrint() {
    if (!map_) return;
    if (print_) {
        print_->raise();
        print_->activateWindow();
        return;
    }
    rebuild();  // (the view as it is now)
    auto* dialog = new PrintPaperworkDialog(paperSource(), mapPainter_,
                                            edit::venue::accountLengthUnit() == edit::venue::LengthUnit::FeetInches, this);
    print_ = dialog;
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    // (Closed: it is deleted later, and a new one opens next time. The old one
    // can be deleted after the next has opened, so each forgets only itself.)
    const auto forget = [this, dialog] {
        if (print_ == dialog) print_ = nullptr;
    };
    connect(dialog, &QDialog::finished, this, forget);
    connect(dialog, &QObject::destroyed, this, forget);
    connect(print_, &PrintPaperworkDialog::openTrainsRequested, this, &LiveOpsPanel::openTrainsRequested);
    connect(print_, &PrintPaperworkDialog::openWaybillsRequested, this, [this] { showTab(Tab::Waybills); });
    connect(print_, &PrintPaperworkDialog::openJobsRequested, this, [this] { showTab(Tab::Jobs); });
    connect(print_, &PrintPaperworkDialog::saved, this, &LiveOpsPanel::paperworkSaved);
    connect(print_, &PrintPaperworkDialog::printed, this, &LiveOpsPanel::paperworkPrinted);
    print_->open();
}

}  // namespace bld::ui
