// The Live Ops panel in the main window (Live Ops design 6): its changes as
// undo steps, and the ways there.

#include "MainWindow.h"

#include "LiveLayout.h"
#include "LiveOpsPanel.h"
#include "MapView.h"
#include "TrainsPanel.h"

#include "../core/Ids.h"
#include "../core/Map.h"
#include "../edit/CutCommands.h"
#include "../edit/OpsCommands.h"
#include "../edit/OpsSessionCommands.h"
#include "../sync/ServerApi.h"
#include "NoticeArea.h"
#include "OpsText.h"
#include "StatusMessages.h"

#include "../rendering/SceneBuilder.h"
#include "../saveload/OpsStep.h"
#include "../track/Paperwork.h"

#include <QDateTime>
#include <QGraphicsScene>
#include <QLabel>
#include <QPainter>
#include <QStatusBar>
#include <QTimer>

#include <QUndoStack>

#include <algorithm>
#include <iterator>

namespace bld::ui {

void MainWindow::setupOps() {
    opsPanel_ = new LiveOpsPanel(parts_, this);
    addDockWidget(Qt::RightDockWidgetArea, opsPanel_);
    opsPanel_->hide();  // Panels > Live Ops, a car's menu, or the tour, shows it
    // A switch list's map: the part of the layout round the job's places, as File > Export as PDF draws it.
    opsPanel_->setMapPainter([this](QPainter& p, const QRectF& target, const QRectF& region) {
        QGraphicsScene* scene = mapView_->scene();
        if (!scene || target.isEmpty() || region.isEmpty()) return;
        constexpr double k = rendering::SceneBuilder::kPixelsPerStud;
        const MapView::SheetFadeOff unfaded(mapView_);
        p.fillRect(target, Qt::white);
        scene->render(&p, target, QRectF(region.topLeft() * k, region.size() * k), Qt::KeepAspectRatio);
    });
    opsPanel_->setLayoutTitle([this] { return layoutTitle(); });
    connect(opsPanel_, &LiveOpsPanel::paperworkSaved, this, [this](const QString& path) {
        showFileMessage(statusBar(), tr("Saved the paperwork to %1").arg(fileNameOf(path)), path, 6000);
    });
    connect(opsPanel_, &LiveOpsPanel::paperworkPrinted, this, [this](int pages) {
        statusBar()->showMessage(pages == 1 ? tr("Sent 1 page to the printer") : tr("Sent %1 pages to the printer").arg(pages), 6000);
    });
    // The fast clock: frozen while paused, so it ticks only while a session runs.
    opsClock_ = new QLabel(this);
    opsClock_->setObjectName(QStringLiteral("opsClock"));
    opsClock_->setToolTip(tr("The session’s fast clock, set in Live Ops › Session before the session starts."));
    opsClock_->hide();
    statusBar()->addPermanentWidget(opsClock_);
    opsClockTimer_ = new QTimer(this);
    opsClockTimer_->setInterval(1000);
    connect(opsClockTimer_, &QTimer::timeout, this, &MainWindow::refreshOpsClock);
    connect(opsPanel_, &LiveOpsPanel::changed, this, [this](const edit::OpsChange& change, const QString& what) {
        core::Map* map = mapView_->currentMap();
        if (!map) return;
        if (edit::turnsSession(*map, change)) {
            turnSession(change, {}, what);
            return;
        }
        // (The log first, and not in the step: it is only ever added to.)
        edit::OpsChange step = change, log;
        const auto isLog = [](const edit::OpsChange::Record& r) { return r.list == QLatin1String("opsLog"); };
        std::copy_if(change.records.begin(), change.records.end(), std::back_inserter(log.records), isLog);
        std::erase_if(step.records, isLog);
        if (!log.isEmpty()) edit::OpsCommand(*map, log, what).redo();
        mapView_->undoStack()->push(new edit::OpsCommand(*map, step, what));
    });
    connect(opsPanel_, &LiveOpsPanel::carLeaves, this, [this](const QString& car, const edit::OpsChange& change, const QString& what) {
        core::Map* map = mapView_->currentMap();
        if (!map) return;
        const auto stock = track::stockById(map->sidecar);
        const auto trains = track::settleTrains(map->sidecar.trains, stock);
        mapView_->undoStack()->beginMacro(what);
        if (track::standingIn(car, trains))
            mapView_->undoStack()->push(new edit::CutCommand(*map, track::takeOut(track::trackNetworkOf(*map, parts_), trains, stock, map->sidecar.switchStates, car, core::newBbmId()), what));
        mapView_->undoStack()->push(new edit::OpsCommand(*map, change, what));
        mapView_->undoStack()->endMacro();
    });
    // Ending a session and putting every car back.
    connect(opsPanel_, &LiveOpsPanel::sessionStep, this, &MainWindow::turnSession);
    connect(opsPanel_, &LiveOpsPanel::sessionDeleted, this, &MainWindow::deletePastSession);
    connect(opsPanel_, &LiveOpsPanel::told, this,
            [this](const QString& text) { statusBar()->showMessage(text, 5000); });
    // The people the live layout is shared with, for the crew.
    connect(opsPanel_, &LiveOpsPanel::peopleWanted, this, [this] {
        if (!live_ || !live_->active() || liveToken_.isEmpty() || liveLayoutId_.isEmpty()) return;
        auto* api = new sync::ServerApi(this);
        api->setBase(liveServer_);
        api->setToken(liveToken_);
        connect(api, &sync::ServerApi::collaboratorsReady, this,
                [this, api](const QString& layoutId, const QList<QPair<QString, QString>>& people) {
                    api->deleteLater();
                    if (live_->active() && layoutId == liveLayoutId_) opsPanel_->setPeople(people);
                });
        connect(api, &sync::ServerApi::requestFailed, api, &QObject::deleteLater);
        api->fetchCollaborators(liveLayoutId_);
    });
    // The banner over the map while a session runs: its Session button.
    connect(mapView_, &MapView::opsSessionRequested, this, [this] {
        opsPanel_->showTab(LiveOpsPanel::Tab::Session);
        opsPanel_->show();
        opsPanel_->raise();
    });
    connect(opsPanel_, &LiveOpsPanel::showSpotRequested, mapView_, &MapView::showSpot);
    connect(opsPanel_, &LiveOpsPanel::openPlacesRequested, this, [this] { showModulePlaces(QString()); });
    connect(opsPanel_, &LiveOpsPanel::openTrainsRequested, this, [this] {
        trainsPanel_->show();
        trainsPanel_->raise();
    });
    // A car's menu: its waybill, or where it goes.
    connect(mapView_, &MapView::carOpsRequested, this, [this](const QString& car) {
        const core::Map* map = mapView_->currentMap();
        const QString waybill = map ? edit::pocketOf(*map, car) : QString();
        if (waybill.isEmpty()) opsPanel_->showTab(LiveOpsPanel::Tab::Cars);
        else opsPanel_->openWaybill(waybill);
        opsPanel_->show();
        opsPanel_->raise();
    });
    connect(mapView_, &MapView::mapLoaded, this, [this] {
        opsLocked_.reset(); // (another layout, or the live one again)
        mapView_->holdUndo(false);
        refreshOps();
    });
    connect(mapView_->undoStack(), &QUndoStack::indexChanged, this, [this](int) { refreshOps(); });
    refreshOps();
}

void MainWindow::turnSession(const edit::OpsChange& change, const track::CutChange& cars, const QString& what) {
    core::Map* map = mapView_->currentMap();
    if (!map) return;
    QUndoStack* stack = mapView_->undoStack();
    if (live_ && live_->active()) {
        // (SyncSession sees what it is, and keeps no undo step of it.)
        stack->beginMacro(what);
        if (!cars.isEmpty()) stack->push(new edit::CutCommand(*map, cars, what));
        stack->push(new edit::OpsCommand(*map, change, what));
        stack->endMacro();
        return;
    }
    // Starting, pausing and ending a session is no undo step: a session that
    // has run is never taken away again.
    if (!cars.isEmpty()) edit::CutCommand(*map, cars, what).redo();
    edit::OpsCommand(*map, change, what).redo();
    if (!saveload::runningSession(map->sidecar).isEmpty()) mapView_->endSessionSetupSteps();
    stack->resetClean();
    // Everything that follows the layout follows this too.
    emit stack->indexChanged(stack->index());
}

void MainWindow::deletePastSession(const QString& id, const QString& name) {
    core::Map* map = mapView_->currentMap();
    if (!map) return;
    // (It may have started, or someone may have started the next one, while the question was open.)
    const QString notNow = tr("A session is running or paused. End it first, then delete the past one.");
    if (live_ && live_->active()) {
        switch (live_->session().deletePastSession(id)) {
        case sync::SyncSession::SessionDelete::Done: break;
        case sync::SyncSession::SessionDelete::NotConnected:
            statusBar()->showMessage(tr("Not connected: try again once you’re back online. The session is still there."), 6000);
            return;
        case sync::SyncSession::SessionDelete::NotNow: statusBar()->showMessage(notNow, 6000); return;
        }
    } else {
        if (!edit::deleteSession(*map, id)) {
            statusBar()->showMessage(notNow, 6000);
            return;
        }
        // No undo step, and those there are stay as they are; the file has changed.
        QUndoStack* stack = mapView_->undoStack();
        stack->resetClean();
        emit stack->indexChanged(stack->index());
    }
    statusBar()->showMessage(tr("Deleted “%1”").arg(name), 5000);
}

void MainWindow::pauseCopiedSession() {
    core::Map* map = mapView_->currentMap();
    if (map && saveload::pauseSessions(map->sidecar) > 0) refreshOps();
}

void MainWindow::refreshUndoActions() {
    if (!undoAct_ || !redoAct_) return;  // (the menus come after the panels)
    undoAct_->setEnabled(mapView_->canUndoStep());
    redoAct_->setEnabled(mapView_->canRedoStep());
}

void MainWindow::setOpsClockNow(std::function<double()> now) {
    opsClockNow_ = now;
    if (opsPanel_) opsPanel_->setClockNow(std::move(now));
    refreshOpsClock();
}

void MainWindow::refreshOpsClock() {
    if (!opsClock_) return;
    QString text;
    bool ticking = false;
    if (const core::Map* map = mapView_->currentMap()) {
        const double now = opsClockNow_ ? opsClockNow_() : static_cast<double>(QDateTime::currentMSecsSinceEpoch());
        for (const auto& v : map->sidecar.opsSessions) {
            const track::OpsSession s = track::asSession(v.toObject());
            const bool running = s.status == QLatin1String("running");
            if ((!running && s.status != QLatin1String("paused")) || s.clockFast <= 0) continue;
            std::vector<track::LogEntry> log;
            for (const auto& e : map->sidecar.opsLog) {
                const QJsonObject o = e.toObject();
                if (o.value(QLatin1String("kind")).toString() == QLatin1String("status") && o.value(QLatin1String("session")).toString() == s.id)
                    log.push_back(track::asLogEntry(o));
            }
            const QString t = track::paper::fastClockText(s, log, now);
            if (t.isEmpty()) continue;
            text = t;
            ticking = running;
            if (running) break;  // (the one running, before one paused)
        }
    }
    opsClock_->setText(text);
    opsClock_->setVisible(!text.isEmpty());
    if (ticking && !opsClockTimer_->isActive()) opsClockTimer_->start();
    else if (!ticking) opsClockTimer_->stop();
}

void MainWindow::refreshOps() {
    if (!opsPanel_) return;
    refreshOpsClock();
    const bool live = live_ && live_->active();
    opsPanel_->setMap(mapView_->currentMap());
    opsPanel_->setReadOnly(live && live_->readOnly());
    // Who you are in an operating session (Live Ops design 4): on a server,
    // your account there; on this computer alone, you host.
    LiveOpsPanel::SessionContext ctx;
    if (live) {
        ctx.userId = live_->userId();
        ctx.layoutId = liveLayoutId_;
        ctx.owner = liveRole_ == QLatin1String("owner");
        ctx.canEdit = !live_->readOnly();
        ctx.live = true;
    }
    opsPanel_->setSessionContext(ctx);
    // While one runs: the track locked, the banner, and what your role moves.
    std::optional<MapView::OpsLock> lock;
    if (const core::Map* map = mapView_->currentMap()) {
        const edit::SessionState st = edit::sessionState(*map, ctx.userId, ctx.layoutId, ctx.owner);
        if (st.running)
            lock = MapView::OpsLock{ st.reach, st.running->id, ctx.userId,
                                     OpsText::banner(st.running->name, st.reach.role) };
    }
    mapView_->setOpsLock(lock);
    if (trainsPanel_) trainsPanel_->setTrackHeld(lock && lock->reach.role != QLatin1String("host"));
    // On this computer alone nothing else holds the lock: a step that
    // changed the track or the sheets while a session runs is taken back.
    // (Live, SyncSession sends only the ops records and puts the rest back.)
    if (lock && !live && !opsPuttingBack_) {
        const sync::merge::Snapshot now = sync::merge::lockedPart(*mapView_->currentMap());
        if (opsLocked_ && !sync::merge::sameLockedPart(*opsLocked_, now)
            && mapView_->undoStack()->canUndo()) {
            opsPuttingBack_ = true;
            mapView_->undoStack()->undo();
            opsPuttingBack_ = false;
            statusBar()->showMessage(
                tr("A session is running, so the track is locked: the host pauses it to change the track."),
                6000);
            refreshOps();
            return;
        }
        opsLocked_ = now;
    } else if (!lock) opsLocked_.reset();
    mapView_->holdUndo(lock && !live);
    refreshUndoActions();
    if (live)
        live_->session().setOpsCrew(
            lock && live_->readOnly()
            && (lock->reach.all || !lock->reach.bricks.isEmpty() || !lock->reach.trains.isEmpty()));
}

void MainWindow::setupOpsSessions() {
    // The server didn't take a change the session doesn't allow: the layout
    // was loaded again from its copy; say why.
    connect(live_, &LiveLayout::opsRefused, this, [this] {
        notices_->showNotice(
            QStringLiteral("ops-refused"), tr("Your last change wasn’t taken"),
            tr("It’s outside what your role may do in this session. The layout was loaded again."),
            { NoticeAction{ tr("OK"), {} } });
    });
    connect(live_, &LiveLayout::opsLockedEdit, this, [this] {
        statusBar()->showMessage(
            tr("A session is running, so the track is locked: the host pauses it to change the track."),
            6000);
    });
    connect(live_, &LiveLayout::opsOffline, this, [this] {
        statusBar()->showMessage(
            tr("Not connected: cars and switches move live in a session. Try again once you’re back online."),
            6000);
    });
}

}  // namespace bld::ui
