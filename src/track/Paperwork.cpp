#include "Paperwork.h"

#include <QCoreApplication>
#include <QRegularExpression>
#include <QSet>

#include <algorithm>
#include <cmath>

namespace bld::track::paper {

namespace {

// lupdate reads the context from Q_DECLARE_TR_FUNCTIONS; call Words::tr().
struct Words {
    Q_DECLARE_TR_FUNCTIONS(bld::track::Paperwork)
};

constexpr double kPtMm = 25.4 / 72;

QString dash() { return QString(kDash); }

QString loadWord(const QString& load) {
    if (load == QLatin1String("loaded")) return Words::tr("Loaded");
    if (load == QLatin1String("empty")) return Words::tr("Empty");
    return dash();
}

QString jobKindWord(const QString& kind) {
    if (kind == QLatin1String("local")) return Words::tr("Local");
    if (kind == QLatin1String("yard")) return Words::tr("Yard job");
    if (kind == QLatin1String("through")) return Words::tr("Through freight");
    if (kind == QLatin1String("turn")) return Words::tr("Turn");
    return kind;
}

QString roleWord(const QString& role) {
    if (role == QLatin1String("dispatcher")) return Words::tr("Dispatcher");
    if (role == QLatin1String("yardmaster")) return Words::tr("Yardmaster");
    return Words::tr("Crew");
}

// The places by id (the first of an id), and their names as printed.
struct Namer {
    QMap<QString, const PaperPlace*> places;
    explicit Namer(const Input& in) {
        for (const auto& p : in.places)
            if (!places.contains(p.id)) places.insert(p.id, &p);
    }
    // A place's name; one that isn't there: deleted.
    QString place(const QString& id) const {
        const PaperPlace* p = places.value(id);
        if (!p) return Words::tr("A place that was deleted");
        return p->name.isEmpty() ? Words::tr("(no name)") : p->name;
    }
    // A spot's name at a place; empty when there's no spot.
    QString spot(const QString& place, const QString& spot) const {
        if (spot.isEmpty()) return {};
        if (const PaperPlace* p = places.value(place))
            for (const auto& [id, name] : p->spots)
                if (id == spot && !name.isEmpty()) return name;
        return Words::tr("A spot");
    }
};

const PaperCar* carById(const Input& in, const QString& id) {
    for (const auto& c : in.cars)
        if (c.id == id) return &c;
    return nullptr;
}

QString label(const PaperCar* c) {
    if (!c) return Words::tr("A car that was deleted");
    return c->label.isEmpty() ? Words::tr("A car") : c->label;
}

}  // namespace

PaperSize paperSize(const QString& paper) {
    if (paper == QLatin1String("letter")) return { 215.9, 279.4 };
    return { 210, 297 };
}

QString paperFor(const QString& lengthUnit) {
    return lengthUnit == QLatin1String("ftin") ? QStringLiteral("letter") : QStringLiteral("a4");
}

double r3(double v) { return std::floor(v * 1000 + 0.5) / 1000; }

double lineMm(double pt) { return r3(pt * kLineHeight * kPtMm); }

GridPages gridPages(const QString& kind, const QString& paper, int count) {
    const PaperSize size = paperSize(paper);
    const bool cards = kind == QLatin1String("carCards");
    const int cols = cards ? kCardCols : kWaybillCols;
    const int rows = cards ? kCardRows : kWaybillRows;
    const double w = r3((size.width - 2 * kMargin) / cols);
    const double h = r3((size.height - 2 * kMargin) / rows);
    const int per = cols * rows;
    GridPages out{ size, {} };
    for (int i = 0; i < std::max(0, count); ++i) {
        const int k = i % per;
        if (k == 0) out.pages.emplace_back();
        GridBox b;
        b.item = i;
        b.x = r3(kMargin + (k % cols) * w);
        b.y = r3(kMargin + static_cast<double>(k / cols) * h);  // (the row: a whole number)
        b.w = w;
        b.h = h;
        out.pages.back().push_back(b);
    }
    return out;
}

std::vector<TextLine> carCardLines(const Box& box, int lines) {
    std::vector<TextLine> out{ { r3(box.y + kPad), lineMm(kFonts.cardTitle), kFonts.cardTitle } };
    double y = box.y + kPad + lineMm(kFonts.cardTitle);
    for (int k = 0; k < lines; ++k) {
        out.push_back({ r3(y), lineMm(kFonts.cardLine), kFonts.cardLine });
        y += lineMm(kFonts.cardLine);
    }
    return out;
}

WaybillLayout waybillLayout(const Box& box) {
    const auto& f = kFonts;
    WaybillLayout out;
    out.title = { r3(box.y + kPad), lineMm(f.waybillTitle), f.waybillTitle };
    for (int k = 0; k < 2; ++k)
        out.sub.push_back({ r3(box.y + kPad + lineMm(f.waybillTitle) + k * lineMm(f.waybillSub)), lineMm(f.waybillSub), f.waybillSub });
    const double top = box.y + kPad + lineMm(f.waybillTitle) + 2 * lineMm(f.waybillSub) + kLegGap;
    const double w = r3((box.w - 2 * kPad - kLegGap) / 2);
    const double h = r3((box.y + box.h - kPad - top - kLegGap) / 2);
    for (int k = 0; k < 4; ++k) {
        LegPanel leg;
        leg.x = r3(box.x + kPad + (k % 2) * (w + kLegGap));
        leg.y = r3(top + static_cast<double>(k / 2) * (h + kLegGap));  // (the row)
        leg.w = w;
        leg.h = h;
        leg.head = { r3(leg.y + kLegPad), lineMm(f.legHead), f.legHead };
        for (int j = 0; j < kLegLines; ++j)
            leg.lines.push_back({ r3(leg.y + kLegPad + lineMm(f.legHead) + j * lineMm(f.legLine)), lineMm(f.legLine), f.legLine });
        out.legs.push_back(std::move(leg));
    }
    return out;
}

ShortIds shortIds(const Input& in) {
    ShortIds out;
    QStringList cars;
    for (const auto& c : in.cars)
        if (!c.engine) cars << c.id;
    QStringList bills;
    for (const auto& w : in.waybills) bills << w.id;
    const auto number = [](QStringList ids, const QString& prefix) {
        ids.removeDuplicates();
        std::sort(ids.begin(), ids.end());
        QMap<QString, QString> m;
        for (qsizetype i = 0; i < ids.size(); ++i) m.insert(ids[i], QStringLiteral("%1-%2").arg(prefix).arg(i + 1));
        return m;
    };
    out.cars = number(cars, QStringLiteral("C"));
    out.waybills = number(bills, QStringLiteral("W"));
    return out;
}

std::vector<CarCard> carCards(const Input& in) {
    const ShortIds ids = shortIds(in);
    const Namer n(in);
    QMap<QString, const Waybill*> bills;
    for (const auto& w : in.waybills) bills.insert(w.id, &w);  // (the last of an id, as a Map has it)
    std::vector<const PaperCar*> cars;
    for (const auto& c : in.cars)
        if (!c.engine && ids.cars.contains(c.id)) cars.push_back(&c);
    std::stable_sort(cars.begin(), cars.end(), [](const PaperCar* a, const PaperCar* b) { return a->id < b->id; });
    std::vector<CarCard> out;
    for (size_t i = 0; i < cars.size(); ++i) {
        const PaperCar& c = *cars[i];
        if (i > 0 && cars[i - 1]->id == c.id) continue;
        const Waybill* w = c.waybill.isEmpty() ? nullptr : bills.value(c.waybill);
        const QString pocket = w && w->car == c.id ? ids.waybills.value(w->id) : QString();
        CarCard card{ c.id, c.label.isEmpty() ? Words::tr("A car") : c.label, {} };
        card.lines << ids.cars.value(c.id);
        card.lines << Words::tr("Type: %1").arg(c.type.trimmed().isEmpty() ? dash() : c.type.trimmed());
        card.lines << Words::tr("Owner: %1").arg(c.owner.trimmed().isEmpty() ? dash() : c.owner.trimmed());
        if (!c.tags.isEmpty()) card.lines << Words::tr("Tags: %1").arg(c.tags.join(QStringLiteral(", ")));
        card.lines << Words::tr("Home: %1").arg(c.home.isEmpty() ? Words::tr("none") : n.place(c.home));
        card.lines << (pocket.isEmpty() ? Words::tr("No waybill") : Words::tr("Waybill: %1").arg(pocket));
        out.push_back(std::move(card));
    }
    return out;
}

std::vector<WaybillCard> waybillCards(const Input& in) {
    const ShortIds ids = shortIds(in);
    const Namer n(in);
    QMap<QString, const Job*> jobs;
    for (const auto& j : in.jobs) jobs.insert(j.id, &j);  // (the last of an id, as a Map has it)
    std::vector<const Waybill*> bills;
    for (const auto& w : in.waybills)
        if (ids.waybills.contains(w.id)) bills.push_back(&w);
    std::stable_sort(bills.begin(), bills.end(), [](const Waybill* a, const Waybill* b) { return a->id < b->id; });
    std::vector<WaybillCard> out;
    for (size_t i = 0; i < bills.size(); ++i) {
        const Waybill& w = *bills[i];
        if (i > 0 && bills[i - 1]->id == w.id) continue;
        const PaperCar* car = nullptr;
        for (const auto& c : in.cars)
            if (c.id == w.car && c.waybill == w.id) {
                car = &c;
                break;
            }
        const int slot = currentSlot(w);
        QString via;
        if (car)
            if (const auto r = in.routed.constFind(car->id); r != in.routed.constEnd() && r->jobs > 1)
                if (const Job* j = jobs.value(r->job); j && r->setOut >= 0 && r->setOut < static_cast<int>(j->stops.size()))
                    via = j->stops[static_cast<size_t>(r->setOut)].place;
        WaybillCard card;
        card.waybill = w.id;
        card.title = ids.waybills.value(w.id);
        for (int k = 1; k <= kWaybillSlots; ++k) {
            const auto& l = w.legs[static_cast<size_t>(k - 1)];
            WaybillLegCard leg;
            leg.n = k;
            if (!l) {
                leg.head = Words::tr("Leg %1").arg(k);
                leg.lines << dash();
                card.legs.push_back(std::move(leg));
                continue;
            }
            leg.used = true;
            leg.now = slot == k;
            leg.head = leg.now ? Words::tr("Leg %1 · Now").arg(k) : Words::tr("Leg %1").arg(k);
            leg.lines << Words::tr("To: %1").arg(n.place(l->to));
            const QString spot = n.spot(l->to, l->spot);
            leg.lines << Words::tr("Spot: %1").arg(spot.isEmpty() ? Words::tr("any") : spot);
            leg.lines << Words::tr("Load: %1").arg(loadWord(l->load));
            if (leg.now && !via.isEmpty()) leg.lines << Words::tr("Via: %1").arg(n.place(via));
            if (!l->note.trimmed().isEmpty()) leg.lines << Words::tr("Note: %1").arg(l->note.trimmed());
            card.legs.push_back(std::move(leg));
        }
        if (car) {
            static const QRegularExpression spaces(QStringLiteral("\\s+"));
            card.sub << Words::tr("For %1 %2").arg(ids.cars.value(car->id), car->label.isEmpty() ? Words::tr("A car") : car->label).replace(spaces, QStringLiteral(" ")).trimmed();
        } else card.sub << Words::tr("Waiting for a car");
        if (!w.from.isEmpty()) card.sub << Words::tr("From %1").arg(n.place(w.from));
        out.push_back(std::move(card));
    }
    return out;
}

std::vector<SwitchList> switchLists(const Input& in, const std::optional<QStringList>& only) {
    const ShortIds ids = shortIds(in);
    const Namer n(in);
    std::vector<SwitchList> out;
    const auto row = [&](const QString& kind, const QString& car, const QString& from, const QString& to) {
        const PaperCar* c = carById(in, car);
        SwitchRow r;
        r.kind = kind;
        r.car = car;
        r.action = kind == QLatin1String("setOut") ? Words::tr("Set out") : Words::tr("Pick up");
        r.shortId = ids.cars.value(car);
        r.label = label(c);
        r.type = c && !c->type.trimmed().isEmpty() ? c->type.trimmed() : dash();
        r.load = loadWord(c ? c->load : QString());
        r.from = from;
        r.to = to;
        return r;
    };
    for (const Job& j : jobsInOrder(in.jobs)) {
        if (only && !only->contains(j.id)) continue;
        std::vector<ListStop> list;
        if (const auto it = in.lists.constFind(j.id); it != in.lists.constEnd()) list = *it;
        else
            for (const auto& st : j.stops) list.push_back({ st.place, {}, {} });
        SwitchList l;
        l.job = j.id;
        l.title = Words::tr("%1 · %2").arg(j.name.isEmpty() ? Words::tr("A job") : j.name, jobKindWord(j.kind));
        if (in.session) {
            const OpsSession& s = *in.session;
            const QString name = s.name.isEmpty() ? Words::tr("Session") : s.name;
            l.meta << (s.clockFast > 0 && parseClock(s.clockStart)
                           ? Words::tr("%1 · fast clock from %2 (×%3)").arg(name, s.clockStart, QString::number(s.clockFast))
                           : name);
            QSet<QString> stops;
            for (const auto& st : j.stops) stops.insert(st.place);
            QStringList parts;
            for (const char* role : { "dispatcher", "yardmaster", "crew" }) {
                QStringList who;
                for (const auto& c : s.crew) {
                    if (c.role != QLatin1String(role)) continue;
                    const bool works = c.role == QLatin1String("dispatcher") ||
                                       (c.role == QLatin1String("crew") ? c.job == j.id
                                                                         : std::any_of(c.places.begin(), c.places.end(), [&](const QString& p) { return stops.contains(p); }));
                    if (works) who << (c.name.isEmpty() ? Words::tr("Someone") : c.name);
                }
                if (!who.isEmpty()) parts << Words::tr("%1: %2").arg(roleWord(QLatin1String(role)), who.join(QStringLiteral(", ")));
            }
            l.meta << (parts.isEmpty() ? Words::tr("Crew: nobody yet") : parts.join(QStringLiteral(" · ")));
        }
        for (size_t i = 0; i < list.size(); ++i) {
            const ListStop& st = list[i];
            SwitchStop stop;
            stop.index = static_cast<int>(i);
            stop.place = st.place;
            stop.title = QStringLiteral("%1. %2").arg(i + 1).arg(n.place(st.place));
            for (const auto& m : st.setOut) {
                const QString spot = n.spot(st.place, m.spot);
                stop.rows.push_back(row(QStringLiteral("setOut"), m.car, Words::tr("Train"), spot.isEmpty() ? Words::tr("Any spot") : spot));
            }
            for (const auto& m : st.pickUp) {
                const PaperCar* c = carById(in, m.car);
                QString from;
                if (c && c->at && c->at->place == st.place) from = n.spot(st.place, c->at->spot);
                stop.rows.push_back(row(QStringLiteral("pickUp"), m.car, from.isEmpty() ? dash() : from, n.place(m.to)));
            }
            if (stop.rows.empty()) stop.empty = Words::tr("Nothing to do here.");
            l.stops.push_back(std::move(stop));
        }
        const PaperTrain* t = nullptr;
        if (!j.train.isEmpty())
            for (const auto& x : in.trains)
                if (x.id == j.train) {
                    t = &x;
                    break;
                }
        l.trainTitle = t ? Words::tr("Cars in train order: %1").arg(t->name.isEmpty() ? Words::tr("Train") : t->name) : Words::tr("Cars in train order");
        if (j.train.isEmpty()) l.trainEmpty = Words::tr("No train yet: give this job a train on the Jobs tab.");
        else if (!t) l.trainEmpty = Words::tr("Its train was deleted.");
        else {
            for (const QString& u : t->units) {
                const PaperCar* c = carById(in, u);
                TrainRow r;
                r.stock = u;
                r.shortId = ids.cars.value(u);
                r.label = label(c);
                r.type = c && c->engine ? Words::tr("Engine") : c && !c->type.trimmed().isEmpty() ? c->type.trimmed() : dash();
                r.load = c && c->engine ? dash() : loadWord(c ? c->load : QString());
                l.trainRows.push_back(std::move(r));
            }
            if (l.trainRows.empty()) l.trainEmpty = Words::tr("Its train has no cars yet.");
        }
        for (const auto& st : j.stops)
            if (!l.places.contains(st.place)) l.places << st.place;
        out.push_back(std::move(l));
    }
    return out;
}

Columns switchListColumns(const QString& paper) {
    const double inner = paperSize(paper).width - 2 * kMargin;
    const auto at = [inner](double v) { return r3(kMargin + v * inner); };
    return { at(kColumns.action), at(kColumns.car), at(kColumns.label), at(kColumns.type), at(kColumns.load), at(kColumns.fromTo) };
}

std::vector<ListPage> switchListPages(const std::vector<SwitchList>& lists, const QString& paper) {
    const auto& f = kFonts;
    const double H = paperSize(paper).height;
    const TextLine footer{ r3(H - kMargin - lineMm(f.footer)), lineMm(f.footer), f.footer };
    const double bottom = footer.y - kBlockGap;
    std::vector<ListPage> out;
    for (const SwitchList& list : lists) {
        struct Want {
            ListLine line;
            bool gap = false;
        };
        std::vector<Want> want;
        const auto line = [](const QString& kind, double pt, bool gap = false) {
            Want w;
            w.line.kind = kind;
            w.line.h = kind == QLatin1String("thumb") ? kThumbHeight : lineMm(pt);
            w.line.pt = pt;
            w.gap = gap;
            return w;
        };
        for (int k = 0; k < list.meta.size(); ++k) {
            Want w = line(QStringLiteral("meta"), f.listMeta);
            w.line.meta = k;
            want.push_back(w);
        }
        for (const auto& st : list.stops) {
            Want s = line(QStringLiteral("stop"), f.listStop, true);
            s.line.stop = st.index;
            want.push_back(s);
            if (st.rows.empty()) {
                Want r = line(QStringLiteral("row"), f.listRow);
                r.line.stop = st.index;
                r.line.row = -1;
                want.push_back(r);
            }
            for (int r = 0; r < static_cast<int>(st.rows.size()); ++r) {
                Want w = line(QStringLiteral("row"), f.listRow);
                w.line.stop = st.index;
                w.line.row = r;
                want.push_back(w);
            }
        }
        want.push_back(line(QStringLiteral("trainHead"), f.listStop, true));
        if (list.trainRows.empty()) {
            Want r = line(QStringLiteral("train"), f.listRow);
            r.line.row = -1;
            want.push_back(r);
        }
        for (int r = 0; r < static_cast<int>(list.trainRows.size()); ++r) {
            Want w = line(QStringLiteral("train"), f.listRow);
            w.line.row = r;
            want.push_back(w);
        }
        if (!list.places.isEmpty()) want.push_back(line(QStringLiteral("thumb"), 0, true));

        std::vector<std::vector<ListLine>> pages;
        double y = 0;
        const auto newPage = [&](bool continued) {
            ListLine t;
            t.kind = QStringLiteral("title");
            t.y = r3(kMargin);
            t.h = lineMm(f.listTitle);
            t.pt = f.listTitle;
            t.continued = continued;
            pages.push_back({ t });
            y = kMargin + t.h;
        };
        newPage(false);
        for (size_t i = 0; i < want.size(); ++i) {
            const Want& w = want[i];
            auto& page = pages.back();
            const double gapHere = w.gap && page.size() > 1 ? kBlockGap : 0;
            // A heading keeps its first line with it.
            const bool heading = w.line.kind == QLatin1String("stop") || w.line.kind == QLatin1String("trainHead");
            const double next = heading && i + 1 < want.size() ? want[i + 1].line.h : 0;
            if (y + gapHere + w.line.h + next > bottom + 1e-9 && page.size() > 1) {
                newPage(true);
                --i;
                continue;
            }
            ListLine l = w.line;
            l.y = r3(y + gapHere);
            page.push_back(l);
            y += gapHere + w.line.h;
        }
        for (size_t k = 0; k < pages.size(); ++k)
            out.push_back({ list.job, static_cast<int>(k + 1), static_cast<int>(pages.size()), std::move(pages[k]), footer });
    }
    return out;
}

QString footerText(const QString& printed, const QString& title, int page, int of) {
    return Words::tr("Printed %1 · %2 · page %3 of %4").arg(printed, title.isEmpty() ? Words::tr("Layout") : title, QString::number(page), QString::number(of));
}

QString printedStamp(int year, int month, int day, int hour, int minute) {
    const auto p = [](int v) { return QStringLiteral("%1").arg(v, 2, 10, QLatin1Char('0')); };
    return QStringLiteral("%1-%2-%3 %4:%5").arg(QString::number(year), p(month), p(day), p(hour), p(minute));
}

std::optional<int> parseClock(const QString& text) {
    static const QRegularExpression hhmm(QStringLiteral("^(\\d{1,2}):(\\d{2})$"));
    const auto m = hhmm.match(text.trimmed());
    if (!m.hasMatch()) return std::nullopt;
    const int h = m.captured(1).toInt();
    const int min = m.captured(2).toInt();
    if (h < 24 && min < 60) return h * 60 + min;
    return std::nullopt;
}

double sessionRunMs(const OpsSession& s, const std::vector<LogEntry>& log, double nowMs) {
    if (s.startedAt <= 0 || s.status == QLatin1String("setup")) return 0;
    std::vector<const LogEntry*> status;
    for (const auto& e : log)
        if (e.session == s.id && e.kind == QLatin1String("status") && e.at >= s.startedAt) status.push_back(&e);
    std::stable_sort(status.begin(), status.end(), [](const LogEntry* a, const LogEntry* b) { return a->at != b->at ? a->at < b->at : a->id < b->id; });
    const auto to = [](const LogEntry* e) { return e->to.isString() ? e->to.toString() : QString(); };
    // Where the time stops: now while it runs; its end; else (paused) the last time it stopped.
    double upTo = nowMs;
    if (s.status == QLatin1String("ended")) upTo = s.endedAt > 0 ? s.endedAt : (status.empty() ? s.startedAt : status.back()->at);
    else if (s.status == QLatin1String("paused")) {
        upTo = status.empty() ? s.startedAt : status.back()->at;
        for (auto it = status.rbegin(); it != status.rend(); ++it)
            if (to(*it) == QLatin1String("paused")) {
                upTo = (*it)->at;
                break;
            }
    }
    double ran = 0;
    // (Running since this time, while running is true.)
    bool running = true;
    double since = s.startedAt;
    for (const LogEntry* e : status) {
        if (e->at > upTo) break;
        const QString t = to(e);
        if ((t == QLatin1String("paused") || t == QLatin1String("ended")) && running) {
            ran += e->at - since;
            running = false;
        } else if (t == QLatin1String("running") && !running) {
            running = true;
            since = e->at;
        }
    }
    if (running && upTo > since) ran += upTo - since;
    return std::max(0.0, ran);
}

std::optional<QString> fastClockAt(const OpsSession& s, const std::vector<LogEntry>& log, double nowMs) {
    const int fast = std::min(kMaxClockFast, s.clockFast);
    const auto start = parseClock(s.clockStart);
    if (fast <= 0 || !start || s.status == QLatin1String("setup") || s.startedAt <= 0) return std::nullopt;
    const auto minutes = static_cast<long long>(std::floor(sessionRunMs(s, log, nowMs) * fast / 60000.0));
    const int t = static_cast<int>(((*start + minutes) % 1440 + 1440) % 1440);
    return QStringLiteral("%1:%2").arg(t / 60, 2, 10, QLatin1Char('0')).arg(t % 60, 2, 10, QLatin1Char('0'));
}

QString fastClockText(const OpsSession& s, const std::vector<LogEntry>& log, double nowMs) {
    if (s.status != QLatin1String("running") && s.status != QLatin1String("paused")) return {};
    const auto t = fastClockAt(s, log, nowMs);
    if (!t) return {};
    return s.status == QLatin1String("paused") ? Words::tr("Fast clock %1 (×%2) · paused").arg(*t, QString::number(s.clockFast))
                                               : Words::tr("Fast clock %1 (×%2)").arg(*t, QString::number(s.clockFast));
}

}  // namespace bld::track::paper
