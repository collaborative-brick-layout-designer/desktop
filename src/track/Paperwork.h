#pragma once

// Live Ops paperwork and the fast clock (Live Ops design 5, phase 5): what is
// printed on each car card, waybill and switch list, where it goes on the
// page (in mm, the same table in both apps), the short ids people find cars
// and waybills by ("C-3", "W-2"), and the fast clock's time.
//
// Both apps print the same pages with the same words in the same order: the
// web as HTML for the browser's print box, the desktop as a PDF (QPdfWriter,
// ui/Paperwork.h). Worked out from the records alone; nothing is stored. The
// words are English here (as the contract has them) and translated where
// they are made, in the "Paperwork" context.
//
// The web's packages/parts-catalog/src/track/paperwork.ts is the twin; both
// check fixtures/contracts/ops-paperwork.json.

#include "Ops.h"
#include "OpsSession.h"

#include <QMap>
#include <QString>
#include <QStringList>

#include <array>
#include <optional>
#include <vector>

namespace bld::track::paper {

// ---- the page

struct PaperSize {
    double width = 0;  // mm
    double height = 0;
};
// "letter" or "a4" (anything else: A4).
PaperSize paperSize(const QString& paper);
// Letter for an account in feet and inches ("ftin"), A4 otherwise.
QString paperFor(const QString& lengthUnit);

// Every size the pages are drawn from: mm, and type sizes in pt.
inline constexpr double kMargin = 10;   // round the page, each side
inline constexpr double kPad = 4;       // inside a card or waybill, each side
inline constexpr double kLegPad = 2;    // inside a waybill's leg panel, each side
inline constexpr double kLegGap = 2;    // between a waybill's leg panels
inline constexpr int kCardCols = 2, kCardRows = 4;
inline constexpr int kWaybillCols = 2, kWaybillRows = 2;
inline constexpr double kLineHeight = 1.25;  // a line is its type's size times this
inline constexpr double kBlockGap = 2;       // above a switch list's stop, its train's cars and its map
inline constexpr double kThumbHeight = 60;   // the switch list's map
// Where each switch-list column starts, as parts of the page's width inside the margins.
struct Columns {
    double action, car, label, type, load, fromTo;
};
inline constexpr Columns kColumns{ 0, 0.12, 0.22, 0.5, 0.64, 0.75 };
struct Fonts {
    double cardTitle, cardLine, waybillTitle, waybillSub, legHead, legLine, listTitle, listMeta, listStop, listRow, footer;
};
inline constexpr Fonts kFonts{ 18, 11, 18, 10, 9, 10, 16, 10, 12, 9.5, 8 };
// Lines a leg panel has room for, under its head.
inline constexpr int kLegLines = 5;
inline constexpr QChar kDash{ 0x2014 };

// Millimetres to a thousandth (both apps round the same).
double r3(double v);
// A line's height (mm) in type of `pt` points.
double lineMm(double pt);

struct Box {
    double x = 0, y = 0, w = 0, h = 0;
};
struct GridBox : Box {
    int item = 0;  // the card's place in the list
};
struct GridPages {
    PaperSize paper;
    std::vector<std::vector<GridBox>> pages;
};
// Car cards (8 to a page; kind "carCards") or waybills (4 to a page; "waybills"): where each goes. The cut lines are the boxes' edges.
GridPages gridPages(const QString& kind, const QString& paper, int count);

struct TextLine {
    double y = 0, h = 0, pt = 0;
};
// A car card's lines in its box: the title, then `lines` lines.
std::vector<TextLine> carCardLines(const Box& box, int lines);

struct LegPanel : Box {
    TextLine head;
    std::vector<TextLine> lines;
};
struct WaybillLayout {
    TextLine title;
    std::vector<TextLine> sub;    // two lines under the title (the car, and where it starts)
    std::vector<LegPanel> legs;   // the four leg panels, 1 to 4: left to right, then top to bottom
};
WaybillLayout waybillLayout(const Box& box);

// ---- the short ids

struct ShortIds {
    QMap<QString, QString> cars;      // id -> "C-<n>"
    QMap<QString, QString> waybills;  // id -> "W-<n>"
};

// ---- what is printed

struct PaperCar {
    QString id;
    QString label;  // its reporting mark and number, as the app shows it
    QString type, owner;
    QStringList tags;
    QString home;     // its home place's id, or empty
    QString load;     // loaded, empty or empty text
    QString waybill;  // the waybill it says it holds (its opsWaybill), or empty
    std::optional<SpotRef> at;
    bool engine = false;
};
struct PaperPlace {
    QString id;
    QString name;  // the name that tells it apart, as the app shows it
    std::vector<std::pair<QString, QString>> spots;  // id, name
};
struct PaperTrain {
    QString id, name;
    QStringList units;  // its stock, front first
};
struct PaperRouted {
    QString job;
    int pickUp = -1, setOut = 0;
    QString spot;
    int jobs = 1;
};
struct Input {
    std::vector<PaperCar> cars;  // every piece of rolling stock (engines marked)
    std::vector<Waybill> waybills;
    std::vector<PaperPlace> places;
    std::vector<Job> jobs;
    std::vector<PaperTrain> trains;
    QMap<QString, PaperRouted> routed;               // routeCars's answer: each car's next move
    QMap<QString, std::vector<ListStop>> lists;      // and each job's switch list
    std::optional<OpsSession> session;  // the one running, else the one being set up or paused
};

// "C-<n>" for each car (not engines) and "W-<n>" for each waybill: 1-based, in id order.
ShortIds shortIds(const Input& input);

struct CarCard {
    QString car, title;
    QStringList lines;  // its C-id, type, owner, tags (if any), home, and its pocket
};
// A card for each car (not engines), in C-id order.
std::vector<CarCard> carCards(const Input& input);

struct WaybillLegCard {
    int n = 0;
    bool used = false;
    bool now = false;  // the leg the car is on
    QString head;
    QStringList lines;
};
struct WaybillCard {
    QString waybill, title;
    QStringList sub;  // the car it rides with, and where it starts (when it says)
    std::vector<WaybillLegCard> legs;
};
// A card for each waybill, in W-id order: the classic four legs.
std::vector<WaybillCard> waybillCards(const Input& input);

struct SwitchRow {
    QString kind;  // setOut, pickUp
    QString car, action, shortId, label, type, load, from, to;
};
struct SwitchStop {
    int index = 0;  // among the job's stops
    QString place, title;
    std::vector<SwitchRow> rows;
    QString empty;  // said when it has no rows (empty when it has)
};
struct TrainRow {
    QString stock, shortId, label, type, load;
};
struct SwitchList {
    QString job, title;
    QStringList meta;  // the session and its clock, and the crew by role (none without a session)
    std::vector<SwitchStop> stops;
    QString trainTitle;
    std::vector<TrainRow> trainRows;
    QString trainEmpty;
    QStringList places;  // the places it stops at (for its map), each once, in stop order
};
// Each job's switch list, in job order (only `only`'s, when given).
std::vector<SwitchList> switchLists(const Input& input, const std::optional<QStringList>& only = std::nullopt);

// ---- switch-list pages

struct ListLine {
    QString kind;  // title, meta, stop, row, trainHead, train, thumb
    double y = 0, h = 0, pt = 0;
    std::optional<int> stop;  // a stop's index (stop, row)
    std::optional<int> row;   // a row's index in it (-1: its "nothing to do" line), or a train row's
    bool continued = false;   // a title on a page after the first
    std::optional<int> meta;  // a meta line's index
};
struct ListPage {
    QString job;
    int page = 1, of = 1;  // 1-based, and how many the job's list has
    std::vector<ListLine> lines;
    TextLine footer;
};
// Where the switch-list columns start (mm from the page's left).
Columns switchListColumns(const QString& paper);
// Each switch list on as many pages as it needs: its title and meta, each stop
// with its rows, the cars in train order, and the map (when it has places). A
// stop's or the train's heading never ends a page; a page after the first
// starts with the title again ("continued").
std::vector<ListPage> switchListPages(const std::vector<SwitchList>& lists, const QString& paper);
// "Printed 2026-12-21 19:42 · Club layout · page 1 of 2".
QString footerText(const QString& printed, const QString& title, int page, int of);
// "2026-12-21 19:42".
QString printedStamp(int year, int month, int day, int hour, int minute);

// ---- the fast clock

// "HH:MM" as minutes after midnight, or none when it isn't a time.
std::optional<int> parseClock(const QString& text);
// How long (ms) a session has run, up to `nowMs`: from its start, less the
// time it was paused (from its log's status entries).
double sessionRunMs(const OpsSession& session, const std::vector<LogEntry>& log, double nowMs);
// The fast clock's time ("HH:MM") at `nowMs`, or none: no fast clock, no start time, or not started.
std::optional<QString> fastClockAt(const OpsSession& session, const std::vector<LogEntry>& log, double nowMs);
// "Fast clock 07:42 (×4)", with " · paused" when it is; empty when there's
// none to show (no clock, or not running or paused). Translated.
QString fastClockText(const OpsSession& session, const std::vector<LogEntry>& log, double nowMs);

}  // namespace bld::track::paper
