// An operating session on the map (Live Ops design 4.3, 4.4; the web's
// EditorPage.tsx OpsSessionBanner and CarDragLayer.tsx): while one runs the
// track and sheets are locked for everyone, the banner over the map says
// who you are in it, and the cars and switches your role reaches still move
// (MapViewCars.cpp, MapViewSwitches.cpp), each written to the session's log.

#include "MapView.h"

#include "OpsText.h"
#include "help/HelpButton.h"

#include <QFrame>
#include <QGraphicsScene>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>

namespace bld::ui {

bool MapView::opsReachesAny() const {
    return opsLock_
           && (opsLock_->reach.all || !opsLock_->reach.bricks.isEmpty() || !opsLock_->reach.trains.isEmpty());
}

QString MapView::opsWhy(const QString& english) const {
    return OpsText::why(english);
}

void MapView::setOpsLock(const std::optional<OpsLock>& lock) {
    if (lock == opsLock_) return;
    const bool was = opsLock_.has_value();
    opsLock_ = lock;
    if (lock.has_value() != was) {
        if (lock) {
            // Nothing is picked or moved, and no tool but picking is on.
            cancelCarDrag();
            if (drawingRoute()) cancelRouteDraft();
            cancelTrainPlacing();
            cancelPlacePick();
            tool_ = Tool::Select;
            if (scene()) scene()->clearSelection();
        }
        setInteractive(!lock && !runMode_);
    }
    if (lock && !opsBar_) {
        auto* bar = new QFrame(viewport());
        bar->setObjectName(QStringLiteral("OpsSessionBar"));
        bar->setFrameShape(QFrame::StyledPanel);
        bar->setAutoFillBackground(true);
        opsBar_ = bar;
        auto* row = new QHBoxLayout(bar);
        row->setContentsMargins(12, 6, 8, 6);
        opsBarText_ = new QLabel(bar);
        opsBarText_->setObjectName(QStringLiteral("OpsSessionBarText"));
        row->addWidget(help::withHelp(opsBarText_, QStringLiteral("ops.roles"), bar));
        auto* open = new QPushButton(tr("Session"), bar);
        open->setObjectName(QStringLiteral("OpsSessionBarOpen"));
        open->setDefault(true);
        connect(open, &QPushButton::clicked, this, &MapView::opsSessionRequested);
        row->addWidget(open);
    }
    if (opsBarText_ && lock)
        opsBarText_->setText(
            tr("<b>%1.</b> The track is locked while it runs.").arg(lock->banner.toHtmlEscaped()));
    if (opsBar_) opsBar_->setVisible(lock.has_value());
    placeOpsBar();
}

void MapView::placeOpsBar() {
    if (!opsBar_ || !opsLock_) return;
    const QRect vp = viewport()->rect();
    int top = 10;
    if (runBar_ && runBar_->isVisible()) top = runBar_->geometry().bottom() + 6;
    opsBar_->adjustSize();
    opsBar_->move(vp.center().x() - opsBar_->width() / 2, top);
    opsBar_->raise();
}

} // namespace bld::ui
