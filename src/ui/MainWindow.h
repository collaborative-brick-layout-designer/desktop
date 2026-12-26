#pragma once

#include "SettingsSections.h"

#include <QMainWindow>
#include "../import/LayoutSource.h"
#include <QString>
#include <QByteArray>
#include <QMap>
#include <QStringList>
#include <QUrl>

#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "../core/SharedModule.h"
#include "Autosave.h"
#include "FileBackups.h"
#include "LayoutMerge.h"
#include "LibraryApi.h"
#include "PartsUpload.h"
#include "PlacementRefusal.h"
#include "ServerApi.h"
#include "TokenStore.h"
#include <QDialog>
#include <QHash>
#include <QJsonObject>
#include <QPointer>
#include <QSet>

class QAction;
class QFileSystemWatcher;
class QLabel;
class QToolButton;
class QMenu;
class QPrinter;
class QComboBox;
class QJsonObject;

namespace bld::core { struct Venue; class Map; struct Sidecar; struct SavedView; struct Module; }
namespace bld::edit { struct OpsChange; }
namespace bld::track { struct CutChange; }
namespace bld::sync {
struct ConnectResult;
class EventStream;
class NotificationCenter;
struct NotificationItem;
class UploadPartsDialog;
namespace merge { struct Snapshot; }
}
namespace bld::parts { class PartsLibrary; }

namespace bld::ui {

struct ModuleLibraryInfo;
struct ConfirmOptions;
struct PreparedPart;

class MapView;
struct NotificationPlace;
class LayerPanel;
class PartsBrowser;
struct ServerSetCopy;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    // The layout to open at start when none was named: the last one, while
    // Settings > Starting up says so and it's still there; else empty.
    static QString fileToReopen();
    explicit MainWindow(parts::PartsLibrary& parts, QWidget* parent = nullptr);
    ~MainWindow() override;

    // The first-launch welcome, unless it was put away before (toursSeen).
    void showWelcomeIfNew();

    bool openFile(const QString& path);
    // The open layout's budget (tests, panels).
    class BudgetSession* budgetSession() const { return budget_; }

    // Seed a blank document if none is loaded. Call once after the
    // startup file-load attempts so the user always opens to a working
    // canvas — without it, currentMap() stays null until File > Open
    // and silent-fail bugs (e.g. add-layer doing nothing) appear.
    void ensureDocument();

    // What time the fast clock takes as now, ms since the epoch (tests; default: the wall clock).
    void setOpsClockNow(std::function<double()> now);

protected:
    void closeEvent(QCloseEvent* e) override;
    // Redraws the toolbar's icons when the theme (palette) changes.
    void changeEvent(QEvent* e) override;

    // Rescans the parts library against all configured paths. Called at
    // startup and after the user edits the paths via onManageLibraries.
    void rescanLibrary(const QStringList& paths);

    // Load/save the user's custom library paths to QSettings. The vendored
    // submodule path is always prepended regardless of user state.
    QStringList loadUserLibraryPaths() const;
    void saveUserLibraryPaths(const QStringList& paths);

    QString defaultVendoredPartsRoot() const;

    // Path where Tools → Import lands rendered library parts. Computed
    // the same way the importer does so the parts panel finds them on
    // every launch — modules library + "/imports" if configured,
    // otherwise AppDataLocation/imports as the universal fallback.
    QString importedPartsRoot() const;
    // The user's own parts, the ones that may go to a server: the imported
    // parts and the folders added in Parts Folders, but not the bundled
    // library or the folders of parts downloaded from a server.
    QStringList ownPartsRoots() const;
    // Whether the part file at `xmlPath` (under `root`) is in a library pack
    // (a folder with config/About.txt, as the Download Center's are).
    static bool inLibraryPack(const QString& xmlPath, const QString& root);
    // A set of yours or one a server sent (not a library's): placed copies keep track of its version.
    bool isCustomSetFile(const QString& xmlPath) const;
    QList<bld::sync::LocalPart> scanOwnParts() const;
    // Your own parts (as scanOwnParts() finds them) that this layout uses,
    // sets' parts included, by part number.
    QStringList ownPartsInLayout() const;

    // Register a freshly-written library part with the in-memory
    // parts library and the parts panel without re-scanning every
    // configured search path or rebuilding the whole grid (which
    // freezes the UI for thousands-of-parts libraries). Returns the
    // library key on success, or an empty string if the file isn't
    // a valid part XML or is already indexed.
    QString registerImportedPart(const QString& xmlAbsPath);

    // Import an LDraw / Studio / LDD file as a new library part: prepare,
    // preview (rotate, connections, name, category), write, register and
    // place it at the view centre.
    void importModelFile(const QString& path);

    // Re-run the import of an imported part from its recorded source file
    // (with the same rotation and removed connection points), through the
    // preview when `interactive`, replacing the part in place.
    // When the file has moved, interactive asks for it (as Replace with
    // Another File does).
    // `lookLost`: which outlines or shading it had and can't keep, and why (when not interactive).
    bool reimportPart(const QString& key, bool interactive, QString* lookLost = nullptr);
    // Tools > Import > Re-import Changed Parts: every imported part whose
    // source file changed since it was imported, then the ones whose file
    // has moved (find each, or skip them).
    void onReimportChangedParts();
    // Replace with Another File (an imported part's menu, in the Parts panel
    // or on the map): the part made again from a model the user picks,
    // through the preview, keeping its part number, name, folder, rotation,
    // alignment and removed connection points. That file is its original
    // file from then on. Every layout using the part shows the new one.
    bool replaceImportedPart(const QString& key);
    // After imported parts changed in place: when the server you're signed
    // in to (or the live layout's) has copies you may change, a notice
    // offers to update them there too.
    void offerToUpdateServerParts(const QStringList& keys);
    // Which model file to import (empty: cancelled), starting in `dir`;
    // tests answer instead of the file picker.
    std::function<QString(const QString& title, const QString& dir)> askModelFile;
    // Which .bbm file a module goes with (empty: cancelled); tests answer
    // instead of the file picker.
    std::function<QString(const QString& title)> askModuleFile;
    // Which model files Batch Import reads (empty: cancelled); tests answer
    // instead of the file picker.
    std::function<QStringList(const QString& title)> askModelFiles;
    // Tools > Parts > Add Parts from a Zip: a parts folder sent as a ZIP (a
    // Brick Track Designer export) unpacked into the imports folder, keeping
    // its folder, then the parts read again and the first set (or part)
    // shown. False with `error` set when nothing was added.
    bool addPartsFromZip(const QString& zipPath, QString* error = nullptr);
    // Which ZIP Add Parts from a Zip reads (empty: cancelled); tests answer
    // instead of the file picker.
    std::function<QString()> askPartsZip;
    // Trains › Import a model… (trains design Phase 6): an LDraw, Studio or
    // LDD model made into a part, then an engine or car drawn with it, its
    // trucks and couplers as confirmed in the StockImportDialog. The model
    // file comes from askModelFile (else the picker); tests confirm the
    // dialog instead of showing it (false: cancelled).
    void importModelAsStock();
    void importModelAsStockFile(const QString& path);
    std::function<bool(class StockImportDialog&)> runStockImportDialog;
    // Save Selection as Set: tests fill in the dialog and say whether it was
    // saved (instead of showing it), and answer which file the set goes to
    // (instead of the file picker; empty: cancelled).
    std::function<bool(class SaveSetDialog&)> runSaveSetDialog;
    std::function<QString(const QString& suggested)> askSetFile;
    // The server refused a set's name: tests fill in the dialog offering a
    // free one and say whether it was taken (instead of showing it).
    std::function<bool(class SetNameTakenDialog&)> runSetNameTakenDialog;
    // Your parts the server lacks are offered for upload: tests look at the
    // dialog and say whether it was accepted (instead of showing it).
    std::function<bool(sync::UploadPartsDialog&)> runUploadPartsDialog;

private slots:
    void onNew();
    void onOpen();
    bool onSave();
    bool onSaveAs();
    void onZoomIn();
    void onZoomOut();
    void onFitToView();
    void onManageLibraries();
    void onReloadLibrary();
    void onBatchImport();
    void onExportPartList();
    void onAbout();
    // Make a module: the picked parts become a module in this layout
    // (MainWindowModuleLibrary.cpp); "Also save to my library" saves it too.
    void onMakeModule();
    // The Module look window for one placed module (its name, colors).
    void editModuleLook(const QString& moduleId);
    // A placed module's table and power (the Table and power dialog).
    void editModuleSetup(const QString& moduleId);
    void onImportBbmAsModule();
    // Writes `module` into the Module library folder: as `name`.bbm when
    // given (asking before replacing one), else asking for a name and file.
    // Returns the file written, empty when not.
    QString saveModuleLocally(const core::Map& module, int partCount, const QString& name = {});
    void onSaveSelectionAsSet();
    void onImportModuleFromLibraryPath(const QString& bbmPath);
    void rebuildRecentMenu();
    void pushRecentFile(const QString& path);

private:
    void setupMenus();
    // The friendlier shell (MainWindowShell.cpp): labelled toolbar, task
    // tabs, panel headers and the status bar's piece count, sheet and zoom.
    void setupShell();
    void refreshShellIcons();
    void addZoomReadout();
    // Build / Venue / Notes / Parts list: shortcuts onto the docks and dialogs.
    void showTask(const QString& task);
    // Every panel, in the web's Panels-menu order (PANEL_TITLES): Parts,
    // Sheets, Views, Parts list, Modules, Module library, Venue library.
    QList<class QDockWidget*> panelDocks() const;
    // View > Panels and the toolbar's Panels button: a tick per panel.
    class QMenu* panelsMenu_ = nullptr;
    // Edit > Settings...: the look and help settings.
    void openSettings();
    // Follows a change made in Settings (the snap step, the paint color, a redraw…).
    void applySetting(bld::ui::settings::Change c);
    // Help › Tour: …: runs the tour, opening the Venue Designer or the
    // server window first for the Venues and Clubs tours.
    void startTourNamed(const QString& id);
    // The server the settings sync with now, or empty.
    QString syncedHost() const;
    void setupMapMenu();           // in MainWindowMapMenu.cpp
    void setupToolsMenu();         // in MainWindowToolsMenu.cpp
    void setupBudgetMenu();        // in MainWindowBudgetMenu.cpp
    // Once, for the budget file older versions kept for the whole app:
    // offers to bring it into the open layout (in MainWindowBudgetMenu.cpp).
    void offerOldBudget();
    void updateTitle();
    bool maybeSave();              // prompts on dirty close
    // Counts every change to the layout: what maybeSave() asked about is out
    // of date when it has moved on (a download that finishes later).
    quint64 changes_ = 0;
    // Venue Library "Start Layout": a new layout (after the usual unsaved-
    // changes prompt) with that venue in place.
    void startLayoutFromVenue(const core::Venue& venue);
    // Puts a just-read map in the window as the document at `path`.
    // Modules that older builds made of placed sets become sets again (with a notice).
    void makeSetsOfSetModules();
    // `keepCopies`: files the first save over them copies to a .bak first
    // (keepCopiesBeforeSaving_), as something in them couldn't be read.
    void showLoadedMap(std::unique_ptr<core::Map> map, const QString& path, const QStringList& warnings,
                       const QStringList& keepCopies = {});
    // What opening a file couldn't read, or read differently, in a notice
    // card that stays until it's put away (a status message went too soon).
    void showOpenWarnings(const QString& path, const QStringList& warnings);
    // Files to copy to a .bak before the first save writes over them: the
    // layout opened with parts left out, a sidecar that couldn't be read.
    // A save over one of them copies it first and says so.
    QStringList keepCopiesBeforeSaving_;
    QStringList keepCopiesBefore(const QString& path);
    // Parts a .bld-layout carries that the library lacks: written to the
    // layout-parts folder, which joins the library paths. Returns what to
    // tell the user, and the parts the library has with other definitions.
    struct LayoutPartsTaken {
        QStringList notes;
        QStringList differing;  // part keys
    };
    LayoutPartsTaken takeInLayoutParts(const QMap<QString, QByteArray>& files);
    // Shows the differing parts side by side and applies what the user
    // picks: the layout's replaces yours (backed up first), or is added under
    // a new number (or a copy kept before that matches it) the layout's
    // bricks switch to, listed in `renames` (from, to) for one undo step
    // once the layout is open. Returns what to tell the user.
    QStringList resolvePartDifferences(const QStringList& keys, const QMap<QString, QByteArray>& files,
                                       QList<QPair<QString, QString>>* renames);
    // A <key>-N copy kept before whose files are exactly `theirs`, or empty.
    QString matchingKeptCopy(const QString& key, const QMap<QString, QByteArray>& theirs) const;
    QString layoutPartsFolder();  // AppDataLocation/layout-parts, kept in the library paths
    // The parts to put in a .bld-layout: the ones outside the bundled library.
    QMap<QString, QByteArray> partsToEmbed() const;
    // Save on a file that isn't a .bld-layout asks once whether to switch.
    bool chooseSaveFormat();
    bool saveFormatChosen_ = false;
    void onExportBbm();

    // Saved views and pictures (MainWindowViews.cpp).
    void setupViews();
    // The Routes panel (trains design 6.2) and the routes this person hid.
    void setupRoutes();
    void refreshRoutes();
    QString routesKey() const;
    // The Trains panel (trains design 6.4; MainWindowTrains.cpp).
    void setupTrains();
    void refreshTrains();
    // The Places panel (Live Ops design 6; MainWindowPlaces.cpp), and a module's Places….
    void setupPlaces();
    void refreshPlaces();
    void setupOps();
    void refreshOps();
    // Start, pause, carry on or end a session (its cars put back too): no undo step.
    void turnSession(const edit::OpsChange& change, const track::CutChange& cars, const QString& what);
    // Delete a past session with its log (Live Ops' Session tab), here or for everyone on a live layout.
    void deletePastSession(const QString& id, const QString& name);
    // The layout here is a copy now (saved as a new one, or no longer live):
    // a session that ran in the one it came from is paused in it.
    void pauseCopiedSession();
    void refreshUndoActions();
    // The fast clock in the status bar while a session runs or stands paused (phase 5 spec 4).
    void refreshOpsClock();
    void setupOpsSessions(); // (after live_ is made)
    void showModulePlaces(const QString& moduleId);
    // Shows a saved view on this screen only: its sheets, grid and labels,
    // fitted to its area.
    void goToView(const core::SavedView& view);
    // Back to the layout as it is.
    void showEverything();
    // Drops the view being looked at without moving the map (a new document).
    void clearActiveView();
    // After the views or the map changed: the panel's list, and the view
    // being looked at follows its saved settings (or ends if it was deleted).
    void refreshViews();
    // File > Share Picture…, with `choice` picked (a view's id, or empty).
    void openSharePicture(const QString& choice = {});
    // Export all views into the remembered folder (asking when `chooseFolder`).
    void exportAllViews(bool chooseFolder);
    // The layout's name for picture files: the live layout's title, else the file's name.
    QString layoutTitle() const;
    class ViewsPanel* viewsPanel_ = nullptr;
    class RoutesPanel* routesPanel_ = nullptr;
    class TrainsPanel* trainsPanel_ = nullptr;
    class PlacesPanel* placesPanel_ = nullptr;
    class LiveOpsPanel* opsPanel_ = nullptr;
    class QLabel* opsClock_ = nullptr;
    class QTimer* opsClockTimer_ = nullptr;
    std::function<double()> opsClockNow_;
    class ViewIndicator* viewIndicator_ = nullptr;
    QString activeViewId_;
    QAction* exportImageAct_ = nullptr;  // File > Export as Image ("More options…")

    parts::PartsLibrary& parts_;
    MapView*      mapView_     = nullptr;
    LayerPanel*   layerPanel_  = nullptr;
    PartsBrowser* partsBrowser_ = nullptr;
    class ModulesPanel* modulesPanel_ = nullptr;
    class ModuleLibraryPanel* moduleLibraryPanel_ = nullptr;
    class VenueLibraryPanel* venueLibraryPanel_ = nullptr;
    class PartUsagePanel* partUsagePanel_ = nullptr;
    class BudgetSession* budget_ = nullptr;
    class UpdateCheck* updates_ = nullptr;
    // Friendly notices over the map: updates, and what a server says.
    class NoticeArea* notices_ = nullptr;
    void showUpdateNotice(const struct ReleaseInfo& release);
public:
    class NoticeArea* notices() const { return notices_; }
    // "Adding to: <sheet>" on the toolbar, kept in step with the sheets.
    void addActiveSheetControl();
    // After an import: a notice offering to send the new part `key` to
    // the server, one click away.
    void offerToSendImportedPart(const QString& key);
private:
    // The import of the existing part `key` again, from `path`: its
    // original file or another one.
    bool reimportFrom(const QString& key, const QString& path, bool interactive, QString* lookLost = nullptr);
    // What to do when a new import's name or part number is an existing
    // imported part's. `rest` > 0 offers "Do the same for the other N"
    // (*applyToAll). Keep both: empty; Replace: that part's key;
    // Cancel: nullopt.
    std::optional<QString> askImportClash(const QString& name, const QString& key, int rest, bool* applyToAll);
    // The imported part a new import named `name` would clash with, if any.
    QString importClashWith(const QString& name) const;
    // A part number for `name` that no part has yet (name, name-2, ...).
    QString freeImportKey(const QString& name, const QString& dir) const;
    // Imported parts whose original file has moved: choose each, or skip.
    void findMovedOriginals(const QStringList& keys);
    // Write a prepared import over the existing imported part `key`, in its
    // folder, as `name`; then the part is read again and every layout redraws.
    QString writeOverImportedPart(const PreparedPart& part, const QString& key, const QString& name, QString* error);

    // The files a layout's modules and picture were made from
    // (core/OriginalFiles.h): where they are, put into a layout just read
    // from `file`, and remembered when one is written.
    static void takeInOriginals(core::Sidecar& sidecar, const QByteArray& mapSha256, const QString& file);
    static void rememberOriginals(const core::Map& map, bool picture);
    void takeInPartOriginals();
    // HD packs (HdPackStore.h). The folders whose parts keep their own
    // pictures; the map, panels and lists after a pack changed; and whether
    // the parts folders may become `folders`: when that takes a pack's parts
    // away, it asks, then removes the pack.
    QStringList partsWithOwnPictures() const;
    void showHdPictures();
    bool hdPacksMayGo(const QStringList& folders);

    QString currentFilePath_;
    // The opened layout file's manifest (its unknown fields are written back)
    // and the server layout it was saved from (MainWindowFileIO.cpp).
    QJsonObject keptManifest_;
    std::optional<import::LayoutSource> fileSource_;
    // The file that was open when a live layout started to open: it is still
    // the one that's open if the live one never comes in.
    struct OpenFile {
        QString path;
        QJsonObject manifest;
        std::optional<import::LayoutSource> source;
    };
    OpenFile beforeLive_;
    // The live layout stopped being live and its copy stays open: the copy's
    // source is that layout, so a file saved from it names the server.
    void keepLiveSource();
    // The live layout ended: what it leaves open is an unsaved copy (nothing changes when it never came in).
    void leaveLiveCopy();
    // A new document, another file, or a live layout: forget both.
    void forgetFileSource();
protected:
    // What a .bld-layout save writes besides the layout: the kept manifest
    // fields, and the source (the live layout while live, else the opened
    // file's own, else none).
    import::LayoutManifestExtras manifestExtras() const;
    // File > Export as PDF and Print: what shows on the map, its background
    // image included. savePdfTo() keeps the PDF that was there when it can't
    // write a new one; printOn() says how many pages it printed (0: it couldn't).
    QRectF pictureRect() const;
    bool savePdfTo(const QString& path);
    int printOn(QPrinter& printer);
    // openServerLayout() for any of your servers.
    void openServerLayoutOn(const QUrl& server, const QString& token, const bld::sync::LayoutEntry& layout);
    // The opened file came from a server layout: a card offers the live
    // version (from one of your servers) or to add the server. Never connects
    // by itself.
    void offerLayoutSource(const import::LayoutSource& source);
    // "Open the live version": connect to the source's server and open its
    // layout, signing in if needed. Virtual so tests see the click.
    virtual void openSourceLive(const import::LayoutSource& source);
    bool newDocument();            // File > New; false when the user cancels the save prompt
    bool writeMapTo(const QString& path);
    bool writeMapFile(const QString& path);
    bool savingAs_ = false;  // File › Save As: under another name, a copy
private:
    int     cleanUndoIndex_ = 0;   // index at which the stack is "clean"
    QAction* undoAct_ = nullptr;
    QAction* redoAct_ = nullptr;

    class QMenu* recentMenu_ = nullptr;
    QAction* generalInfoAct_ = nullptr;   // Map > General Info (the Notes tab)
    QAction* helpContentsAct_ = nullptr;
    class QMenu* helpMenu_ = nullptr;     // Help (also behind the toolbar's "?")
    class QToolBar* mainToolbar_ = nullptr;
    class QLabel* saveStatus_ = nullptr;  // "✓ Saved" / "● Not saved" in the status bar
    QByteArray defaultDockState_;  // the panels as they first come
    QList<QPair<QAction*, QString>> shellIcons_;  // toolbar actions and their icon names
    std::function<void()> refreshPaintSwatch_;

    // Live layouts on a collaborative server (MainWindowLive.cpp).
    void setupLiveMenu(QMenu* file);
    void onDisconnect();
    void onPublishToServer();
    // File › Servers…: your servers (add, rename, remove, sign in, Main).
    void onManageServers();
    // After Servers… closed, while a layout is live: settings follow the Main
    // server as it is now, and a layout whose server was signed out of (or
    // removed) stops being live, with a card that says so.
    // `liveSignInWasKept`: the live server's sign-in was in the keychain before.
    void afterServersChanged(bool liveSignInWasKept);
    // The live layout's sign-in was given up (signed out of its server, or
    // the server removed): it stops being live, stays open as an unsaved
    // copy, and a card says why.
    void endLiveSignedOut();
    // "Browse the catalog on the web…" in the Parts panel and Module library:
    // the last-used server's catalog page in the browser.
    void openCatalogOnWeb(bool parts);
    // The server's Home page (its layouts, modules and parts) in the browser.
    void openServerHomeOnWeb();
protected:
    // Open a server layout live in this window. Protected so tests can open
    // one without the connect dialog.
    void openLive(const bld::sync::ConnectResult& r);
    // A live hint from the server (GET /api/events): something changed,
    // ask again. Protected so tests can send one.
    void onServerHint(const QJsonObject& hint);
    // The live server's sign-in ran out (a 401 while live): sign in again
    // there (the device sign-in), then resumeLive with the new token.
    // Virtual so tests sign in without a browser.
    // After Save to Server: your own parts this layout uses that the
    // server lacks, offered unticked.
    void offerPartsUpload(bool quiet);
    // Save to Server's openLive: parts go on the sheet they went on here.
    void openLiveFromHere(const bld::sync::ConnectResult& r) {
        carrySheetIntoLive_ = true;
        openLive(r);
    }
    virtual void signInToLiveServer();
    // Connect the live layout again with a new token; its offline edits
    // (kept on disk) come back for review once it's in step.
    void resumeLive(const QString& token);
    // Where sign-in tokens are kept (the OS keychain; tests use memory).
    void setTokenStore(std::shared_ptr<bld::sync::TokenStore> store);
    bld::sync::TokenStore& tokenStore() { return *tokens_; }
private:
    std::shared_ptr<bld::sync::TokenStore> tokens_ = bld::sync::MigratingTokenStore::keychain();
    // A sign-in the keychain couldn't keep says so (a notice), instead of
    // being lost without a word at the next start.
    void watchTokenSaves();
    // Settings follow your account on the Main server (ServerList::settingsAccount):
    // with the live server's token when it is Main, else with Main's own.
    void startPrefsSync(const bld::sync::ConnectResult& r);
    // The live server's name as you call it (Servers), for the title and status bar.
    QString liveServerName() const;
protected:
    // While live: why these parts (`what`: MapView::Placing) can't go in the
    // layout, when only another server than the live one has one of them
    // (a set's own parts count); empty when they all can.
    PlacementRefusal otherServerRefusal(const QStringList& partKeys, int what) const;
    // Before the open layout is saved to `server`: when it uses parts that
    // only another of your servers has (and `server`'s own catalog lacks),
    // say how many and from where, and that people there will see them as
    // missing. `then(true)` to save (nothing to warn about, or Save Anyway).
    void confirmOtherServerParts(const QUrl& server, const QString& token, QWidget* parent,
                                 const std::function<void(bool)>& then);
private:
    // Offer to upload the user's parts the live server lacks; `quiet`: say
    // nothing when there are none (after publishing).
    QUrl liveServer_;
    QString liveToken_;
    QString liveLayoutId_;  // the live layout's id, for a saved file's source
    QString liveRole_;
    // A session runs on a layout here alone: what it locks, as it was (refreshOps puts a change to it back).
    std::optional<sync::merge::Snapshot> opsLocked_;
    bool opsPuttingBack_ = false; // owner / editor / viewer on the live layout (empty: not known yet)
    // What the live server said about itself (versions, features).
    bld::sync::ServerInfo liveInfo_;
    // "Please update" and "this server can't do everything yet" notices.
    void showServerNotices(const bld::sync::ServerInfo& info);
    // Settings sync with the connected server's account.
    class PrefsSync* prefsSync_ = nullptr;
    // Your own parts you place while live that the server lacks: each is
    // offered for upload once per session. The catalog is fetched on open
    // and after uploads, not per edit.
    void loadLivePartsCatalog();
    void offerPlacedParts();
    QList<bld::sync::LocalPart> liveLocalParts_;
    QSet<QString> liveServerParts_; // upper-cased keys and part numbers
    bool liveCatalogReady_ = false;
    QSet<QString> liveAskedParts_;  // offered already, or in the layout as opened
    bool liveLayoutSeen_ = false;
    // The sheet new parts go on, kept across going live and the live
    // layout's reloads (the shared copy keeps the file's own choice).
    struct LiveSheet {
        int index = -1;
        QString name;
    };
    LiveSheet liveSheet_;
    bool carrySheetIntoLive_ = false;  // Save to Server: the local layout's sheet
    void rememberLiveSheet(int index);
    bool keepLiveSheet();  // true when it picked another sheet
    bool liveOfferOpen_ = false;
    // Bring this server's parts into the library (in the background):
    // missing or changed ones are downloaded to a folder named after it.
    // `then` runs once it's done (or straight away when one is already
    // running for this server). One for another server runs after it.
    void syncServerParts(const QUrl& server, const QString& token, const std::function<void()>& then = {});
    // Another server's, waiting for the running one (the latest asked).
    std::function<void()> partsSyncNext_;
    // When server parts didn't all download, a button in the status bar
    // says so (they draw as outlines until they do) and tries again.
    QToolButton* partsSyncFailed_ = nullptr;
    // The server's parts failed, then the connection dropped: fetched again once back in step.
    bool partsRetryOnReconnect_ = false;
    // "People here (2)" in the status bar while live with others.
    QToolButton* peopleHere_ = nullptr;
    void updatePeopleHere();
    // "Downloading server parts… 1,204 of 2,853" over the map (a child of it).
    class LoadingCard* partsDownloadCard_ = nullptr;
    QAction* downloadPartsAct_ = nullptr;
    bool partsSyncRunning_ = false;
    // When the server's parts were last checked (ms since epoch; -1 never), and which server.
    qint64 lastPartsSyncMs_ = -1;
    QUrl lastPartsSyncServer_;
    void showPartsSyncFailed(const QString& summary, const QStringList& details);
    void onLiveReloaded();
    void updateLiveUi();
    // Back in step with offline edits: the compare window, then apply,
    // discard, replace the server's or save mine as a new layout.
    void onReviewOfflineEdits();
    // Select and centre the brick with this id, if the map shows it.
    void showBrick(const QString& guid);
    // Publish my offline version as a new layout of mine; the edits are
    // resolved (the live layout keeps the server's) once it is published.
    void saveOfflineAsNew(const bld::sync::merge::Snapshot& mine);
    QAction* reviewOfflineAct_ = nullptr;
    // File › Version History… (the live layout's, kept by the server).
    QAction* versionHistoryAct_ = nullptr;
    // Keep a version of the live layout on the server, then run `then`
    // (whatever the answer; an older server has no history).
    void keepLiveVersionThen(const QString& reason, std::function<void()> then);
    class LiveLayout* live_ = nullptr;
    QLabel* liveStatus_ = nullptr;
    QAction* disconnectAct_ = nullptr;
    QAction* liveUndoAct_ = nullptr;
    QAction* liveRedoAct_ = nullptr;
    // Your access to the live layout can change while it's open (a club
    // role, a share): asked again on the server's hints, when the live
    // connection comes back, when you come back to the window, and every
    // minute. Down to view only, the layout becomes read only here too.
    void checkLiveRole();
    void applyLiveRole(const QString& role);
    // The 401 behind it: a notice to sign in again (the edits are kept).
    void liveSignInNeeded();
    class QTimer* liveRoleCheck_ = nullptr;  // a burst of reasons asks once
    class QTimer* liveRolePoll_ = nullptr;
    // The "You're not live" notice is up for this many waiting edits (-1: not shown).
    int liveReviewNotice_ = -1;

    // The server half of the Module library and your notices (MainWindowModules.cpp).
    void setupServerLibrary();
    // Which server the library shows: the live layout's, else the one used
    // last; with its token from the keychain.
    void updateLibraryServer();
    // The status bar's server line (connected / signed out / offline /
    // no server); a click opens Servers.
    void updateServerStatus();
    QToolButton* serverStatus_ = nullptr;
    void signInToLibraryServer();
    // Adds the server module to the open layout (its parts fetched first
    // when the library lacks them), at the middle of the map.
    void insertServerModule(const QString& moduleId);
    // A catalog module: copied into your modules, then added.
    void insertCatalogModule(const bld::sync::CatalogItem& item);
    // Opens the module as the document here; Save makes a new version.
    void openServerModule(const QString& moduleId);
    // A placed module and its library copy (MainWindowModuleLibrary.cpp).
    void saveModuleToLibrary(const QString& moduleId);
    void publishModule(const QString& moduleId);
    // `askIfChanged` false: the parts are replaced without asking (Load theirs, after a refused save).
    void pullModule(const QString& moduleId, bool askIfChanged = true);
    // Update Module library version was refused: someone saved the module meanwhile. Load theirs, or
    // Save mine as a new version (the same choice as a module being changed here).
    void publishChangedElsewhere(const QString& moduleId, const QString& libraryId, const QString& title,
                                 const std::shared_ptr<core::Map>& module, const QString& note);
protected:
    void onModuleLibraryAction(const QString& moduleId, const QString& action);
    // Its file is on another computer: choose it again (or another one).
    void chooseModuleFile(const QString& moduleId);
    ModuleLibraryInfo moduleLibraryInfo(const core::Module& m) const;
private:
    // Saves `module` (the parts of placed module `moduleId`) to the library
    // (or this computer), then links the placed module to what was saved.
    // `baseDocVersion` (>= 0): the library module's docVersion this copy was made from (Update Module
    // library version): someone else's save since then is refused and asked about, never overwritten.
    void saveModuleMap(core::Map module, const QString& moduleId, const QString& title, bool onThisComputer,
                       const QString& orgSlug, const QString& updateId, const QString& note, int baseDocVersion = -1);
    void linkModule(const QString& moduleId, const QString& libraryId, int version, const QString& sourceFile);
    void replaceWithLibrary(const QString& moduleId, core::Map& library, const QString& libraryId, int version);
    void pullThroughServer(const QString& moduleId, int version);
    bool confirmModuleLibrary(const ConfirmOptions& o);

    // ---- Shared (read-only) modules (MainWindowSharedModules.cpp; docs/shared-modules.md) ----
    void setupSharedModules();
    // Asks again, soon (a burst of reasons asks once).
    void refreshSharedModules();
    // What the layout's shared modules are on the server: the live layout's
    // own list, or (a file) what the Module library says about each.
    void fetchSharedModules();
    // The notices, the map's badges and the Modules panel's lines, from what is known now.
    void showSharedModules();
    // On opening, once per placed copy: is it still its owner's version?
    void checkSharedDrift();
    void sharedDriftFound(const QString& placedId);
    // Whether the server puts versions in (a live layout, in step with it).
    bool sharedByServer() const;
    // The server a file's shared module lives on, when the Module library is signed in there.
    sync::LibraryApi* sharedFileApi(const core::SharedPlaced& placed) const;
    sync::LibraryApi& sharedLiveApi();
    const sync::LayoutSharedModule* sharedRow(const QString& placedId) const;
    // A module's menu entries: "shared-versions", "shared-update", "shared-putback", "shared-detach".
    void sharedModuleAction(const QString& placedId, const QString& action);
    // Puts `version` in (0: the newest): by the server on a live layout, here for a file.
    // `again`: the same version over a copy changed outside the app.
    void applySharedVersion(const QString& placedId, int version, bool again = false);
    void applySharedLocally(const QString& placedId, int version, bool again);
    void updateSharedModules();
    void okSharedReviews();
    void detachSharedModule(const QString& placedId);
    void showSharedVersions(const QString& placedId);
    void sharedStepFailed(const sync::ServerRefusal& r);
    // How to link the library module `m` when it's placed here: `place`
    // false: it can't go in this layout (the person was told whom to ask);
    // `shared` set: placed shared (locked, following its owner).
    void sharedLinkFor(const sync::ServerModule& m, const std::function<void(bool place, std::optional<QJsonObject> shared)>& done);
    void sharedTipOnce();
    // Modules › Updates from Shared Modules…: the live layout's setting (Ask first / Automatically).
    void showSharedUpdatesSetting();
    // "Updated while you were away": asked once per live layout opened; the notice with Show, Go back and OK.
    void askSharedWhileAway();
    void showSharedWhileAway();
    // The live layout's copies the "while you were away" notice is about (they aren't also told as "is now version N").
    QList<sync::SharedAwayUpdate> sharedAway_;
    QString sharedAwayAskedFor_;
    class SharedUpdatesDialog* sharedUpdatesDialog_ = nullptr;  // (null again when it closes)
    // Set while insertServerModule runs again with how the module is linked.
    std::unique_ptr<std::optional<QJsonObject>> insertingSharedLink_;
    sync::LibraryApi* sharedApi_ = nullptr;
    QTimer* sharedRefresh_ = nullptr;
    sync::LayoutSharedModules sharedRows_;
    bool sharedRowsKnown_ = false;
    bool sharedCantCheck_ = false;
    QString sharedStamp_;
    QString sharedDoc_;                 // which layout the checks below were made for
    int sharedLoads_ = 0;               // files opened: each is a layout of its own, the same file again too
    QSet<QString> sharedDriftChecked_;  // "<placed id>:<version>" looked at already
    QSet<QString> sharedChangedOutside_;
    QHash<QString, QString> sharedBadges_;
    QString sharedPanelSaid_;
    bool sharedBusy_ = false;
    int sharedGen_ = 0;
    bool saveEditedModule();
    // Writes `module` to the server: a new module (`title`, `orgSlug`) or
    // a new version of `updateId`, then its picture.
    void uploadModule(bld::sync::LibraryApi& api, const std::shared_ptr<core::Map>& module,
                      const QString& updateId, const QString& title, const QString& orgSlug,
                      const QString& note,
                      const std::function<void(bool saved, const QString& id, int version)>& done,
                      int baseDocVersion = -1,
                      // A save refused because someone saved the module since `baseDocVersion` (409
                      // module_changed); without one, the module being changed here is asked about.
                      const std::function<void(const std::shared_ptr<core::Map>& module, const QString& note)>&
                          changedElsewhere = {});
    void clearEditingModule();
    // A save refused because someone else saved the module meanwhile: Load theirs, or Save mine as a new
    // version.
    void moduleChangedElsewhere(const std::shared_ptr<core::Map>& module, const QString& note);
    // Your warnings not yet acknowledged, as a notice over the map.
    void refreshNotices();
    void showNextNotice(const QList<bld::sync::Notice>& notices);
    class ServerLibrary* serverLibrary_ = nullptr;
    bld::sync::EventStream* serverEvents_ = nullptr;
    // File › Open from Server… (ServerWindow.h): made the first time it opens.
    class ServerWindow* serverWindow_ = nullptr;
    // The server picked in the Server window, shown until another is picked
    // there or a layout goes live (else the live server, else the last used).
    QUrl browseServer_;
    // The Server window's rows: open a layout live (after checking the
    // server takes this app), start a layout in a venue (kept in the Venue
    // library too), keep a venue or a module on this computer, and bring a
    // custom part into the parts library.
    void openServerLayout(const bld::sync::LayoutEntry& layout);
    void useServerVenue(const QString& venueId);
    void addServerVenue(const QString& venueId, const QString& name);
    void saveServerModuleCopy(const QString& moduleId);
    void addServerPart(const QString& partNumber);
    void showPartInBrowser(const QString& partNumber);
    // Sending to the server (MainWindowSend.cpp): what's on this computer
    // only, for the Server window's "Not on the server yet" rows; sending one
    // of them (Send…); a layout file; your parts the server lacks (all, or
    // `only` these); a venue; a Module library file; sharing a server thing
    // to the public catalog. Each asks where it goes (Me or a club) first.
    void refreshServerLocal();
    void checkMissingParts();
    // Whether `server` takes sets of your parts (its features list "uploadSets").
    static bool serverTakesSets(const QUrl& server);
    // Where Save Selection as Set can put the set too: the server you're
    // signed in to, else the live layout's, when it takes sets (its features
    // list "uploadSets"). None: the dialog has no "Also put it on the server".
    struct SetServer {
        QUrl server;
        QString token;
        QString label;
    };
    std::optional<SetServer> setUploadServer() const;
    // Sends one set (its XML) to `to` as one of your custom parts, and says
    // how it went in the status bar.
    void uploadSet(const SetServer& to, const sync::LocalPart& set);
    // `to` already has a part or set with `set`'s number: offer a free name
    // ("Yard (2)"), and on yes rename the set here (its file too: nothing
    // uses it yet) and send it again.
    void offerAnotherSetName(const SetServer& to, const sync::LocalPart& set);
    // The part numbers of your own parts (scanOwnParts) in the set `setKey`,
    // and in any set inside it.
    QStringList ownPartsInSet(const QString& setKey) const;
    // Your set (`set`) or part `key` on the servers you're signed in to (and
    // the live layout's): `found` gets the copy you may change, for the Parts
    // panel's Rename set…, Delete set… and Delete imported part….
    void findServerCopy(const QString& key, bool set, const std::function<void(const ServerSetCopy&)>& found);
    // Whether `server` lets the desktop delete your parts there (its
    // features list "deletePartsFromDesktop").
    bool serverDeletesParts(const QUrl& server) const;
    // Deletes your part or set `id` (called `name`) on `on`, and says how it went.
    void deletePartOnServer(const SetServer& on, const QString& id, const QString& name);
    // Renames your set `id` (number `partNumber`) on `on` to `name`: its
    // name in the lists and the English name in its XML.
    void renameSetOnServer(const SetServer& on, const QString& id, const QString& partNumber, const QString& name);
    // Every parts folder: the bundled library, yours and the imports folder.
    QStringList allLibraryPaths() const;
    // Folders kept on every rescan: the ones the library already had when
    // the window opened (a caller's own, read first, as before), and the
    // ones parts were imported into this session.
    QStringList startupFolders_;
    QStringList importedPartFolders_;
    void sendLocalToServer(int tab, const QString& localId);
    void saveLayoutFileToServer();
    // `ticked`: the parts start ticked in the window (you asked to upload).
    void uploadPartsTo(const QUrl& server, const QString& token, bool quiet, const QStringList& only = {},
                       bool ticked = true);
    void saveVenueToServer(const core::Venue& venue);
    void saveModuleFileToServer(const QString& bbmPath);
    void shareToCatalog(const bld::sync::CatalogShare& share, bool update, const QString& clubReview);
    // Signed in to a server, or (false) the Server window says how to get there.
    bool readyToSend();
    // The club the Server window shows (new things start there), or empty for Me.
    QString defaultSaveOwner() const;
    class QTimer* localRefresh_ = nullptr;
    QFileSystemWatcher* localWatch_ = nullptr;
    QList<bld::sync::LocalPart> missingParts_;  // your parts the library server lacks, last checked
    bool checkingParts_ = false;
    class QTimer* libraryRefresh_ = nullptr;
    struct EditingModule {
        QUrl server;
        QString token;
        QString id;
        QString title;
        // The module's docVersion this started from (or last saved): the save names it, so it
        // can't overwrite someone else's (-1: the server didn't say).
        int docVersion = -1;
    } editingModule_;
    QString shownNotice_;  // the notice card's warning id
    // Your notifications on every server you're signed in to
    // (MainWindowNotifications.cpp): the bell, its panel, the window, the
    // warning card, and Open's places in the app.
    void setupNotifications();
    void showNextWarning();
    // Does `run` once the library shows `server` and is ready (switching to it first).
    void whenLibraryOn(const QUrl& server, std::function<void()> run);
    void openLayoutOn(const QUrl& server, const QString& token, const QString& layoutId, const QString& fallbackTitle);
    bld::sync::NotificationCenter* notifications_ = nullptr;
    class NotificationBell* notificationBell_ = nullptr;
    class DesktopNotifier* desktopNotifier_ = nullptr;
    // Keychain answers may come after the window is gone: they check this first.
    std::shared_ptr<int> alive_ = std::make_shared<int>(0);
public:
    // File › Open from Server…: the Server window on that tab (ServerWindow::Tab), in front.
    void showServerWindow(int tab = 0);
    // The bell's panel (shown or hidden), and the whole Notifications window.
    void toggleNotificationPanel();
    void showNotificationsWindow();
    // Open on a notification: its place in the app, else its page on the website.
    void openNotification(const QUrl& server, const bld::sync::NotificationItem& n, const NotificationPlace& place);
    bld::sync::NotificationCenter* notifications() const { return notifications_; }
    class NotificationBell* notificationBell() const { return notificationBell_; }
    class DesktopNotifier* desktopNotifier() const { return desktopNotifier_; }
    class NotificationPanel* notificationPanel() const;
    class NotificationsWindow* notificationsWindow() const;
    // Opens a page of the website (QDesktopServices; tests replace it).
    std::function<void(const QUrl&)> openWebLink;
    // How Send… asks where things go and which file (tests answer instead):
    // the dialog's name and owner (nullopt: cancelled), and the layout file to send.
    std::function<std::optional<std::pair<QString, QString>>(const QString& what, const QString& name)> askSaveToServer;
    std::function<QString()> askLayoutFileToSend;
    // Someone else saved the module being changed here (409 module_changed):
    // 1 Load theirs, 2 Save mine as a new version, 0 not now (tests answer instead).
    std::function<int(const QString& title)> askModuleChanged;
    // For tests.
    class ServerLibrary* serverLibrary() const { return serverLibrary_; }
    class ServerWindow* serverWindow() const { return serverWindow_; }
    const EditingModule& editingModule() const { return editingModule_; }
    // How Update from library and Update library file ask first (tests answer instead).
    std::function<bool(const ConfirmOptions&)> confirmModuleLibrary_;
    // What the server (or, for a file, the Module library) says about the layout's shared modules.
    const sync::LayoutSharedModules& sharedModuleRows() const { return sharedRows_; }
    bool sharedModuleRowsKnown() const { return sharedRowsKnown_; }
    // Modules › Updates from Shared Modules…, while it is open (or null).
    class SharedUpdatesDialog* sharedUpdatesDialog() const;
    // The dialog "What changed (versions)…" opened, or null.
    QDialog* sharedVersionsDialog() const { return sharedVersions_; }
    QDialog* sharedVersions_ = nullptr;
    QObject* sharedVersionsGone_ = nullptr;
private:

    // Auto-save: flushes the current map to a sidecar file every N seconds if
    // the undo stack is dirty. On startup, if an autosave file is newer than
    // the last-opened file, we offer to restore it (see restoreAutosaveIfAny).
    class QTimer* autosaveTimer_ = nullptr;
    class QTimer* autosaveSoon_ = nullptr;  // the save a few seconds after an edit
    class QLabel* autosaveLabel_ = nullptr;
    bool performAutosave();
    void performAutosaveThrottled();  // called on every undo-stack change
    // This window's layout's own autosave (Autosave.h).
    AutosaveSlot autosave_;
    // Opens a leftover autosave as the layout, with its changes still to be saved.
    bool recover(const AutosaveLeftover& leftover);

public:
    // Where the open layout autosaves (its own file in AppData/autosave).
    QString autosavePath() { return autosave_.path(); }
    // At start: offers the unsaved work a copy of the app left when it
    // closed before saving (Autosave.h), every one of them. Returns true
    // when one was recovered (main.cpp then doesn't reopen the last file).
    bool offerRecovery();
    // File › Recover Unsaved Work…: the same list, any time.
    void onRecoverUnsavedWork();
    // File › Version History…: the live layout's versions on the server (VersionHistoryDialog.h).
    void onVersionHistory();
    // Whether the server keeps new versions (Admin › Backups can switch it off): File › Version History… says so while it is off.
    void refreshVersionHistoryStatus();
    void updateVersionHistoryAction();
    bool versionHistoryOn_ = true;
    std::shared_ptr<int> versionStatusAlive_ = std::make_shared<int>(0);
    // File › Earlier Saves…: the copies kept each time a file was saved over (FileBackups.h).
    void onEarlierSaves();
    // Opens an earlier save as a new, unsaved layout (the file it came from stays as it is).
    bool openSavedCopy(const SavedCopy& copy, const QString& file);
};

}
