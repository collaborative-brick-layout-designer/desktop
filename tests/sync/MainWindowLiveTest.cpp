// The main window with a live layout: offline edits, back in step, go
// through the compare window, which applies, discards, replaces the
// server's or saves mine as a new layout.

#include "FakeHttp.h"
#include "FakeSyncServer.h"

#include "Compat.h"
#include "ConnectDialog.h"
#include "Presence.h"
#include "ServerList.h"
#include "ServersDialog.h"
#include "TokenStore.h"
#include "CompareDialog.h"
#include "core/LayerBrick.h"
#include "core/ModuleEdit.h"
#include "edit/EditCommands.h"
#include "edit/ModuleCommands.h"
#include "import/LayoutFile.h"
#include "parts/PartsLibrary.h"
#include "ui/LayerPanel.h"
#include "ui/LiveLayout.h"
#include "UploadPartsDialog.h"
#include "core/Ids.h"
#include "ui/LoadingCard.h"
#include "ui/MainWindow.h"
#include "ui/ModuleLibraryPanel.h"
#include "ui/tours/Tours.h"
#include "ui/MapView.h"
#include "ui/NoticeArea.h"
#include "ui/ModulesPanel.h"
#include "ui/ModuleLibraryMenu.h"
#include "ui/ConfirmDialog.h"
#include "ui/ServerLibrary.h"
#include "ui/SharedModulesBar.h"
#include "ui/SharedUpdatesDialog.h"
#include <QRadioButton>
#include "core/SharedModule.h"
#include "sync/Compat.h"
#include "sync/ModuleDoc.h"
#include "ui/PartsBrowser.h"
#include "ui/TrainsPanel.h"
#include "LayoutMerge.h"
#include "ui/UpdateCheck.h"
#include "ui/theme/AppPrefs.h"
#include "ui/theme/ThemeManager.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QAbstractButton>
#include <QLabel>
#include <QTranslator>

#include <QAction>
#include <QCheckBox>
#include <QApplication>
#include <QCryptographicHash>
#include <QUuid>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QImage>
#include <QLineEdit>
#include <QTemporaryDir>
#include <QListWidget>
#include <QFile>
#include <QFrame>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMessageBox>
#include <QPointer>
#include <QRegularExpression>
#include <QPushButton>
#include <QSettings>
#include <QSizeGrip>
#include <QStatusBar>

#include <algorithm>
#include <QStandardPaths>
#include <QTabWidget>
#include <QTimer>
#include <QMenu>
#include <QToolButton>
#include <QUndoStack>

#include <functional>
#include <optional>
#include <utility>
#include <vector>

using namespace bld;
using namespace bld::synctest;
using namespace std::chrono_literals;
using Status = sync::SyncClient::Status;

namespace {

// Answers the modal dialogs that open while `run` runs, in order; a dialog
// beyond the answers is closed and counted as unexpected.
// Each dialog is answered once. The poll sees a dialog again while its
// queued click hasn't landed yet, while it is busy (an upload in flight), or
// for a moment once a box it opened has closed (before the dialog itself
// finishes): none of that is a new dialog. A dialog answered before only
// takes the next answer when it comes back to the front after another one,
// as the compare window does when its confirmation is turned down.
struct Answers {
    std::vector<std::function<void(QWidget*)>> steps;
    int unexpected = 0;
    std::size_t given = 0;
    void during(const std::function<void()>& run) {
        QTimer poll;
        poll.setInterval(20);
        QList<QPointer<QWidget>> answered;
        QPointer<QWidget> last;
        QObject::connect(&poll, &QTimer::timeout, [&] {
            QWidget* modal = QApplication::activeModalWidget();
            if (!modal || !modal->isVisible() || modal == last) return;
            const bool again = answered.contains(modal);
            if (again && given == steps.size()) return;
            last = modal;
            if (!again) answered << modal;
            if (given < steps.size()) steps[given++](modal);
            else {
                ++unexpected;
                modal->close();
            }
        });
        poll.start();
        run();
        poll.stop();
        EXPECT_EQ(given, steps.size()) << "fewer dialogs than expected";
    }
    // Every answer given and no dialog left open.
    bool done() const { return given == steps.size() && !QApplication::activeModalWidget(); }
};

// Presses the button, queued: what it opens next is answered by the next step.
std::function<void(QWidget*)> press(const QString& text) {
    return [text](QWidget* w) {
        for (auto* b : w->findChildren<QPushButton*>())
            if (QString(b->text()).remove(QLatin1Char('&')) == text) {
                QMetaObject::invokeMethod(b, &QPushButton::click, Qt::QueuedConnection);
                return;
            }
        ADD_FAILURE() << "no button " << text.toStdString() << " in " << w->metaObject()->className();
        w->close();
    };
}

// The compare window, then `text` pressed in it.
std::function<void(QWidget*)> compare(const QString& text) {
    return [text](QWidget* w) {
        EXPECT_NE(qobject_cast<sync::CompareDialog*>(w), nullptr) << w->metaObject()->className();
        press(text)(w);
    };
}

// A message box whose text contains `about`, answered with `button`.
std::function<void(QWidget*)> box(const QString& about, const QString& button) {
    return [about, button](QWidget* w) {
        auto* b = qobject_cast<QMessageBox*>(w);
        ASSERT_NE(b, nullptr) << w->metaObject()->className();
        EXPECT_TRUE(b->text().contains(about)) << b->text().toStdString();
        press(button)(w);
    };
}

// The file picker, answered with `path`.
std::function<void(QWidget*)> chooseFile(const QString& path) {
    return [path](QWidget* w) {
        auto* dialog = qobject_cast<QFileDialog*>(w);
        ASSERT_NE(dialog, nullptr) << w->metaObject()->className();
        dialog->setDirectory(QFileInfo(path).absolutePath());
        auto* name = dialog->findChild<QLineEdit*>(QStringLiteral("fileNameEdit"));
        ASSERT_NE(name, nullptr);
        name->setText(QFileInfo(path).fileName());
        QMetaObject::invokeMethod(dialog, "accept", Qt::QueuedConnection);
    };
}

core::Brick& brickAt(core::Map& m, int i) {
    for (auto& l : m.layers())
        if (l->kind() == core::LayerKind::Brick) return static_cast<core::LayerBrick&>(*l).bricks[i];
    throw std::runtime_error("no bricks");
}

QRectF brickArea(const sync::SyncDoc& d, int i) { return brickAt(*sync::mapFromDocJson(d.toJson()), i).displayArea; }

edit::BrickRef brickRef(core::Map& m, int i) {
    for (int l = 0; l < static_cast<int>(m.layers().size()); ++l)
        if (m.layers()[l]->kind() == core::LayerKind::Brick)
            return { l, static_cast<core::LayerBrick&>(*m.layers()[l]).bricks[i].guid };
    return {};
}

// openLive() without the connect dialog.
class TestWindow : public ui::MainWindow {
public:
    using ui::MainWindow::MainWindow;
    using ui::MainWindow::openLive;
    using ui::MainWindow::onServerHint;
    using ui::MainWindow::resumeLive;
    // Signing in again without the browser: the token it would bring.
    QString newToken;
    int signIns = 0;
    void signInToLiveServer() override {
        ++signIns;
        if (!newToken.isEmpty()) resumeLive(newToken);
    }
    using ui::MainWindow::setTokenStore;
    using ui::MainWindow::manifestExtras;
    using ui::MainWindow::offerPartsUpload;
    using ui::MainWindow::openLiveFromHere;
    using ui::MainWindow::openServerLayoutOn;
    using ui::MainWindow::ownPartsInLayout;
    using ui::MainWindow::confirmOtherServerParts;
    using ui::MainWindow::runUploadPartsDialog;
    using ui::MainWindow::scanOwnParts;
};

QString liveCache() {
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/live");
}

class MainWindowLive : public ::testing::Test {
protected:
    void SetUp() override {
        QStandardPaths::setTestModeEnabled(true);
        ui::UpdateCheck::setCheckAtStartupEnabled(false);
        QDir(liveCache()).removeRecursively();
        // No servers from an earlier test.
        QSettings().remove(QStringLiteral("sync/serverAddress"));
        QSettings().setValue(QLatin1String(sync::ServerList::kKey), QByteArray("[]"));
        http_.upgrade = [this](QTcpSocket* s) { ws_.take(s); };
        beforeOpen();
        window_ = std::make_unique<TestWindow>(parts_);
        window_->setTokenStore(tokens_);
        view_ = window_->findChild<ui::MapView*>();
        live_ = window_->findChild<ui::LiveLayout*>();
        ASSERT_TRUE(view_ && live_);
        live_->session().client().setReconnectDelays(50ms, 200ms);
        window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L1"),
                           QStringLiteral("Show 2026"), false, serverInfo() });
        ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && view_->currentMap(); }));
        original_ = brickArea(ws_.doc, 0);
        otherOriginal_ = brickArea(ws_.doc, 1);
        original2_ = brickArea(ws_.doc, 2);
    }
    void TearDown() override {
        window_.reset();
        QDir(liveCache()).removeRecursively();
        QStandardPaths::setTestModeEnabled(false);
    }

    // Before the window opens the live layout.
    virtual void beforeOpen() {}
    // What the server said about itself (default: a server from before the
    // version checks, which asks nothing and is taken to have everything).
    virtual sync::ServerInfo serverInfo() const { return {}; }

    sync::SyncSession& session() { return live_->session(); }
    QAction* reviewAction() {
        for (QAction* a : window_->findChildren<QAction*>())
            if (a->text() == QStringLiteral("Review Off&line Changes…")) return a;
        return nullptr;
    }

    // Offline: I move brick 0 right by 8 in the view while someone else
    // moves brick 1 down by 16 on the server. With `clash`, we both move
    // brick 2 too (I right by 4, they down by 24), so the compare window
    // opens; without it, the edits are sent by themselves.
    void editOffline(bool clash = true) {
        ws_.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
        ASSERT_TRUE(waitFor([&] { return session().status() != Status::Synced; }));
        core::Map& m = *view_->currentMap();
        const QPointF at = brickAt(m, 0).displayArea.topLeft();
        view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
        if (clash) {
            const QPointF at2 = brickAt(m, 2).displayArea.topLeft();
            view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 2), at2, at2 + QPointF(4, 0) } }));
        }
        ASSERT_TRUE(waitFor([&] { return session().offlineEdits().has_value(); }));
        ws_.remoteEdit([clash](core::Map& s) {
            brickAt(s, 1).displayArea.translate(0, 16);
            if (clash) brickAt(s, 2).displayArea.translate(0, 24);
        });
    }

    // What the one "Live layout closed" box said.
    struct ClosedBox {
        QString title, text, detail;
    };
    // After an edit of mine, the live layout closes for good with `code`
    // and `reason`: from the server, or (`foundHere`) as the app ends it
    // itself for a layout or an update it can't read. One box shows; the
    // layout stays open as an unsaved copy with my edit in it, no longer live.
    void closesWith(int code, const QString& reason, ClosedBox& said, bool foundHere = false) {
        core::Map& m = *view_->currentMap();
        const QPointF at = brickAt(m, 0).displayArea.topLeft();
        view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(0, 8) } }));
        ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(0, 8); }));
        Answers closed{ { [&](QWidget* w) {
            auto* b = qobject_cast<QMessageBox*>(w);
            ASSERT_NE(b, nullptr) << w->metaObject()->className();
            said = { b->windowTitle(), b->text(), b->detailedText() };
            press(QStringLiteral("OK"))(w);
        } } };
        closed.during([&] {
            if (foundHere) QTimer::singleShot(0, &session(), [&] { emit session().ended(code, reason); });
            else ws_.dropAll(code, reason);
            ASSERT_TRUE(waitFor([&] { return closed.done() && !live_->active(); }));
        });
        EXPECT_EQ(closed.unexpected, 0);
#ifndef Q_OS_MACOS
        // (A message box has no title on macOS: the message says it all there.)
        EXPECT_EQ(said.title, QStringLiteral("Live layout closed"));
#endif
        // One plain message: no sentence wrapped around another, and never the server's own word for it.
        EXPECT_FALSE(said.text.contains(QStringLiteral("ended the live session"))) << said.text.toStdString();
        EXPECT_FALSE(said.text.contains(reason)) << said.text.toStdString();
        EXPECT_TRUE(said.text.at(0).isUpper()) << said.text.toStdString();
        EXPECT_TRUE(said.text.endsWith(QLatin1Char('.'))) << said.text.toStdString();
        // It says once that the copy is kept, unsaved, and how to save it.
        EXPECT_EQ(said.text.count(QStringLiteral("unsaved")), 1) << said.text.toStdString();
        EXPECT_TRUE(said.text.contains(QStringLiteral("File > Save As"))) << said.text.toStdString();
        ASSERT_NE(view_->currentMap(), nullptr);
        EXPECT_EQ(brickAt(*view_->currentMap(), 0).displayArea, original_.translated(0, 8));
        EXPECT_FALSE(view_->undoStack()->isClean());
        EXPECT_FALSE(window_->windowTitle().contains(QStringLiteral("Live on"))) << window_->windowTitle().toStdString();
        // The copy still knows which server layout it came from.
        const auto extras = window_->manifestExtras();
        ASSERT_TRUE(extras.source);
        EXPECT_EQ(extras.source->layoutId, QStringLiteral("L1"));
    }
    // The end of every such message but a refused merge's, which says it its own way.
    static QString kept() { return QStringLiteral(" Your copy stays open here, unsaved. To keep it, save it (File > Save As)."); }

    FakeHttp http_;
    FakeServer ws_;
    std::shared_ptr<sync::MemoryTokenStore> tokens_ = std::make_shared<sync::MemoryTokenStore>();
    parts::PartsLibrary parts_;
    std::unique_ptr<TestWindow> window_;
    ui::MapView* view_ = nullptr;
    ui::LiveLayout* live_ = nullptr;
    QRectF original_, otherOriginal_, original2_;
};

}  // namespace

TEST_F(MainWindowLive, BackInStepTheCompareWindowOpensAndApplyMerges) {
    editOffline();
    Answers answers{ { compare(QStringLiteral("Apply")) } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); })); });
    EXPECT_EQ(answers.unexpected, 0);
    // Mine and theirs, both on the server.
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
    EXPECT_EQ(brickAt(*view_->currentMap(), 1).displayArea, otherOriginal_.translated(0, 16));
    EXPECT_FALSE(reviewAction()->isEnabled());
}

// Full review area 4, Bug 6: a short drop with an edit nothing clashes with
// opened the compare window (8 buttons, modal). Now it's sent by itself.
TEST_F(MainWindowLive, OfflineEditsNothingClashesWithAreSentWithoutAsking) {
    editOffline(false);
    Answers none;
    none.during([&] { ASSERT_TRUE(waitFor([&] { return !session().offlineEdits(); })); });
    EXPECT_EQ(none.unexpected, 0);
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
    auto* notices = window_->findChild<ui::NoticeArea*>();
    EXPECT_TRUE(notices->isShown(QStringLiteral("live-offline-sent")));
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-review")));
    EXPECT_EQ(live_->statusText(), QStringLiteral("Connected"));
}

TEST_F(MainWindowLive, LaterKeepsThemForReviewOfflineChangesAndDiscardLeavesTheServer) {
    QAction* review = reviewAction();
    ASSERT_NE(review, nullptr);
    EXPECT_FALSE(review->isEnabled());
    editOffline();
    Answers later{ { compare(QStringLiteral("Later")) } };
    later.during([&] { ASSERT_TRUE(waitFor([&] { return later.done(); })); });
    EXPECT_EQ(later.unexpected, 0);
    ASSERT_TRUE(session().offlineEdits());
    EXPECT_TRUE(review->isEnabled());
    // Full review area 4, Bug 5: brick 0, which nothing clashed with, went by
    // itself; only the clash (brick 2) waits, and it says so.
    auto* notices = window_->findChild<ui::NoticeArea*>();
    EXPECT_TRUE(notices->isShown(QStringLiteral("live-review")));
    EXPECT_TRUE(live_->statusText().startsWith(QStringLiteral("Connected, 1 change")))
        << live_->statusText().toStdString();
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    // The editor shows mine on the clash, and theirs elsewhere.
    EXPECT_EQ(brickAt(*view_->currentMap(), 0).displayArea, original_.translated(8, 0));
    EXPECT_EQ(brickAt(*view_->currentMap(), 1).displayArea, otherOriginal_.translated(0, 16));

    Answers discard{ { compare(QStringLiteral("Discard My Changes")),
                       box(QStringLiteral("Throw away"), QStringLiteral("Yes")) } };
    discard.during([&] { review->trigger(); });
    EXPECT_EQ(discard.unexpected, 0);
    EXPECT_FALSE(session().offlineEdits());
    EXPECT_FALSE(review->isEnabled());
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-review")));
    waitFor([] { return false; }, 150);
    // Discard throws away the clash (brick 2); brick 0 was sent before.
    EXPECT_EQ(brickArea(ws_.doc, 0), original_.translated(8, 0));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
    EXPECT_EQ(brickArea(ws_.doc, 2), brickAt(*view_->currentMap(), 2).displayArea);
}

// Full review area 4, Bug 5, the fuller fix: after "Later", the desktop
// stays live. Others' changes show, its own edits that don't clash are
// sent, only the clash waits, and both sides end up the same.
TEST_F(MainWindowLive, AfterLaterOthersChangesShowAndEditsThatDontClashAreSent) {
    editOffline();
    Answers later{ { compare(QStringLiteral("Later")) } };
    later.during([&] { ASSERT_TRUE(waitFor([&] { return later.done(); })); });
    EXPECT_EQ(later.unexpected, 0);
    auto* notices = window_->findChild<ui::NoticeArea*>();
    // Said: what was sent, and what waits.
    EXPECT_TRUE(notices->isShown(QStringLiteral("live-offline-sent")));
    const QString sentText = notices->card(QStringLiteral("live-offline-sent"))->findChild<QLabel*>(QStringLiteral("NoticeText"))->text();
    EXPECT_TRUE(sentText.contains(QStringLiteral("1 offline change"))) << sentText.toStdString();
    EXPECT_TRUE(sentText.contains(QStringLiteral("Waiting for review: 1 change"))) << sentText.toStdString();
    EXPECT_TRUE(notices->isShown(QStringLiteral("live-review")));
    EXPECT_TRUE(live_->statusText().startsWith(QStringLiteral("Connected, 1 change"))) << live_->statusText().toStdString();
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));

    // Someone else adds a part: it shows here while the clash waits.
    const auto hasBrick = [](core::Map& m, const QString& guid) {
        for (auto& l : m.layers())
            if (l->kind() == core::LayerKind::Brick)
                for (const auto& b : static_cast<core::LayerBrick&>(*l).bricks)
                    if (b.guid == guid) return true;
        return false;
    };
    ws_.remoteEdit([](core::Map& s) {
        core::Brick b;
        b.guid = QStringLiteral("theirs-new");
        b.partNumber = QStringLiteral("3001.1");
        b.displayArea = QRectF(400, 400, 8, 8);
        for (auto& l : s.layers())
            if (l->kind() == core::LayerKind::Brick) { static_cast<core::LayerBrick&>(*l).bricks.push_back(b); break; }
    });
    ASSERT_TRUE(waitFor([&] { return hasBrick(*view_->currentMap(), QStringLiteral("theirs-new")); }));
    // I move brick 1 a little further: nothing clashes, so it reaches the server by itself.
    // An ordinary edit, made while connected: no "Your 1 offline change was sent" for it.
    notices->hideNotice(QStringLiteral("live-offline-sent"));
    core::Map& m = *view_->currentMap();
    const QPointF at1 = brickAt(m, 1).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 1), at1, at1 + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 1).topLeft() == at1 + QPointF(8, 0); }));
    EXPECT_EQ(session().unsyncedEdits(), 1);
    waitFor([] { return false; }, 100);
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-offline-sent")));

    // Reviewed, keeping the server's brick 2: both sides are the same, and nothing was lost.
    Answers apply{ { compare(QStringLiteral("Apply")) } };
    apply.during([&] { reviewAction()->trigger(); });
    EXPECT_EQ(apply.unexpected, 0);
    ASSERT_TRUE(waitFor([&] { return !session().offlineEdits(); }));
    waitFor([] { return false; }, 200);
    sync::SyncSession other;
    other.open(ws_.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return other.status() == Status::Synced && other.currentMap(); }));
    const auto theirs = other.currentMap();
    core::Map* mine = view_->currentMap();
    const auto areas = [](core::Map& m) {
        QMap<QString, QRectF> out;
        for (auto& l : m.layers())
            if (l->kind() == core::LayerKind::Brick)
                for (const auto& b : static_cast<core::LayerBrick&>(*l).bricks) out.insert(b.guid, b.displayArea);
        return out;
    };
    EXPECT_EQ(areas(*mine), areas(*theirs));
    EXPECT_EQ(brickAt(*mine, 0).displayArea, original_.translated(8, 0));
    EXPECT_EQ(brickAt(*mine, 1).displayArea.topLeft(), otherOriginal_.translated(0, 16).topLeft() + QPointF(8, 0));
    EXPECT_EQ(brickAt(*mine, 2).displayArea, original2_.translated(0, 24));  // the server's version of the clash
    EXPECT_TRUE(hasBrick(*mine, QStringLiteral("theirs-new")));
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-review")));
    EXPECT_EQ(live_->statusText(), QStringLiteral("Connected"));
    other.close();
}

TEST_F(MainWindowLive, ReplaceServerWithMineAsksThenPutsMyVersionInPlace) {
    editOffline();
    Answers answers{ { compare(QStringLiteral("Replace Server with Mine…")),
                       box(QStringLiteral("in place of the server's"), QStringLiteral("Yes")) } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); })); });
    EXPECT_EQ(answers.unexpected, 0);
    // Mine wins the clash (brick 2); brick 0 went by itself; their move of
    // brick 1, which nothing clashed with, stays.
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 2) == brickAt(*view_->currentMap(), 2).displayArea; }));
    EXPECT_EQ(brickArea(ws_.doc, 2).topLeft(), original2_.topLeft() + QPointF(4, 0));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
}

TEST_F(MainWindowLive, ReplaceServerCanBeCancelledAtTheConfirmation) {
    editOffline();
    Answers answers{ { compare(QStringLiteral("Replace Server with Mine…")),
                       box(QStringLiteral("in place of the server's"), QStringLiteral("No")),
                       compare(QStringLiteral("Later")) } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done(); })); });
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_TRUE(session().offlineEdits());
    EXPECT_EQ(brickArea(ws_.doc, 0), original_.translated(8, 0));  // (sent by itself; the clash waits)
    EXPECT_EQ(brickArea(ws_.doc, 2), original2_.translated(0, 24));
}

// Someone else edits while the compare window is open: Apply puts mine on
// the server's layout as it is by then, so their newer edit stays.
TEST_F(MainWindowLive, ApplyKeepsWhatOthersChangedWhileTheCompareWindowWasOpen) {
    editOffline();
    Answers answers{ { [&](QWidget* w) {
        ws_.remoteEdit([](core::Map& s) { brickAt(s, 1).displayArea.translate(4, 0); });
        EXPECT_TRUE(waitFor([&] {
            const auto now = session().currentMap();
            return now && brickAt(*now, 1).displayArea == otherOriginal_.translated(4, 16);
        }));
        compare(QStringLiteral("Apply"))(w);
    } } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); })); });
    EXPECT_EQ(answers.unexpected, 0);
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    waitFor([] { return false; }, 150);
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(4, 16));
    EXPECT_EQ(brickAt(*view_->currentMap(), 1).displayArea, otherOriginal_.translated(4, 16));
}

// The connection drops and comes back while the compare window is open:
// back in step again, it doesn't open a second one.
TEST_F(MainWindowLive, AReconnectWhileComparingOpensNoSecondCompareWindow) {
    editOffline();
    bool reconnected = false;
    Answers answers{ { [&](QWidget* w) {
        EXPECT_NE(qobject_cast<sync::CompareDialog*>(w), nullptr) << w->metaObject()->className();
        ws_.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
        // Apply once it is back in step and a second window would have
        // opened (the poll counts and closes one as unexpected).
        auto* later = new QTimer(w);
        later->setInterval(20);
        auto dropped = std::make_shared<bool>(false);
        auto synced = std::make_shared<int>(0);
        QObject::connect(&session(), &sync::SyncSession::statusChanged, w, [dropped](Status s) {
            if (s != Status::Synced) *dropped = true;
        });
        QObject::connect(later, &QTimer::timeout, w, [&, w, later, dropped, synced] {
            if (*dropped && session().status() == Status::Synced && ++*synced == 15) {
                reconnected = true;
                later->stop();
                compare(QStringLiteral("Apply"))(w);
            }
        });
        later->start();
    } } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); }, 8000)); });
    EXPECT_TRUE(reconnected);
    EXPECT_EQ(answers.unexpected, 0);
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
}

TEST_F(MainWindowLive, SaveMineAsANewLayoutPublishesItAndLeavesTheLiveOne) {
    http_.reply("/api/layouts", 201,
                QJsonObject{ { QStringLiteral("id"), QStringLiteral("L2") },
                             { QStringLiteral("title"), QStringLiteral("Show 2026 (offline copy)") } });
    editOffline();
    Answers answers{ { compare(QStringLiteral("Save Mine as a New Layout…")),
                       box(QStringLiteral("saved as \"Show 2026 (offline copy)\""), QStringLiteral("OK")) } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); })); });
    EXPECT_EQ(answers.unexpected, 0);

    const Request* post = nullptr;
    for (const auto& r : http_.requests)
        if (r.method == "POST" && r.path == "/api/layouts") post = &r;
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->authorization, QByteArrayLiteral("Bearer bld_pat_test"));
    const QJsonObject body = QJsonDocument::fromJson(post->body).object();
    EXPECT_EQ(body.value(QStringLiteral("title")).toString(), QStringLiteral("Show 2026 (offline copy)"));
    EXPECT_FALSE(body.value(QStringLiteral("bbm")).toString().isEmpty());
    EXPECT_FALSE(body.contains(QStringLiteral("orgSlug")));

    // The live layout keeps the server's on the clash (brick 2): theirs is
    // there, mine isn't. Brick 0, which nothing clashed with, went by itself.
    waitFor([] { return false; }, 150);
    EXPECT_EQ(brickArea(ws_.doc, 0), original_.translated(8, 0));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
    EXPECT_EQ(brickArea(ws_.doc, 2), original2_.translated(0, 24));
    EXPECT_EQ(brickAt(*view_->currentMap(), 2).displayArea, original2_.translated(0, 24));
    EXPECT_FALSE(reviewAction()->isEnabled());
}

TEST_F(MainWindowLive, AFailedSaveAsNewKeepsTheOfflineEdits) {
    http_.reply("/api/layouts", 500, QJsonObject{ { QStringLiteral("error"), QStringLiteral("disk full") } });
    editOffline();
    Answers answers{ { compare(QStringLiteral("Save Mine as a New Layout…")),
                       box(QStringLiteral("disk full"), QStringLiteral("OK")) } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done(); })); });
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_TRUE(session().offlineEdits());
    EXPECT_TRUE(reviewAction()->isEnabled());
    EXPECT_EQ(brickArea(ws_.doc, 2), original2_.translated(0, 24));  // the clash still waits
}

namespace {

// A part of my own that the server's catalog lacks.
class MainWindowLiveMyPart : public MainWindowLive {
protected:
    void beforeOpen() override {
        const QString dir =
            QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/imports");
        QDir(dir).removeRecursively();
        ASSERT_TRUE(QDir().mkpath(dir));
        QFile xml(dir + QStringLiteral("/MYPART.1.xml"));
        ASSERT_TRUE(xml.open(QIODevice::WriteOnly));
        xml.write("<part><Description><en>My curve</en></Description></part>");
        xml.close();
        QFile gif(dir + QStringLiteral("/MYPART.1.gif"));
        ASSERT_TRUE(gif.open(QIODevice::WriteOnly));
        gif.write("GIF89a");
        gif.close();
        http_.reply("/api/parts/catalog", 200,
                    QJsonObject{ { QStringLiteral("parts"),
                                   QJsonArray{ QJsonObject{ { QStringLiteral("key"), QStringLiteral("3001") },
                                                            { QStringLiteral("partNumber"), QStringLiteral("3001") } } } } });
    }
    void TearDown() override {
        MainWindowLive::TearDown();
        QStandardPaths::setTestModeEnabled(true);
        QDir(QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/imports"))
            .removeRecursively();
        QStandardPaths::setTestModeEnabled(false);
    }

    // Once the catalog is in: without it nothing is offered.
    void waitForCatalog() {
        ASSERT_TRUE(waitFor([&] {
            for (const auto& r : http_.requests)
                if (r.path == "/api/parts/catalog") return true;
            return false;
        }));
        waitFor([] { return false; }, 150);
    }

    // Places a MYPART.1 brick in the view, as the parts browser would.
    void place(double x) {
        core::Map& m = *view_->currentMap();
        core::Brick b;
        b.guid = QStringLiteral("my-%1").arg(x);
        b.partNumber = QStringLiteral("MYPART.1");
        b.displayArea = QRectF(x, 0, 8, 8);
        view_->undoStack()->push(new edit::AddBrickCommand(m, brickRef(m, 0).layerIndex, b));
    }

    int customPartPosts() const {
        int n = 0;
        for (const auto& r : http_.requests)
            if (r.method == "POST" && r.path == "/api/custom-parts") ++n;
        return n;
    }
};

}  // namespace

TEST_F(MainWindowLiveMyPart, NotNowAsksOnlyOnce) {
    waitForCatalog();
    Answers answers{ { box(QStringLiteral("MYPART.1 isn't on the server yet"), QStringLiteral("Not Now")) } };
    answers.during([&] {
        place(400);
        ASSERT_TRUE(waitFor([&] { return answers.done(); }));
        // Another one of it: not asked again.
        place(420);
        waitFor([] { return false; }, 300);
    });
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_EQ(customPartPosts(), 0);
}

// The offer box deletes itself on close; the upload dialog, with its own
// event loop, must open after the box's finished signal has returned, not
// inside it, or the box is destroyed while it is still closing.
TEST_F(MainWindowLiveMyPart, TheUploadDialogOpensOnceTheOfferBoxHasClosed) {
    waitForCatalog();
    bool boxFinishedReturned = false;
    bool dialogSeen = false;
    const auto answerBox = box(QStringLiteral("MYPART.1 isn't on the server yet"), QStringLiteral("Upload…"));
    Answers answers{ { [&](QWidget* w) {
                          // Connected after the window's own handler, so this runs once that has returned.
                          QObject::connect(qobject_cast<QMessageBox*>(w), &QMessageBox::finished,
                                           [&] { boxFinishedReturned = true; });
                          answerBox(w);
                      },
                       [&](QWidget* w) {
                           dialogSeen = true;
                           EXPECT_TRUE(boxFinishedReturned)
                               << "the upload dialog opened inside the offer box's finished signal";
                           press(QStringLiteral("Cancel"))(w);
                       } } };
    answers.during([&] {
        place(400);
        ASSERT_TRUE(waitFor([&] { return answers.done(); }));
    });
    EXPECT_TRUE(dialogSeen);
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_EQ(customPartPosts(), 0);
}

TEST_F(MainWindowLiveMyPart, UploadSendsThePartToTheServer) {
    http_.reply("/api/custom-parts", 201, QJsonObject{ { QStringLiteral("id"), QStringLiteral("p1") } });
    waitForCatalog();
    Answers answers{ { box(QStringLiteral("MYPART.1 isn't on the server yet"), QStringLiteral("Upload…")),
                       press(QStringLiteral("Save to server")) } };
    answers.during([&] {
        place(400);
        ASSERT_TRUE(waitFor([&] { return answers.done() && customPartPosts() == 1; }));
    });
    EXPECT_EQ(answers.unexpected, 0);
    const Request* post = nullptr;
    for (const auto& r : http_.requests)
        if (r.method == "POST" && r.path == "/api/custom-parts") post = &r;
    ASSERT_NE(post, nullptr);
    EXPECT_EQ(post->authorization, QByteArrayLiteral("Bearer bld_pat_test"));
    const QJsonObject body = QJsonDocument::fromJson(post->body).object();
    EXPECT_EQ(body.value(QStringLiteral("partNumber")).toString(), QStringLiteral("MYPART.1"));
    EXPECT_EQ(body.value(QStringLiteral("displayName")).toString(), QStringLiteral("My curve"));
}

namespace {

// The server's parts list fails once, then works.
class MainWindowLiveServerParts : public MainWindowLive {
protected:
    void beforeOpen() override {
        http_.reply("/api/parts/manifest", 503, QJsonObject{});
        http_.reply("/api/parts/manifest", 200,
                    QJsonObject{ { QStringLiteral("libraries"), QJsonArray{} },
                                 { QStringLiteral("customParts"), QJsonArray{} } });
    }
    QToolButton* failedButton() { return window_->findChild<QToolButton*>(QStringLiteral("partsSyncFailed")); }
    int manifestGets() const {
        int n = 0;
        for (const auto& r : http_.requests)
            if (r.path == "/api/parts/manifest") ++n;
        return n;
    }
};

}  // namespace

TEST_F(MainWindowLiveServerParts, AFailedDownloadStaysInSightAndTryAgainFetchesThem) {
    QToolButton* button = failedButton();
    ASSERT_NE(button, nullptr);
    ASSERT_TRUE(waitFor([&] { return button->isVisibleTo(window_.get()); }));
    EXPECT_TRUE(button->text().contains(QStringLiteral("Try again"))) << button->text().toStdString();
    EXPECT_TRUE(button->toolTip().contains(QStringLiteral("503"))) << button->toolTip().toStdString();
    // It doesn't time out like a status message.
    waitFor([] { return false; }, 300);
    EXPECT_TRUE(button->isVisibleTo(window_.get()));

    button->click();
    ASSERT_TRUE(waitFor([&] { return manifestGets() == 2 && !button->isVisibleTo(window_.get()); }));
}

// Full review area 4, Idea 3: back in step after a drop, the parts the
// server couldn't give are fetched again without Try again.
TEST_F(MainWindowLiveServerParts, AfterADropTheServersPartsAreFetchedAgainByThemselves) {
    QToolButton* button = failedButton();
    ASSERT_NE(button, nullptr);
    ASSERT_TRUE(waitFor([&] { return button->isVisibleTo(window_.get()); }));
    const int before = manifestGets();
    ws_.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
    ASSERT_TRUE(waitFor([&] { return manifestGets() > before; }, 8000));
}

namespace {

// The first server is slow to answer for its parts; meanwhile a layout on
// another server is opened.
class MainWindowLiveSlowParts : public MainWindowLive {
protected:
    void beforeOpen() override {
        http_.hold.insert("/api/parts/manifest");
        other_.upgrade = [this](QTcpSocket* s) { otherWs_.take(s); };
        other_.reply("/api/parts/manifest", 200,
                     QJsonObject{ { QStringLiteral("libraries"), QJsonArray{} },
                                  { QStringLiteral("customParts"), QJsonArray{} } });
    }
    static int manifestGets(const FakeHttp& http) {
        return static_cast<int>(std::count_if(http.requests.cbegin(), http.requests.cend(),
                                              [](const Request& r) { return r.path == "/api/parts/manifest"; }));
    }
    FakeHttp other_;
    FakeServer otherWs_;
};

}  // namespace

// The second server's parts are fetched once the first server's are done
// (they were never fetched: the running check for the first one stood in).
TEST_F(MainWindowLiveSlowParts, ALayoutOnAnotherServerStillGetsThatServersParts) {
    ASSERT_TRUE(waitFor([&] { return manifestGets(http_) == 1; }));
    window_->openLive({ other_.base(), QStringLiteral("bld_pat_other"), QStringLiteral("L2"),
                        QStringLiteral("Club table"), false, serverInfo() });
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && !otherWs_.peers.empty(); }));
    EXPECT_EQ(manifestGets(other_), 0);

    http_.release("/api/parts/manifest");
    ASSERT_TRUE(waitFor([&] { return manifestGets(other_) == 1; }));
    for (const auto& r : other_.requests) {
        if (r.path == "/api/parts/manifest") {
            EXPECT_EQ(r.authorization, QByteArrayLiteral("Bearer bld_pat_other"));
        }
    }
    // Done: Download Server Parts Again works again.
    QAction* again = nullptr;
    for (QAction* a : window_->findChildren<QAction*>())
        if (a->text() == QStringLiteral("Do&wnload Server Parts Again")) again = a;
    ASSERT_NE(again, nullptr);
    ASSERT_TRUE(waitFor([&] { return again->isEnabled(); }));
    EXPECT_EQ(manifestGets(http_), 1);
}

namespace {

// Replies that come late: the first server is slow to say who we are, and
// to answer for our role.
class MainWindowLiveSlowReplies : public MainWindowLive {
protected:
    void beforeOpen() override {
        http_.hold.insert("/api/tokens/current");
        http_.reply("/api/tokens/current", 200,
                    { { QStringLiteral("user"), QJsonObject{ { QStringLiteral("id"), QStringLiteral("u-first") },
                                                             { QStringLiteral("displayName"), QStringLiteral("First Me") } } } });
        other_.upgrade = [this](QTcpSocket* s) { otherWs_.take(s); };
        other_.reply("/api/tokens/current", 200,
                     { { QStringLiteral("user"), QJsonObject{ { QStringLiteral("id"), QStringLiteral("u-other") },
                                                              { QStringLiteral("displayName"), QStringLiteral("Other Me") } } } });
    }
    // Our presence as the other server has it.
    QJsonObject ourUserThere() {
        const auto it = otherWs_.presence.constFind(session().clientId());
        return it != otherWs_.presence.cend() && it->state ? it->state->value(QStringLiteral("user")).toObject()
                                                           : QJsonObject{};
    }
    int requestsTo(const QByteArray& path) const {
        return static_cast<int>(std::count_if(http_.requests.cbegin(), http_.requests.cend(),
                                              [&](const Request& r) { return r.path == path; }));
    }
    FakeHttp other_;
    FakeServer otherWs_;
};

}  // namespace

// Who we are on the first layout's server comes back after a layout on
// another server was opened: our cursor there keeps that server's name and
// that layout's color.
TEST_F(MainWindowLiveSlowReplies, ALateWhoAmIForTheLayoutBeforeIsIgnored) {
    ASSERT_TRUE(waitFor([&] { return requestsTo("/api/tokens/current") == 1; }));
    window_->openLive({ other_.base(), QStringLiteral("bld_pat_other"), QStringLiteral("L2"),
                        QStringLiteral("Club table"), false, serverInfo() });
    ASSERT_TRUE(waitFor([&] { return ourUserThere().value(QStringLiteral("displayName")) == QStringLiteral("Other Me"); }));
    const QString color = sync::presence::colorFor(QStringLiteral("u-other"), QStringLiteral("L2"));
    EXPECT_EQ(ourUserThere().value(QStringLiteral("color")).toString(), color);

    http_.release("/api/tokens/current");
    waitFor([] { return false; }, 400);
    EXPECT_EQ(ourUserThere().value(QStringLiteral("displayName")).toString(), QStringLiteral("Other Me"));
    EXPECT_EQ(ourUserThere().value(QStringLiteral("color")).toString(), color);
    window_.reset();  // before the other server goes
}

// A role check sent with the sign-in that ran out comes back refused after
// signing in again: it doesn't ask to sign in once more.
TEST_F(MainWindowLiveSlowReplies, ARefusalForTheSignInBeforeDoesntAskAgain) {
    auto* notices = window_->findChild<ui::NoticeArea*>();
    ASSERT_NE(notices, nullptr);
    // On a slow computer the check made on opening the layout is already
    // answered here: only one from now on is held.
    const int before = requestsTo("/api/layouts/L1");
    http_.hold.insert("/api/layouts/L1");
    // The old sign-in's check is refused; the new one's answers.
    http_.reply("/api/layouts/L1", 401, QJsonObject{ { QStringLiteral("error"), QStringLiteral("invalid_token") } });
    http_.reply("/api/layouts/L1", 200,
                { { QStringLiteral("layout"), QJsonObject{ { QStringLiteral("id"), QStringLiteral("L1") } } },
                  { QStringLiteral("role"), QStringLiteral("editor") } });
    window_->onServerHint(QJsonObject{ { QStringLiteral("kind"), QStringLiteral("layout") },
                                       { QStringLiteral("id"), QStringLiteral("L1") } });
    ASSERT_TRUE(waitFor([&] { return requestsTo("/api/layouts/L1") > before; }));
    window_->resumeLive(QStringLiteral("bld_pat_new"));
    ASSERT_TRUE(waitFor([&] {
        return std::any_of(http_.requests.cbegin(), http_.requests.cend(), [](const Request& r) {
            return r.path == "/api/layouts/L1" && r.authorization == "Bearer bld_pat_new";
        });
    }));
    http_.release("/api/layouts/L1");
    waitFor([] { return false; }, 400);
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-signin")));
    EXPECT_TRUE(live_->active());
    window_.reset();
}

namespace {

// The server has 20 part files this computer doesn't.
class MainWindowLiveDownloadCard : public MainWindowLive {
protected:
    static constexpr int kFiles = 20;
    static QString serverParts() {
        return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/server-parts");
    }
    void beforeOpen() override {
        // Files left by an earlier run would be skipped as up to date.
        QDir(serverParts()).removeRecursively();
        QJsonArray files;
        for (int i = 0; i < kFiles; ++i) {
            const QByteArray data = "<part>" + QByteArray::number(i) + "</part>";
            const QString path = QStringLiteral("dl/p%1.xml").arg(i);
            files.append(QJsonObject{
                { QStringLiteral("path"), path },
                { QStringLiteral("sha256"),
                  QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex()) },
                { QStringLiteral("size"), data.size() } });
            http_.replyRaw("/parts/libraries/club/" + path.toUtf8(), 200, data, "text/xml");
        }
        // A new hash every run, so nothing is skipped as already fetched.
        const QString hash = QUuid::createUuid().toString(QUuid::WithoutBraces);
        http_.reply("/api/parts/manifest", 200,
                    { { QStringLiteral("libraries"),
                        QJsonArray{ QJsonObject{ { QStringLiteral("slug"), QStringLiteral("club") },
                                                 { QStringLiteral("name"), QStringLiteral("Club parts") },
                                                 { QStringLiteral("urlPrefix"), QStringLiteral("/parts/libraries/club/") },
                                                 { QStringLiteral("hash"), hash } } } },
                      { QStringLiteral("customParts"), QJsonArray{} } });
        http_.reply("/api/parts/manifest/libraries/club", 200,
                    { { QStringLiteral("slug"), QStringLiteral("club") },
                      { QStringLiteral("urlPrefix"), QStringLiteral("/parts/libraries/club/") },
                      { QStringLiteral("files"), files } });
        // Write down what the download card says, every turn of the event loop.
        sampler_.setInterval(0);
        QObject::connect(&sampler_, &QTimer::timeout, [this] {
            for (QWidget* w : QApplication::allWidgets()) {
                if (w->objectName() != QStringLiteral("partsDownloadCard")) continue;
                auto* card = static_cast<ui::LoadingCard*>(w);
                const QString now = card->isVisibleTo(card->window())
                                        ? card->title() + QLatin1Char('|') + card->count()
                                        : QStringLiteral("hidden");
                if (seen_.isEmpty() || seen_.last() != now) seen_ << now;
            }
        });
        sampler_.start();
    }
    void TearDown() override {
        sampler_.stop();
        MainWindowLive::TearDown();
        QStandardPaths::setTestModeEnabled(true);
        QDir(serverParts()).removeRecursively();
        QStandardPaths::setTestModeEnabled(false);
    }
    int fileGets() const {
        int n = 0;
        for (const auto& r : http_.requests)
            if (r.path.startsWith("/parts/libraries/club/dl/")) ++n;
        return n;
    }
    QTimer sampler_;
    QStringList seen_;
};

}  // namespace

TEST_F(MainWindowLiveDownloadCard, DownloadingServerPartsShowsACountThenGoesAway) {
    auto* card = window_->findChild<ui::LoadingCard*>(QStringLiteral("partsDownloadCard"));
    ASSERT_NE(card, nullptr);
    ASSERT_TRUE(waitFor([&] { return fileGets() == kFiles && !card->isVisibleTo(window_.get()); }));
    waitFor([] { return false; }, 50);
    const QString all = seen_.join(QLatin1Char('\n'));
    EXPECT_TRUE(seen_.contains(QStringLiteral("Checking the server's parts…|"))) << all.toStdString();
    bool midway = false;
    for (const QString& s : seen_) {
        if (!s.startsWith(QStringLiteral("Downloading server parts…|"))) continue;
        const QString count = s.section(QLatin1Char('|'), 1);
        EXPECT_TRUE(count.endsWith(QStringLiteral(" of %1").arg(kFiles))) << all.toStdString();
        midway |= count != QStringLiteral("%1 of %1").arg(kFiles);
    }
    EXPECT_TRUE(midway) << all.toStdString();
    EXPECT_EQ(seen_.last(), QStringLiteral("hidden")) << all.toStdString();
}

// A server that suggests a newer app and lacks some features.
class MainWindowLiveOlderServer : public MainWindowLive {
protected:
    void beforeOpen() override {
        before_ = QCoreApplication::applicationVersion();
        QCoreApplication::setApplicationVersion(QStringLiteral("1.3.0"));
    }
    void TearDown() override {
        MainWindowLive::TearDown();
        QCoreApplication::setApplicationVersion(before_);
    }
    QString before_;
    sync::ServerInfo serverInfo() const override {
        sync::ServerInfo info;
        info.version = QStringLiteral("nightly-old");
        info.schemaVersion = 1;
        info.protocols = { QStringLiteral("y-websocket/1") };
        info.desktopMinimum = QStringLiteral("0.1.0");
        info.desktopRecommended = QStringLiteral("99.0.0");
        info.downloadUrl = QStringLiteral("https://example.org/get");
        info.features = QStringList{ QStringLiteral("liveSync"), QStringLiteral("signIn"), QStringLiteral("publish"),
                                     QStringLiteral("clubs"), QStringLiteral("venues"), QStringLiteral("uploadParts"),
                                     QStringLiteral("ownerTags"), QStringLiteral("partFilesWithToken") };
        return info;
    }
};

TEST_F(MainWindowLiveOlderServer, SaysToUpdateNamesWhatIsMissingAndDoesntAskForIt) {
    auto* notices = window_->notices();
    ASSERT_TRUE(notices->isShown(QStringLiteral("server-update")));
    QWidget* update = notices->card(QStringLiteral("server-update"));
    EXPECT_EQ(update->findChild<QLabel*>(QStringLiteral("NoticeTitle"))->text(),
              QStringLiteral("Please update Collaborative Brick Layout Designer"));
    EXPECT_TRUE(update->findChild<QLabel*>(QStringLiteral("NoticeText"))->text().contains(QStringLiteral("99.0.0")));

    ASSERT_TRUE(notices->isShown(QStringLiteral("server-features")));
    const QString text =
        notices->card(QStringLiteral("server-features"))->findChild<QLabel*>(QStringLiteral("NoticeText"))->text();
    EXPECT_TRUE(text.contains(QStringLiteral("• Getting the server's parts"))) << text.toStdString();
    EXPECT_TRUE(text.contains(QStringLiteral("• Your settings on every computer"))) << text.toStdString();
    EXPECT_FALSE(text.contains(QStringLiteral("venue library"))) << text.toStdString();
    // The live layout itself still works.
    EXPECT_EQ(session().status(), Status::Synced);
    // What the server lacks isn't asked for.
    waitFor([] { return false; }, 200);
    for (const auto& r : http_.requests) {
        EXPECT_FALSE(r.path.startsWith("/api/parts/manifest")) << r.path.toStdString();
        EXPECT_NE(r.path, QByteArray("/api/me/preferences"));
    }
}

// Saving a live layout as a file records which server layout it is.
TEST_F(MainWindowLive, AFileSavedWhileLiveNamesTheServerLayout) {
    const auto extras = window_->manifestExtras();
    ASSERT_TRUE(extras.source);
    EXPECT_EQ(extras.source->server, import::layoutServerBase(http_.base().toString()));
    EXPECT_EQ(extras.source->layoutId, QStringLiteral("L1"));
    EXPECT_EQ(extras.source->title, QStringLiteral("Show 2026"));
    const QDateTime at = QDateTime::fromString(extras.source->exportedAt, Qt::ISODateWithMs);
    ASSERT_TRUE(at.isValid()) << extras.source->exportedAt.toStdString();
    EXPECT_LT(qAbs(at.secsTo(QDateTime::currentDateTimeUtc())), 60);
}

// Disconnecting leaves a copy of the live layout open. A file saved from that
// copy still says which server layout it is a copy of, so opening it later
// offers the live version on the right server.
TEST_F(MainWindowLive, TheCopyLeftAfterDisconnectingStillNamesTheServerLayout) {
    for (QAction* a : window_->findChildren<QAction*>())
        if (QString(a->text()).remove(QLatin1Char('&')) == QStringLiteral("Disconnect")) a->trigger();
    ASSERT_FALSE(live_->active());
    const auto extras = window_->manifestExtras();
    ASSERT_TRUE(extras.source);
    EXPECT_EQ(extras.source->server, import::layoutServerBase(http_.base().toString()));
    EXPECT_EQ(extras.source->layoutId, QStringLiteral("L1"));
    EXPECT_EQ(extras.source->title, QStringLiteral("Show 2026"));
    // Saved and read back: the file names it.
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("copy.bld-layout"));
    QString error;
    ASSERT_TRUE(import::writeLayoutFile(*view_->currentMap(), path, &error, nullptr, {}, extras)) << error.toStdString();
    const auto read = import::readLayoutFile(path, dir.path());
    ASSERT_TRUE(read.source);
    EXPECT_EQ(read.source->layoutId, QStringLiteral("L1"));
}

// File > Servers…, Sign Out on the server the layout is live on: the layout
// stops being live (it used to go on with the sign-in that was given up, and
// nothing said so). A card says why; the copy stays open, unsaved, and still
// knows which server layout it came from.
TEST_F(MainWindowLive, SigningOutOfTheLiveLayoutsServerEndsLiveAndSaysSo) {
    tokens_->save(http_.base(), QStringLiteral("bld_pat_test"));
    QAction* servers = window_->findChild<QAction*>(QStringLiteral("manageServers"));
    ASSERT_NE(servers, nullptr);
    Answers answers{ { [&](QWidget* w) {
        auto* d = qobject_cast<sync::ServersDialog*>(w);
        ASSERT_NE(d, nullptr) << w->metaObject()->className();
        d->signOut(http_.base());
        QMetaObject::invokeMethod(d, "reject", Qt::QueuedConnection);
    } } };
    answers.during([&] { servers->trigger(); });
    EXPECT_EQ(answers.unexpected, 0);
    ASSERT_TRUE(waitFor([&] { return !live_->active(); }));
    EXPECT_TRUE(tokens_->tokens.isEmpty());
    ASSERT_TRUE(window_->notices()->isShown(QStringLiteral("live-signed-out")));
    auto* card = window_->notices()->card(QStringLiteral("live-signed-out"));
    EXPECT_EQ(card->findChild<QLabel*>(QStringLiteral("NoticeTitle"))->text(), QStringLiteral("This layout is no longer live"));
    EXPECT_TRUE(card->findChild<QLabel*>(QStringLiteral("NoticeText"))->text().startsWith(QStringLiteral("You’re no longer signed in to ")))
        << card->findChild<QLabel*>(QStringLiteral("NoticeText"))->text().toStdString();
    EXPECT_FALSE(window_->windowTitle().contains(QStringLiteral("Live on"))) << window_->windowTitle().toStdString();
    ASSERT_NE(view_->currentMap(), nullptr);
    EXPECT_FALSE(view_->undoStack()->isClean());
    const auto extras = window_->manifestExtras();
    ASSERT_TRUE(extras.source);
    EXPECT_EQ(extras.source->layoutId, QStringLiteral("L1"));
    ASSERT_TRUE(waitFor([&] { return ws_.peers.empty(); }));
}

// Closing Servers… with the sign-in as it was changes nothing: still live, no card.
TEST_F(MainWindowLive, ClosingServersWithTheSignInAsItWasStaysLive) {
    tokens_->save(http_.base(), QStringLiteral("bld_pat_test"));
    QAction* servers = window_->findChild<QAction*>(QStringLiteral("manageServers"));
    ASSERT_NE(servers, nullptr);
    Answers answers{ { [&](QWidget* w) { QMetaObject::invokeMethod(w, "reject", Qt::QueuedConnection); } } };
    answers.during([&] { servers->trigger(); });
    waitFor([] { return false; }, 200);
    EXPECT_TRUE(live_->active());
    EXPECT_EQ(session().status(), Status::Synced);
    EXPECT_FALSE(window_->notices()->isShown(QStringLiteral("live-signed-out")));
}

TEST_F(MainWindowLive, AServerFromBeforeTheChecksAsksNothing) {
    // No "please update"; only a quiet note that it may not do everything.
    EXPECT_FALSE(window_->notices()->isShown(QStringLiteral("server-update")));
    ASSERT_TRUE(window_->notices()->isShown(QStringLiteral("server-features")));
    EXPECT_EQ(window_->notices()->card(QStringLiteral("server-features"))->findChild<QLabel*>(QStringLiteral("NoticeTitle"))->text(),
              QStringLiteral("This server may not do everything yet"));
}

namespace {

// Two servers: the club's is Main; the layout is live on the other one.
class MainWindowLiveElsewhere : public MainWindowLive {
protected:
    void beforeOpen() override {
        sync::ServerList list;
        list.add(main_.base(), QStringLiteral("Train club"));
        list.add(http_.base(), QStringLiteral("Show hall"));
        list.save();
        tokens_->save(main_.base(), QStringLiteral("bld_pat_main"));
        tokens_->save(http_.base(), QStringLiteral("bld_pat_test"));
        main_.reply("/api/me/preferences", 200,
                    { { QStringLiteral("prefs"), QJsonObject{} }, { QStringLiteral("updatedAt"), QJsonValue() } });
    }
    FakeHttp main_;
};

}  // namespace

TEST_F(MainWindowLiveElsewhere, SettingsFollowTheMainServerWithItsOwnToken) {
    ASSERT_TRUE(waitFor([&] {
        return std::any_of(main_.requests.cbegin(), main_.requests.cend(),
                           [](const auto& r) { return r.path == "/api/me/preferences"; });
    }));
    for (const auto& r : main_.requests) EXPECT_EQ(r.authorization, QByteArray("Bearer bld_pat_main")) << r.path.toStdString();
    // The live server is never asked for settings, nor sent Main's token.
    waitFor([] { return false; }, 200);
    for (const auto& r : http_.requests) {
        EXPECT_NE(r.path, QByteArray("/api/me/preferences"));
        EXPECT_TRUE(r.authorization.isEmpty() || r.authorization == "Bearer bld_pat_test") << r.path.toStdString();
    }
    for (const QString& h : ws_.authHeaders) EXPECT_EQ(h, QStringLiteral("Bearer bld_pat_test"));
}

TEST_F(MainWindowLiveElsewhere, TheWindowSaysWhichServerItIsLiveOnAndRemembersTheLayout) {
    EXPECT_TRUE(window_->windowTitle().contains(QStringLiteral("Live on Show hall"))) << window_->windowTitle().toStdString();
    bool status = false;
    for (QLabel* l : window_->findChildren<QLabel*>()) status |= l->text().startsWith(QStringLiteral("Live on Show hall: "));
    EXPECT_TRUE(status);
    // Said once: no "Connected to Show hall" beside "Live on Show hall: …".
    auto* serverStatus = window_->findChild<QToolButton*>(QStringLiteral("serverStatus"));
    ASSERT_TRUE(serverStatus);
    EXPECT_TRUE(serverStatus->isHidden() || !serverStatus->text().contains(QStringLiteral("Show hall")))
        << serverStatus->text().toStdString();
    const sync::ServerList list = sync::ServerList::load();
    const sync::ServerEntry* live = list.find(http_.base());
    ASSERT_NE(live, nullptr);
    ASSERT_EQ(live->recent.size(), 1);
    EXPECT_EQ(live->recent.first().id, QStringLiteral("L1"));
    EXPECT_EQ(live->recent.first().title, QStringLiteral("Show 2026"));
    EXPECT_TRUE(list.find(main_.base())->recent.isEmpty());
    EXPECT_EQ(list.lastUsed()->url, http_.base());
    EXPECT_EQ(list.settingsAccount(), main_.base());
}

namespace {

// A keychain that answers only when told (it may be asking the person).
class SlowTokenStore : public sync::MemoryTokenStore {
public:
    void load(const QUrl& server, std::function<void(const QString&)> done) override {
        waiting.push_back([this, server, done = std::move(done)] { done(tokens.value(keyFor(server))); });
    }
    void answer() {
        for (auto& w : std::exchange(waiting, {})) w();
    }
    std::vector<std::function<void()>> waiting;
};

class MainWindowLiveSlowKeychain : public MainWindowLiveElsewhere {
protected:
    void beforeOpen() override {
        auto slow = std::make_shared<SlowTokenStore>();
        slow_ = slow.get();
        tokens_ = slow;
        MainWindowLiveElsewhere::beforeOpen();
    }
    SlowTokenStore* slow_ = nullptr;
};

}  // namespace

// The window closes while the keychain is still looking up Main's token
// for settings: its answer, when it comes, is ignored.
TEST_F(MainWindowLiveSlowKeychain, AKeychainAnswerAfterTheWindowClosedIsIgnored) {
    ASSERT_TRUE(waitFor([&] { return !slow_->waiting.empty(); }));
    window_.reset();
    slow_->answer();
    waitFor([] { return false; }, 200);
    for (const auto& r : main_.requests) EXPECT_NE(r.path, QByteArray("/api/me/preferences"));
}

TEST_F(MainWindowLive, LiveOnTheOnlyServerItBecomesMainAndKeepsItsSettings) {
    const sync::ServerList list = sync::ServerList::load();
    ASSERT_EQ(list.servers().size(), 1);
    EXPECT_EQ(list.settingsAccount(), http_.base());
    ASSERT_TRUE(waitFor([&] {
        return std::any_of(http_.requests.cbegin(), http_.requests.cend(),
                           [](const auto& r) { return r.path == "/api/me/preferences"; });
    }));
}

// The server's merge guard closes the socket (1008 layout_merge_refused):
// no reconnecting, the window says why in plain words, and the layout with
// my edits stays open as an unsaved copy that File > Save keeps.
TEST_F(MainWindowLive, ARefusedMergeKeepsMyCopyOpenUnsavedAndSaveKeepsIt) {
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(0, 8) } }));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(0, 8); }));
    // Another edit, and the server refuses it.
    core::Map& now = *view_->currentMap();
    const QPointF other = brickAt(now, 1).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(now, { { brickRef(now, 1), other, other + QPointF(16, 0) } }));
    const std::size_t connections = ws_.authHeaders.size();

    Answers closed{ { box(QStringLiteral("Nothing is lost: your copy stays open here"), QStringLiteral("OK")) } };
    closed.during([&] {
        ws_.dropAll(QWebSocketProtocol::CloseCodePolicyViolated, QStringLiteral("layout_merge_refused"));
        ASSERT_TRUE(waitFor([&] { return closed.done() && !live_->active(); }));
    });
    EXPECT_EQ(closed.unexpected, 0);

    // It doesn't reconnect (the reconnect delay here is 50 ms).
    waitFor([] { return false; }, 400);
    EXPECT_EQ(ws_.authHeaders.size(), connections);
    EXPECT_TRUE(ws_.peers.empty());

    // My edits are still here, and the copy is unsaved.
    ASSERT_NE(view_->currentMap(), nullptr);
    EXPECT_EQ(brickAt(*view_->currentMap(), 0).displayArea, original_.translated(0, 8));
    EXPECT_EQ(brickAt(*view_->currentMap(), 1).displayArea.topLeft(), other + QPointF(16, 0));
    EXPECT_FALSE(view_->undoStack()->isClean());
    EXPECT_TRUE(window_->windowTitle().contains(QStringLiteral(" *"))) << window_->windowTitle().toStdString();
    EXPECT_FALSE(window_->windowTitle().contains(QStringLiteral("Live on"))) << window_->windowTitle().toStdString();

    // File > Save asks where (it's no longer a server layout) and keeps it.
    QAction* save = nullptr;
    for (QAction* a : window_->findChildren<QAction*>())
        if (a->text() == QStringLiteral("&Save")) save = a;
    ASSERT_NE(save, nullptr);
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("kept.bld-layout"));
    Answers saving{ { chooseFile(path) } };
    saving.during([&] {
        QTimer::singleShot(0, save, &QAction::trigger);
        ASSERT_TRUE(waitFor([&] { return saving.done() && QFile::exists(path) && view_->undoStack()->isClean(); }));
    });
    EXPECT_EQ(saving.unexpected, 0);
    EXPECT_FALSE(window_->windowTitle().contains(QStringLiteral(" *"))) << window_->windowTitle().toStdString();
    const auto saved = import::readLayoutFile(path, dir.filePath(QStringLiteral("assets")));
    ASSERT_TRUE(saved.ok()) << saved.error.toStdString();
    EXPECT_EQ(brickAt(*saved.map, 0).displayArea, original_.translated(0, 8));
    EXPECT_EQ(brickAt(*saved.map, 1).displayArea.topLeft(), other + QPointF(16, 0));
}

namespace {
QJsonObject layoutRole(const char* role) {
    return { { QStringLiteral("layout"), QJsonObject{ { QStringLiteral("id"), QStringLiteral("L1") } } },
             { QStringLiteral("role"), QLatin1String(role) } };
}
}  // namespace

// A club admin lowers my role while the layout is open (web #368: the
// server keeps the connection but drops my edits). The club hint makes the
// window ask again: it becomes view only, says so, and puts back an edit
// instead of sending it. Raised again, my edits reach the server.
TEST_F(MainWindowLive, ARoleLoweredWhileOpenMakesItViewOnlyAndRaisedAgainEditable) {
    auto* notices = window_->findChild<ui::NoticeArea*>();
    ASSERT_NE(notices, nullptr);
    ws_.dropEdits = true;
    http_.reply("/api/layouts/L1", 200, layoutRole("viewer"));
    window_->onServerHint(QJsonObject{ { QStringLiteral("kind"), QStringLiteral("club") },
                                       { QStringLiteral("action"), QStringLiteral("update:members") } });
    ASSERT_TRUE(waitFor([&] { return live_->readOnly() && session().status() == Status::Synced; }));
    EXPECT_TRUE(live_->active());
    EXPECT_TRUE(notices->isShown(QStringLiteral("live-access")));
    EXPECT_TRUE(live_->statusText().contains(QStringLiteral("view only"))) << live_->statusText().toStdString();
    // The server's layout, as it was: nothing of mine was dropped.
    EXPECT_EQ(brickAt(*view_->currentMap(), 0).displayArea, original_);

    // An edit (a menu command) is put back, not sent.
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return brickAt(*view_->currentMap(), 0).displayArea == original_; }));
    EXPECT_EQ(brickArea(ws_.doc, 0), original_);

    // Raised again (a share on top of the role): my edits go to everyone.
    ws_.dropEdits = false;
    http_.clear("/api/layouts/L1");
    http_.reply("/api/layouts/L1", 200, layoutRole("editor"));
    window_->onServerHint(QJsonObject{ { QStringLiteral("kind"), QStringLiteral("layout") },
                                       { QStringLiteral("id"), QStringLiteral("L1") } });
    ASSERT_TRUE(waitFor([&] { return !live_->readOnly(); }));
    EXPECT_FALSE(live_->statusText().contains(QStringLiteral("view only")));
    core::Map& now = *view_->currentMap();
    const QPointF from = brickAt(now, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(now, { { brickRef(now, 0), from, from + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
}

// Lowered before this desktop heard of it: the edit made meanwhile went to
// the server, which dropped it. Once it knows, it stays live as a viewer
// (full review area 4, Bug 11: the session used to end, with one message
// nested in another), and a notice offers to save the edit it didn't take
// as a new layout.
TEST_F(MainWindowLive, ARoleLoweredUnheardStaysLiveAndOffersTheDroppedEditForSaving) {
    // Taken: before the change.
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(0, 8) } }));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(0, 8); }));
    // Lowered: the next edit is sent and dropped.
    ws_.dropEdits = true;
    core::Map& now = *view_->currentMap();
    const QPointF other = brickAt(now, 1).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(now, { { brickRef(now, 1), other, other + QPointF(16, 0) } }));
    waitFor([] { return false; }, 150);
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_);

    // The connection drops and comes back: back in step, it asks again.
    http_.reply("/api/layouts/L1", 200, layoutRole("viewer"));
    auto* notices = window_->findChild<ui::NoticeArea*>();
    Answers none;
    none.during([&] {
        ws_.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
        ASSERT_TRUE(waitFor([&] { return notices->isShown(QStringLiteral("live-not-taken")); }, 8000));
    });
    EXPECT_EQ(none.unexpected, 0);
    // Still live, viewing the server's copy.
    EXPECT_TRUE(live_->active());
    EXPECT_TRUE(live_->readOnly());
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced; }));
    ASSERT_TRUE(waitFor([&] { return view_->currentMap() && brickAt(*view_->currentMap(), 1).displayArea == otherOriginal_; }));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_);
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-access")));
    // The edit it didn't take is kept for saving.
    ASSERT_TRUE(session().notTaken().has_value());
    const auto kept = sync::merge::mapOf(*session().notTaken());
    ASSERT_NE(kept, nullptr);
    EXPECT_EQ(brickAt(*kept, 1).displayArea.topLeft(), other + QPointF(16, 0));
    // Let Them Go: gone.
    QPushButton* letGo = nullptr;
    for (auto* b : notices->card(QStringLiteral("live-not-taken"))->findChildren<QPushButton*>())
        if (b->text() == QStringLiteral("Let Them Go")) letGo = b;
    ASSERT_NE(letGo, nullptr);
    letGo->click();
    EXPECT_TRUE(waitFor([&] { return !session().notTaken().has_value(); }));
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-not-taken")));
}

namespace {
QAction* actionNamed(QWidget* window, const QString& text) {
    for (QAction* a : window->findChildren<QAction*>())
        if (a->text() == text) return a;
    return nullptr;
}
}  // namespace

// Disconnected with offline edits, then the same layout opened again: they
// come back, and (nothing clashes) go to the server without asking.
TEST_F(MainWindowLive, OfflineEditsComeBackWhenTheLayoutIsOpenedAgain) {
    ws_.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
    ASSERT_TRUE(waitFor([&] { return session().status() != Status::Synced; }));
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return session().offlineEdits().has_value(); }));
    QAction* disconnect = actionNamed(window_.get(), QStringLiteral("Dis&connect"));
    ASSERT_NE(disconnect, nullptr);
    disconnect->trigger();
    EXPECT_FALSE(live_->active());
    EXPECT_FALSE(disconnect->isEnabled());
    waitFor([] { return false; }, 150);
    EXPECT_EQ(brickArea(ws_.doc, 0), original_);

    Answers answers{ {} };
    answers.during([&] {
        window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L1"),
                            QStringLiteral("Show 2026"), false, serverInfo() });
        ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); }));
    });
    EXPECT_EQ(answers.unexpected, 0);
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    EXPECT_TRUE(disconnect->isEnabled());
}

// From a layout on one server to a layout on another: the first is left
// (its connection closed, nothing more sent to it), and edits go only to
// the second, as the second's own layout.
TEST_F(MainWindowLive, OpeningALayoutOnAnotherServerLeavesTheFirst) {
    FakeHttp otherHttp;
    FakeServer otherWs;
    otherWs.remoteEdit([](core::Map& s) { brickAt(s, 0).displayArea.translate(0, 40); });
    otherHttp.upgrade = [&](QTcpSocket* s) { otherWs.take(s); };
    const QRectF otherArea = brickArea(otherWs.doc, 0);

    window_->openLive({ otherHttp.base(), QStringLiteral("bld_pat_other"), QStringLiteral("L2"),
                        QStringLiteral("Club table"), false, serverInfo() });
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && !otherWs.peers.empty(); }));
    ASSERT_TRUE(waitFor([&] { return ws_.peers.empty(); }));
    ASSERT_TRUE(waitFor([&] { return view_->currentMap() && brickAt(*view_->currentMap(), 0).displayArea == otherArea; }));
    EXPECT_EQ(otherWs.authHeaders.back(), QStringLiteral("Bearer bld_pat_other"));

    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return brickArea(otherWs.doc, 0) == otherArea.translated(8, 0); }));
    waitFor([] { return false; }, 150);
    EXPECT_EQ(brickArea(ws_.doc, 0), original_);
    EXPECT_TRUE(ws_.peers.empty());
    EXPECT_TRUE(window_->windowTitle().contains(QStringLiteral("Club table"))) << window_->windowTitle().toStdString();
    window_.reset();  // before the other server goes
}

namespace {
// A part with a picture in `dir` (a server's parts folder, say).
void writeServerPart(const QString& dir, const QString& name) {
    ASSERT_TRUE(QDir().mkpath(dir));
    QFile f(dir + QLatin1Char('/') + name + QStringLiteral(".xml"));
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write("<part><Author>t</Author></part>");
    f.close();
    QImage img(16, 16, QImage::Format_ARGB32);
    img.fill(Qt::red);
    ASSERT_TRUE(img.save(dir + QLatin1Char('/') + name + QStringLiteral(".png"), "PNG"));
}
int partsIn(const core::Map& m) {
    int n = 0;
    for (const auto& l : m.layers())
        if (l->kind() == core::LayerKind::Brick) n += static_cast<int>(static_cast<const core::LayerBrick&>(*l).bricks.size());
    return n;
}
}  // namespace

// Live on one server, a part only another of your servers has can't go in the
// layout (nobody else there could see it): not from the Parts panel, not
// inside a module, not pasted. The status bar says why, naming the server,
// in a short phrase a narrow window doesn't cut off; the whole reason is
// its tooltip, for as long as the phrase is there.
// This server's own parts, and one both servers have, are placed as ever; and
// once the layout is no longer live, so is the other server's.
TEST_F(MainWindowLive, APartOnlyAnotherServerHasIsntPlacedWhileLiveAndTheStatusBarSaysWhy) {
    QTemporaryDir root;
    const QString base = root.path() + QStringLiteral("/server-parts/");
    const QString here = sync::ServerList::folderName(http_.base());
    writeServerPart(base + QStringLiteral("friend.example/custom"), QStringLiteral("FRIENDPART"));
    writeServerPart(base + QStringLiteral("friend.example/custom"), QStringLiteral("BOTHPART"));
    writeServerPart(base + here + QStringLiteral("/custom"), QStringLiteral("HEREPART"));
    writeServerPart(base + here + QStringLiteral("/custom"), QStringLiteral("BOTHPART"));
    parts_.addSearchPath(base + QStringLiteral("friend.example"));
    parts_.addSearchPath(base + here);
    parts_.scan();
    {
        sync::ServerList list = sync::ServerList::load();
        list.add(QUrl(QStringLiteral("https://friend.example")), QStringLiteral("Sam’s server"));
        list.save();
    }
    core::Map& m = *view_->currentMap();
    const int before = partsIn(m);
    const QString why = QStringLiteral("This part is on another server (Sam’s server). It can’t go in this live layout, "
                                       "because nobody else here could see it.");

    view_->addPartAtViewCenter(QStringLiteral("FRIENDPART"));
    EXPECT_EQ(partsIn(m), before);
    const QString brief = QStringLiteral("This part is on another server (Sam’s server).");
    EXPECT_EQ(window_->statusBar()->currentMessage(), brief);
    EXPECT_EQ(window_->statusBar()->toolTip(), why);
    // The phrase fits a narrow window whole (the reason didn't: it was cut off mid-sentence).
    EXPECT_LT(window_->statusBar()->fontMetrics().horizontalAdvance(brief), 480);
    EXPECT_GT(window_->statusBar()->fontMetrics().horizontalAdvance(why), 480);
    window_->statusBar()->clearMessage();
    // The tooltip goes with the phrase.
    EXPECT_TRUE(window_->statusBar()->toolTip().isEmpty());

    view_->addPartAtViewCenter(QStringLiteral("HEREPART"));
    view_->addPartAtViewCenter(QStringLiteral("BOTHPART"));
    EXPECT_EQ(partsIn(m), before + 2);
    EXPECT_NE(window_->statusBar()->currentMessage(), brief);
    EXPECT_TRUE(window_->statusBar()->toolTip().isEmpty());

    // A module with the other server's part in it.
    core::Map module;
    auto layer = std::make_unique<core::LayerBrick>();
    core::Brick b;
    b.guid = QStringLiteral("mod-1");
    b.partNumber = QStringLiteral("FRIENDPART");
    b.displayArea = QRectF(0, 0, 2, 2);
    layer->bricks.push_back(b);
    module.layers().push_back(std::move(layer));
    EXPECT_FALSE(view_->placeModule(module, QStringLiteral("Yard"), QString(), QPointF(0, 0)));
    EXPECT_EQ(partsIn(m), before + 2);
    EXPECT_EQ(window_->statusBar()->currentMessage(), QStringLiteral("This module has parts on another server (Sam’s server)."));
    EXPECT_EQ(window_->statusBar()->toolTip(),
              QStringLiteral("This module has parts that are on another server (Sam’s server). It can’t go in this live "
                             "layout, because nobody else here could see them."));
    // Another message takes the phrase's place: its tooltip goes too.
    window_->statusBar()->showMessage(QStringLiteral("Saved"));
    EXPECT_TRUE(window_->statusBar()->toolTip().isEmpty());

    // No longer live: the copy here is yours alone, and takes any part.
    for (QAction* a : window_->findChildren<QAction*>())
        if (QString(a->text()).remove(QLatin1Char('&')) == QStringLiteral("Disconnect")) a->trigger();
    ASSERT_FALSE(live_->active());
    view_->addPartAtViewCenter(QStringLiteral("FRIENDPART"));
    EXPECT_EQ(partsIn(*view_->currentMap()), before + 3);
}

// Save to Server with parts that only another of your servers has: before the
// layout is sent, a box says how many, from where, and that people on the
// server it is going to will see them as missing; Cancel leaves it unsent,
// Save Anyway sends it. Parts the server has itself aren't counted, and a
// layout without such parts is saved without a question.
TEST_F(MainWindowLive, SavingToAServerWarnsAboutPartsOnlyAnotherServerHas) {
    QTemporaryDir root;
    const QString base = root.path() + QStringLiteral("/server-parts/");
    writeServerPart(base + QStringLiteral("friend.example/custom"), QStringLiteral("FRIENDPART"));
    writeServerPart(base + QStringLiteral("friend.example/custom"), QStringLiteral("SHAREDPART"));
    parts_.addSearchPath(base + QStringLiteral("friend.example"));
    parts_.scan();
    {
        sync::ServerList list = sync::ServerList::load();
        list.add(QUrl(QStringLiteral("https://friend.example")), QStringLiteral("Sam’s server"));
        list.rename(http_.base(), QStringLiteral("Train club"));
        list.save();
    }
    // A copy of my own, no longer live.
    for (QAction* a : window_->findChildren<QAction*>())
        if (QString(a->text()).remove(QLatin1Char('&')) == QStringLiteral("Disconnect")) a->trigger();
    ASSERT_FALSE(live_->active());
    const auto catalogAsks = [&] {
        int n = 0;
        for (const auto& r : http_.requests) n += r.path == "/api/parts/catalog";
        return n;
    };
    std::optional<bool> go;
    const auto check = [&] {
        go.reset();
        window_->confirmOtherServerParts(http_.base(), QStringLiteral("bld_pat_test"), window_.get(), [&](bool g) { go = g; });
    };

    // Nothing from another server: saved without a question, and the server isn't even asked.
    {
        Answers none{ {} };
        none.during([&] {
            check();
            ASSERT_TRUE(waitFor([&] { return go.has_value(); }));
        });
        EXPECT_EQ(none.unexpected, 0);
        EXPECT_EQ(go, true);
        EXPECT_EQ(catalogAsks(), 0);
    }

    view_->addPartAtViewCenter(QStringLiteral("FRIENDPART"));
    view_->addPartAtViewCenter(QStringLiteral("FRIENDPART"));
    view_->addPartAtViewCenter(QStringLiteral("SHAREDPART"));
    // The club's own catalog has SHAREDPART (never downloaded here), not FRIENDPART.
    http_.reply("/api/parts/catalog", 200,
                { { QStringLiteral("parts"),
                    QJsonArray{ QJsonObject{ { QStringLiteral("key"), QStringLiteral("SHAREDPART") },
                                             { QStringLiteral("partNumber"), QStringLiteral("SHAREDPART") } } } } });
    QString said, more;
    QStringList buttons;
    const auto answer = [&](const QString& button) {
        return [&, button](QWidget* w) {
            auto* b = qobject_cast<QMessageBox*>(w);
            ASSERT_NE(b, nullptr) << w->metaObject()->className();
            EXPECT_EQ(b->objectName(), QStringLiteral("otherServerPartsWarning"));
            said = b->text();
            more = b->informativeText();
            buttons.clear();
            for (auto* p : b->findChildren<QPushButton*>()) buttons << QString(p->text()).remove(QLatin1Char('&'));
            press(button)(w);
        };
    };
    {
        Answers cancel{ { answer(QStringLiteral("Cancel")) } };
        cancel.during([&] {
            check();
            ASSERT_TRUE(waitFor([&] { return go.has_value() && cancel.done(); }));
        });
        EXPECT_EQ(cancel.unexpected, 0);
        EXPECT_EQ(go, false);
    }
    // Two placed parts, from the server as it is named in Servers, to the server by its name.
    EXPECT_TRUE(said.startsWith(QStringLiteral("2 part"))) << said.toStdString();
    EXPECT_TRUE(said.contains(QStringLiteral("in this layout come from Sam’s server. People on Train club will see them as missing.")))
        << said.toStdString();
    EXPECT_EQ(more, QStringLiteral("You can save anyway, or cancel and replace those parts first."));
    EXPECT_TRUE(buttons.contains(QStringLiteral("Save Anyway")) && buttons.contains(QStringLiteral("Cancel")))
        << buttons.join(QLatin1Char(',')).toStdString();
    {
        Answers save{ { answer(QStringLiteral("Save Anyway")) } };
        save.during([&] {
            check();
            ASSERT_TRUE(waitFor([&] { return go.has_value() && save.done(); }));
        });
        EXPECT_EQ(go, true);
    }

    // The server can't be asked: go by what is on this computer (all three).
    http_.clear("/api/parts/catalog");
    http_.reply("/api/parts/catalog", 500, { { QStringLiteral("error"), QStringLiteral("internal") } });
    {
        Answers cancel{ { answer(QStringLiteral("Cancel")) } };
        cancel.during([&] {
            check();
            ASSERT_TRUE(waitFor([&] { return go.has_value() && cancel.done(); }));
        });
        EXPECT_EQ(go, false);
        EXPECT_TRUE(said.startsWith(QStringLiteral("3 part"))) << said.toStdString();
    }

    // Saving to the server those parts came from: nothing to warn about.
    {
        Answers none{ {} };
        none.during([&] {
            go.reset();
            window_->confirmOtherServerParts(QUrl(QStringLiteral("https://friend.example")), QStringLiteral("t"), window_.get(),
                                             [&](bool g) { go = g; });
            ASSERT_TRUE(waitFor([&] { return go.has_value(); }));
        });
        EXPECT_EQ(none.unexpected, 0);
        EXPECT_EQ(go, true);
    }
}

// File > Servers…, Remove with "Also remove the parts downloaded from …":
// the removed server's parts leave the parts library and the Parts panel at
// once, while the window is still open, and its folder is gone.
TEST_F(MainWindowLive, RemovingAServerWithItsDownloadsDropsItsPartsFromThePartsPanelAtOnce) {
    const QUrl gone(QStringLiteral("https://friend.example"));
    const QStringList data = sync::ServerList::dataFolders(gone);
    for (const QString& f : data) QDir(f).removeRecursively();
    writeServerPart(data[0] + QStringLiteral("/custom"), QStringLiteral("FRIENDPART"));
    {
        sync::ServerList list = sync::ServerList::load();
        list.add(gone, QStringLiteral("Sam’s server"));
        list.save();
    }
    QSettings().setValue(QStringLiteral("partsLibrary/userPaths"), QStringList{ data[0] });
    ASSERT_TRUE(QMetaObject::invokeMethod(window_.get(), "onReloadLibrary"));
    ASSERT_TRUE(parts_.metadata(QStringLiteral("FRIENDPART")));
    auto* browser = window_->findChild<ui::PartsBrowser*>();
    ASSERT_NE(browser, nullptr);
    const auto listed = [&] {
        for (auto* grid : browser->findChildren<QListWidget*>())
            for (int i = 0; i < grid->count(); ++i)
                if (grid->item(i)->toolTip().startsWith(QStringLiteral("FRIENDPART"), Qt::CaseInsensitive)) return true;
        return false;
    };
    ASSERT_TRUE(listed());

    QAction* servers = window_->findChild<QAction*>(QStringLiteral("manageServers"));
    ASSERT_NE(servers, nullptr);
    bool inLibraryAfter = true, listedAfter = true;
    Answers answers{ { [&](QWidget* w) {
        auto* d = qobject_cast<sync::ServersDialog*>(w);
        ASSERT_NE(d, nullptr) << w->metaObject()->className();
        EXPECT_FALSE(d->removeDataOffer(gone).isEmpty());
        d->removeServer(gone, true);
        // At once: the window is still open.
        inLibraryAfter = parts_.metadata(QStringLiteral("FRIENDPART")).has_value();
        listedAfter = listed();
        QMetaObject::invokeMethod(d, "reject", Qt::QueuedConnection);
    } } };
    answers.during([&] { servers->trigger(); });
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_FALSE(inLibraryAfter);
    EXPECT_FALSE(listedAfter);
    EXPECT_FALSE(QDir(data[0]).exists());
    EXPECT_FALSE(QSettings().value(QStringLiteral("partsLibrary/userPaths")).toStringList().contains(data[0]));
    // The layout live on the other server carries on.
    EXPECT_TRUE(live_->active());
    QSettings().remove(QStringLiteral("partsLibrary/userPaths"));
}

// Removing the server a layout is live on, downloads and all: the layout
// lets go of its copy there first and stays open as an unsaved copy, with
// the card that says why; the server's live copies are gone from this computer.
TEST_F(MainWindowLive, RemovingTheLiveLayoutsServerWithItsDownloadsEndsLiveFirst) {
    tokens_->save(http_.base(), QStringLiteral("bld_pat_test"));
    const QStringList data = sync::ServerList::dataFolders(http_.base());
    // The live layout's copy (its folder is made on the first save there).
    ASSERT_TRUE(QDir().mkpath(data[1] + QStringLiteral("/L1")));
    {
        QFile copy(data[1] + QStringLiteral("/L1/layout.bbm"));
        ASSERT_TRUE(copy.open(QIODevice::WriteOnly));
        copy.write("x");
    }
    QAction* servers = window_->findChild<QAction*>(QStringLiteral("manageServers"));
    ASSERT_NE(servers, nullptr);
    Answers answers{ { [&](QWidget* w) {
        auto* d = qobject_cast<sync::ServersDialog*>(w);
        ASSERT_NE(d, nullptr) << w->metaObject()->className();
        d->removeServer(http_.base(), true);
        EXPECT_FALSE(live_->active());
        QMetaObject::invokeMethod(d, "reject", Qt::QueuedConnection);
    } } };
    answers.during([&] { servers->trigger(); });
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_FALSE(live_->active());
    EXPECT_TRUE(window_->notices()->isShown(QStringLiteral("live-signed-out")));
    ASSERT_NE(view_->currentMap(), nullptr);
    EXPECT_FALSE(view_->undoStack()->isClean());
    waitFor([] { return false; }, 200);
    EXPECT_FALSE(QDir(data[1]).exists());
    EXPECT_TRUE(sync::ServerList::load().isEmpty());
}

// The "Live layout closed" box, one test per ending. Each is one plain
// message of whole sentences. It used to be the ending's words dropped into
// "The server ended the live session (…). The layout stays open here as an
// unsaved copy.", which read as one message inside another and said
// "unsaved copy" twice for a refused merge.

// Removed from the layout while it's open (a club admin took the role, the
// owner stopped sharing).
TEST_F(MainWindowLive, ClosedBecauseAccessWasTakenAway) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(4404, QStringLiteral("access_revoked"), said));
    EXPECT_EQ(said.text, QStringLiteral("You can't open this layout any more: it was deleted, or its owner or a club admin "
                                        "changed who can open it.")
                             + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

// The same words when the server only says it can't find it.
TEST_F(MainWindowLive, ClosedBecauseTheServerNoLongerFindsIt) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(4404, QStringLiteral("not_found"), said));
    EXPECT_TRUE(said.text.startsWith(QStringLiteral("You can't open this layout any more: "))) << said.text.toStdString();
    EXPECT_TRUE(said.text.endsWith(kept())) << said.text.toStdString();
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

TEST_F(MainWindowLive, ClosedBecauseTheLayoutWasDeleted) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(4404, QStringLiteral("layout_deleted"), said));
    EXPECT_EQ(said.text, QStringLiteral("This layout was deleted on the server.") + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

// (What the copy is good for afterwards: ARefusedMergeKeepsMyCopyOpenUnsavedAndSaveKeepsIt.)
TEST_F(MainWindowLive, ClosedBecauseAMergeWasRefused) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(QWebSocketProtocol::CloseCodePolicyViolated, QStringLiteral("layout_merge_refused"), said));
    EXPECT_EQ(said.text,
              QStringLiteral("Your latest changes weren't taken, because they looked like another layout's parts being merged "
                             "into this one, so the layout is no longer live here. Nothing is lost: your copy stays open "
                             "here, unsaved. Save it (File > Save As) and tell the site admin."));
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

TEST_F(MainWindowLive, ClosedBecauseTheAccountIsBeingDeleted) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(QWebSocketProtocol::CloseCodePolicyViolated, QStringLiteral("account_pending_deletion"), said));
    EXPECT_EQ(said.text, QStringLiteral("This account is being deleted, so the layout is no longer live here. To keep the "
                                        "account, sign in on the website before the date in your email, then open the "
                                        "layout again.")
                             + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

TEST_F(MainWindowLive, ClosedBecauseTheAccountIsOnHold) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(QWebSocketProtocol::CloseCodePolicyViolated, QStringLiteral("account_restricted"), said));
    EXPECT_EQ(said.text, QStringLiteral("Your account is on hold (read only) while a privacy request is looked at, so the "
                                        "layout is no longer live here. Ask the site admin.")
                             + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

TEST_F(MainWindowLive, ClosedBecauseThisVersionIsTooOldForTheServer) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(4426, QStringLiteral("update_required"), said));
    EXPECT_EQ(said.text, QStringLiteral("This version of Collaborative Brick Layout Designer is too old for this server, so "
                                        "the layout is no longer live here. Download the new version (Help > Check for "
                                        "Updates).")
                             + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

TEST_F(MainWindowLive, ClosedBecauseTooManyPeopleHaveItOpen) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(4429, QStringLiteral("limit_reached"), said));
    EXPECT_EQ(said.text, QStringLiteral("Too many people have this layout open right now, so it's no longer live here. Try "
                                        "again in a little while.")
                             + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

// The app itself ends it: a newer version saved the layout in a way this one can't read.
TEST_F(MainWindowLive, ClosedBecauseANewerVersionSavedTheLayout) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(sync::kUnreadableDocCode, QStringLiteral("unreadable_doc"), said, true));
    EXPECT_EQ(said.text, QStringLiteral("This layout was saved by a newer version of Collaborative Brick Layout Designer, so "
                                        "this version can't keep it live. Download the new version (Help > Check for "
                                        "Updates) to work on it live again.")
                             + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

// Or one live update it can't read.
TEST_F(MainWindowLive, ClosedBecauseALiveUpdateCouldntBeRead) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(sync::kUnreadableUpdateCode, QStringLiteral("unreadable_update"), said, true));
    EXPECT_EQ(said.text, QStringLiteral("A live update to this layout couldn't be read, so it's no longer live here. Open it "
                                        "from the server again to keep working on it with everyone.")
                             + kept());
    EXPECT_TRUE(said.detail.isEmpty()) << said.detail.toStdString();
}

// An ending this version doesn't know: a general sentence, with the
// server's own code kept out of the message, under Show Details.
TEST_F(MainWindowLive, ClosedForAReasonThisVersionDoesntKnow) {
    ClosedBox said;
    ASSERT_NO_FATAL_FAILURE(closesWith(QWebSocketProtocol::CloseCodePolicyViolated, QStringLiteral("something_new"), said));
    EXPECT_EQ(said.text, QStringLiteral("The server closed this live layout.") + kept());
    EXPECT_EQ(said.detail, QStringLiteral("The server's close code: 1008 (something_new)"));
}

// BLD_REVIEW_SHOTS=<dir>: the "Live layout closed" box for a deleted layout
// and for a refused merge, light and dark, for a PR (skipped otherwise). It
// grabs whatever box shows, so the same test takes the "before" pictures on
// an older build.
TEST_F(MainWindowLive, PicturesOfTheLiveLayoutClosedBox) {
    const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
    if (out.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS not set";
    ui::theme::PrefsStore store(QStringLiteral("review-closed-shots"));
    ui::theme::ThemeManager themer(store);
    window_->resize(1100, 700);
    window_->show();
    const struct {
        int code;
        const char* reason;
        const char* name;
    } endings[] = { { 4404, "layout_deleted", "deleted" }, { 1008, "layout_merge_refused", "merge-refused" } };
    for (const auto& ending : endings) {
        for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
            ui::theme::AppPrefs p = store.prefs();
            p.theme = mode;
            store.update(p);
            window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L1"),
                               QStringLiteral("Show 2026"), false, serverInfo() });
            ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced; })) << ending.reason;
            const QString file = out + QStringLiteral("/closed-%1-%2.png")
                                           .arg(QLatin1String(ending.name),
                                                mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark")
                                                                                     : QStringLiteral("light"));
            Answers closed{ { [&](QWidget* w) {
                // Laid out and painted in the theme before it's grabbed.
                QTimer::singleShot(400, w, [w, file] {
                    EXPECT_TRUE(w->grab().save(file)) << file.toStdString();
                    press(QStringLiteral("OK"))(w);
                });
            } } };
            closed.during([&] {
                ws_.dropAll(ending.code, QLatin1String(ending.reason));
                ASSERT_TRUE(waitFor([&] { return closed.done() && !live_->active() && QFile::exists(file); }));
            });
        }
    }
}

// I'm in Edit module when someone else ungroups (or deletes) that module:
// Edit module closes, and a notice says why (it used to close without a word).
TEST_F(MainWindowLive, TheModuleIEditUngroupedBySomeoneElseSaysWhyEditModuleClosed) {
    auto* notices = window_->findChild<ui::NoticeArea*>();
    ASSERT_NE(notices, nullptr);
    core::Map& m = *view_->currentMap();
    auto* create = new edit::CreateModuleCommand(m, QStringLiteral("Harbour"), { { brickRef(m, 0).layerIndex, brickRef(m, 0).guid } });
    const QString id = create->moduleId();
    view_->undoStack()->push(create);
    ASSERT_TRUE(waitFor([&] { return sync::mapFromDocJson(ws_.doc.toJson())->sidecar.modules.size() == 1; }));
    ASSERT_TRUE(waitFor([&] { return core::findModule(view_->currentMap()->sidecar.modules, id) != nullptr; }));
    view_->setEditingModule(id);
    ASSERT_EQ(view_->editingModule(), id);
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-module-gone")));

    // Someone else ungroups it: the parts stay, the module goes.
    ws_.remoteEdit([](core::Map& s) { s.sidecar.modules.clear(); });
    ASSERT_TRUE(waitFor([&] { return view_->editingModule().isEmpty(); }));
    ASSERT_TRUE(waitFor([&] { return notices->isShown(QStringLiteral("live-module-gone")); }));
    auto* card = notices->card(QStringLiteral("live-module-gone"));
    EXPECT_EQ(card->findChild<QLabel*>(QStringLiteral("NoticeTitle"))->text(), QStringLiteral("Edit module closed"));
    EXPECT_EQ(card->findChild<QLabel*>(QStringLiteral("NoticeText"))->text(),
              QStringLiteral("“Harbour” isn't a module any more: someone ungrouped or deleted it. You're back in the whole "
                             "layout."));
    EXPECT_EQ(brickAt(*view_->currentMap(), 0).displayArea, original_);
    // My own Undo taking a module away needs no telling.
    notices->hideNotice(QStringLiteral("live-module-gone"));
    core::Map& now = *view_->currentMap();
    auto* again = new edit::CreateModuleCommand(now, QStringLiteral("Quay"), { { brickRef(now, 0).layerIndex, brickRef(now, 0).guid } });
    const QString second = again->moduleId();
    view_->undoStack()->push(again);
    ASSERT_TRUE(waitFor([&] { return sync::mapFromDocJson(ws_.doc.toJson())->sidecar.modules.size() == 1 && live_->canUndo(); }));
    view_->setEditingModule(second);
    ASSERT_TRUE(live_->undo());
    ASSERT_TRUE(waitFor([&] { return view_->editingModule().isEmpty(); }));
    waitFor([] { return false; }, 100);
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-module-gone")));
}

// BLD_REVIEW_SHOTS=<dir> BLD_PARTS=<library dirs, ':'-separated>: the live
// window right after someone else ungrouped the module being edited, light
// and dark, for a PR (skipped otherwise). The same test takes the "before"
// pictures on an older build, where nothing says why Edit module closed.
TEST_F(MainWindowLive, PicturesOfEditModuleClosedBySomeoneElse) {
    const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
    const QStringList libs = qEnvironmentVariable("BLD_PARTS").split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (out.isEmpty() || libs.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS / BLD_PARTS not set";
    for (const QString& p : libs) parts_.addSearchPath(p);
    ASSERT_GT(parts_.scan(), 700);
    ui::theme::PrefsStore store(QStringLiteral("review-module-gone-shots"));
    ui::theme::ThemeManager themer(store);
    window_->resize(1440, 900);
    window_->show();
    waitFor([] { return false; }, 300);
    view_->rebuildScene();
    waitFor([&] { return !view_->loadingCard() || !view_->loadingCard()->isVisible(); }, 30000);
    // No part without its picture in these.
    int missing = 0;
    for (const auto& L : view_->currentMap()->layers())
        if (L->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks)
                if (!parts_.metadata(b.partNumber) || parts_.pixmap(b.partNumber).isNull()) ++missing;
    ASSERT_EQ(missing, 0);
    window_->findChild<ui::NoticeArea*>()->hideNotice(QStringLiteral("server-features"));  // (the fake server's age)
    // (And its lack of a parts list: not what the pictures are of.)
    if (auto* warning = window_->findChild<QWidget*>(QStringLiteral("partsSyncFailed"))) warning->hide();
    view_->fitAll();

    core::Map& m = *view_->currentMap();
    auto* create = new edit::CreateModuleCommand(
        m, QStringLiteral("Harbour"),
        { { brickRef(m, 0).layerIndex, brickRef(m, 0).guid }, { brickRef(m, 1).layerIndex, brickRef(m, 1).guid } });
    const QString id = create->moduleId();
    view_->undoStack()->push(create);
    ASSERT_TRUE(waitFor([&] { return sync::mapFromDocJson(ws_.doc.toJson())->sidecar.modules.size() == 1; }));
    ASSERT_TRUE(waitFor([&] { return core::findModule(view_->currentMap()->sidecar.modules, id) != nullptr; }));
    view_->setEditingModule(id);
    ws_.remoteEdit([](core::Map& s) { s.sidecar.modules.clear(); });
    ASSERT_TRUE(waitFor([&] { return view_->editingModule().isEmpty(); }));
    waitFor([] { return false; }, 500);
    for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
        ui::theme::AppPrefs p = store.prefs();
        p.theme = mode;
        store.update(p);
        waitFor([] { return false; }, 600);
        window_->statusBar()->clearMessage();
        EXPECT_TRUE(window_->grab().save(out + QStringLiteral("/module-ungrouped-%1.png")
                                                   .arg(mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark")
                                                                                              : QStringLiteral("light"))));
    }
}

// The copy of a live layout kept on this computer goes in a folder named
// after its id when the id is in the server's format (a UUID), else after
// the id's hash.
TEST_F(MainWindowLive, ALiveLayoutsCopyFolderIsItsIdOrItsHash) {
    const QString folder = liveCache() + QLatin1Char('/') + sync::ServerList::folderName(http_.base());
    const auto copyIn = [&](const QString& name) {
        return waitFor([&] { return QFile::exists(folder + QLatin1Char('/') + name + QStringLiteral("/layout.ydoc")); }, 4000);
    };
    const QString uuid = QStringLiteral("3f2504e0-4f89-41d3-9a0c-0305e82c3301");
    window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), uuid, QStringLiteral("Show"), false, serverInfo() });
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && session().loaded(); }));
    EXPECT_TRUE(copyIn(uuid));

    const QString odd = QStringLiteral("not a uuid/with:odd*chars");
    window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), odd, QStringLiteral("Odd"), false, serverInfo() });
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && session().loaded(); }));
    const QString hash = QString::fromLatin1(QCryptographicHash::hash(odd.toUtf8(), QCryptographicHash::Sha256).toHex());
    EXPECT_TRUE(copyIn(hash));
    EXPECT_FALSE(QDir(folder + QStringLiteral("/not a uuid")).exists());
}

// The sign-in runs out while live (its token expired or was removed): the
// socket can't connect again and nothing said why. Now the window asks the
// server, hears 401 and says to sign in again; edits meanwhile are kept,
// and once signed in the layout reconnects with the new token and they come
// back for review.
TEST_F(MainWindowLive, ASignInThatRanOutSaysToSignInAgainAndKeepsTheEdits) {
    auto* notices = window_->findChild<ui::NoticeArea*>();
    ASSERT_NE(notices, nullptr);
    http_.reply("/api/layouts/L1", 401, QJsonObject{ { QStringLiteral("error"), QStringLiteral("invalid_token") } });
    http_.upgrade = nullptr;  // the server refuses the handshake now
    ws_.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
    ASSERT_TRUE(waitFor([&] { return notices->isShown(QStringLiteral("live-signin")); }));
    EXPECT_TRUE(live_->active());
    // An edit meanwhile is kept, as an offline edit.
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return session().offlineEdits().has_value(); }));

    // Sign In...: back with a new token, in step, and the edit sent.
    window_->newToken = QStringLiteral("bld_pat_new");
    http_.clear("/api/layouts/L1");
    http_.upgrade = [this](QTcpSocket* s) { ws_.take(s); };
    QPushButton* signIn = nullptr;
    for (auto* b : notices->card(QStringLiteral("live-signin"))->findChildren<QPushButton*>())
        if (b->text() == QStringLiteral("Sign In…")) signIn = b;
    ASSERT_NE(signIn, nullptr);
    Answers answers{ {} };  // (nothing clashes: sent without asking)
    answers.during([&] {
        signIn->click();
        ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); }, 8000));
    });
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_EQ(window_->signIns, 1);
    EXPECT_EQ(ws_.authHeaders.back(), QStringLiteral("Bearer bld_pat_new"));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-signin")));
}

// The server ends the sign-in while live: 1008 token_revoked, which it
// sends when the token ran out, reached its longest (web #457: 180 days by
// default, so a desktop in daily use meets it), or was removed on the
// website. The layout used to close with a box saying to sign in and open
// it again, and edits after that lived only in an unsaved copy. Now it
// stays open and live: no box, the status says signed out, the notice says
// to sign in again, edits meanwhile are kept, and Sign In... reconnects
// with the new token and sends them for review.
TEST_F(MainWindowLive, ASignInEndedByTheServerKeepsTheLayoutOpenAndSignInAgainSendsTheEdits) {
    auto* notices = window_->findChild<ui::NoticeArea*>();
    ASSERT_NE(notices, nullptr);
    Answers none;
    none.during([&] {
        ws_.dropAll(QWebSocketProtocol::CloseCodePolicyViolated, QStringLiteral("token_revoked"));
        ASSERT_TRUE(waitFor([&] { return notices->isShown(QStringLiteral("live-signin")); }));
        // Time for a "Live layout closed" box to show, if one would.
        waitFor([] { return false; }, 300);
    });
    EXPECT_EQ(none.unexpected, 0);
    EXPECT_TRUE(live_->active());
    EXPECT_TRUE(live_->signedOut());
    EXPECT_TRUE(live_->statusText().startsWith(QStringLiteral("Signed out"))) << live_->statusText().toStdString();
    EXPECT_TRUE(window_->windowTitle().contains(QStringLiteral("Live on"))) << window_->windowTitle().toStdString();
    // It doesn't try again with the ended sign-in (the reconnect delay here is 50 ms).
    const std::size_t connections = ws_.authHeaders.size();
    waitFor([] { return false; }, 400);
    EXPECT_EQ(ws_.authHeaders.size(), connections);

    // An edit meanwhile is kept, as an offline edit.
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return session().offlineEdits().has_value(); }));
    EXPECT_TRUE(live_->statusText().contains(QStringLiteral("kept"))) << live_->statusText().toStdString();

    // Sign In...: back with a new token, in step, and the edit sent.
    window_->newToken = QStringLiteral("bld_pat_new");
    QPushButton* signIn = nullptr;
    for (auto* b : notices->card(QStringLiteral("live-signin"))->findChildren<QPushButton*>())
        if (b->text() == QStringLiteral("Sign In…")) signIn = b;
    ASSERT_NE(signIn, nullptr);
    Answers answers{ {} };  // (nothing clashes: sent without asking)
    answers.during([&] {
        signIn->click();
        ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); }, 8000));
    });
    EXPECT_EQ(answers.unexpected, 0);
    EXPECT_EQ(window_->signIns, 1);
    EXPECT_EQ(ws_.authHeaders.back(), QStringLiteral("Bearer bld_pat_new"));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
    EXPECT_FALSE(notices->isShown(QStringLiteral("live-signin")));
    EXPECT_FALSE(live_->signedOut());
    EXPECT_EQ(live_->statusText(), QStringLiteral("Connected"));
}

// Signed out elsewhere (a browser session's reason) or refused at the
// handshake ("unauthorized") end the sign-in the same way; other 1008
// reasons still close the layout (ARefusedMerge… above).
TEST_F(MainWindowLive, EverySignInEndedReasonKeepsTheLayoutOpen) {
    for (const char* reason : { "session_revoked", "unauthorized" }) {
        window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L1"),
                           QStringLiteral("Show 2026"), false, serverInfo() });
        ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced; })) << reason;
        Answers none{ {} };
        none.during([&] {
            ws_.dropAll(QWebSocketProtocol::CloseCodePolicyViolated, QLatin1String(reason));
            ASSERT_TRUE(waitFor([&] { return live_->signedOut(); })) << reason;
            waitFor([] { return false; }, 200);
        });
        EXPECT_EQ(none.unexpected, 0) << reason;
        EXPECT_TRUE(live_->active()) << reason;
    }
}

// Journey 7: a desktop member's show day, one chain on one live layout.
// Live edit → offline edit while someone else edits → back in step, the
// compare window, Apply → both edits on the server → the Module library
// says it is this computer's and links to the web → Share Picture and
// Export All Views are there → the editor tour runs from the Help menu.
// (Server parts, publishing and several servers have their own fixtures
// above: MainWindowLiveServerParts, SaveMineAsANewLayout…, MainWindowLiveElsewhere.)
TEST_F(MainWindowLive, JourneyADesktopMembersShowDay) {
    // Live: a move reaches the server.
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(0, 8) } }));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(0, 8); }));

    // Offline: mine and someone else's; back in step, Apply keeps both.
    editOffline();
    Answers answers{ { compare(QStringLiteral("Apply")) } };
    answers.during([&] { ASSERT_TRUE(waitFor([&] { return answers.done() && !session().offlineEdits(); })); });
    EXPECT_EQ(answers.unexpected, 0);
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 8); }));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
    EXPECT_FALSE(reviewAction()->isEnabled());

    // The Module library has this computer's modules, the server's and the catalog.
    auto* modules = window_->findChild<ui::ModuleLibraryPanel*>();
    ASSERT_NE(modules, nullptr);
    ASSERT_EQ(modules->tabs()->count(), 3);
    EXPECT_EQ(modules->tabs()->tabText(0), QStringLiteral("This computer"));
    EXPECT_FALSE(modules->tabs()->tabText(1).isEmpty());
    EXPECT_EQ(modules->tabs()->tabText(2), QStringLiteral("Catalog"));

    // A picture of the layout, and all its views.
    auto* share = window_->findChild<QAction*>(QStringLiteral("action.sharePicture"));
    auto* views = window_->findChild<QAction*>(QStringLiteral("action.exportAllViews"));
    ASSERT_TRUE(share && views);
    EXPECT_TRUE(share->isEnabled());

    // Help › Tour: The editor starts the tour over the window.
    auto* tour = window_->findChild<QAction*>(QStringLiteral("help.tour.editor"));
    ASSERT_NE(tour, nullptr);
    window_->show();
    tour->trigger();
    ASSERT_TRUE(waitFor([&] { return !window_->findChildren<ui::tours::TourOverlay*>().isEmpty(); }));
}

// With no working keychain (no Secret Service, a locked keyring) the sign-in
// used to be lost without a word at the next start: now a notice says why.
TEST(MainWindowKeychain, ASignInTheKeychainCantKeepSaysSo) {
    QStandardPaths::setTestModeEnabled(true);
    ui::UpdateCheck::setCheckAtStartupEnabled(false);
    QSettings().setValue(QLatin1String(sync::ServerList::kKey), QByteArray("[]"));
    parts::PartsLibrary parts;
    TestWindow window(parts);
    auto tokens = std::make_shared<sync::MemoryTokenStore>();
    window.setTokenStore(tokens);
    auto* notices = window.findChild<ui::NoticeArea*>();
    ASSERT_TRUE(notices);
    const QUrl server(QStringLiteral("https://layouts.club.example"));

    tokens->save(server, QStringLiteral("bld_pat_kept"));  // a keychain that works: nothing to say
    EXPECT_FALSE(notices->isShown(QStringLiteral("keychain")));

    tokens->saveError = QStringLiteral("The name org.freedesktop.secrets was not provided");
    tokens->save(server, QStringLiteral("bld_pat_new"));
    ASSERT_TRUE(notices->isShown(QStringLiteral("keychain")));
    QStringList texts;
    for (auto* l : notices->card(QStringLiteral("keychain"))->findChildren<QLabel*>()) texts << l->text();
    const QString all = texts.join(QLatin1Char('\n'));
    EXPECT_TRUE(all.contains(QStringLiteral("layouts.club.example"))) << all.toStdString();
    EXPECT_TRUE(all.contains(QStringLiteral("sign in again"))) << all.toStdString();
    EXPECT_TRUE(all.contains(QStringLiteral("org.freedesktop.secrets"))) << all.toStdString();
    QStandardPaths::setTestModeEnabled(false);
}

namespace {
void writeFile(const QString& path, const QByteArray& data) {
    QDir().mkpath(QFileInfo(path).absolutePath());
    QFile f(path);
    ASSERT_TRUE(f.open(QIODevice::WriteOnly));
    f.write(data);
}
// A part file and its picture.
void writePart(const QString& dir, const QString& key) {
    writeFile(dir + QLatin1Char('/') + key + QStringLiteral(".xml"),
              "<part><Description><en>" + key.toUtf8() + "</en></Description></part>");
    writeFile(dir + QLatin1Char('/') + key + QStringLiteral(".gif"), "GIF89a");
}
}  // namespace

// Save to Server used to offer every Download Center part as "parts of
// yours", all ticked: one click sent hundreds to the club. Now only your
// own parts this layout uses, unticked.
TEST_F(MainWindowLive, SaveToServerOffersOnlyYourOwnPartsInTheLayoutUnticked) {
    QTemporaryDir modules, folder;
    // Your imported part, used; another of yours, not used.
    writePart(modules.path() + QStringLiteral("/imports/Mine"), QStringLiteral("MY.1"));
    writePart(modules.path() + QStringLiteral("/imports/Mine"), QStringLiteral("UNUSED.1"));
    // A Download Center pack where Get More Parts installs them, and a copy of one in a folder of yours.
    const QString packs = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation) + QStringLiteral("/parts");
    writeFile(packs + QStringLiteral("/Town/config/About.txt"), "version=1.3");
    writePart(packs + QStringLiteral("/Town/parts"), QStringLiteral("TOWN.1"));
    writeFile(folder.path() + QStringLiteral("/Castle/config/About.txt"), "version=1.1");
    writePart(folder.path() + QStringLiteral("/Castle/parts"), QStringLiteral("CASTLE.1"));
    writePart(folder.path(), QStringLiteral("FOLDER.1"));
    QSettings().setValue(QStringLiteral("modules/libraryPath"), modules.path());
    const QVariant userPaths = QSettings().value(QStringLiteral("partsLibrary/userPaths"));
    QSettings().setValue(QStringLiteral("partsLibrary/userPaths"), QStringList{ packs, folder.path() });

    QStringList own;
    for (const auto& p : window_->scanOwnParts()) own << p.key;
    own.sort();
    EXPECT_EQ(own, (QStringList{ QStringLiteral("FOLDER.1"), QStringLiteral("MY.1"), QStringLiteral("UNUSED.1") }));

    // The layout uses MY.1, TOWN.1 and CASTLE.1 (and the parts it had).
    core::Map& m = *view_->currentMap();
    for (const char* key : { "MY.1", "TOWN.1", "CASTLE.1" }) {
        core::Brick b = brickAt(m, 0);
        b.guid = core::newBbmId();
        b.partNumber = QString::fromLatin1(key);
        for (auto& l : m.layers())
            if (l->kind() == core::LayerKind::Brick) {
                static_cast<core::LayerBrick&>(*l).bricks.push_back(b);
                break;
            }
    }
    EXPECT_EQ(window_->ownPartsInLayout(), QStringList{ QStringLiteral("MY.1") });

    http_.reply("/api/parts/catalog", 200, { { QStringLiteral("parts"), QJsonArray{} } });
    QStringList offered;
    QList<Qt::CheckState> states;
    bool canSave = true, savesOnceTicked = false;
    window_->runUploadPartsDialog = [&](sync::UploadPartsDialog& d) {
        auto* list = d.findChild<QListWidget*>(QStringLiteral("parts"));
        auto* save = d.findChild<QPushButton*>(QStringLiteral("upload"));
        for (int i = 0; list && i < list->count(); ++i) {
            offered << list->item(i)->text();
            states << list->item(i)->checkState();
        }
        canSave = save->isEnabled();
        if (list && list->count() > 0) list->item(0)->setCheckState(Qt::Checked);
        savesOnceTicked = save->isEnabled();
        return false;
    };
    window_->offerPartsUpload(false);
    ASSERT_TRUE(waitFor([&] { return !offered.isEmpty(); }));
    EXPECT_EQ(offered, QStringList{ QStringLiteral("MY.1") });
    EXPECT_EQ(states, QList<Qt::CheckState>{ Qt::Unchecked });
    EXPECT_FALSE(canSave);
    EXPECT_TRUE(savesOnceTicked);

    window_->runUploadPartsDialog = nullptr;
    QDir(packs).removeRecursively();
    QSettings().remove(QStringLiteral("modules/libraryPath"));
    if (userPaths.isValid()) QSettings().setValue(QStringLiteral("partsLibrary/userPaths"), userPaths);
    else QSettings().remove(QStringLiteral("partsLibrary/userPaths"));
}

// Going live switched the sheet new parts go on ("Adding to: rulers"):
// the sheet picked here stays, going live and through others' edits.
TEST_F(MainWindowLive, TheSheetPartsGoOnStaysWhenGoingLiveAndThroughOthersEdits) {
    core::Map* m = view_->currentMap();
    std::vector<int> sheets;
    for (int i = 0; i < static_cast<int>(m->layers().size()); ++i)
        if (m->layers()[i]->kind() == core::LayerKind::Brick) sheets.push_back(i);
    ASSERT_FALSE(sheets.empty());
    // Opened live: on a parts sheet, whatever the shared copy says.
    EXPECT_EQ(m->layers()[m->selectedLayerIndex]->kind(), core::LayerKind::Brick);
    const int picked = sheets.front();
    auto* panel = window_->findChild<ui::LayerPanel*>();
    ASSERT_TRUE(panel);
    // Another sheet first (a sheet that isn't for parts, when there's one), then the parts sheet.
    for (int i = 0; i < static_cast<int>(m->layers().size()); ++i)
        if (i != picked) {
            m->selectedLayerIndex = i;
            break;
        }
    emit panel->activeLayerChanged(picked);
    m->selectedLayerIndex = picked;
    ws_.remoteEdit([](core::Map& s) { brickAt(s, 1).displayArea.translate(0, 16); });
    ASSERT_TRUE(waitFor([&] { return brickAt(*view_->currentMap(), 1).displayArea == otherOriginal_.translated(0, 16); }));
    EXPECT_EQ(view_->currentMap()->selectedLayerIndex, picked);

    // Save to Server from here: the live copy starts on the same sheet.
    window_->openLiveFromHere({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L1"),
                                QStringLiteral("Show 2026"), false, {} });
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && view_->currentMap(); }));
    waitFor([] { return false; }, 200);
    EXPECT_EQ(view_->currentMap()->selectedLayerIndex, picked);
    // The status bar names that sheet too.
    const QString name = view_->currentMap()->layers()[picked]->name;
    bool named = false;
    for (QLabel* l : window_->findChildren<QLabel*>()) named |= l->text() == QStringLiteral("Sheet: ") + name;
    EXPECT_TRUE(named);
}

// BLD_REVIEW_SHOTS=<dir> BLD_PARTS=<library dirs, ':'-separated>: the live
// window after "Later" in the offline review, light and dark, for a PR
// (skipped otherwise). Finds the window by its menu text, so the same test
// takes the "before" pictures on an older build.
TEST_F(MainWindowLive, PicturesAfterLaterInTheOfflineReview) {
    const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
    const QStringList libs = qEnvironmentVariable("BLD_PARTS").split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (out.isEmpty() || libs.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS / BLD_PARTS not set";
    for (const QString& p : libs) parts_.addSearchPath(p);
    ASSERT_GT(parts_.scan(), 700);
    ui::theme::PrefsStore store(QStringLiteral("review-offline-shots"));
    ui::theme::ThemeManager themer(store);
    window_->resize(1440, 900);
    window_->show();
    waitFor([] { return false; }, 300);
    view_->rebuildScene();
    waitFor([&] { return !view_->loadingCard() || !view_->loadingCard()->isVisible(); }, 30000);
    // English plurals ("1 change", "2 changes"), as the app shows them.
    QTranslator english;
    for (const QString& qm : { QStringLiteral(":/i18n/bld_en.qm"), QStringLiteral(":/translations/bld_en.qm"),
                               qEnvironmentVariable("BLD_EN_QM") })
        if (!qm.isEmpty() && english.load(qm)) {
            QCoreApplication::installTranslator(&english);
            break;
        }
    editOffline();
    Answers later{ { compare(QStringLiteral("Later")) } };
    later.during([&] { ASSERT_TRUE(waitFor([&] { return later.done(); })); });
    waitFor([] { return false; }, 500);
    window_->findChild<ui::NoticeArea*>()->hideNotice(QStringLiteral("server-features"));  // (the fake server's age)
    for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
        ui::theme::AppPrefs p = store.prefs();
        p.theme = mode;
        store.update(p);
        waitFor([] { return false; }, 600);
        window_->statusBar()->clearMessage();
        window_->grab().save(out + QStringLiteral("/after-later-%1.png")
                                       .arg(mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark")
                                                                                  : QStringLiteral("light")));
    }
}

// BLD_REVIEW_SHOTS=<dir> BLD_PARTS=<library dirs, ':'-separated>: the live
// window after Save to Server, light and dark, for a PR (skipped otherwise).
TEST_F(MainWindowLive, PicturesOfTheSheetAfterGoingLive) {
    const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
    const QStringList libs = qEnvironmentVariable("BLD_PARTS").split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (out.isEmpty() || libs.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS / BLD_PARTS not set";
    for (const QString& p : libs) parts_.addSearchPath(p);
    ASSERT_GT(parts_.scan(), 1000);
    ui::theme::PrefsStore store(QStringLiteral("review-live-shots"));
    ui::theme::ThemeManager themer(store);
    window_->resize(1440, 900);
    window_->show();
    waitFor([] { return false; }, 300);
    window_->openLiveFromHere({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L1"),
                                QStringLiteral("Show 2026"), false, {} });
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && view_->currentMap(); }));
    view_->rebuildScene();
    waitFor([&] { return !view_->loadingCard() || !view_->loadingCard()->isVisible(); }, 30000);
    for (QFrame* card : window_->findChildren<QFrame*>(QStringLiteral("NoticeCard"))) card->hide();
    int missing = 0;
    for (const auto& L : view_->currentMap()->layers())
        if (L->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks)
                if (!parts_.metadata(b.partNumber) || parts_.pixmap(b.partNumber).isNull()) ++missing;
    ASSERT_EQ(missing, 0);
    for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
        ui::theme::AppPrefs p = store.prefs();
        p.theme = mode;
        store.update(p);
        waitFor([] { return false; }, 600);
        window_->statusBar()->clearMessage();
        window_->grab().save(out + QStringLiteral("/review-after-live-sheet-%1.png")
                                       .arg(mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark")
                                                                                  : QStringLiteral("light")));
    }
}

// BLD_REVIEW_SHOTS=<dir> BLD_PARTS=<library dirs, ':'-separated>: pictures to
// look at (not compared), in the light and dark themes, of
// - the Parts panel while live, with a part only another of your servers has
//   (grayed) beside the same part on this server, and the status bar after
//   trying to add the grayed one. BLD_SHOTS_TAG=before leaves other servers'
//   parts out of the list, as the app did before they were listed grayed;
// - the card after signing out of the server the layout is live on.
TEST_F(MainWindowLive, PicturesOfAnotherServersPartsAndOfSigningOutWhileLive) {
    const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
    const QStringList libs = qEnvironmentVariable("BLD_PARTS").split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (out.isEmpty() || libs.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS / BLD_PARTS not set";
    const QString tag = qEnvironmentVariable("BLD_SHOTS_TAG", QStringLiteral("after"));
    QDir().mkpath(out);
    for (const QString& p : libs) parts_.addSearchPath(p);
    ASSERT_GT(parts_.scan(), 1000);
    // A real part of the library, as a server part of this server and of a friend's.
    QString model;
    for (const QString& key : parts_.keys()) {
        const auto meta = parts_.metadata(key);
        if (meta && meta->kind != parts::PartKind::Group && !meta->notListed && !meta->gifFilePath.isEmpty()
            && key.startsWith(QStringLiteral("30"))) {
            model = key;
            break;
        }
    }
    ASSERT_FALSE(model.isEmpty());
    QTemporaryDir root;
    const QString base = root.path() + QStringLiteral("/server-parts/");
    const QString here = sync::ServerList::folderName(http_.base());
    const auto serverPart = [&](const QString& folder, const QString& number, const QString& name) {
        const auto meta = parts_.metadata(model);
        const QString dir = base + folder + QStringLiteral("/custom");
        ASSERT_TRUE(QDir().mkpath(dir));
        QFile in(meta->xmlFilePath);
        ASSERT_TRUE(in.open(QIODevice::ReadOnly));
        QString xml = QString::fromUtf8(in.readAll());
        xml.replace(QRegularExpression(QStringLiteral("<en>[^<]*</en>")), QStringLiteral("<en>%1</en>").arg(name));
        QFile outXml(dir + QLatin1Char('/') + number + QStringLiteral(".xml"));
        ASSERT_TRUE(outXml.open(QIODevice::WriteOnly));
        outXml.write(xml.toUtf8());
        ASSERT_TRUE(QFile::copy(meta->gifFilePath,
                                dir + QLatin1Char('/') + number + QLatin1Char('.') + QFileInfo(meta->gifFilePath).suffix()));
    };
    ASSERT_NO_FATAL_FAILURE(serverPart(here, QStringLiteral("CLUBSTATION"), QStringLiteral("Station brick (club)")));
    ASSERT_NO_FATAL_FAILURE(serverPart(QStringLiteral("friend.example"), QStringLiteral("SAMSTATION"), QStringLiteral("Station brick (Sam)")));
    parts_.addSearchPath(base + here);
    parts_.addSearchPath(base + QStringLiteral("friend.example"));
    parts_.scan();
    {
        sync::ServerList list = sync::ServerList::load();
        list.rename(http_.base(), QStringLiteral("Club server"));
        list.add(QUrl(QStringLiteral("https://friend.example")), QStringLiteral("Sam’s server"));
        list.save();
    }
    tokens_->save(http_.base(), QStringLiteral("bld_pat_test"));
    QSettings().setValue(QStringLiteral("parts/showAllServers"), tag != QLatin1String("before"));
    ui::theme::PrefsStore store(QStringLiteral("review-live-shots"));
    ui::theme::ThemeManager themer(store);
    window_->resize(1440, 900);
    window_->show();
    waitFor([] { return false; }, 300);
    window_->openLiveFromHere({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L1"),
                                QStringLiteral("Show 2026"), false, {} });
    ASSERT_TRUE(waitFor([&] { return session().status() == Status::Synced && view_->currentMap(); }));
    view_->rebuildScene();
    waitFor([&] { return !view_->loadingCard() || !view_->loadingCard()->isVisible(); }, 30000);
    for (QFrame* card : window_->findChildren<QFrame*>(QStringLiteral("NoticeCard"))) card->hide();
    int missing = 0;
    for (const auto& L : view_->currentMap()->layers())
        if (L->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks)
                if (!parts_.metadata(b.partNumber) || parts_.pixmap(b.partNumber).isNull()) ++missing;
    ASSERT_EQ(missing, 0);
    auto* browser = window_->findChild<ui::PartsBrowser*>();
    ASSERT_NE(browser, nullptr);
    browser->rebuild();
    for (auto* edit : browser->findChildren<QLineEdit*>())
        if (edit->placeholderText().startsWith(QStringLiteral("Search parts"))) edit->setText(QStringLiteral("station brick"));
    waitFor([] { return false; }, 1500);
    const auto shoot = [&](const QString& name) {
        for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
            ui::theme::AppPrefs p = store.prefs();
            p.theme = mode;
            store.update(p);
            waitFor([] { return false; }, 600);
            window_->grab().save(out + QStringLiteral("/servers-%1-%2-%3.png")
                                           .arg(tag, name, mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
        }
    };
    // Trying to add Sam's part says why it can't go in (nothing to try while it isn't listed).
    if (tag != QLatin1String("before")) view_->addPartAtViewCenter(QStringLiteral("SAMSTATION"));
    else window_->statusBar()->clearMessage();
    shoot(QStringLiteral("parts"));
    if (tag == QLatin1String("before")) {
        QSettings().remove(QStringLiteral("parts/showAllServers"));
        return;
    }
    // Signed out of the live layout's server in File > Servers….
    window_->statusBar()->clearMessage();
    QAction* servers = window_->findChild<QAction*>(QStringLiteral("manageServers"));
    ASSERT_NE(servers, nullptr);
    Answers answers{ { [&](QWidget* w) {
        auto* d = qobject_cast<sync::ServersDialog*>(w);
        ASSERT_NE(d, nullptr);
        waitFor([] { return false; }, 400);
        for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
            ui::theme::AppPrefs p = store.prefs();
            p.theme = mode;
            store.update(p);
            waitFor([] { return false; }, 600);
            d->grab().save(out + QStringLiteral("/servers-%1-your-servers-%2.png")
                                     .arg(tag, mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark") : QStringLiteral("light")));
        }
        d->signOut(http_.base());
        QMetaObject::invokeMethod(d, "reject", Qt::QueuedConnection);
    } } };
    answers.during([&] { servers->trigger(); });
    ASSERT_TRUE(waitFor([&] { return !live_->active() && window_->notices()->isShown(QStringLiteral("live-signed-out")); }));
    shoot(QStringLiteral("signed-out"));
    QSettings().remove(QStringLiteral("parts/showAllServers"));
    view_->undoStack()->setClean();
}

// Full review area 4, Unclear UI 2: the desktop had no list of who's here
// (cursors miss anyone with the mouse off the map, or on a phone).
TEST_F(MainWindowLive, PeopleHereListsEveryoneElse) {
    auto* people = window_->findChild<QToolButton*>(QStringLiteral("peopleHere"));
    ASSERT_NE(people, nullptr);
    EXPECT_FALSE(people->isVisibleTo(window_.get()));
    sync::SyncSession other;
    other.open(ws_.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return other.status() == Status::Synced; }));
    other.setPresence(sync::presence::state({ QStringLiteral("u-sam"), QStringLiteral("Sam"), QStringLiteral("#60a5fa") },
                                            std::nullopt, {}, 1));
    ASSERT_TRUE(waitFor([&] { return people->isVisibleTo(window_.get()); }));
    EXPECT_EQ(people->text(), QStringLiteral("People here (1)"));
    ASSERT_EQ(people->menu()->actions().size(), 1);
    EXPECT_EQ(people->menu()->actions()[0]->text(), QStringLiteral("Sam"));
    other.setPresence(std::nullopt);
    EXPECT_TRUE(waitFor([&] { return !people->isVisibleTo(window_.get()); }));
}

// A narrow window: the status bar's readouts left no room, so the phrase
// about another server's part didn't show at all. While it is up, the
// readouts beside it step aside; they come back when it goes.
TEST_F(MainWindowLive, InANarrowWindowTheStatusBarPhraseShowsWhole) {
    QTemporaryDir root;
    const QString base = root.path() + QStringLiteral("/server-parts/");
    writeServerPart(base + QStringLiteral("friend.example/custom"), QStringLiteral("FRIENDPART"));
    parts_.addSearchPath(base + QStringLiteral("friend.example"));
    parts_.scan();
    {
        sync::ServerList list = sync::ServerList::load();
        list.add(QUrl(QStringLiteral("https://friend.example")), QStringLiteral("Sam’s server"));
        list.save();
    }
    window_->resize(760, 560);
    window_->show();
    waitFor([] { return false; }, 300);
    QStatusBar* bar = window_->statusBar();
    const auto room = [bar] {
        int used = 0;
        for (QWidget* w : bar->findChildren<QWidget*>(Qt::FindDirectChildrenOnly))
            if (w->isVisible() && !qobject_cast<QSizeGrip*>(w)) used += w->width();
        return bar->contentsRect().width() - used;
    };
    // Each readout: its words, and the room it has and may take.
    struct Readout {
        QString words;
        int width, most;
    };
    const auto readouts = [bar] {
        std::map<QWidget*, Readout> all;
        for (QWidget* w : bar->findChildren<QWidget*>(Qt::FindDirectChildrenOnly)) {
            if (!w->isVisible() || qobject_cast<QSizeGrip*>(w)) continue;
            QStringList words;
            const auto say = [&words](const QWidget* from) {
                if (const auto* l = qobject_cast<const QLabel*>(from)) words << l->text();
                if (const auto* b = qobject_cast<const QAbstractButton*>(from)) words << b->text();
            };
            say(w);
            for (const QWidget* inner : w->findChildren<QWidget*>()) say(inner);
            all[w] = { words.join(QLatin1Char('|')), w->width(), w->maximumWidth() };
        }
        return all;
    };
    const auto wordsOf = [](const std::map<QWidget*, Readout>& all) {
        QStringList words;
        for (const auto& [w, r] : all) words << r.words;
        return words;
    };
    // Some words come from the server and may still be on their way (the live
    // status, the parts sync): measured once they have been still for a while.
    QStringList last;
    int still = 0;
    ASSERT_TRUE(waitFor([&] {
        waitFor([] { return false; }, 50);
        const QStringList now = wordsOf(readouts());
        still = now == last ? still + 1 : 0;
        last = now;
        return still >= 8;
    }, 10000));
    const QString brief = QStringLiteral("This part is on another server (Sam’s server).");
    const int need = bar->fontMetrics().horizontalAdvance(brief);
    // Without a message the readouts fill the bar.
    ASSERT_LT(room(), need);
    const auto before = readouts();

    view_->addPartAtViewCenter(QStringLiteral("FRIENDPART"));
    ASSERT_EQ(bar->currentMessage(), brief);
    waitFor([] { return false; }, 200);
    EXPECT_GE(room(), need);
    bar->clearMessage();
    waitFor([] { return false; }, 200);
    // All back, with the room they had. The words are compared first: other
    // words need other room.
    const auto after = readouts();
    EXPECT_EQ(wordsOf(after), wordsOf(before));
    ASSERT_EQ(after.size(), before.size());
    for (const auto& [w, was] : before) {
        ASSERT_TRUE(after.contains(w)) << was.words.toStdString();
        EXPECT_EQ(after.at(w).most, was.most) << was.words.toStdString();
        EXPECT_EQ(after.at(w).width, was.width) << was.words.toStdString();
    }
    window_->hide();
}

// BLD_REVIEW_SHOTS=<dir> BLD_PARTS=<library dirs, ':'-separated>: pictures for
// a PR, light and dark (skipped otherwise): a narrow window whose status bar
// says why another server's part wasn't placed. Places the part the way the
// Parts panel does, so the same test takes the "before" picture on an older build.
TEST_F(MainWindowLive, PicturesOfTheStatusBarInANarrowWindow) {
    const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
    const QStringList libs = qEnvironmentVariable("BLD_PARTS").split(QLatin1Char(':'), Qt::SkipEmptyParts);
    if (out.isEmpty() || libs.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS / BLD_PARTS not set";
    QTemporaryDir root;
    const QString base = root.path() + QStringLiteral("/server-parts/");
    writeServerPart(base + QStringLiteral("friend.example/custom"), QStringLiteral("FRIENDPART"));
    for (const QString& p : libs) parts_.addSearchPath(p);
    parts_.addSearchPath(base + QStringLiteral("friend.example"));
    ASSERT_GT(parts_.scan(), 1000);
    {
        sync::ServerList list = sync::ServerList::load();
        list.add(QUrl(QStringLiteral("https://friend.example")), QStringLiteral("Sam’s server"));
        list.rename(http_.base(), QStringLiteral("Train club"));
        list.save();
    }
    ui::theme::PrefsStore store(QStringLiteral("review-statusbar-shots"));
    ui::theme::ThemeManager themer(store);
    window_->resize(760, 560);
    window_->show();
    waitFor([] { return false; }, 300);
    if (auto* browser = window_->findChild<ui::PartsBrowser*>()) browser->rebuild();
    view_->rebuildScene();
    waitFor([&] { return !view_->loadingCard() || !view_->loadingCard()->isVisible(); }, 30000);
    for (QFrame* card : window_->findChildren<QFrame*>(QStringLiteral("NoticeCard"))) card->hide();
    int missing = 0;
    for (const auto& L : view_->currentMap()->layers())
        if (L->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks)
                if (!parts_.metadata(b.partNumber) || parts_.pixmap(b.partNumber).isNull()) ++missing;
    ASSERT_EQ(missing, 0);
    for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
        ui::theme::AppPrefs p = store.prefs();
        p.theme = mode;
        store.update(p);
        waitFor([] { return false; }, 600);
        view_->addPartAtViewCenter(QStringLiteral("FRIENDPART"));
        waitFor([] { return false; }, 200);
        ASSERT_TRUE(window_->grab().save(out + QStringLiteral("/statusbar-narrow-%1.png")
                                                   .arg(mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark")
                                                                                              : QStringLiteral("light"))));
    }
}

// BLD_REVIEW_SHOTS=<dir>: pictures for a PR, light and dark (skipped
// otherwise): the question Save to Server asks when the layout uses parts
// only another of your servers has.
TEST_F(MainWindowLive, PicturesOfTheSaveToServerWarning) {
    const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
    if (out.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS not set";
    QTemporaryDir root;
    const QString base = root.path() + QStringLiteral("/server-parts/");
    writeServerPart(base + QStringLiteral("friend.example/custom"), QStringLiteral("FRIENDPART"));
    parts_.addSearchPath(base + QStringLiteral("friend.example"));
    parts_.scan();
    {
        sync::ServerList list = sync::ServerList::load();
        list.add(QUrl(QStringLiteral("https://friend.example")), QStringLiteral("Sam’s server"));
        list.rename(http_.base(), QStringLiteral("Train club"));
        list.save();
    }
    // English plurals ("1 part", "3 parts"), as the app shows them.
    QTranslator english;
    for (const QString& qm : { QStringLiteral(":/i18n/bld_en.qm"), QStringLiteral(":/translations/bld_en.qm"),
                               qEnvironmentVariable("BLD_EN_QM") })
        if (!qm.isEmpty() && english.load(qm)) {
            QCoreApplication::installTranslator(&english);
            break;
        }
    for (QAction* a : window_->findChildren<QAction*>())
        if (QString(a->text()).remove(QLatin1Char('&')) == QStringLiteral("Disconnect")) a->trigger();
    ASSERT_FALSE(live_->active());
    for (int i = 0; i < 3; ++i) view_->addPartAtViewCenter(QStringLiteral("FRIENDPART"));
    http_.reply("/api/parts/catalog", 200, { { QStringLiteral("parts"), QJsonArray{} } });
    ui::theme::PrefsStore store(QStringLiteral("review-save-warning-shots"));
    ui::theme::ThemeManager themer(store);
    for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
        ui::theme::AppPrefs p = store.prefs();
        p.theme = mode;
        store.update(p);
        waitFor([] { return false; }, 400);
        std::optional<bool> go;
        Answers cancel{ { [&](QWidget* w) {
            waitFor([] { return false; }, 300);
            EXPECT_TRUE(w->grab().save(out + QStringLiteral("/save-warning-%1.png")
                                                 .arg(mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark")
                                                                                            : QStringLiteral("light"))));
            press(QStringLiteral("Cancel"))(w);
        } } };
        cancel.during([&] {
            window_->confirmOtherServerParts(http_.base(), QStringLiteral("bld_pat_test"), window_.get(), [&](bool g) { go = g; });
            ASSERT_TRUE(waitFor([&] { return go.has_value() && cancel.done(); }));
        });
        QCoreApplication::removeTranslator(&english);
        QCoreApplication::installTranslator(&english);
    }
    QCoreApplication::removeTranslator(&english);
}


// ---- Shared (read-only) modules on a live layout (docs/shared-modules.md) ----

namespace {

const QString kSharedLib = QStringLiteral("5f0c1a2b-3c4d-4e5f-8a9b-0c1d2e3f4a5b");

class SharedModulesLive : public MainWindowLive {
protected:
    sync::ServerInfo serverInfo() const override {
        sync::ServerInfo info;
        info.features = QStringList{ QStringLiteral("liveSync"), QStringLiteral("signIn"), QStringLiteral("moduleMemberKeys"),
                                     QStringLiteral("sharedModules") };
        return info;
    }
    void beforeOpen() override {
        rows(8, true, false);
        // (No kept version to compare with: "no longer available", asked for once.)
    }
    // What the server says about the layout's shared modules.
    void rows(int latest, bool canUpdate, bool canDetach, const QString& state = QStringLiteral("shared")) {
        http_.clear("/api/layouts/L1/shared-modules");
        http_.reply("/api/layouts/L1/shared-modules", 200,
                    { { QStringLiteral("canUpdate"), canUpdate },
                      { QStringLiteral("canDetach"), canDetach },
                      { QStringLiteral("modules"),
                        QJsonArray{ QJsonObject{ { QStringLiteral("placedId"), QStringLiteral("M") }, { QStringLiteral("moduleId"), kSharedLib },
                                                 { QStringLiteral("state"), state }, { QStringLiteral("version"), 7 },
                                                 { QStringLiteral("title"), QStringLiteral("Harbor crane") },
                                                 { QStringLiteral("owner"), QJsonObject{ { QStringLiteral("kind"), QStringLiteral("user") },
                                                                                         { QStringLiteral("name"), QStringLiteral("Alice") } } },
                                                 { QStringLiteral("latest"), latest },
                                                 { QStringLiteral("latestNote"), QStringLiteral("longer pier") } } } } });
    }
    // Someone placed Alice's shared module (the layout's first two parts) in the layout.
    void placeShared() {
        ws_.remoteEdit([](core::Map& s) {
            core::Module m;
            m.id = QStringLiteral("M");
            m.name = QStringLiteral("Harbor crane");
            m.memberIds = { brickAt(s, 0).guid, brickAt(s, 1).guid };
            m.libraryModuleId = kSharedLib;
            m.libraryVersion = 7;
            m.shared = QJsonObject{ { QStringLiteral("by"), QStringLiteral("Alice") } };
            s.sidecar.modules.push_back(m);
        });
        ASSERT_TRUE(waitFor([&] { return view_->currentMap() && !view_->currentMap()->sidecar.modules.empty(); }));
        ASSERT_TRUE(waitFor([&] { return window_->sharedModuleRowsKnown(); }));
    }
    // The server's own step, as its room sends it: version `to`, with what to review.
    void serverPuts(int to, int from) {
        ws_.remoteEdit([to, from](core::Map& s) {
            core::Module& m = s.sidecar.modules.front();
            m.libraryVersion = to;
            m = core::withReview(m, core::SharedReview{ from, to, 1 });
        });
        ASSERT_TRUE(waitFor([&] { return mod().libraryVersion == to; }));
    }
public:
    void pictures(bool after) {
        const QString out = qEnvironmentVariable("BLD_REVIEW_SHOTS");
        const QStringList libs = qEnvironmentVariable("BLD_PARTS").split(QLatin1Char(':'), Qt::SkipEmptyParts);
        if (out.isEmpty() || libs.isEmpty()) GTEST_SKIP() << "BLD_REVIEW_SHOTS / BLD_PARTS not set";
        for (const QString& p : libs) parts_.addSearchPath(p);
        ASSERT_GT(parts_.scan(), 700);
        ui::theme::PrefsStore store(QStringLiteral("review-shared-p2-shots"));
        ui::theme::ThemeManager themer(store);
        window_->resize(1440, 900);
        window_->show();
        const QByteArray away = "/api/layouts/L1/shared-modules/away";
        http_.hold.insert(away);
        QJsonArray list;
        if (after)
            list << QJsonObject{ { QStringLiteral("placedId"), QStringLiteral("M") }, { QStringLiteral("moduleId"), kSharedLib },
                                 { QStringLiteral("from"), 7 }, { QStringLiteral("to"), 8 }, { QStringLiteral("version"), 8 },
                                 { QStringLiteral("title"), QStringLiteral("Harbor crane") }, { QStringLiteral("at"), 1 } };
        http_.reply(away, 200, { { QStringLiteral("updates"), list } });
        placeShared();
        ASSERT_TRUE(waitFor([&] { return posts(away) == 1; }));
        serverPuts(8, 7);
        rows(8, true, false);
        http_.release(away);
        waitFor([] { return false; }, 300);
        view_->rebuildScene();
        waitFor([&] { return !view_->loadingCard() || !view_->loadingCard()->isVisible(); }, 30000);
        int missing = 0;
        for (const auto& L : view_->currentMap()->layers())
            if (L->kind() == core::LayerKind::Brick)
                for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks)
                    if (!parts_.metadata(b.partNumber) || parts_.pixmap(b.partNumber).isNull()) ++missing;
        ASSERT_EQ(missing, 0);
        window_->findChild<ui::NoticeArea*>()->hideNotice(QStringLiteral("server-features"));
        if (auto* warning = window_->findChild<QWidget*>(QStringLiteral("partsSyncFailed"))) warning->hide();
        view_->fitAll();
        ui::SharedUpdatesDialog* dlg = nullptr;
        if (after) {
            window_->findChild<QAction*>(QStringLiteral("modules.sharedUpdates"))->trigger();
            dlg = window_->sharedUpdatesDialog();
            ASSERT_NE(dlg, nullptr);
            ASSERT_TRUE(waitFor([&] { return !dlg->current().isEmpty(); }));
        }
        for (const auto mode : { ui::theme::ThemeChoice::Light, ui::theme::ThemeChoice::Dark }) {
            ui::theme::AppPrefs p = store.prefs();
            p.theme = mode;
            store.update(p);
            waitFor([] { return false; }, 600);
            window_->statusBar()->clearMessage();
            const QString scheme = mode == ui::theme::ThemeChoice::Dark ? QStringLiteral("dark") : QStringLiteral("light");
            EXPECT_TRUE(window_->grab().save(out + QStringLiteral("/%1-opening-%2.png").arg(after ? QStringLiteral("after") : QStringLiteral("before"), scheme)));
            if (dlg) {
                EXPECT_TRUE(dlg->grab().save(out + QStringLiteral("/after-setting-%1.png").arg(scheme)));
            }
        }
        if (dlg) dlg->close();
    }
protected:
    const core::Module& mod() { return view_->currentMap()->sidecar.modules.front(); }
    ui::SharedModulesBar* bar() { return view_->sharedModulesBar(); }
    ui::NoticeArea* notices() { return window_->findChild<ui::NoticeArea*>(); }
    int posts(const QByteArray& path) const {
        int n = 0;
        for (const auto& r : http_.requests)
            if (r.method == "POST" && r.path == path) ++n;
        return n;
    }
    QJsonObject lastBody(const QByteArray& path) const {
        for (auto it = http_.requests.rbegin(); it != http_.requests.rend(); ++it)
            if (it->method == "POST" && it->path == path) return QJsonDocument::fromJson(it->body).object();
        return {};
    }
    ui::ModuleLibraryEntry entry(const QString& action) {
        // (the Modules panel's menu for the module)
        QMenu menu;
        window_->findChild<ui::ModulesPanel*>()->fillMenu(menu, QStringLiteral("M"));
        for (QAction* a : menu.actions())
            if (a->objectName() == QStringLiteral("moduleLibrary_") + action) return { action, a->text(), a->isEnabled(), a->toolTip() };
        return {};
    }
};

}  // namespace

// A layout with a shared module is doc shape 4, so builds that don't know
// the lock are told plainly instead of being cut off mid-edit; one without
// stays in the shape it has.
TEST_F(SharedModulesLive, ALayoutMovesToShape4WithItsFirstSharedModule) {
    const auto stamp = [&] { return ws_.doc.toJson().value(QLatin1String("meta")).toObject().value(QLatin1String("schemaVersion")).toInt(); };
    EXPECT_LT(stamp(), sync::kDocShapeShared);
    placeShared();
    EXPECT_EQ(stamp(), sync::kDocShapeShared);
    // This build reads it; one that writes shape 3 (2.1.4) doesn't, and says so.
    EXPECT_TRUE(sync::canReadDoc(4));
    EXPECT_FALSE(sync::canReadDoc(4, 3, 1));
    EXPECT_TRUE(live_->active());
}

// Update on a live layout is the server's step: one writer, so two people
// pressing it get the parts once. The desktop changes nothing itself; the
// change arrives like any edit, with Go back.
TEST_F(SharedModulesLive, UpdateAndGoBackAreTheServersSteps) {
    placeShared();
    ASSERT_TRUE(waitFor([&] { return bar()->updatesShown(); }));
    EXPECT_EQ(bar()->updatesText(), QStringLiteral("“Harbor crane” has a new version from Alice (v8): “longer pier”."));
    const QByteArray apply = "/api/layouts/L1/shared-modules/M/apply";
    http_.hold.insert(apply);
    http_.reply(apply, 200, { { QStringLiteral("ok"), true }, { QStringLiteral("placedId"), QStringLiteral("M") },
                              { QStringLiteral("changed"), true }, { QStringLiteral("version"), 8 }, { QStringLiteral("from"), 7 } });
    const QSet<QString> members = mod().memberIds;
    bar()->updateButton()->click();
    ASSERT_TRUE(waitFor([&] { return posts(apply) == 1; }));
    EXPECT_EQ(lastBody(apply), (QJsonObject{ { QStringLiteral("version"), 8 } }));
    // While it's on its way: no second press, and nothing changed here.
    EXPECT_FALSE(bar()->updateButton()->isEnabled());
    bar()->updateButton()->click();
    EXPECT_EQ(mod().memberIds, members);
    EXPECT_EQ(mod().libraryVersion, 7);
    rows(8, true, false);
    http_.release(apply);
    serverPuts(8, 7);
    EXPECT_EQ(posts(apply), 1);
    ASSERT_TRUE(waitFor([&] { return bar()->reviewShown() && !bar()->updatesShown(); }));
    EXPECT_TRUE(bar()->reviewText().startsWith(QStringLiteral("“Harbor crane” is now version 8.")));
    EXPECT_FALSE(live_->canUndo()) << "the server's change is in nobody's undo";

    // Go back to version 7: the same step with the older version.
    ASSERT_TRUE(waitFor([&] { return bar()->goBackButton()->isEnabled(); }));
    EXPECT_EQ(bar()->goBackButton()->text(), QStringLiteral("Go back to version 7"));
    bar()->goBackButton()->click();
    ASSERT_TRUE(waitFor([&] { return posts(apply) == 2; }));
    EXPECT_EQ(lastBody(apply), (QJsonObject{ { QStringLiteral("version"), 7 } }));

    // OK is an ordinary edit: everyone in the layout stops seeing the notice.
    ASSERT_TRUE(waitFor([&] { return bar()->okButton()->isEnabled(); }));
    bar()->okButton()->click();
    ASSERT_TRUE(waitFor([&] {
        const auto map = sync::mapFromDocJson(ws_.doc.toJson());
        return map && !map->sidecar.modules.empty() && !core::sharedPlaced(map->sidecar.modules.front())->review;
    }));
    EXPECT_TRUE(live_->active());
}

// Updated while you were away: an Automatically layout the server updated
// while you didn't have it open says so on opening (once), instead of "is
// now version 8", with Go back (the server's step) and OK.
TEST_F(SharedModulesLive, UpdatedWhileYouWereAwayIsSaidOnOpeningWithGoBack) {
    const QByteArray away = "/api/layouts/L1/shared-modules/away";
    http_.hold.insert(away);
    http_.reply(away, 200,
                { { QStringLiteral("updates"),
                    QJsonArray{ QJsonObject{ { QStringLiteral("placedId"), QStringLiteral("M") }, { QStringLiteral("moduleId"), kSharedLib },
                                             { QStringLiteral("from"), 7 }, { QStringLiteral("to"), 8 }, { QStringLiteral("version"), 8 },
                                             { QStringLiteral("title"), QStringLiteral("Harbor crane") }, { QStringLiteral("at"), 1 } } } } });
    placeShared();
    ASSERT_TRUE(waitFor([&] { return posts(away) == 1; }));
    serverPuts(8, 7);
    http_.release(away);
    const QString id = QStringLiteral("shared-away");
    ASSERT_TRUE(waitFor([&] { return notices()->isShown(id); }));
    auto* card = notices()->card(id);
    EXPECT_EQ(card->findChild<QLabel*>(QStringLiteral("NoticeTitle"))->text(), QStringLiteral("Updated while you were away"));
    EXPECT_TRUE(card->findChild<QLabel*>(QStringLiteral("NoticeText"))
                    ->text()
                    .startsWith(QStringLiteral("“Harbor crane” went from version 7 to 8: this layout takes Alice's updates automatically.")))
        << card->findChild<QLabel*>(QStringLiteral("NoticeText"))->text().toStdString();
    // Not also told as "is now version 8".
    for (int i = 0; i < 5; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    EXPECT_FALSE(bar()->reviewShown());
    // Asked once per opening.
    EXPECT_EQ(posts(away), 1);
    // Go back: the server's step with version 7.
    const QByteArray apply = "/api/layouts/L1/shared-modules/M/apply";
    http_.reply(apply, 200, { { QStringLiteral("ok"), true }, { QStringLiteral("placedId"), QStringLiteral("M") },
                              { QStringLiteral("changed"), true }, { QStringLiteral("version"), 7 }, { QStringLiteral("from"), 8 } });
    QPushButton* back = nullptr;
    for (auto* b : card->findChildren<QPushButton*>())
        if (b->text() == QStringLiteral("Go Back to Version 7")) back = b;
    ASSERT_NE(back, nullptr);
    back->click();
    ASSERT_TRUE(waitFor([&] { return posts(apply) == 1; }));
    EXPECT_EQ(lastBody(apply), (QJsonObject{ { QStringLiteral("version"), 7 } }));
    ASSERT_TRUE(waitFor([&] { return !notices()->isShown(id); }));
}

// Modules › Updates from Shared Modules…: the server's setting, Ask first
// to begin with; choosing Automatically asks the server, and a change made
// elsewhere shows at once.
TEST_F(SharedModulesLive, TheSettingIsTheServersAndFollowsIt) {
    placeShared();
    auto* act = window_->findChild<QAction*>(QStringLiteral("modules.sharedUpdates"));
    ASSERT_NE(act, nullptr);
    act->trigger();
    ui::SharedUpdatesDialog* dlg = window_->sharedUpdatesDialog();
    ASSERT_NE(dlg, nullptr);
    ASSERT_TRUE(waitFor([&] { return dlg->current() == QStringLiteral("ask"); }));
    EXPECT_TRUE(dlg->askButton()->isChecked());
    ASSERT_TRUE(waitFor([&] { return dlg->autoButton()->isEnabled(); }));
    const QByteArray put = "/api/layouts/L1/shared-modules/updates";
    http_.reply(put, 200, { { QStringLiteral("ok"), true }, { QStringLiteral("updates"), QStringLiteral("auto") } });
    dlg->autoButton()->click();
    ASSERT_TRUE(waitFor([&] {
        for (const auto& r : http_.requests)
            if (r.method == "PUT" && r.path == put) return QJsonDocument::fromJson(r.body).object() == QJsonObject{ { QStringLiteral("updates"), QStringLiteral("auto") } };
        return false;
    }));
    EXPECT_TRUE(dlg->autoButton()->isChecked());
    // Someone else sets it back (the layout's live hint): the dialog follows.
    http_.clear("/api/layouts/L1/shared-modules");
    http_.reply("/api/layouts/L1/shared-modules", 200,
                { { QStringLiteral("updates"), QStringLiteral("ask") }, { QStringLiteral("canUpdate"), true }, { QStringLiteral("modules"), QJsonArray{} } });
    window_->onServerHint(QJsonObject{ { QStringLiteral("kind"), QStringLiteral("layout") }, { QStringLiteral("id"), QStringLiteral("L1") } });
    ASSERT_TRUE(waitFor([&] { return dlg->current() == QStringLiteral("ask"); }));
    dlg->close();
}

// BLD_REVIEW_SHOTS=<dir> BLD_PARTS=<library dirs>: phase 2's pictures, light
// and dark. "Before": opening a layout the server updated meanwhile, as
// main shows it (the server says nothing about the time away). "After":
// "Updated while you were away", and the setting.
TEST_F(SharedModulesLive, PicturesBeforePhase2) { pictures(false); }
TEST_F(SharedModulesLive, PicturesOfPhase2) { pictures(true); }

// The lock on a live layout: a change to the module's parts never leaves
// this desktop (the server would end the connection over it).
TEST_F(SharedModulesLive, AChangeToItsPartsIsRefusedHereAndNeverSent) {
    placeShared();
    const QByteArray before = ws_.doc.encodeState();
    core::Map& m = *view_->currentMap();
    view_->undoStack()->push(new edit::RenameModuleCommand(m, QStringLiteral("M"), QStringLiteral("My crane")));
    edit::DeleteBricksCommand::Entry e;
    e.layerIndex = brickRef(m, 0).layerIndex;
    e.indexInLayer = 0;
    e.brick = brickAt(m, 0);
    view_->undoStack()->push(new edit::DeleteBricksCommand(m, { e }));
    for (int i = 0; i < 10; ++i) QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
    EXPECT_EQ(mod().name, QStringLiteral("Harbor crane"));
    EXPECT_EQ(mod().memberIds.size(), 2);
    EXPECT_TRUE(notices()->isShown(QStringLiteral("shared-lock")));
    EXPECT_EQ(ws_.doc.encodeState(), before) << "nothing reached the server";
    EXPECT_TRUE(live_->active());

    // Moving it whole is an ordinary edit, and its placement goes with it.
    view_->undoStack()->push(new edit::MoveModuleCommand(m, QStringLiteral("M"), QPointF(16, 0)));
    ASSERT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(16, 0); }));
    EXPECT_TRUE(live_->active());
}

// Make it mine is for the layout's owner: greyed with the reason for anyone
// else; for the owner it asks first, says it can't be undone, and is the
// server's step.
TEST_F(SharedModulesLive, MakeItMineIsTheOwnersAndTheServersStep) {
    placeShared();
    ui::ModuleLibraryEntry mine = entry(QStringLiteral("shared-detach"));
    EXPECT_EQ(mine.label, QStringLiteral("Make It Mine…"));
    EXPECT_FALSE(mine.enabled);
    EXPECT_TRUE(mine.tip.startsWith(QStringLiteral("Only the layout's owner can do this")));
    EXPECT_TRUE(entry(QStringLiteral("shared-update")).enabled);
    EXPECT_EQ(entry(QStringLiteral("shared-update")).label, QStringLiteral("Update to Version 8"));

    rows(8, true, true);
    window_->onServerHint({ { QStringLiteral("kind"), QStringLiteral("layout") }, { QStringLiteral("id"), QStringLiteral("L1") } });
    ASSERT_TRUE(waitFor([&] { return entry(QStringLiteral("shared-detach")).enabled; })) << "a change of role shows without reopening";
    const QByteArray detach = "/api/layouts/L1/shared-modules/M/detach";
    http_.reply(detach, 200, { { QStringLiteral("ok"), true }, { QStringLiteral("changed"), true } });
    ui::ConfirmOptions asked;
    window_->confirmModuleLibrary_ = [&](const ui::ConfirmOptions& o) {
        asked = o;
        return false;
    };
    emit window_->findChild<ui::ModulesPanel*>()->libraryActionRequested(QStringLiteral("M"), QStringLiteral("shared-detach"));
    EXPECT_EQ(asked.title, QStringLiteral("Make “Harbor crane” yours?"));
    EXPECT_EQ(asked.removes, QStringLiteral("It stops following Alice: no more updates, and this can't be undone."));
    EXPECT_EQ(posts(detach), 0);
    window_->confirmModuleLibrary_ = [](const ui::ConfirmOptions&) { return true; };
    emit window_->findChild<ui::ModulesPanel*>()->libraryActionRequested(QStringLiteral("M"), QStringLiteral("shared-detach"));
    ASSERT_TRUE(waitFor([&] { return posts(detach) == 1; }));
    EXPECT_TRUE(core::isSharedModule(mod())) << "the desktop leaves the change to the server";
}

// The owner stopped sharing: the copy stays as it is and says so; the server
// refusing a step is told in plain words.
TEST_F(SharedModulesLive, ACopyNoLongerSharedSaysSoAndGetsNoUpdates) {
    rows(9, true, false, QStringLiteral("unshared"));
    placeShared();
    EXPECT_FALSE(bar()->updatesShown());
    auto* list = window_->findChild<ui::ModulesPanel*>()->findChild<QListWidget*>();
    ASSERT_TRUE(waitFor([&] { return list->count() > 0 && list->item(0)->text().contains(QStringLiteral("No longer shared · v7: no more updates")); }))
        << list->item(0)->text().toStdString();
    EXPECT_TRUE(entry(QStringLiteral("shared-update")).action.isEmpty());

    const QByteArray apply = "/api/layouts/L1/shared-modules/M/apply";
    http_.reply(apply, 409, { { QStringLiteral("error"), QStringLiteral("no_longer_shared") } });
    emit window_->findChild<ui::ModulesPanel*>()->libraryActionRequested(QStringLiteral("M"), QStringLiteral("shared-putback"));
    ASSERT_TRUE(waitFor([&] { return notices()->isShown(QStringLiteral("shared-step")); }));
    EXPECT_TRUE(live_->active());
}

namespace {

// A live layout with an ordinary module linked to the Module library (yours: not locked).
class LinkedModuleLive : public SharedModulesLive {
protected:
    void beforeOpen() override {
        SharedModulesLive::beforeOpen();
        http_.reply("/api/orgs", 200, { { QStringLiteral("orgs"), QJsonArray{} } });
        http_.reply("/api/catalog/settings", 200, QJsonObject{});
        http_.reply("/api/notices", 200, { { QStringLiteral("notices"), QJsonArray{} } });
        http_.reply("/api/modules", 200,
                    { { QStringLiteral("modules"),
                        QJsonArray{ QJsonObject{ { QStringLiteral("id"), kSharedLib }, { QStringLiteral("title"), QStringLiteral("Freight yard") },
                                                 { QStringLiteral("role"), QStringLiteral("owner") }, { QStringLiteral("docVersion"), 2 },
                                                 { QStringLiteral("latestVersion"), 2 } } } } });
        http_.reply("/api/modules?owner=shared", 200, { { QStringLiteral("modules"), QJsonArray{} } });
        core::Map module;
        auto sheet = std::make_unique<core::LayerBrick>();
        sheet->guid = core::newBbmId();
        sheet->name = QStringLiteral("Track");
        core::Brick b;
        b.guid = core::newBbmId();
        b.partNumber = QStringLiteral("3001.1");
        b.displayArea = QRectF(0, 0, 4, 2);
        sheet->bricks.push_back(b);
        module.layers().push_back(std::move(sheet));
        http_.replyRaw(("/api/modules/" + kSharedLib + "/snapshot").toUtf8(), 200, sync::moduleSnapshotFor(module, {}),
                       "application/octet-stream");
    }
};

}  // namespace

// "Update from Module library" on a live layout goes through the server:
// the desktop used to take the old parts out and put the new ones in
// itself, and two people doing that at the same moment each put a full set
// in. Now it is the server's one step, for everyone; Go back takes it back.
TEST_F(LinkedModuleLive, UpdateFromModuleLibraryIsTheServersStepSoTwoPeopleCantDoubleTheParts) {
    ws_.remoteEdit([](core::Map& s) {
        core::Module m;
        m.id = QStringLiteral("M");
        m.name = QStringLiteral("Freight yard");
        m.memberIds = { brickAt(s, 0).guid, brickAt(s, 1).guid };
        m.libraryModuleId = kSharedLib;
        m.libraryVersion = 1;
        s.sidecar.modules.push_back(m);
    });
    ASSERT_TRUE(waitFor([&] { return view_->currentMap() && !view_->currentMap()->sidecar.modules.empty(); }));
    auto* library = window_->findChild<ui::ServerLibrary*>();
    ASSERT_NE(library, nullptr);
    ASSERT_TRUE(waitFor([&] { return library->state() == ui::ServerLibrary::State::Ready && library->module(kSharedLib); }))
        << library->stateText().toStdString();
    EXPECT_EQ(entry(QStringLiteral("pull")).label, QStringLiteral("Update from Module library (v2)"));

    const QByteArray apply = "/api/layouts/L1/shared-modules/M/apply";
    http_.reply(apply, 200, { { QStringLiteral("ok"), true }, { QStringLiteral("placedId"), QStringLiteral("M") },
                              { QStringLiteral("changed"), true }, { QStringLiteral("version"), 2 }, { QStringLiteral("from"), 1 } });
    ui::ConfirmOptions asked;
    window_->confirmModuleLibrary_ = [&](const ui::ConfirmOptions& o) {
        asked = o;
        return true;
    };
    const QSet<QString> members = mod().memberIds;
    const QByteArray before = ws_.doc.encodeState();
    emit window_->findChild<ui::ModulesPanel*>()->libraryActionRequested(QStringLiteral("M"), QStringLiteral("pull"));
    ASSERT_TRUE(waitFor([&] { return posts(apply) == 1; }));
    EXPECT_EQ(lastBody(apply), (QJsonObject{ { QStringLiteral("version"), 2 } }));
    // (Its version 1 isn't kept to compare with, so it asked first, and says how to take it back.)
    EXPECT_EQ(asked.keeps, QStringLiteral("Its name, colors and place on the map stay. You can go back to the version it has now."));
    ASSERT_TRUE(waitFor([&] { return notices()->isShown(QStringLiteral("module-pulled")); }));
    // The desktop itself changed nothing: the parts come from the server's step.
    EXPECT_EQ(mod().memberIds, members);
    EXPECT_EQ(ws_.doc.encodeState(), before);
    EXPECT_FALSE(live_->canUndo());
    EXPECT_TRUE(live_->active());
}

// An operating session runs on the server (Live Ops design 4.3): the desktop
// locks the track with the banner, puts a part moved meanwhile back without
// sending it, and the server's 1008 "ops_refused" loads the layout again
// with a notice saying why, still live (no "Live layout closed" box).
TEST_F(MainWindowLive, ASessionLocksTheTrackAndARefusalLoadsTheLayoutAgain) {
    ws_.remoteEdit([](core::Map& m) {
        m.sidecar.opsSessions.append(QJsonObject{ { QStringLiteral("id"), QStringLiteral("os-1") },
                                                  { QStringLiteral("name"), QStringLiteral("Session 12") },
                                                  { QStringLiteral("status"), QStringLiteral("running") },
                                                  { QStringLiteral("host"), QStringLiteral("someone") },
                                                  { QStringLiteral("layout"), QStringLiteral("L1") },
                                                  { QStringLiteral("crew"), QJsonArray() } });
    });
    ASSERT_TRUE(waitFor([&] { return view_->opsLock().has_value(); }));
    ASSERT_TRUE(view_->opsBanner() && !view_->opsBanner()->isHidden()); // (the window isn't shown here)
    EXPECT_TRUE(view_->opsBanner()
                    ->findChild<QLabel*>(QStringLiteral("OpsSessionBarText"))
                    ->text()
                    .contains(QStringLiteral("Session 12 running")));

    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    const int sent = ws_.updatesReceived;
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(0, 8) } }));
    ASSERT_TRUE(waitFor([&] { return brickAt(*view_->currentMap(), 0).displayArea == original_; }));
    waitFor([] { return false; }, 200);
    EXPECT_EQ(brickArea(ws_.doc, 0), original_);
    EXPECT_EQ(ws_.updatesReceived, sent);

    auto* notices = window_->findChild<ui::NoticeArea*>();
    ASSERT_TRUE(notices);
    const std::size_t connections = ws_.authHeaders.size();
    Answers none;
    none.during([&] {
        ws_.dropAll(QWebSocketProtocol::CloseCodePolicyViolated, QStringLiteral("ops_refused"));
        ASSERT_TRUE(waitFor([&] { return notices->isShown(QStringLiteral("ops-refused")); }));
        ASSERT_TRUE(waitFor(
            [&] { return ws_.authHeaders.size() > connections && session().status() == Status::Synced; }));
    });
    EXPECT_EQ(none.unexpected, 0);
    EXPECT_TRUE(live_->active());
    ASSERT_TRUE(waitFor([&] { return view_->opsLock().has_value(); }));
}

namespace {

QAction* actionCalled(QWidget& window, const QString& text) {
    for (QAction* a : window.findChildren<QAction*>())
        if (QString(a->text()).remove(QLatin1Char('&')) == text) return a;
    ADD_FAILURE() << "no action " << text.toStdString();
    return nullptr;
}

QJsonObject runningSession() {
    return { { QStringLiteral("id"), QStringLiteral("os-1") },
             { QStringLiteral("name"), QStringLiteral("Session 12") },
             { QStringLiteral("status"), QStringLiteral("running") },
             { QStringLiteral("host"), QStringLiteral("someone") },
             { QStringLiteral("layout"), QStringLiteral("L1") },
             { QStringLiteral("startedAt"), 1000 },
             { QStringLiteral("crew"), QJsonArray() } };
}

QString sessionStatus(const core::Map& m) {
    return m.sidecar.opsSessions.at(0).toObject().value(QStringLiteral("status")).toString();
}

} // namespace

// Disconnect says the layout stays open "as an unsaved copy": it was taken
// for saved, so closing the app or opening another layout dropped it unasked.
TEST_F(MainWindowLive, TheCopyLeftAfterDisconnectingIsUnsavedAsItSays) {
    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    ASSERT_FALSE(live_->active());
    ASSERT_TRUE(view_->currentMap());
    EXPECT_FALSE(view_->undoStack()->isClean());
    EXPECT_TRUE(window_->windowTitle().contains(QStringLiteral(" *"))) << window_->windowTitle().toStdString();
    view_->undoStack()->setClean();
}

// A session that runs on the server is paused in a copy: a file saved from
// the live layout, and what is left here after disconnecting. The live
// layout's own goes on.
TEST_F(MainWindowLive, ASessionIsPausedInTheCopiesOfALiveLayout) {
    ws_.remoteEdit([](core::Map& m) { m.sidecar.opsSessions.append(runningSession()); });
    ASSERT_TRUE(waitFor([&] { return view_->opsLock().has_value(); }));
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("copy.bld-layout"));
    Answers save{ { chooseFile(path) } };
    save.during([&] { actionCalled(*window_, QStringLiteral("Save As…"))->trigger(); });
    EXPECT_EQ(save.unexpected, 0);
    const auto file = import::readLayoutFile(path, dir.path());
    ASSERT_TRUE(file.ok()) << file.error.toStdString();
    EXPECT_EQ(sessionStatus(*file.map), QStringLiteral("paused"));
    EXPECT_EQ(sessionStatus(*view_->currentMap()), QStringLiteral("running"));
    EXPECT_TRUE(live_->active());

    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    ASSERT_FALSE(live_->active());
    EXPECT_EQ(sessionStatus(*view_->currentMap()), QStringLiteral("paused"));
    EXPECT_FALSE(view_->opsLock());
    waitFor([] { return false; }, 100);
    EXPECT_EQ(sessionStatus(*sync::mapFromDocJson(ws_.doc.toJson())), QStringLiteral("running"));
    view_->undoStack()->setClean();
}

// A file that can't be opened leaves the live layout live.
TEST_F(MainWindowLive, AFileThatCantBeOpenedLeavesTheLiveLayoutLive) {
    QTemporaryDir dir;
    const QString bad = dir.filePath(QStringLiteral("broken.bbm"));
    {
        QFile f(bad);
        ASSERT_TRUE(f.open(QIODevice::WriteOnly));
        f.write("<Map><Version>9</Ver");
    }
    Answers told{ { box(QStringLiteral("broken.bbm couldn't be opened"), QStringLiteral("OK")) } };
    bool opened = true;
    told.during([&] { opened = window_->openFile(bad); });
    EXPECT_FALSE(opened);
    EXPECT_TRUE(live_->active());
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    EXPECT_TRUE(waitFor([&] { return brickArea(ws_.doc, 0) == original_.translated(8, 0); }));
}

// Changes made offline while a session had started on the server: the card
// says so in words, and offers to keep them as a new layout.
TEST_F(MainWindowLive, OfflineChangesDuringASessionAreSaidAndKept) {
    ws_.dropAll(QWebSocketProtocol::CloseCodeGoingAway);
    ASSERT_TRUE(waitFor([&] { return session().status() != Status::Synced; }));
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    ASSERT_TRUE(waitFor([&] { return session().offlineEdits().has_value(); }));
    ws_.remoteEdit([](core::Map& s) { s.sidecar.opsSessions.append(runningSession()); });
    auto* notices = window_->notices();
    ASSERT_TRUE(waitFor([&] { return notices->isShown(QStringLiteral("live-not-taken")); }));
    auto* card = notices->card(QStringLiteral("live-not-taken"));
    QStringList words;
    for (auto* l : card->findChildren<QLabel*>()) words << l->text();
    const QString all = words.join(QLatin1Char('\n'));
    EXPECT_TRUE(all.contains(QStringLiteral("An operating session is running in “Show 2026”"))) << all.toStdString();
    EXPECT_FALSE(all.contains(QStringLiteral("view only"))) << all.toStdString();
    bool keep = false;
    for (auto* b : card->findChildren<QPushButton*>())
        keep = keep || QString(b->text()).remove(QLatin1Char('&')) == QStringLiteral("Save My Changes as a New Layout");
    EXPECT_TRUE(keep);
    EXPECT_TRUE(live_->active());
    EXPECT_EQ(brickArea(ws_.doc, 0), original_);
}

// Someone else's change arrives while a window here is open to change
// something on the map: it waits, and both changes are kept. The window
// answered about a map that was gone by then.
TEST_F(MainWindowLive, SomeoneElsesChangeWaitsForAnOpenWindow) {
    Answers info{ { [&](QWidget* w) {
        auto* author = w->findChild<QLineEdit*>();
        ASSERT_NE(author, nullptr);
        ws_.remoteEdit([](core::Map& s) { brickAt(s, 1).displayArea.translate(0, 16); });
        waitFor([] { return false; }, 300);
        EXPECT_EQ(brickAt(*view_->currentMap(), 1).displayArea, otherOriginal_);
        author->setText(QStringLiteral("Riverside LUG"));
        qobject_cast<QDialog*>(w)->accept();
    } } };
    info.during([&] { actionCalled(*window_, QStringLiteral("General Info…"))->trigger(); });
    EXPECT_EQ(info.unexpected, 0);
    EXPECT_TRUE(waitFor([&] { return brickAt(*view_->currentMap(), 1).displayArea == otherOriginal_.translated(0, 16); }));
    EXPECT_TRUE(waitFor([&] {
        const auto there = sync::mapFromDocJson(ws_.doc.toJson());
        return there && there->author == QStringLiteral("Riverside LUG");
    }));
    EXPECT_EQ(brickArea(ws_.doc, 1), otherOriginal_.translated(0, 16));
    EXPECT_EQ(view_->currentMap()->author, QStringLiteral("Riverside LUG"));
}

// Other people's pointers and picks are on the map, not in its pictures.
TEST_F(MainWindowLive, OthersPointersArentInAnExportedPicture) {
    QTemporaryDir dir;
    const auto exported = [&](const QString& name) {
        const QString path = dir.filePath(name);
        Answers ok{ { [&](QWidget* w) {
            w->findChild<QLineEdit*>(QStringLiteral("exportImagePath"))->setText(path);
            press(QStringLiteral("OK"))(w);
        } } };
        ok.during([&] { actionCalled(*window_, QStringLiteral("Export as Image…"))->trigger(); });
        return QImage(path);
    };
    const QImage before = exported(QStringLiteral("before.png"));
    ASSERT_FALSE(before.isNull());
    sync::SyncSession other;
    other.open(ws_.url(), {}, false);
    ASSERT_TRUE(waitFor([&] { return other.status() == Status::Synced; }));
    other.setPresence(sync::presence::state({ QStringLiteral("u-sam"), QStringLiteral("Sam"), QStringLiteral("#60a5fa") },
                                            original_.center() + QPointF(400, 0), {}, 1));
    ASSERT_TRUE(waitFor([&] { return live_->people().size() == 1; }));
    const QImage with = exported(QStringLiteral("with.png"));
    EXPECT_EQ(with.size(), before.size());
    EXPECT_EQ(with, before);
}

// Opening a layout from the server asks about unsaved changes first; what is
// changed while the server answers is asked about too.
TEST_F(MainWindowLive, ALayoutOpenedFromTheServerAsksAboutChangesMadeMeanwhile) {
    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    view_->undoStack()->setClean();
    http_.reply("/api/version", 200,
                { { QStringLiteral("version"), QStringLiteral("9.0.0") },
                  { QStringLiteral("schemaVersion"), sync::kDocSchemaVersion },
                  { QStringLiteral("protocols"), QJsonArray{ QStringLiteral("y-websocket/1") } } });
    http_.hold.insert("/api/version");
    sync::LayoutEntry layout;
    layout.id = QStringLiteral("L2");
    layout.title = QStringLiteral("Winter show");
    layout.role = QStringLiteral("editor");
    window_->openServerLayoutOn(http_.base(), QStringLiteral("bld_pat_test"), layout);
    ASSERT_TRUE(waitFor([&] {
        return std::any_of(http_.requests.begin(), http_.requests.end(), [](const auto& r) { return r.path == "/api/version"; });
    }));
    core::Map& m = *view_->currentMap();
    const QPointF at = brickAt(m, 0).displayArea.topLeft();
    view_->undoStack()->push(new edit::MoveBricksCommand(m, { { brickRef(m, 0), at, at + QPointF(8, 0) } }));
    Answers asks{ { box(QStringLiteral("unsaved changes"), QStringLiteral("Cancel")) } };
    asks.during([&] {
        http_.release("/api/version");
        waitFor([&] { return asks.done(); }, 3000);
        waitFor([] { return false; }, 100);
    });
    EXPECT_FALSE(live_->active());
    EXPECT_EQ(brickAt(*view_->currentMap(), 0).displayArea, original_.translated(8, 0));
    view_->undoStack()->setClean();
}

// Disconnected before the live layout came in: what is open is the layout
// from before, which isn't a copy of the server's.
TEST_F(MainWindowLive, ALayoutThatNeverCameInDoesntNameTheOneThatStayed) {
    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    view_->undoStack()->setClean();
    ASSERT_TRUE(window_->openFile(QStringLiteral(BLD_SOURCE_DIR "/fixtures/bbm-corpus/tight-corner.bbm")));
    ASSERT_FALSE(window_->manifestExtras().source);
    http_.upgrade = [](QTcpSocket* s) { s->abort(); }; // (no way to the live layout)
    window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L9"), QStringLiteral("Elsewhere"), false, {} });
    waitFor([] { return false; }, 200);
    EXPECT_FALSE(window_->manifestExtras().source);
    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    ASSERT_FALSE(live_->active());
    EXPECT_FALSE(window_->manifestExtras().source);
    view_->undoStack()->setClean();
}

// The same, in your own layout with a session running: it isn't a copy, so
// it stays saved and its session goes on, whether you disconnect or the
// server ends it. What you change while it connects still counts.
TEST_F(MainWindowLive, ALayoutThatNeverCameInLeavesYourOwnAsItWas) {
    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    view_->undoStack()->setClean();
    QTemporaryDir dir;
    const QString path = dir.filePath(QStringLiteral("mine.bld-layout"));
    {
        QJsonObject own = runningSession();
        own.insert(QStringLiteral("layout"), QString()); // (started on this computer)
        view_->currentMap()->sidecar.opsSessions = QJsonArray{ own };
        QString error;
        ASSERT_TRUE(import::writeLayoutFile(*view_->currentMap(), path, &error)) << error.toStdString();
    }
    http_.upgrade = [](QTcpSocket* s) { s->abort(); }; // (no way to the live layout)
    const auto openMineThenLive = [&] {
        view_->undoStack()->setClean();
        ASSERT_TRUE(window_->openFile(path));
        ASSERT_TRUE(view_->undoStack()->isClean());
        window_->openLive({ http_.base(), QStringLiteral("bld_pat_test"), QStringLiteral("L9"), QStringLiteral("Elsewhere"), false, {} });
        waitFor([] { return false; }, 100);
        ASSERT_TRUE(live_->active());
        ASSERT_FALSE(live_->shown());
    };
    openMineThenLive();
    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    ASSERT_FALSE(live_->active());
    EXPECT_TRUE(view_->undoStack()->isClean());
    // Still that file: its name shows, and Save goes there.
    EXPECT_TRUE(window_->windowTitle().contains(QStringLiteral("mine.bld-layout"))) << window_->windowTitle().toStdString();
    EXPECT_EQ(sessionStatus(*view_->currentMap()), QStringLiteral("running"));

    openMineThenLive();
    Answers closed{ { press(QStringLiteral("OK")) } };
    closed.during([&] {
        QTimer::singleShot(0, &session(), [&] { emit session().ended(4404, QStringLiteral("not_found")); });
        ASSERT_TRUE(waitFor([&] { return closed.done() && !live_->active(); }));
    });
    EXPECT_TRUE(view_->undoStack()->isClean());
    EXPECT_EQ(sessionStatus(*view_->currentMap()), QStringLiteral("running"));

    openMineThenLive();
    view_->undoStack()->push(new QUndoCommand(QStringLiteral("a change")));
    waitFor([] { return false; }, 50);
    actionCalled(*window_, QStringLiteral("Disconnect"))->trigger();
    EXPECT_FALSE(view_->undoStack()->isClean());
    view_->undoStack()->setClean();
}

// Sheet options… on a live layout: they were set here and never sent, so the
// next change from anyone put them back.
TEST_F(MainWindowLive, SheetOptionsGoToTheServer) {
    const auto hulls = [](const core::Map& m) {
        for (const auto& l : m.layers())
            if (l->kind() == core::LayerKind::Brick) return l->hull.displayHulls;
        return false;
    };
    int sheet = -1;
    for (int i = 0; i < static_cast<int>(view_->currentMap()->layers().size()) && sheet < 0; ++i)
        if (view_->currentMap()->layers()[static_cast<size_t>(i)]->kind() == core::LayerKind::Brick) sheet = i;
    ASSERT_GE(sheet, 0);
    ASSERT_FALSE(hulls(*view_->currentMap()));
    Answers options{ { [](QWidget* w) {
        for (auto* box : w->findChildren<QCheckBox*>())
            if (box->text() == QStringLiteral("Display selection hulls")) box->setChecked(true);
        press(QStringLiteral("OK"))(w);
    } } };
    options.during([&] { emit window_->findChild<ui::LayerPanel*>()->layerOptionsRequested(sheet); });
    EXPECT_TRUE(waitFor([&] { return hulls(*sync::mapFromDocJson(ws_.doc.toJson())); }));
    ws_.remoteEdit([](core::Map& s) { brickAt(s, 1).displayArea.translate(0, 16); });
    ASSERT_TRUE(waitFor([&] { return brickAt(*view_->currentMap(), 1).displayArea == otherOriginal_.translated(0, 16); }));
    EXPECT_TRUE(hulls(*view_->currentMap()));
}

// While someone else's session runs, the Trains panel offers only what the
// session takes from you: a car's own facts, not where it stands or what it
// carries. A pause brings it all back.
TEST_F(MainWindowLive, TheTrainsPanelHoldsBackInSomeoneElsesSession) {
    auto* trains = window_->findChild<ui::TrainsPanel*>();
    ASSERT_NE(trains, nullptr);
    ws_.remoteEdit([](core::Map& m) { m.sidecar.rollingStock.push_back(core::simpleStock(QStringLiteral("car-1"), 24)); });
    const auto offered = [&] {
        QStringList out;
        auto* row = trains->findChild<QFrame*>(QStringLiteral("stock_car-1"));
        for (const char* name : { "carPlace", "carLoad", "stockChange" })
            if (row && row->findChild<QWidget*>(QLatin1String(name))) out << QLatin1String(name);
        if (trains->findChild<QPushButton*>(QStringLiteral("trainNew"))->isEnabled()) out << QStringLiteral("trainNew");
        return out.join(QLatin1Char(' ')).toStdString();
    };
    const std::string all = "carPlace carLoad stockChange trainNew";
    ASSERT_TRUE(waitFor([&] { return offered() == all; })) << offered();
    ws_.remoteEdit([](core::Map& m) { m.sidecar.opsSessions.append(runningSession()); });
    EXPECT_TRUE(waitFor([&] { return offered() == "stockChange"; })) << offered();
    ws_.remoteEdit([](core::Map& m) {
        QJsonObject s = m.sidecar.opsSessions.at(0).toObject();
        s.insert(QStringLiteral("status"), QStringLiteral("paused"));
        m.sidecar.opsSessions.replace(0, s);
    });
    EXPECT_TRUE(waitFor([&] { return offered() == all; })) << offered();
}
