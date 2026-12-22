// Live Ops paperwork and the fast clock against the shared contract
// (fixtures/contracts/ops-paperwork.json): the web's
// packages/parts-catalog/src/track/paperwork.test.ts checks the same, so both
// apps print the same pages, with the same words in the same places, and
// show the same fast clock.

#include "track/Paperwork.h"

#include <gtest/gtest.h>

#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include <cmath>

using namespace bld::track;
using namespace bld::track::paper;

namespace {

QJsonObject contract() {
    static const QJsonObject d = [] {
        QFile f(QStringLiteral(BLD_SOURCE_DIR "/fixtures/contracts/ops-paperwork.json"));
        EXPECT_TRUE(f.open(QIODevice::ReadOnly));
        return QJsonDocument::fromJson(f.readAll()).object();
    }();
    return d;
}
QJsonValue at(const char* key) { return contract().value(QLatin1String(key)); }
std::string text(const QJsonValue& v) { return QJsonDocument(QJsonArray{ v }).toJson(QJsonDocument::Compact).toStdString(); }

// The same JSON, numbers to a millionth of a mm; where they differ, and how.
::testing::AssertionResult same(const QJsonValue& want, const QJsonValue& got, const QString& path = QStringLiteral("$")) {
    if (want.isDouble() && got.isDouble()) {
        if (std::abs(want.toDouble() - got.toDouble()) <= 1e-6) return ::testing::AssertionSuccess();
    } else if (want.isObject() && got.isObject()) {
        const QJsonObject a = want.toObject();
        const QJsonObject b = got.toObject();
        if (a.keys() != b.keys()) return ::testing::AssertionFailure() << path.toStdString() << ": keys " << text(QJsonArray::fromStringList(a.keys())) << " vs " << text(QJsonArray::fromStringList(b.keys()));
        for (const QString& k : a.keys())
            if (auto r = same(a.value(k), b.value(k), path + QLatin1Char('.') + k); !r) return r;
        return ::testing::AssertionSuccess();
    } else if (want.isArray() && got.isArray()) {
        const QJsonArray a = want.toArray();
        const QJsonArray b = got.toArray();
        if (a.size() != b.size()) return ::testing::AssertionFailure() << path.toStdString() << ": " << a.size() << " items vs " << b.size() << ": " << text(got).substr(0, 600);
        for (qsizetype i = 0; i < a.size(); ++i)
            if (auto r = same(a[i], b[i], path + QStringLiteral("[%1]").arg(i)); !r) return r;
        return ::testing::AssertionSuccess();
    } else if (want == got) return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure() << path.toStdString() << ": want " << text(want) << " got " << text(got);
}

QJsonArray strings(const QStringList& l) { return QJsonArray::fromStringList(l); }
QJsonObject json(const Box& b) { return { { "x", b.x }, { "y", b.y }, { "w", b.w }, { "h", b.h } }; }
QJsonObject json(const TextLine& l) { return { { "y", l.y }, { "h", l.h }, { "pt", l.pt } }; }
QJsonArray json(const std::vector<TextLine>& l) {
    QJsonArray out;
    for (const auto& x : l) out.append(json(x));
    return out;
}
QJsonObject json(const Columns& c) {
    return { { "action", c.action }, { "car", c.car }, { "label", c.label }, { "type", c.type }, { "load", c.load }, { "fromTo", c.fromTo } };
}
QJsonObject json(const GridPages& g) {
    QJsonArray pages;
    for (const auto& p : g.pages) {
        QJsonArray boxes;
        for (const auto& b : p) {
            QJsonObject o = json(static_cast<const Box&>(b));
            o.insert(QStringLiteral("item"), b.item);
            boxes.append(o);
        }
        pages.append(QJsonObject{ { "boxes", boxes } });
    }
    return { { "paper", QJsonObject{ { "width", g.paper.width }, { "height", g.paper.height } } }, { "pages", pages } };
}
QJsonObject json(const WaybillLayout& w) {
    QJsonArray legs;
    for (const auto& l : w.legs) {
        QJsonObject o = json(static_cast<const Box&>(l));
        o.insert(QStringLiteral("head"), json(l.head));
        o.insert(QStringLiteral("lines"), json(l.lines));
        legs.append(o);
    }
    return { { "title", json(w.title) }, { "sub", json(w.sub) }, { "legs", legs } };
}
QJsonArray json(const std::vector<CarCard>& cards) {
    QJsonArray out;
    for (const auto& c : cards) out.append(QJsonObject{ { "car", c.car }, { "title", c.title }, { "lines", strings(c.lines) } });
    return out;
}
QJsonArray json(const std::vector<WaybillCard>& cards) {
    QJsonArray out;
    for (const auto& c : cards) {
        QJsonArray legs;
        for (const auto& l : c.legs) legs.append(QJsonObject{ { "n", l.n }, { "used", l.used }, { "now", l.now }, { "head", l.head }, { "lines", strings(l.lines) } });
        out.append(QJsonObject{ { "waybill", c.waybill }, { "title", c.title }, { "sub", strings(c.sub) }, { "legs", legs } });
    }
    return out;
}
QJsonArray json(const std::vector<SwitchList>& lists) {
    QJsonArray out;
    for (const auto& l : lists) {
        QJsonArray stops;
        for (const auto& s : l.stops) {
            QJsonArray rows;
            for (const auto& r : s.rows)
                rows.append(QJsonObject{ { "kind", r.kind }, { "car", r.car }, { "action", r.action }, { "short", r.shortId }, { "label", r.label }, { "type", r.type }, { "load", r.load }, { "from", r.from }, { "to", r.to } });
            stops.append(QJsonObject{ { "index", s.index }, { "place", s.place }, { "title", s.title }, { "rows", rows }, { "empty", s.empty } });
        }
        QJsonArray trainRows;
        for (const auto& r : l.trainRows) trainRows.append(QJsonObject{ { "stock", r.stock }, { "short", r.shortId }, { "label", r.label }, { "type", r.type }, { "load", r.load } });
        out.append(QJsonObject{ { "job", l.job },
                                { "title", l.title },
                                { "meta", strings(l.meta) },
                                { "stops", stops },
                                { "train", QJsonObject{ { "title", l.trainTitle }, { "rows", trainRows }, { "empty", l.trainEmpty } } },
                                { "places", strings(l.places) } });
    }
    return out;
}
QJsonArray json(const std::vector<ListPage>& pages) {
    QJsonArray out;
    for (const auto& p : pages) {
        QJsonArray lines;
        for (const auto& l : p.lines) {
            QJsonObject o{ { "kind", l.kind }, { "y", l.y }, { "h", l.h }, { "pt", l.pt } };
            if (l.stop) o.insert(QStringLiteral("stop"), *l.stop);
            if (l.row) o.insert(QStringLiteral("row"), *l.row);
            if (l.continued) o.insert(QStringLiteral("continued"), true);
            if (l.meta) o.insert(QStringLiteral("meta"), *l.meta);
            lines.append(o);
        }
        out.append(QJsonObject{ { "job", p.job }, { "page", p.page }, { "of", p.of }, { "lines", lines }, { "footer", json(p.footer) } });
    }
    return out;
}
Box box(const QJsonValue& v) {
    const QJsonObject o = v.toObject();
    return { o.value(QLatin1String("x")).toDouble(), o.value(QLatin1String("y")).toDouble(), o.value(QLatin1String("w")).toDouble(), o.value(QLatin1String("h")).toDouble() };
}
QStringList stringList(const QJsonValue& v) {
    QStringList out;
    for (const auto& x : v.toArray()) out << x.toString();
    return out;
}

Input input() {
    const QJsonObject in = at("input").toObject();
    Input out;
    for (const auto& v : in.value(QLatin1String("places")).toArray()) {
        const QJsonObject o = v.toObject();
        PaperPlace p{ o.value(QLatin1String("id")).toString(), o.value(QLatin1String("name")).toString(), {} };
        for (const auto& s : o.value(QLatin1String("spots")).toArray()) p.spots.emplace_back(s.toObject().value(QLatin1String("id")).toString(), s.toObject().value(QLatin1String("name")).toString());
        out.places.push_back(p);
    }
    for (const auto& v : in.value(QLatin1String("cars")).toArray()) {
        const QJsonObject o = v.toObject();
        PaperCar c;
        c.id = o.value(QLatin1String("id")).toString();
        c.label = o.value(QLatin1String("label")).toString();
        c.type = o.value(QLatin1String("type")).toString();
        c.owner = o.value(QLatin1String("owner")).toString();
        c.tags = stringList(o.value(QLatin1String("tags")));
        c.home = o.value(QLatin1String("home")).toString();
        c.load = o.value(QLatin1String("load")).toString();
        c.waybill = o.value(QLatin1String("waybill")).toString();
        if (o.value(QLatin1String("at")).isObject()) {
            const QJsonObject a = o.value(QLatin1String("at")).toObject();
            c.at = SpotRef{ a.value(QLatin1String("place")).toString(), a.value(QLatin1String("spot")).toString() };
        }
        c.engine = o.value(QLatin1String("engine")).toBool();
        out.cars.push_back(c);
    }
    for (const auto& v : in.value(QLatin1String("waybills")).toArray()) out.waybills.push_back(asWaybill(v.toObject()));
    for (const auto& v : in.value(QLatin1String("jobs")).toArray()) out.jobs.push_back(asJob(v.toObject()));
    for (const auto& v : in.value(QLatin1String("trains")).toArray()) {
        const QJsonObject o = v.toObject();
        out.trains.push_back({ o.value(QLatin1String("id")).toString(), o.value(QLatin1String("name")).toString(), stringList(o.value(QLatin1String("units"))) });
    }
    const QJsonObject routing = in.value(QLatin1String("routing")).toObject();
    const QJsonObject cars = routing.value(QLatin1String("cars")).toObject();
    for (auto it = cars.begin(); it != cars.end(); ++it) {
        const QJsonObject r = it.value().toObject();
        out.routed.insert(it.key(), { r.value(QLatin1String("job")).toString(), r.value(QLatin1String("pickUp")).toInt(), r.value(QLatin1String("setOut")).toInt(),
                                      r.value(QLatin1String("spot")).toString(), r.value(QLatin1String("jobs")).toInt() });
    }
    const QJsonObject lists = routing.value(QLatin1String("lists")).toObject();
    for (auto it = lists.begin(); it != lists.end(); ++it) {
        std::vector<ListStop> l;
        for (const auto& sv : it.value().toArray()) {
            const QJsonObject s = sv.toObject();
            ListStop st;
            st.place = s.value(QLatin1String("place")).toString();
            for (const auto& m : s.value(QLatin1String("setOut")).toArray()) st.setOut.push_back({ m.toObject().value(QLatin1String("car")).toString(), m.toObject().value(QLatin1String("spot")).toString() });
            for (const auto& m : s.value(QLatin1String("pickUp")).toArray()) st.pickUp.push_back({ m.toObject().value(QLatin1String("car")).toString(), m.toObject().value(QLatin1String("to")).toString() });
            l.push_back(st);
        }
        out.lists.insert(it.key(), l);
    }
    out.session = asSession(in.value(QLatin1String("session")).toObject());
    return out;
}

// A switch list of this shape (switchListPages counts lines; their words don't matter).
SwitchList shaped(const QJsonObject& s) {
    SwitchList l;
    l.job = QStringLiteral("long");
    l.title = QStringLiteral("A long job");
    for (int k = 0; k < s.value(QLatin1String("meta")).toInt(); ++k) l.meta << QString();
    int index = 0;
    for (const auto& n : s.value(QLatin1String("stops")).toArray()) {
        SwitchStop st;
        st.index = index++;
        st.rows.resize(static_cast<size_t>(n.toInt()));
        if (n.toInt() == 0) st.empty = QStringLiteral("Nothing to do here.");
        l.stops.push_back(st);
    }
    l.trainRows.resize(static_cast<size_t>(s.value(QLatin1String("train")).toInt()));
    for (int k = 0; k < s.value(QLatin1String("places")).toInt(); ++k) l.places << QStringLiteral("p%1").arg(k);
    return l;
}

}  // namespace

TEST(Paperwork, ThePageTableIsTheContracts) {
    const QJsonObject g = at("geometry").toObject();
    const QJsonObject papers = g.value(QLatin1String("papers")).toObject();
    for (const char* p : { "letter", "a4" }) {
        const PaperSize s = paperSize(QLatin1String(p));
        EXPECT_TRUE(same(papers.value(QLatin1String(p)), QJsonObject{ { "width", s.width }, { "height", s.height } }));
    }
    const QJsonObject want{ { "margin", kMargin },
                            { "pad", kPad },
                            { "legPad", kLegPad },
                            { "legGap", kLegGap },
                            { "carCards", QJsonObject{ { "cols", kCardCols }, { "rows", kCardRows } } },
                            { "waybills", QJsonObject{ { "cols", kWaybillCols }, { "rows", kWaybillRows } } },
                            { "lineHeight", kLineHeight },
                            { "blockGap", kBlockGap },
                            { "thumbHeight", kThumbHeight },
                            { "columns", json(kColumns) },
                            { "fonts", QJsonObject{ { "cardTitle", kFonts.cardTitle },
                                                    { "cardLine", kFonts.cardLine },
                                                    { "waybillTitle", kFonts.waybillTitle },
                                                    { "waybillSub", kFonts.waybillSub },
                                                    { "legHead", kFonts.legHead },
                                                    { "legLine", kFonts.legLine },
                                                    { "listTitle", kFonts.listTitle },
                                                    { "listMeta", kFonts.listMeta },
                                                    { "listStop", kFonts.listStop },
                                                    { "listRow", kFonts.listRow },
                                                    { "footer", kFonts.footer } } } };
    EXPECT_TRUE(same(g.value(QLatin1String("paperwork")), want));
    EXPECT_EQ(paperFor(QStringLiteral("ftin")), QStringLiteral("letter"));
    EXPECT_EQ(paperFor(QStringLiteral("m")), QStringLiteral("a4"));
    EXPECT_EQ(paperFor(QStringLiteral("studs")), QStringLiteral("a4"));
}

TEST(Paperwork, WhereThingsGoOnThePage) {
    for (const auto& v : at("grid").toArray()) {
        const QJsonObject c = v.toObject();
        EXPECT_TRUE(same(c.value(QLatin1String("expect")), json(gridPages(c.value(QLatin1String("kind")).toString(), c.value(QLatin1String("paper")).toString(),
                                                                        c.value(QLatin1String("count")).toInt()))))
            << c.value(QLatin1String("kind")).toString().toStdString() << " " << c.value(QLatin1String("count")).toInt();
    }
    const QJsonObject lines = at("carCardLines").toObject();
    EXPECT_TRUE(same(lines.value(QLatin1String("expect")), json(carCardLines(box(lines.value(QLatin1String("box"))), lines.value(QLatin1String("lines")).toInt()))));
    for (const auto& v : at("waybillLayout").toArray())
        EXPECT_TRUE(same(v.toObject().value(QLatin1String("expect")), json(waybillLayout(box(v.toObject().value(QLatin1String("box")))))));
    for (const auto& v : at("columns").toArray())
        EXPECT_TRUE(same(v.toObject().value(QLatin1String("expect")), json(switchListColumns(v.toObject().value(QLatin1String("paper")).toString()))));
    const auto per = [](const GridPages& g) {
        std::vector<size_t> n;
        for (const auto& p : g.pages) n.push_back(p.size());
        return n;
    };
    EXPECT_EQ(per(gridPages(QStringLiteral("carCards"), QStringLiteral("letter"), 9)), (std::vector<size_t>{ 8, 1 }));
    EXPECT_EQ(per(gridPages(QStringLiteral("waybills"), QStringLiteral("a4"), 5)), (std::vector<size_t>{ 4, 1 }));
}

TEST(Paperwork, ShortIdsNumberCarsNotEnginesAndWaybillsInIdOrder) {
    Input in = input();
    ShortIds ids = shortIds(in);
    EXPECT_EQ(ids.cars.keys(), (QStringList{ "c1", "c2", "c3", "c4" }));
    EXPECT_EQ(ids.cars.values(), (QStringList{ "C-1", "C-2", "C-3", "C-4" }));
    EXPECT_EQ(ids.waybills.values(), (QStringList{ "W-1", "W-2", "W-3", "W-4" }));
    std::reverse(in.cars.begin(), in.cars.end());
    EXPECT_EQ(shortIds(in).cars.value(QStringLiteral("c3")), QStringLiteral("C-3"));
}

TEST(Paperwork, WhatIsPrinted) {
    Input in = input();
    const QJsonObject want = at("expect").toObject();
    EXPECT_TRUE(same(want.value(QLatin1String("carCards")), json(carCards(in))));
    EXPECT_TRUE(same(want.value(QLatin1String("waybills")), json(waybillCards(in))));
    EXPECT_TRUE(same(want.value(QLatin1String("switchLists")), json(switchLists(in))));
    in.session.reset();
    EXPECT_TRUE(same(at("noSession"), json(switchLists(in))));
    const auto only = switchLists(input(), QStringList{ QStringLiteral("j2") });
    ASSERT_EQ(only.size(), 1u);
    EXPECT_EQ(only[0].job, QStringLiteral("j2"));
}

TEST(Paperwork, SwitchListPages) {
    for (const auto& v : at("pages").toArray()) {
        const QJsonObject c = v.toObject();
        const std::vector<SwitchList> lists =
            c.value(QLatin1String("from")).toString() == QLatin1String("input") ? switchLists(input()) : std::vector<SwitchList>{ shaped(c.value(QLatin1String("shape")).toObject()) };
        const auto pages = switchListPages(lists, c.value(QLatin1String("paper")).toString());
        EXPECT_TRUE(same(c.value(QLatin1String("expect")), json(pages))) << c.value(QLatin1String("name")).toString().toStdString();
        // Nothing runs into the footer.
        for (const auto& p : pages)
            for (const auto& l : p.lines) EXPECT_LE(l.y + l.h, p.footer.y + 1e-9);
    }
    for (const auto& v : at("stamp").toArray()) {
        const QJsonObject s = v.toObject();
        EXPECT_EQ(printedStamp(s.value(QLatin1String("year")).toInt(), s.value(QLatin1String("month")).toInt(), s.value(QLatin1String("day")).toInt(),
                               s.value(QLatin1String("hour")).toInt(), s.value(QLatin1String("minute")).toInt()),
                  s.value(QLatin1String("expect")).toString());
    }
    for (const auto& v : at("footer").toArray()) {
        const QJsonArray f = v.toArray();
        EXPECT_EQ(footerText(f[0].toString(), f[1].toString(), f[2].toInt(), f[3].toInt()), f[4].toString());
    }
}

TEST(Paperwork, TheFastClock) {
    for (const auto& v : at("clock").toArray()) {
        const QJsonObject c = v.toObject();
        const OpsSession s = asSession(c.value(QLatin1String("session")).toObject());
        std::vector<LogEntry> log;
        for (const auto& e : c.value(QLatin1String("log")).toArray()) log.push_back(asLogEntry(e.toObject()));
        const double now = c.value(QLatin1String("now")).toDouble();
        const auto t = fastClockAt(s, log, now);
        const QJsonObject got{ { "time", t ? QJsonValue(*t) : QJsonValue(QJsonValue::Null) }, { "text", fastClockText(s, log, now) }, { "ranMs", sessionRunMs(s, log, now) } };
        EXPECT_TRUE(same(c.value(QLatin1String("expect")), got)) << c.value(QLatin1String("name")).toString().toStdString();
    }
}
