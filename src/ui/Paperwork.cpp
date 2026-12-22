#include "Paperwork.h"

#include "TrainDialogs.h"

#include "../core/Map.h"
#include "../track/Cuts.h"
#include "../track/PlacesOnTrack.h"

#include <QFontMetricsF>
#include <QJsonArray>
#include <QPageLayout>
#include <QPageSize>
#include <QPainter>
#include <QPainterPath>
#include <QPdfWriter>
#include <QPrinter>
#include <QSaveFile>

#include <algorithm>
#include <cmath>
#include <limits>

namespace bld::ui {

namespace paper = track::paper;

namespace {

const QColor kInk(0, 0, 0);
const QColor kMuted(0x55, 0x55, 0x55);
const QColor kCut(0x77, 0x77, 0x77);
const QColor kFrame(0x99, 0x99, 0x99);
const QColor kMark(234, 88, 12, 217);  // the job's track on its map

QPageSize pageSizeOf(const QString& paperName) {
    return QPageSize(paperName == QLatin1String("letter") ? QPageSize::Letter : QPageSize::A4);
}

// Draws in mm on a page.
struct Pen {
    QPainter& p;
    double k;  // device pixels a mm
    QFont base;
    QRectF px(double x, double y, double w, double h) const { return { x * k, y * k, w * k, h * k }; }
    void text(double x, double w, const paper::TextLine& l, const QString& words, bool bold = false, const QColor& color = kInk) {
        QFont f = base;
        f.setPointSizeF(l.pt);
        f.setBold(bold);
        p.setFont(f);
        p.setPen(color);
        const QRectF r = px(x, l.y, w, l.h);
        const QFontMetricsF m(f, p.device());
        p.drawText(r, Qt::AlignLeft | Qt::AlignVCenter | Qt::TextSingleLine, m.elidedText(words, Qt::ElideRight, r.width()));
    }
    void line(double x0, double y0, double x1, double y1, const QColor& c, double widthMm, Qt::PenStyle style = Qt::SolidLine) {
        QPen pen(c, widthMm * k, style);
        pen.setCapStyle(Qt::FlatCap);
        p.setPen(pen);
        p.drawLine(QPointF(x0 * k, y0 * k), QPointF(x1 * k, y1 * k));
    }
    void frame(const paper::Box& b, const QColor& c, double widthMm, Qt::PenStyle style = Qt::SolidLine) {
        p.setPen(QPen(c, widthMm * k, style));
        p.setBrush(Qt::NoBrush);
        p.drawRect(px(b.x, b.y, b.w, b.h));
    }
    // A card's cut lines: right and bottom always, left and top on the page's first column and row.
    void cuts(const paper::Box& b) {
        const bool col = b.x <= paper::kMargin + 1e-6;
        const bool row = b.y <= paper::kMargin + 1e-6;
        line(b.x + b.w, b.y, b.x + b.w, b.y + b.h, kCut, 0.3, Qt::DashLine);
        line(b.x, b.y + b.h, b.x + b.w, b.y + b.h, kCut, 0.3, Qt::DashLine);
        if (col) line(b.x, b.y, b.x, b.y + b.h, kCut, 0.3, Qt::DashLine);
        if (row) line(b.x, b.y, b.x + b.w, b.y, kCut, 0.3, Qt::DashLine);
    }
};

}  // namespace

Paperwork::Source Paperwork::source(const core::Map& map, const track::OpsView& view, const track::TrackNetwork& net,
                                    const std::vector<track::TrackRun>& runs, const std::optional<track::OpsSession>& session) {
    Source s;
    paper::Input& in = s.input;
    for (const auto& st : map.sidecar.rollingStock) {
        paper::PaperCar c;
        c.id = st.id;
        c.label = stockLabel(st);
        c.type = st.type;
        c.owner = st.extras.value(QLatin1String("owner")).toString();
        for (const auto& t : st.extras.value(QLatin1String("tags")).toArray())
            if (t.isString()) c.tags << t.toString();
        c.home = st.opsHome.value_or(QString());
        c.load = st.opsLoad;
        c.waybill = st.opsWaybill.value_or(QString());
        if (const auto at = view.at.constFind(st.id); at != view.at.constEnd()) c.at = *at;
        c.engine = track::isEngine(st);
        in.cars.push_back(std::move(c));
    }
    for (const auto& w : view.waybills) in.waybills.push_back(w);
    for (const auto& p : view.places) {
        paper::PaperPlace pp{ p.id, p.name, {} };
        Lines lines;
        for (const auto& sv : p.place.value(QLatin1String("spots")).toArray()) {
            const QJsonObject spot = sv.toObject();
            pp.spots.emplace_back(spot.value(QLatin1String("id")).toString(), spot.value(QLatin1String("name")).toString());
            if (const auto now = track::spotNow(&net, runs, spot); now.at && !now.at->line.empty()) lines.push_back(now.at->line);
        }
        in.places.push_back(std::move(pp));
        if (!lines.empty()) s.lines.insert(p.id, lines);
    }
    in.jobs = view.jobs;
    for (const auto& t : view.trains) {
        paper::PaperTrain pt{ t.id, t.name, {} };
        for (const auto& u : t.units) pt.units << u.stock;
        in.trains.push_back(std::move(pt));
    }
    for (auto it = view.routing.cars.constBegin(); it != view.routing.cars.constEnd(); ++it)
        in.routed.insert(it.key(), { it->job, it->pickUp, it->setOut, it->spot, it->jobs });
    for (const auto& [job, list] : view.routing.lists) in.lists.insert(job, list);
    in.session = session;
    return s;
}

int Paperwork::count(Kind kind, const Source& s) {
    switch (kind) {
    case Kind::CarCards:
        return static_cast<int>(paper::carCards(s.input).size());
    case Kind::Waybills:
        return static_cast<int>(paper::waybillCards(s.input).size());
    case Kind::SwitchLists:
        return static_cast<int>(paper::switchLists(s.input).size());
    }
    return 0;
}

int Paperwork::pageCount(Kind kind, const Source& s, const QString& paperName) {
    switch (kind) {
    case Kind::CarCards:
        return static_cast<int>(paper::gridPages(QStringLiteral("carCards"), paperName, count(kind, s)).pages.size());
    case Kind::Waybills:
        return static_cast<int>(paper::gridPages(QStringLiteral("waybills"), paperName, count(kind, s)).pages.size());
    case Kind::SwitchLists:
        return static_cast<int>(paper::switchListPages(paper::switchLists(s.input), paperName).size());
    }
    return 0;
}

std::optional<QRectF> Paperwork::thumbRegion(const Lines& lines, double boxW, double boxH) {
    double x0 = std::numeric_limits<double>::infinity();
    double y0 = x0;
    double x1 = -x0;
    double y1 = -x0;
    for (const auto& l : lines)
        for (const QPointF& p : l) {
            x0 = std::min(x0, p.x());
            y0 = std::min(y0, p.y());
            x1 = std::max(x1, p.x());
            y1 = std::max(y1, p.y());
        }
    if (!std::isfinite(x0) || boxW <= 0 || boxH <= 0) return std::nullopt;
    constexpr double kAround = 32;
    double w = x1 - x0 + 2 * kAround;
    double h = y1 - y0 + 2 * kAround;
    const double want = boxW / boxH;
    if (w / h < want) w = h * want;
    else h = w / want;
    return QRectF((x0 + x1) / 2 - w / 2, (y0 + y1) / 2 - h / 2, w, h);
}

void Paperwork::paint(QPainter& p, QPagedPaintDevice& device, Kind kind, const QString& paperName, const Source& s, const MapPainter& map) {
    const double k = device.logicalDpiX() / 25.4;
    Pen pen{ p, k, p.font() };
    bool first = true;
    const auto next = [&] {
        if (!first) device.newPage();
        first = false;
    };
    if (kind == Kind::CarCards) {
        const auto cards = paper::carCards(s.input);
        for (const auto& page : paper::gridPages(QStringLiteral("carCards"), paperName, static_cast<int>(cards.size())).pages) {
            next();
            for (const auto& b : page) {
                const auto& c = cards[static_cast<size_t>(b.item)];
                pen.cuts(b);
                const auto lines = paper::carCardLines(b, static_cast<int>(c.lines.size()));
                const double w = b.w - 2 * paper::kPad;
                pen.text(b.x + paper::kPad, w, lines[0], c.title, true);
                for (qsizetype n = 0; n < c.lines.size(); ++n) pen.text(b.x + paper::kPad, w, lines[static_cast<size_t>(n + 1)], c.lines[n], n == 0);
            }
        }
        return;
    }
    if (kind == Kind::Waybills) {
        const auto cards = paper::waybillCards(s.input);
        for (const auto& page : paper::gridPages(QStringLiteral("waybills"), paperName, static_cast<int>(cards.size())).pages) {
            next();
            for (const auto& b : page) {
                const auto& c = cards[static_cast<size_t>(b.item)];
                pen.cuts(b);
                const auto lay = paper::waybillLayout(b);
                const double w = b.w - 2 * paper::kPad;
                pen.text(b.x + paper::kPad, w, lay.title, c.title, true);
                for (qsizetype n = 0; n < c.sub.size() && n < static_cast<qsizetype>(lay.sub.size()); ++n)
                    pen.text(b.x + paper::kPad, w, lay.sub[static_cast<size_t>(n)], c.sub[n], false, n == 0 ? kInk : kMuted);
                for (size_t n = 0; n < c.legs.size() && n < lay.legs.size(); ++n) {
                    const auto& l = c.legs[n];
                    const auto& at = lay.legs[n];
                    if (l.now) pen.frame(at, kInk, 0.9);
                    else pen.frame(at, kFrame, 0.3, l.used ? Qt::SolidLine : Qt::DotLine);
                    const double lw = at.w - 2 * paper::kLegPad;
                    pen.text(at.x + paper::kLegPad, lw, at.head, l.head, true);
                    for (qsizetype j = 0; j < l.lines.size() && j < static_cast<qsizetype>(at.lines.size()); ++j)
                        pen.text(at.x + paper::kLegPad, lw, at.lines[static_cast<size_t>(j)], l.lines[j]);
                }
            }
        }
        return;
    }
    const auto lists = paper::switchLists(s.input);
    QMap<QString, const paper::SwitchList*> byJob;
    for (const auto& l : lists) byJob.insert(l.job, &l);
    const double m = paper::kMargin;
    const double inner = paper::paperSize(paperName).width - 2 * m;
    const paper::Columns col = paper::switchListColumns(paperName);
    const QString stamp = paper::printedStamp(s.printed.date().year(), s.printed.date().month(), s.printed.date().day(), s.printed.time().hour(),
                                              s.printed.time().minute());
    const auto span = [&](double from, double to, const paper::TextLine& l, const QString& words, bool bold = false) { pen.text(from, to - from - 1, l, words, bold); };
    for (const auto& page : paper::switchListPages(lists, paperName)) {
        next();
        const paper::SwitchList& list = *byJob.value(page.job);
        for (const auto& l : page.lines) {
            const paper::TextLine tl{ l.y, l.h, l.pt };
            if (l.kind == QLatin1String("title")) pen.text(m, inner, tl, l.continued ? tr("%1 (continued)").arg(list.title) : list.title, true);
            else if (l.kind == QLatin1String("meta")) pen.text(m, inner, tl, list.meta.value(l.meta.value_or(0)), false, kMuted);
            else if (l.kind == QLatin1String("stop")) {
                for (const auto& st : list.stops)
                    if (st.index == l.stop.value_or(-1)) pen.text(m, inner, tl, st.title, true);
            } else if (l.kind == QLatin1String("row")) {
                const paper::SwitchStop* st = nullptr;
                for (const auto& x : list.stops)
                    if (x.index == l.stop.value_or(-1)) st = &x;
                if (!st) continue;
                if (l.row.value_or(0) < 0) {
                    pen.text(col.car, inner, tl, st->empty, false, kMuted);
                    continue;
                }
                const auto& r = st->rows[static_cast<size_t>(l.row.value_or(0))];
                span(col.action, col.car, tl, r.action);
                span(col.car, col.label, tl, r.shortId, true);
                span(col.label, col.type, tl, r.label);
                span(col.type, col.load, tl, r.type);
                span(col.load, col.fromTo, tl, r.load);
                pen.text(col.fromTo, m + inner - col.fromTo, tl, tr("%1 → %2").arg(r.from, r.to));
            } else if (l.kind == QLatin1String("trainHead")) pen.text(m, inner, tl, list.trainTitle, true);
            else if (l.kind == QLatin1String("train")) {
                if (l.row.value_or(0) < 0) {
                    pen.text(col.car, inner, tl, list.trainEmpty, false, kMuted);
                    continue;
                }
                const auto& r = list.trainRows[static_cast<size_t>(l.row.value_or(0))];
                span(col.action, col.car, tl, QStringLiteral("%1.").arg(l.row.value_or(0) + 1));
                span(col.car, col.label, tl, r.shortId, true);
                span(col.label, col.type, tl, r.label);
                span(col.type, col.load, tl, r.type);
                span(col.load, col.fromTo, tl, r.load);
            } else if (l.kind == QLatin1String("thumb")) {
                Lines lines;
                for (const QString& place : list.places)
                    for (const auto& line : s.lines.value(place)) lines.push_back(line);
                const auto region = thumbRegion(lines, inner, l.h);
                if (!region || !map) {
                    pen.text(m, inner, { l.y, paper::lineMm(9), 9 }, tr("No map: the places it stops at aren’t on the track."), false, kMuted);
                    continue;
                }
                const QRectF target = pen.px(m, l.y, inner, l.h);
                p.save();
                p.setClipRect(target);
                map(p, target, *region);
                // The job's track, drawn over in orange.
                const double scale = target.width() / region->width();
                QPen mark(kMark, std::max(1.2 * k, target.width() / 120));
                mark.setCapStyle(Qt::RoundCap);
                mark.setJoinStyle(Qt::RoundJoin);
                p.setPen(mark);
                p.setBrush(Qt::NoBrush);
                for (const auto& line : lines) {
                    QPainterPath path;
                    for (size_t i = 0; i < line.size(); ++i) {
                        const QPointF at = target.topLeft() + (line[i] - region->topLeft()) * scale;
                        if (i == 0) path.moveTo(at);
                        else path.lineTo(at);
                    }
                    if (line.size() == 1) path.lineTo(path.currentPosition() + QPointF(0.1, 0));
                    p.drawPath(path);
                }
                p.restore();
                pen.frame({ m, l.y, inner, l.h }, kFrame, 0.3);
            }
        }
        pen.text(m, inner, page.footer, paper::footerText(stamp, s.title, page.page, page.of), false, kMuted);
    }
}

bool Paperwork::savePdf(const QString& path, Kind kind, const QString& paperName, const Source& s, const MapPainter& map, QString* why) {
    const auto refused = [why] {
        if (why) *why = tr("The PDF couldn’t be written there. Pick another folder.");
        return false;
    };
    // Whole or not at all: a full disk is said, and the PDF that was there stays.
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) return refused();
    QPdfWriter pdf(&file);
    pdf.setCreator(QCoreApplication::applicationName());
    pdf.setResolution(300);
    pdf.setPageLayout(QPageLayout(pageSizeOf(paperName), QPageLayout::Portrait, QMarginsF(0, 0, 0, 0), QPageLayout::Millimeter));
    QPainter p;
    if (!p.begin(&pdf)) return refused();
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    paint(p, pdf, kind, paperName, s, map);
    return (p.end() && file.commit()) || refused();
}

void Paperwork::setUpPrinter(QPrinter& printer, const QString& paperName) {
    // (Full page is part of the layout on Windows, so it is set in the layout
    // and again after it, not before: a layout set later would turn it off.)
    QPageLayout layout(pageSizeOf(paperName), QPageLayout::Portrait, QMarginsF(0, 0, 0, 0), QPageLayout::Millimeter);
    layout.setMode(QPageLayout::FullPageMode);
    printer.setPageLayout(layout);
    printer.setFullPage(true);
}

bool Paperwork::print(QPrinter& printer, Kind kind, const QString& paperName, const Source& s, const MapPainter& map) {
    printer.setFullPage(true);
    QPainter p;
    if (!p.begin(&printer)) return false;
    p.setRenderHint(QPainter::Antialiasing);
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    paint(p, printer, kind, paperName, s, map);
    return p.end();
}

}  // namespace bld::ui
