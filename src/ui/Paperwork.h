#pragma once

// Live Ops paperwork on the desktop (phase 5): car cards, waybills and switch
// lists, their words and places on the page from the shared builders
// (track/Paperwork.h; the web's apps/web/src/editor/paperwork.ts draws the
// same as HTML), painted with QPainter to a PDF (QPdfWriter) or a printer
// (QPrinter), the same pages either way.

#include "../track/OpsView.h"
#include "../track/Paperwork.h"

#include <QCoreApplication>
#include <QDateTime>
#include <QPointF>
#include <QRectF>
#include <QString>

#include <functional>
#include <optional>
#include <vector>

class QPainter;
class QPagedPaintDevice;
class QPrinter;

namespace bld::core { class Map; }

namespace bld::ui {

class Paperwork {
    Q_DECLARE_TR_FUNCTIONS(bld::ui::Paperwork)
public:
    enum class Kind { CarCards, Waybills, SwitchLists };

    // The stretches of track a switch list's map marks (its places' spots), studs.
    using Lines = std::vector<std::vector<QPointF>>;

    // What a printout is made from.
    struct Source {
        track::paper::Input input;
        QString title;  // the layout's
        QDateTime printed;
        QMap<QString, Lines> lines;  // place id -> its spots on the track
    };
    // `session`: the one running, else the one being set up or paused.
    static Source source(const core::Map& map, const track::OpsView& view, const track::TrackNetwork& net,
                         const std::vector<track::TrackRun>& runs, const std::optional<track::OpsSession>& session);

    // How many there are to print, and on how many pages (paper: letter or a4).
    static int count(Kind kind, const Source& s);
    static int pageCount(Kind kind, const Source& s, const QString& paper);

    // The studs a switch list's map shows: its spots, a little round them, at the shape of `box`; none when none is on the track.
    static std::optional<QRectF> thumbRegion(const Lines& lines, double boxW, double boxH);
    // Draws the layout's map of `region` (studs) into `target` (device pixels); may draw nothing.
    using MapPainter = std::function<void(QPainter& p, const QRectF& target, const QRectF& region)>;

    // The pages on `device` (already set to the paper, with no margins).
    static void paint(QPainter& p, QPagedPaintDevice& device, Kind kind, const QString& paper, const Source& s, const MapPainter& map);
    // A PDF of the pages; false (with why) when it can't be written.
    static bool savePdf(const QString& path, Kind kind, const QString& paper, const Source& s, const MapPainter& map, QString* why = nullptr);
    // The printer set to the paper, full page (call before its print dialog).
    static void setUpPrinter(QPrinter& printer, const QString& paper);
    static bool print(QPrinter& printer, Kind kind, const QString& paper, const Source& s, const MapPainter& map);
};

}  // namespace bld::ui
