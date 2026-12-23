#pragma once

// The Live Ops panel (Live Ops design 6; the web's LiveOpsPanel.tsx): what
// each car does next. Cars: where each is and goes, its home, and Set aside.
// Waybills: each car's orders, by hand or made for every car at once. Jobs:
// one crew's work each, with its switch list, which follows every move. Cars
// that can't be routed are listed above, each with why. Session: operating
// sessions (Live Ops design 4; the web's OpsSessionTab.tsx): start one,
// give people roles, send jobs out, pause, end, the next session and past
// sessions with their log, which can be deleted. Every change goes out as a
// signal the main window turns into one undo step (but for sessions).

#include "../edit/OpsCommands.h"
#include "../edit/OpsSessionCommands.h"
#include "../track/OpsView.h"
#include "Paperwork.h"

#include <QDockWidget>
#include <QDateTime>
#include <QPointF>
#include <QString>

#include <functional>
#include <optional>

class QScrollArea;
class QVBoxLayout;

namespace bld::core { class Map; }
namespace bld::parts { class PartsLibrary; }

namespace bld::ui {

class LiveOpsPanel : public QDockWidget {
    Q_OBJECT
public:
    enum class Tab { Session, Cars, Waybills, Jobs };

    // Who you are, for the Session tab: your id on the server (edit::kLocalUser
    // with none), the layout's, whether you own it, and whether you may set
    // sessions up (an owner or editor; a viewer only watches).
    struct SessionContext {
        QString userId = edit::kLocalUser;
        QString layoutId;
        bool owner = true;
        bool canEdit = true;
        bool live = false; // on a server: the crew are the people it's shared with
        bool operator==(const SessionContext&) const = default;
    };
    void setSessionContext(const SessionContext& c);
    const SessionContext& sessionContext() const { return ctx_; }
    // The people the layout is shared with (user id, name), to add to a crew.
    void setPeople(const QList<QPair<QString, QString>>& people);

    explicit LiveOpsPanel(parts::PartsLibrary& parts, QWidget* parent = nullptr);
    ~LiveOpsPanel() override;
    LiveOpsPanel(const LiveOpsPanel&) = delete;
    LiveOpsPanel& operator=(const LiveOpsPanel&) = delete;

    // The layout it is about (null: none). Call again after any change.
    void setMap(const core::Map* map);
    void setReadOnly(bool readOnly);
    void showTab(Tab tab);
    void openWaybill(const QString& id);
    void openJob(const QString& id);
    const track::OpsView& view() const { return view_; }
    const QString& openWaybillId() const { return waybill_; }
    const QString& openJobId() const { return job_; }
    // Asks before deleting (default: a Yes / No box).
    void setConfirm(std::function<bool(const QString& question)> f) { confirm_ = std::move(f); }
    // Draws waiting changes now (they are drawn once the event that made them is done).
    void drawNow();

    // What the controls do, callable directly.
    void addWaybill(const QString& car);
    void startMaking();
    void shuffle();
    void addMade();
    void delivered(const QString& car);
    void addJob();
    void removeOpen();
    // The Session tab's controls.
    void newSession();
    void startSession();
    void pauseSession();
    void askEnd();
    void endSession(bool carsBack);
    void sendJob(const QString& job, const QString& status);
    void addCrew(const QString& userId); // "guest": someone on this device
    void setCrew(int index, const track::CrewMember& member);
    void removeCrew(int index);
    void nextSession();
    void togglePast(const QString& id);
    void deletePast(const QString& id); // asks first
    // The session's fast clock (phase 5 spec 4): how many times as fast (0: off) and its start, "HH:MM".
    void setClock(int fast, const QString& start);

    // Print… (phase 5 spec 1): car cards, waybills and switch lists. The
    // dialog stays up to date while it is open (null: not open).
    void openPrint();
    class PrintPaperworkDialog* printDialog() const { return print_; }
    // Draws the track plan on a switch list (the main window's map).
    void setMapPainter(Paperwork::MapPainter f) { mapPainter_ = std::move(f); }
    // The layout's title, for the switch lists' footer.
    void setLayoutTitle(std::function<QString()> f) { layoutTitle_ = std::move(f); }
    // When the paperwork says it was printed (default: now).
    void setNow(std::function<QDateTime()> f) { now_ = std::move(f); }
    // What time the Session tab's fast clock takes as now, ms (default: the wall clock).
    void setClockNow(std::function<double()> f) { clockNow_ = std::move(f); later(); }

signals:
    void changed(const bld::edit::OpsChange& change, const QString& what);
    // A session step that puts cars back as well (End, put every car back): one undo step.
    void sessionStep(const bld::edit::OpsChange& change, const bld::track::CutChange& cars,
                     const QString& what);
    // Delete a past session, named `name`, with its log: no undo step.
    void sessionDeleted(const QString& id, const QString& name);
    // Something the Session tab couldn't do, and why (for the status line).
    void told(const QString& text);
    // The Session tab wants the people the layout is shared with (setPeople).
    void peopleWanted();
    // Delivered to a place off the layout: the car leaves the track, and the change is made, as one step.
    void carLeaves(const QString& car, const bld::edit::OpsChange& change, const QString& what);
    void showSpotRequested(QPointF studs);
    void openPlacesRequested();
    void openTrainsRequested();
    // The paperwork was saved as a PDF (for the status line).
    void paperworkSaved(const QString& path);
    void paperworkPrinted(int pages);

protected:
    void showEvent(QShowEvent* e) override;

private:
    void later();
    void drawSoon(int ms);
    void rebuild();
    void build(QVBoxLayout* v);
    void buildCant(QVBoxLayout* v);
    void buildCars(QVBoxLayout* v);
    void buildWaybills(QVBoxLayout* v);
    void buildMaking(QVBoxLayout* v);
    void buildWaybill(QVBoxLayout* v, const track::Waybill& w);
    void buildJobs(QVBoxLayout* v);
    void buildJob(QVBoxLayout* v, const track::Job& j);
    void buildSession(QVBoxLayout* v);
    void buildCrew(QVBoxLayout* v, const track::OpsSession& s, bool canEdit);
    void buildBoard(QVBoxLayout* v, const track::OpsSession& s, bool board);
    void buildPast(QVBoxLayout* v, bool canNext);
    // Why no session can start with a full log, and the way out.
    QWidget* logFullNote(const QString& status, QWidget* parent);
    void buildClock(QVBoxLayout* col, QWidget* head, const track::OpsSession& s, bool canEdit);
    Paperwork::Source paperSource() const;
    QString logLine(const track::OpsSession& s, const track::LogEntry& e) const;
    std::optional<track::OpsSession> currentSession() const;
    void change(const edit::OpsChange& c, const QString& what);
    // Whether a car's next place is off the layout, so that delivering it takes it off the track.
    bool leavesLayout(const QString& car) const;
    // While a session runs: not a car that would leave the track outside your role's reach.
    bool mayDeliver(const QString& car) const;
    static QString anotherRoles();
    void editCar(const QString& car, const std::function<void(edit::CarOps&)>& f, const QString& what);

    parts::PartsLibrary& parts_;
    const core::Map* map_ = nullptr;
    track::OpsView view_;
    bool readOnly_ = false;
    bool waiting_ = false;
    bool making_ = false;
    quint32 seed_ = 0;
    Tab tab_ = Tab::Cars;
    SessionContext ctx_;
    edit::SessionState session_;
    QList<QPair<QString, QString>> people_;
    bool peopleAsked_ = false;
    QString ending_;  // the session "End the session" asks about
    QString openPast_;
    QString pastFirst_; // the session a full log kept from starting: the past ones show right under it
    bool sessionSeen_ = false; // the first layout with a running session opens on its tab
    QString waybill_;
    QString job_;
    QScrollArea* scroll_ = nullptr;
    std::function<bool(const QString&)> confirm_;
    class PrintPaperworkDialog* print_ = nullptr;
    Paperwork::MapPainter mapPainter_;
    std::function<QString()> layoutTitle_;
    std::function<QDateTime()> now_;
    std::function<double()> clockNow_;
};

}  // namespace bld::ui
