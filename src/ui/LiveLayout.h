#pragma once

#include <QSet>

#include <optional>

// A layout open live from a collaborative server, shown in the MapView
// (sync phase P4). While it is open:
//
// - the map is reloaded from the shared document whenever it changes
//   (first sync, other people's edits, undo / redo), keeping the view's
//   zoom and scroll position;
// - each of the editor's own edits (an undo-stack step) goes to the server,
//   and the undo stack is emptied: Undo / Redo go through undo() / redo(),
//   which revert only this desktop's own edits;
// - others' changes wait while a mouse button is down on the map;
// - with view-only access, clicks on the map are ignored and any edit that
//   still happens (a menu command) is put back;
// - out of step with the server, edits are offline edits (SyncSession):
//   the map shows them, and back in step offlineEditsReady() asks for the
//   compare window.

#include "Presence.h"
#include "SyncSession.h"

#include <QObject>
#include <QString>
#include <QUrl>

class QGraphicsItem;
class QTimer;

namespace bld::ui {

class MapView;

class LiveLayout : public QObject {
    Q_OBJECT
public:
    explicit LiveLayout(MapView& view, QObject* parent = nullptr);
    ~LiveLayout() override;

    // `cacheDir` keeps the layout and offline edits on disk; empty for none.
    void open(const QUrl& socketUrl, const QString& token, bool readOnly, const QString& title,
              const QString& cacheDir = {});
    void close();
    bool active() const { return active_; }
    // The layout has come in and is what the map shows (before that, the map
    // still shows what was open).
    bool shown() const { return reloadedOnce_; }
    // This layout, for its background picture (core/OriginalFiles.h).
    const QString& pictureScope() const { return pictureScope_; }
    // The server ended the sign-in (sync::isSignInEnded): still open here,
    // edits kept as offline edits until its owner signs in again.
    bool signedOut() const { return signedOut_; }
    QString title() const { return title_; }
    // The server's id of the layout open (empty before setUser).
    QString layoutId() const { return layoutId_; }
    // Our user id on the server (empty before setUser).
    QString userId() const { return user_.id; }
    bool readOnly() const { return session_.readOnly(); }
    // Our access changed while open: view only, or editor again
    // (SyncSession::setReadOnly). Edits the server didn't take end the
    // session with them left open as an unsaved copy (ended()).
    void setReadOnly(bool readOnly);

    bool undo();
    bool redo();
    bool canUndo() const { return session_.canUndo(); }
    bool canRedo() const { return session_.canRedo(); }

    // "Connected", "Reconnecting…", "Offline, 2 unsynced edits", plus
    // "view only".
    QString statusText() const;

    sync::SyncSession& session() { return session_; }

    // Who we are on this layout, for our cursor's name and color (the
    // color is the web's, per user and layout).
    void setUser(const QString& userId, const QString& displayName, const QString& layoutId);
    // Other people's cursors and selections drawn on the map right now.
    int drawnPeers() const { return drawnPeers_; }
    // Everyone else here, one entry per person (however many apps or tabs
    // they have open), in the colors every app gives them; by name.
    struct Person {
        QString name;
        QString color;
        bool operator==(const Person&) const = default;
    };
    const QList<Person>& people() const { return people_; }

signals:
    // The map was replaced: panels bound to the old one must re-bind.
    void mapReloaded();
    void statusTextChanged(const QString& text);
    void undoStateChanged();
    // An undo (or a redo, `undo` false) found the step changed by someone else since: nothing changed.
    void nothingToUndo(bool undo);
    // Down to view only before our latest edits reached the server: it didn't
    // take them. Still live; session().notTaken() holds them for saving.
    void editsNotTaken();
    void peopleChanged();
    // Someone else ungrouped or deleted the module being edited here: Edit
    // module has closed (MapView leaves it); `name` is the module's.
    void editedModuleGone(const QString& name);
    // The live layout closed for good (access taken away, the layout
    // deleted, a refused merge…): the whole message to show
    // (sync::liveCloseText), and the server's own code as details when the
    // message couldn't say why (sync::liveCloseDetail).
    void ended(const QString& message, const QString& detail);
    // The server ended the sign-in, not the layout: it stays open, and its
    // edits are sent once its owner signs in again (MainWindow::resumeLive).
    void signInEnded();
    // Back in step with offline edits to resolve (SyncSession::resolveOffline).
    void offlineEditsReady();
    // Offline edits nothing clashed with went to the server by themselves;
    // `clashesLeft` still wait for review.
    void offlineEditsSent(int sent, int clashesLeft);
    // One of this desktop's own edits went to the shared layout.
    void localEdited();
    // Operating sessions (SyncSession::opsRefused, opsLockedEdit, opsOffline).
    void opsRefused();
    void opsLockedEdit();
    void opsOffline();

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void reload();
    void onLocalStep();
    void schedulePresence();
    void publishPresence();
    void drawPeers();
    // Others' changes wait while a drag or a window needs the map as it is.
    void hold(bool mouse, bool window);
    bool mouseHold_ = false, windowHold_ = false;

    MapView& view_;
    sync::SyncSession session_;
    QString title_;
    QString pictureScope_;
    bool active_ = false;
    bool signedOut_ = false;
    bool reloading_ = false;
    // A right-click's menu opened: it takes the button's release, so the
    // hold the press began ends once the menu has closed (eventFilter).
    bool afterMenu_ = false;
    bool clearing_ = false;
    bool reloadedOnce_ = false;
    // The parts on the map before an undo or redo, until its reload picks what came back.
    std::optional<QSet<QString>> partsBeforeStep_;
    sync::presence::User user_{ {}, QStringLiteral("Desktop"), QStringLiteral("#888888") };
    QString layoutId_;
    std::optional<QPointF> cursorStuds_;
    QTimer* presenceTimer_ = nullptr;
    QList<QGraphicsItem*> peerItems_;
    int drawnPeers_ = 0;
    QList<Person> people_; // the first load fits the view; later ones keep it
};

} // namespace bld::ui
