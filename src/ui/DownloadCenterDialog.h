#pragma once

#include <QDialog>
#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <QVector>

#include <optional>

class QCheckBox;
class QCloseEvent;
class QLineEdit;
class QListWidget;
class QListWidgetItem;
class QNetworkAccessManager;
class QNetworkReply;
class QProgressBar;
class QPushButton;
class QLabel;

namespace bld::ui {

class HdPacksSection;
class HdPackStore;

// Mirrors BlueBrick's two-step Download Center workflow:
//   Step 1 — LibraryPackageSourceForm: user ticks one or more sources
//            (Official, Non-LEGO, Custom URL), we fetch the HTML index
//            page for each and regex-parse `<a href="X.zip">X.zip</a>`
//            entries to build a package list. Each package is shown as
//            new, as an update ("Update 1.2 → 1.3") or as Included when
//            any parts folder already has that version or a newer one.
//   Step 2 — DownloadCenterForm: the user ticks which to install; each
//            is downloaded to a temporary file (with a size cap, a stall
//            timeout and Cancel), unpacked beside the library and only
//            then moved into <libraryRoot>/, so a bad archive leaves
//            nothing half-installed. The dialog stays open afterwards.
class DownloadCenterDialog : public QDialog {
    Q_OBJECT
public:
    // libraryRoot is where packages are installed (AppData/parts).
    // libraryFolders are every parts folder the app reads (the bundled
    // library included), checked for what's already installed.
    explicit DownloadCenterDialog(QString libraryRoot, QStringList libraryFolders = {},
                                  QWidget* parent = nullptr);
    ~DownloadCenterDialog() override;

    QString libraryRoot() const { return libraryRoot_; }
    // Packages installed while the dialog was open (however it closed).
    int     installedCount() const { return installedCount_; }

    // Biggest package accepted, in bytes (tests lower it).
    void setMaxPackageBytes(qint64 bytes) { maxPackageBytes_ = bytes; }
    // How long a download may go without receiving anything (tests lower it).
    void setStallTimeoutMs(int ms) { stallTimeoutMs_ = ms; }

    // Adds "HD pictures" (HdPacksSection.h), which stays hidden while there is
    // nothing to show. `packages`: the parts packages the app has now, lower
    // case. Its changed() says when the map's pictures may have.
    HdPacksSection* addHdPacks(const HdPackStore& store, const QUrl& address, const QSet<QString>& packages);

public slots:
    // While downloading, Esc and Close stop the download instead.
    void reject() override;

protected:
    void closeEvent(QCloseEvent* e) override;

private slots:
    void onSearchClicked();
    void onCustomToggled(bool on);
    void onDownloadClicked();

private:
    struct Package {
        QString name;          // basename without version, e.g. "LegoTrains"
        QString version;       // version part of filename (may be empty)
        QString sourceUrl;     // full http(s) URL to the .zip
        QString fileName;      // bare filename ("X.zip")
    };

    // Fetch one URL (with a per-request timeout) and return its body as
    // text. Sets `error` on failure, returns empty.
    QString fetchUrl(const QUrl& url, QString* error);

    // Every parts folder's packages: name (case-folded) -> newest version
    // there (from config/About.txt).
    QHash<QString, QString> readInstalledVersions() const;

    // Download one package's zip to a temporary file, unpack it beside
    // libraryRoot_, then move it into place. Returns true on success, sets
    // `error` otherwise (nothing is left behind on failure).
    bool downloadAndInstall(const Package& pkg, QString* error);
    // The download itself: at most `max` bytes, with progress and Cancel.
    std::optional<QByteArray> download(const QUrl& url, qint64 max, QString* error);
    // While something downloads: only Cancel can be clicked.
    void setDownloading(bool on);
    // Gets the parts package from the places ticked, for an HD pack that
    // needs it: "" or why it didn't come.
    QString getPackage(const QString& name);
    void installTicked(const QString& only);
    bool unpackAndMove(const QByteArray& zipBytes, QString* error);
    void cancelDownload();

    QString          libraryRoot_;
    QStringList libraryFolders_;
    int              installedCount_ = 0;
    qint64 maxPackageBytes_;
    int stallTimeoutMs_;
    bool downloading_ = false;
    bool cancelled_ = false;
    QNetworkAccessManager* nam_ = nullptr;
    QNetworkReply* current_ = nullptr;  // the download going, only while download() runs

    // ---- Source selection ----
    QCheckBox*  cbOfficial_   = nullptr;
    QCheckBox*  cbNonLego_    = nullptr;
    QCheckBox*  cbCustom_     = nullptr;
    QLineEdit*  customUrl_    = nullptr;
    QPushButton* searchBtn_   = nullptr;
    QLabel*     statusLabel_  = nullptr;
    HdPacksSection* hdPacks_ = nullptr;

    // ---- Candidate list (populated after search) ----
    QListWidget* candidates_  = nullptr;
    QPushButton* downloadBtn_ = nullptr;
    QPushButton* cancelBtn_ = nullptr;
    QPushButton* closeBtn_    = nullptr;
    QProgressBar* progress_   = nullptr;
};

}  // namespace bld::ui
