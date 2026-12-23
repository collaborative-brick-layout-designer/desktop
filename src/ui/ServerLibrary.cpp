#include "ServerLibrary.h"
#include "ConfirmDialog.h"
#include "ModuleShareDialog.h"
#include "ModuleSetupDialog.h"
#include "NotificationViews.h"
#include "PlacesText.h"
#include "help/HelpButton.h"
#include "ReturnWording.h"

#include "../sync/Compat.h"
#include "../sync/ServerList.h"
#include "../sync/ui/ClubLogoViews.h"
#include "../sync/WhileAlive.h"

#include <QCryptographicHash>
#include <QComboBox>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QMenu>
#include <QMessageBox>
#include <QPixmap>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QTabBar>
#include <QScrollBar>
#include <QScroller>
#include <QStandardPaths>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace bld::ui {

namespace {
constexpr int kRowPicture = 48;
}  // namespace

QLabel* libraryRowPicture(QWidget* parent) {
    auto* l = new QLabel(parent);
    l->setObjectName(QStringLiteral("rowPicture"));
    l->setFixedSize(kRowPicture, kRowPicture);
    l->setAlignment(Qt::AlignCenter);
    l->setProperty("libraryPicture", true);
    return l;
}

void showLibraryPicture(QLabel* label, const QImage& img) {
    if (img.isNull()) return;
    const qreal dpr = label->devicePixelRatioF();
    QPixmap px = QPixmap::fromImage(img.scaled(QSize(kRowPicture, kRowPicture) * dpr, Qt::KeepAspectRatio,
                                               Qt::SmoothTransformation));
    px.setDevicePixelRatio(dpr);
    label->setPixmap(px);
}

// A library module's places, counted ("2 industries, 1 yard").
QString placesLine(const sync::ServerModule& m) {
    QList<std::pair<QString, int>> counts;
    for (const auto& v : m.placeCounts)
        counts.append({ v.toObject().value(QLatin1String("kind")).toString(), v.toObject().value(QLatin1String("count")).toInt() });
    return PlacesText::counts(counts);
}

QLabel* libraryMutedLabel(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setTextFormat(Qt::PlainText);  // names from the server, never markup
    l->setProperty("muted", true);
    l->setWordWrap(true);
    return l;
}

QLabel* libraryGroupHeader(const QString& text, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setProperty("groupHeader", true);
    return l;
}

QWidget* libraryClubHeader(const QString& text, const QUrl& server, const QString& slug, QWidget* parent) {
    if (slug.isEmpty()) return libraryGroupHeader(text, parent);
    // The club's logo before its name (hidden while it has none).
    auto* box = new QWidget(parent);
    box->setObjectName(QStringLiteral("clubHeader:") + slug);
    auto* row = new QHBoxLayout(box);
    row->setContentsMargins(0, 0, 0, 0);
    row->setSpacing(6);
    auto* logo = sync::clubLogoLabel(server, slug, 20, box);
    row->addWidget(logo, 0, Qt::AlignBottom);
    row->addWidget(libraryGroupHeader(text, box), 1);
    return box;
}

QFrame* libraryRowFrame(QWidget* parent) {
    auto* f = new QFrame(parent);
    f->setProperty("libraryRow", true);
    return f;
}

QString studsSizeText(int widthStuds, int heightStuds) {
    if (widthStuds <= 0 || heightStuds <= 0) return {};
    return QObject::tr("%1 × %2 studs (%3 × %4 m)")
        .arg(widthStuds)
        .arg(heightStuds)
        .arg(QLocale().toString(widthStuds * 0.008, 'f', 1), QLocale().toString(heightStuds * 0.008, 'f', 1));
}

// ---------- ServerLibrary --------------------------------------------------

ServerLibrary::ServerLibrary(QObject* parent) : QObject(parent) {}

void ServerLibrary::setServer(const QUrl& url, const QString& label, const QString& token) {
    const bool same = url == server_ && token == api_.token();
    server_ = url;
    label_ = label;
    api_.setBase(url);
    api_.setToken(token);
    if (same && state_ != State::NoServer) return;
    ++generation_;
    ++session_;
    modules_.clear();
    orgs_.clear();
    catalog_ = {};
    waiting_.clear();
    missing_.clear();
    if (!url.isValid()) {
        setState(State::NoServer);
    } else if (token.isEmpty()) {
        setState(State::SignedOut);
    } else {
        // Another server (or sign-in), even when the one before was Ready:
        // whoever shows this library hears of it and drops that one's lists.
        // (Ready stayed Ready, so the Server window kept showing the first
        // server's layouts under the second server's name.)
        setState(State::Loading);
        refresh();
        return;
    }
    emit changed();
}

QString ServerLibrary::stateText() const {
    switch (state_) {
    case State::NoServer:
        return tr("Add your club's server to see the layouts, venues, modules and parts you and your clubs keep there, and the catalog.");
    case State::SignedOut:
        return tr("Sign in to %1 to see your layouts, venues, modules and parts, your clubs' and the catalog.").arg(label_);
    case State::Loading:
        return tr("Loading…");
    case State::Offline:
        // Why, in the words Connect uses (not reachable, the certificate, took too long), and what to do.
        if (!why_.isEmpty()) return why_ + QLatin1Char(' ') + tr("Your modules on this computer still work.");
        return tr("Can't reach %1 right now. Your modules on this computer still work.").arg(label_);
    case State::Refused:
        return why_;
    case State::Ready:
        break;
    }
    return {};
}

void ServerLibrary::setState(State s, const QString& why) {
    if (s == state_ && why == why_) return;
    state_ = s;
    why_ = why;
    emit stateChanged();
}

QString ServerLibrary::refusalText(const sync::ServerRefusal& r) {
    const QString code = r.code;
    // A club's roles said no: which permission to ask a club admin for.
    if (!r.permission.isEmpty()) return sync::describe(r);
    if (code == QLatin1String("forbidden"))
        return tr("You can't do that with this module. Ask its owner, or your club's admins, for editor rights.");
    if (code == QLatin1String("catalog_off")) return tr("This server's catalog is turned off.");
    if (code == QLatin1String("not_found")) return tr("It isn't there any more. Someone may have deleted it.");
    // A club that doesn't take it, a sign-in that can't do it, the demo account.
    return sync::describe(r);
}

void ServerLibrary::fail(const sync::ServerRefusal& r) {
    if (r.status == 0) {
        setState(State::Offline, r.networkError);
    } else if (sync::isServerDown(r)) {
        // A proxy's page: the app behind it is down or restarting.
        setState(State::Offline, sync::networkFailureText(QNetworkReply::ConnectionRefusedError, server_.host()));
    } else if (sync::isNotOurServer(r)) {
        // A web page where the app's answer should be: another website at this address.
        setState(State::Refused, sync::notOurServerText(server_.host(), r.status));
    } else if (r.status == 401 || r.code == QLatin1String("invalid_token")) {
        // The token was revoked or ran out: back to "Sign in".
        api_.setToken({});
        setState(State::SignedOut);
    } else {
        setState(State::Refused, refusalText(r));
    }
}

void ServerLibrary::refresh() {
    if (!server_.isValid() || api_.token().isEmpty()) return;
    const int gen = ++generation_;
    if (state_ != State::Ready) setState(State::Loading);
    const bool askShared = knowsSharedModules();
    auto pending = std::make_shared<int>(askShared ? 5 : 3);
    auto failed = std::make_shared<bool>(false);
    auto settle = [this, gen, pending, failed] {
        if (gen != generation_ || --*pending > 0 || *failed) return;
        setState(State::Ready);
        emit changed();
    };
    auto onFail = [this, gen, failed](const sync::ServerRefusal& r) {
        if (gen != generation_ || *failed) return;
        *failed = true;
        fail(r);
        emit changed();
    };
    api_.listModules([this, gen, settle](const QList<sync::ServerModule>& list) {
        if (gen != generation_) return;
        modules_ = list;
        settle();
    }, onFail);
    // Shared with me: its own list. A server that can't say has none (never a reason to fail the rest).
    if (askShared)
        api_.sharedWithMe([this, gen, settle](const QList<sync::ServerModule>& list) {
            if (gen != generation_) return;
            shared_ = list;
            settle();
        }, [this, gen, settle](const sync::ServerRefusal&) {
            if (gen != generation_) return;
            shared_.clear();
            settle();
        });
    else shared_.clear();
    // What waits for the clubs you look after. A server without partner clubs has nothing (never a reason to fail).
    if (askShared)
        api_.clubRequestCount([this, gen, settle](const QList<sync::ClubRequestCount>& list) {
            if (gen != generation_) return;
            clubAsks_ = list;
            settle();
        }, [this, gen, settle](const sync::ServerRefusal&) {
            if (gen != generation_) return;
            clubAsks_.clear();
            settle();
        });
    else clubAsks_.clear();
    api_.orgs([this, gen, settle](const QList<sync::OrgEntry>& list) {
        if (gen != generation_) return;
        orgs_ = list;
        settle();
    }, onFail);
    // A server without the catalog (or before it) simply has none.
    api_.catalogSettings([this, gen, settle](const sync::CatalogSettings& s) {
        if (gen != generation_) return;
        catalog_ = s;
        settle();
    }, [this, gen, settle](const sync::ServerRefusal& r) {
        if (gen != generation_) return;
        if (r.status == 0) {
            if (state_ != State::Offline) fail(r);
            return;
        }
        catalog_ = {};
        settle();
    });
}

const sync::ServerModule* ServerLibrary::sharedModule(const QString& id) const {
    for (const auto& m : shared_)
        if (m.id == id) return &m;
    return nullptr;
}

bool ServerLibrary::fromAnotherClub(const sync::ServerModule& m) {
    return m.sharedWithMe && m.owner.isClub() && !m.sharedDirect && !m.sharedClubs.isEmpty();
}

bool ServerLibrary::knowsSharedModules() const {
    if (knowsShared_) return *knowsShared_;
    if (!server_.isValid()) return false;
    const sync::ServerList list = sync::ServerList::load();
    const sync::ServerEntry* e = list.find(server_);
    return e && e->features && e->features->contains(QLatin1String(sync::kSharedModulesFeature));
}

void ServerLibrary::setKnowsSharedModules(std::optional<bool> knows) {
    if (knows == knowsShared_) return;
    knowsShared_ = knows;
    emit changed();
}

bool ServerLibrary::mayRemoveFromClub(const QString& slug) const {
    for (const auto& o : orgs_) {
        if (o.slug != slug) continue;
        if (o.permissions) return o.permissions->contains(QStringLiteral("delete_items"));
        return o.role == QLatin1String("admin") || o.role == QLatin1String("manager");
    }
    return false;
}

const sync::ServerModule* ServerLibrary::module(const QString& id) const {
    for (const auto& m : modules_)
        if (m.id == id) return &m;
    return nullptr;
}

QList<sync::ServerModule> ServerLibrary::editableModules() const {
    QList<sync::ServerModule> out;
    for (const auto& m : modules_)
        if (m.canEdit()) out << m;
    return out;
}

void ServerLibrary::setEditingModule(const QString& id) {
    if (editing_ == id) return;
    editing_ = id;
    emit editingChanged();
}

void ServerLibrary::setInserting(const QString& id) {
    if (inserting_ == id) return;
    inserting_ = id;
    emit editingChanged();
}

QString ServerLibrary::pictureCacheDir() const {
    QString root = cacheRoot_;
    if (root.isEmpty()) {
        const QString base = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
        if (base.isEmpty()) return {};
        root = base + QStringLiteral("/server-pictures");
    }
    return root + QLatin1Char('/') + sync::ServerList::folderName(server_);
}

void ServerLibrary::picture(const QString& path, QObject* context, std::function<void(const QImage&)> done) {
    if (path.isEmpty() || !server_.isValid() || missing_.contains(path)) return;
    const QString dir = pictureCacheDir();
    const QString file = dir.isEmpty() ? QString()
                                       : dir + QLatin1Char('/') +
                                             QString::fromLatin1(QCryptographicHash::hash(path.toUtf8(), QCryptographicHash::Sha1).toHex()) +
                                             QStringLiteral(".img");
    if (!file.isEmpty() && QFile::exists(file)) {
        const QImage img(file);
        if (!img.isNull()) {
            done(img);
            return;
        }
    }
    // Rows come and go while pictures load: only the ones still there get theirs.
    auto alive = std::make_shared<bool>(true);
    connect(context, &QObject::destroyed, this, [alive] { *alive = false; });
    auto deliver = [alive, done = std::move(done)](const QImage& img) {
        if (*alive) done(img);
    };
    auto& queue = waiting_[path];
    queue << deliver;
    if (queue.size() > 1) return;  // already on its way
    // Only another server (or sign-in) drops the answer: a refresh while it
    // is on its way still delivers it to the rows drawn since.
    const int session = session_;
    api_.picture(path, [this, session, path, file, dir](const QByteArray& bytes) {
        if (session != session_) return;
        QImage img;
        img.loadFromData(bytes);
        if (!img.isNull() && !file.isEmpty() && QDir().mkpath(dir)) {
            QFile f(file);
            if (f.open(QIODevice::WriteOnly)) f.write(bytes);
        }
        const auto callbacks = waiting_.take(path);
        for (const auto& cb : callbacks) cb(img);
    }, [this, session, path](const sync::ServerRefusal& r) {
        if (session != session_) return;
        // Not there (or not yours to see): don't ask this server again.
        if (r.status == 403 || r.status == 404 || r.status == 410) missing_.insert(path);
        // The placeholder stays.
        waiting_.remove(path);
    });
}

// ---------- LibraryStatusLine ----------------------------------------------

LibraryStatusLine::LibraryStatusLine(ServerLibrary& library, QWidget* parent) : QWidget(parent), library_(library) {
    setObjectName(QStringLiteral("libraryStatus"));
    auto* row = new QVBoxLayout(this);
    row->setContentsMargins(8, 8, 8, 8);
    text_ = new QLabel(this);
    text_->setObjectName(QStringLiteral("libraryStatusText"));
    text_->setWordWrap(true);
    button_ = new QPushButton(this);
    button_->setObjectName(QStringLiteral("libraryStatusButton"));
    button_->setProperty("accent", true);
    row->addWidget(text_);
    row->addWidget(button_, 0, Qt::AlignLeft);
    connect(button_, &QPushButton::clicked, this, [this] {
        switch (library_.state()) {
        case ServerLibrary::State::NoServer: emit library_.addServerRequested(); break;
        case ServerLibrary::State::SignedOut: emit library_.signInRequested(); break;
        default: library_.refresh(); break;
        }
    });
    showState();
}

void LibraryStatusLine::showState() {
    using S = ServerLibrary::State;
    const S s = library_.state();
    setVisible(s != S::Ready);
    text_->setText(library_.stateText());
    switch (s) {
    case S::NoServer: button_->setText(tr("Add a server…")); break;
    case S::SignedOut: button_->setText(tr("Sign in")); break;
    case S::Offline:
    case S::Refused: button_->setText(tr("Try again")); break;
    default: break;
    }
    button_->setVisible(s != S::Loading && s != S::Ready);
}

// ---------- ServerModulesTab -----------------------------------------------

ServerModulesTab::ServerModulesTab(ServerLibrary& library, QWidget* parent) : QWidget(parent), library_(library) {
    setObjectName(QStringLiteral("serverModulesTab"));
    auto* col = new QVBoxLayout(this);
    col->setContentsMargins(2, 4, 2, 2);
    col->setSpacing(4);
    status_ = new LibraryStatusLine(library_, this);
    col->addWidget(status_);
    filter_ = new QLineEdit(this);
    filter_->setObjectName(QStringLiteral("serverModulesFilter"));
    filter_->setPlaceholderText(tr("Filter modules…"));
    filter_->setClearButtonEnabled(true);
    col->addWidget(filter_);
    // Mine / Clubs / Shared with me (the web's Module library tabs).
    tabs_ = new QTabBar(this);
    tabs_->setObjectName(QStringLiteral("serverModulesTabs"));
    tabs_->setAccessibleName(tr("Whose modules"));
    tabs_->setDrawBase(false);
    tabs_->setExpanding(false);
    tabs_->setUsesScrollButtons(true);
    tabs_->addTab(tr("Mine"));
    tabs_->addTab(tr("Clubs"));
    tabs_->addTab(tr("Shared with me"));
    tabs_->hide();
    col->addWidget(tabs_);
    connect(tabs_, &QTabBar::currentChanged, this, &ServerModulesTab::rebuild);
    confirmRemoveFromClub = [this](const sync::ServerModule& m, const sync::ClubRef& club) {
        ConfirmOptions o;
        o.title = tr("Take “%1” off %2?").arg(m.title, club.name);
        o.keeps = tr("The club's layouts keep it as it is now.");
        o.removes = m.owner.name.isEmpty()
                        ? tr("The club gets no more updates of it, and its members can't place it again. Its owner is told.")
                        : tr("The club gets no more updates of it, and its members can't place it again. %1 is told.")
                              .arg(m.owner.name);
        o.confirmLabel = tr("Remove");
        o.danger = false;
        return ConfirmDialog::ask(this, o);
    };
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    listHost_ = new QWidget(scroll);
    list_ = new QVBoxLayout(listHost_);
    list_->setContentsMargins(0, 0, 0, 0);
    list_->setSpacing(4);
    list_->addStretch(1);
    scroll->setWidget(listHost_);
    // A finger flicks the list up and down.
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
    col->addWidget(scroll, 1);

    askName = [this](const sync::ServerModule& m) {
        bool ok = false;
        const QString t = QInputDialog::getText(this, tr("Rename module"), tr("Module name"), QLineEdit::Normal, m.title, &ok);
        return ok ? t.trimmed() : QString();
    };
    confirmDelete = [this](const sync::ServerModule& m) {
        return ConfirmDialog::confirmDelete(this, m.title,
                                            ConfirmDialog::moduleWording(sync::ServerList::keepsDeleted(library_.server())));
    };
    confirmReturn = [this](const sync::ServerModule& m, bool give) {
        return ConfirmDialog::ask(this, returnOptions(ReturnKind::Module, m.title, m.credit, give));
    };

    connect(filter_, &QLineEdit::textChanged, this, &ServerModulesTab::rebuild);
    connect(&library_, &ServerLibrary::changed, this, &ServerModulesTab::rebuild);
    connect(&library_, &ServerLibrary::editingChanged, this, &ServerModulesTab::rebuild);
    connect(&library_, &ServerLibrary::stateChanged, this, &ServerModulesTab::rebuild);
    rebuild();
}

QWidget* ServerModulesTab::row(const QString& id) const { return rows_.value(id); }

void ServerModulesTab::rebuild() {
    status_->showState();
    // Rows may be rebuilt from one of their own buttons: let them go later.
    while (list_->count() > 1) {
        QLayoutItem* it = list_->takeAt(0);
        if (QWidget* w = it->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete it;
    }
    rows_.clear();
    const bool ready = library_.state() == ServerLibrary::State::Ready;
    filter_->setVisible(ready);
    if (!ready) return;

    const QString f = filter_->text().trimmed();
    // On a server with shared modules: Mine / Clubs / Shared with me, each
    // with how many it has. Other people's modules shared with you are on
    // their own tab, each with its owner.
    const bool tabbed = library_.knowsSharedModules();
    QSet<QString> sharedIds;
    for (const auto& m : library_.sharedModules()) sharedIds.insert(m.id);
    QList<sync::ServerModule> mine, clubs;
    for (const auto& m : library_.modules()) {
        if (sharedIds.contains(m.id)) continue;
        (m.owner.isClub() ? clubs : mine) << m;
    }
    // Another club's module shared with a club of yours: on the Clubs tab,
    // under "From ‹that club›" (docs/shared-modules.md, section 11).
    QList<sync::ServerModule> fromClubs, sharedWithMe;
    for (const auto& m : library_.sharedModules()) (ServerLibrary::fromAnotherClub(m) ? fromClubs : sharedWithMe) << m;
    std::stable_sort(fromClubs.begin(), fromClubs.end(), [](const sync::ServerModule& a, const sync::ServerModule& b) {
        return QString::localeAwareCompare(a.owner.name, b.owner.name) < 0;
    });
    if (tabbed) {
        const QSignalBlocker quiet(tabs_);
        const auto label = [](const QString& text, qsizetype n) { return n > 0 ? QStringLiteral("%1 (%2)").arg(text).arg(n) : text; };
        tabs_->setTabText(Mine, label(tr("Mine"), mine.size()));
        tabs_->setTabText(Clubs, label(tr("Clubs"), clubs.size() + fromClubs.size()));
        tabs_->setTabText(Shared, label(tr("Shared with me"), sharedWithMe.size()));
    }
    tabs_->setVisible(tabbed);
    const int tab = tabbed ? tabs_->currentIndex() : -1;
    const QList<sync::ServerModule> all = tab == Mine ? mine : tab == Clubs ? clubs : tab == Shared ? sharedWithMe : mine + clubs;
    QList<sync::ServerModule> shown;
    for (const auto& m : all)
        if (f.isEmpty() || m.title.contains(f, Qt::CaseInsensitive)) shown << m;
    QList<sync::ServerModule> shownFrom;
    if (tab == Clubs)
        for (const auto& m : std::as_const(fromClubs))
            if (f.isEmpty() || m.title.contains(f, Qt::CaseInsensitive)) shownFrom << m;
    int at = 0;
    // The Clubs tab: what waits for an answer in the clubs you look after.
    // Partner requests and module offers are answered on the website.
    if (tab == Clubs) {
        for (const auto& w : library_.clubRequests()) list_->insertWidget(at++, clubWaitingLine(library_, w, listHost_));
    }
    if (tab == Shared) {
        auto* about = new QWidget(listHost_);
        auto* row = new QHBoxLayout(about);
        row->setContentsMargins(4, 0, 4, 0);
        auto* words = libraryMutedLabel(tr("Modules other people shared with you or your clubs. Place one, and it follows its owner's updates."), about);
        words->setObjectName(QStringLiteral("sharedModulesAbout"));
        row->addWidget(words, 1);
        row->addWidget(new help::HelpButton(QStringLiteral("module.shared"), about), 0, Qt::AlignTop);
        list_->insertWidget(at++, about);
    }
    if (shown.isEmpty() && shownFrom.isEmpty()) {
        auto* empty = libraryMutedLabel(
            !f.isEmpty()     ? tr("No modules match.")
            : tab == Shared ? tr("Nothing is shared with you yet. When someone shares a module with you or one of your "
                                 "clubs, it shows here, ready to place.")
            : tab == Clubs  ? tr("Your clubs have no modules yet.")
                            : tr("No saved modules yet. Make a module in a layout, then choose Save to Module library… from its menu."),
            listHost_);
        empty->setObjectName(QStringLiteral("serverModulesEmpty"));
        list_->insertWidget(at++, empty);
        return;
    }
    if (tab == Shared) {
        for (const auto& m : std::as_const(shown)) {
            QWidget* r = makeSharedRow(m);
            rows_.insert(m.id, r);
            list_->insertWidget(at++, r);
        }
        return;
    }
    // Yours first, then each club (in the order the server lists them), then shared with you.
    QStringList groups;
    QHash<QString, QString> names;
    QHash<QString, QString> slugs;
    for (const auto& m : shown) {
        const QString key = m.owner.isClub() ? m.owner.id : QStringLiteral("me");
        if (!groups.contains(key)) groups << key;
        if (m.owner.isClub()) names.insert(key, m.owner.name.isEmpty() ? tr("A club") : m.owner.name);
        if (m.owner.isClub() && !m.owner.slug.isEmpty()) slugs.insert(key, m.owner.slug);
    }
    groups.removeAll(QStringLiteral("me"));
    groups.prepend(QStringLiteral("me"));
    for (const QString& g : std::as_const(groups)) {
        QList<sync::ServerModule> inGroup;
        for (const auto& m : shown)
            if ((m.owner.isClub() ? m.owner.id : QStringLiteral("me")) == g) inGroup << m;
        if (inGroup.isEmpty()) continue;
        list_->insertWidget(at++, g == QLatin1String("me") ? libraryGroupHeader(tr("Yours"), listHost_)
                                                          : libraryClubHeader(names.value(g), library_.server(), slugs.value(g), listHost_));
        for (const auto& m : std::as_const(inGroup)) {
            QWidget* r = makeRow(m);
            rows_.insert(m.id, r);
            list_->insertWidget(at++, r);
        }
    }
    // Then other clubs' modules shared with yours, under the club that shared each.
    QString lastFrom;
    for (const auto& m : std::as_const(shownFrom)) {
        if (m.owner.name != lastFrom || lastFrom.isEmpty()) {
            lastFrom = m.owner.name;
            QLabel* head = libraryGroupHeader(tr("From %1").arg(m.owner.name.isEmpty() ? tr("A club") : m.owner.name), listHost_);
            head->setObjectName(QStringLiteral("fromClubHeader"));
            list_->insertWidget(at++, head);
        }
        QWidget* r = makeSharedRow(m);
        rows_.insert(m.id, r);
        list_->insertWidget(at++, r);
    }
}

QWidget* ServerModulesTab::clubWaitingLine(ServerLibrary& library, const sync::ClubRequestCount& w, QWidget* parent) {
    auto* box = new QWidget(parent);
    box->setObjectName(QStringLiteral("clubRequestsWaiting:") + w.slug);
    sync::NotificationCenter* center = library.notifications();
    // A server with notifications: answered right here.
    if (center && center->support(library.server()) == sync::NotificationCenter::Support::Yes) {
        auto* col = new QVBoxLayout(box);
        col->setContentsMargins(4, 0, 4, 0);
        auto* top = new QHBoxLayout();
        auto* words = libraryMutedLabel(
            tr("%1: %n partner request(s) or module offer(s) wait for your answer.", nullptr, w.count).arg(w.name), box);
        top->addWidget(words, 1);
        top->addWidget(new help::HelpButton(QStringLiteral("club.moduleOffers"), box), 0, Qt::AlignTop);
        col->addLayout(top);
        auto* answers = new NotificationRequests(
            *center, library.server(), { QStringLiteral("club.partner_request"), QStringLiteral("club.offer_received") }, w.slug, box);
        QObject::connect(answers, &NotificationRequests::openRequested, box,
                         [&library](const QUrl& server, const sync::NotificationItem& n, const NotificationPlace& place) {
                             library.openNotification(server, n, place);
                         });
        col->addWidget(answers);
        return box;
    }
    auto* row = new QHBoxLayout(box);
    row->setContentsMargins(4, 0, 4, 0);
    auto* words = libraryMutedLabel(
        tr("%1: %n partner request(s) or module offer(s) wait for an answer. Answer them on the website.", nullptr, w.count)
            .arg(w.name),
        box);
    row->addWidget(words, 1);
    auto* open = new QPushButton(tr("Open on the Website"), box);
    open->setObjectName(QStringLiteral("openClubPartners"));
    const QUrl url = library.api().clubPartnersWebUrl(w.slug);
    connect(open, &QPushButton::clicked, box, [url] { QDesktopServices::openUrl(url); });
    row->addWidget(open, 0, Qt::AlignTop);
    row->addWidget(new help::HelpButton(QStringLiteral("club.moduleOffers"), box), 0, Qt::AlignTop);
    return box;
}

QWidget* ServerModulesTab::makeRow(const sync::ServerModule& m) {
    // Narrow docks: the picture, then the words with the button under them.
    QFrame* frame = libraryRowFrame(listHost_);
    frame->setObjectName(QStringLiteral("moduleRow:") + m.id);
    auto* h = new QHBoxLayout(frame);
    h->setContentsMargins(6, 6, 6, 6);
    h->setSpacing(8);
    QLabel* pic = libraryRowPicture(frame);
    h->addWidget(pic, 0, Qt::AlignTop);
    // List rows ask for the small picture (servers without one send the full one).
    if (const QString path = m.thumbnailPath(); !path.isEmpty())
        library_.picture(path + QStringLiteral("&size=small"), pic, [pic](const QImage& img) { showLibraryPicture(pic, img); });

    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* top = new QHBoxLayout();
    auto* title = new QLabel(m.title, frame);
    title->setTextFormat(Qt::PlainText);
    title->setObjectName(QStringLiteral("rowTitle"));
    title->setProperty("rowTitle", true);
    title->setWordWrap(true);
    top->addWidget(title, 1);
    text->addLayout(top);
    QString sub = tr("v%1").arg(m.shownVersion());
    if (m.updatedAt.isValid()) sub += QStringLiteral(" · ") + QLocale().toString(m.updatedAt.date(), QLocale::ShortFormat);
    auto* subtitle = libraryMutedLabel(sub, frame);
    subtitle->setObjectName(QStringLiteral("rowSubtitle"));
    text->addWidget(subtitle);
    // Its places ("2 industries, 1 yard"), and its table and power ("MILS · 30¾″ · Power: 2 outlets").
    if (const QString line = placesLine(m); !line.isEmpty()) {
        auto* places = libraryMutedLabel(line, frame);
        places->setObjectName(QStringLiteral("rowPlaces"));
        text->addWidget(places);
    }
    if (const QString line = ModuleSetupText::setupLine(core::setupFromJson(m.setup), ModuleSetupText::heightUnit(nullptr)); !line.isEmpty()) {
        auto* setup = libraryMutedLabel(line, frame);
        setup->setObjectName(QStringLiteral("rowSetup"));
        text->addWidget(setup);
    }
    if (m.empty) {
        auto* none = libraryMutedLabel(tr("No parts yet"), frame);
        none->setObjectName(QStringLiteral("rowEmpty"));
        none->setToolTip(tr("Open it to add some parts, then it can go in a layout."));
        text->addWidget(none);
    }
    // "by Sam · in ArkLUG · based on Yard by Sam".
    if (const QString credit = sync::creditLine(m.credit); !credit.isEmpty()) {
        auto* by = libraryMutedLabel(credit, frame);
        by->setObjectName(QStringLiteral("rowCredit"));
        text->addWidget(by);
    }
    h->addLayout(text, 1);

    if (m.id == library_.editingModule()) {
        auto* pill = new QLabel(tr("Editing now"), frame);
        pill->setObjectName(QStringLiteral("editingNow"));
        pill->setProperty("pill", true);
        text->addWidget(pill, 0, Qt::AlignLeft);
        return frame;
    }
    const bool inModule = !library_.editingModule().isEmpty();
    auto* add = new QPushButton(library_.inserting() == m.id ? tr("Adding…")
                                : inModule                   ? tr("Add to this module")
                                                             : tr("Add to layout"),
                                frame);
    add->setObjectName(QStringLiteral("insertModule"));
    add->setEnabled(library_.inserting().isEmpty() && !m.empty);
    if (m.empty) add->setToolTip(tr("No parts yet: open it to add some"));
    const QString id = m.id;
    connect(add, &QPushButton::clicked, this, [this, id] { emit library_.insertRequested(id); });
    text->addWidget(add, 0, Qt::AlignLeft);

    auto* more = new QToolButton(frame);
    more->setObjectName(QStringLiteral("moduleMore"));
    more->setText(QStringLiteral("⋯"));
    more->setToolTip(tr("More for %1").arg(m.title));
    more->setAccessibleName(tr("More for %1").arg(m.title));
    more->setPopupMode(QToolButton::InstantPopup);
    more->setProperty("rowMore", true);
    auto* menu = new QMenu(more);
    QAction* open = menu->addAction(tr("Open to change it"));
    open->setObjectName(QStringLiteral("openModule"));
    open->setEnabled(m.canEdit());
    if (!m.canEdit()) open->setToolTip(tr("You can look at this module, not change it."));
    connect(open, &QAction::triggered, this, [this, id] { emit library_.openRequested(id); });
    QAction* ren = menu->addAction(tr("Rename…"));
    ren->setObjectName(QStringLiteral("renameModule"));
    connect(ren, &QAction::triggered, this, [this, id] { rename(id); });
    QAction* setup = menu->addAction(tr("Table and power…"));
    setup->setObjectName(QStringLiteral("moduleSetup"));
    setup->setEnabled(m.canEdit());
    if (!m.canEdit()) setup->setToolTip(tr("You can look at this module, not change it."));
    connect(setup, &QAction::triggered, this, [this, id] { editSetup(id); });
    // Share it, read-only, with a club you're in (its owner; a club's own module is its members' already).
    if (library_.knowsSharedModules() && m.canDelete() && !m.owner.isClub()) {
        QAction* share = menu->addAction(tr("Share with a Club…"));
        share->setObjectName(QStringLiteral("shareModule"));
        share->setToolTip(tr("A club you share with can place it in the club's layouts and gets your updates."));
        connect(share, &QAction::triggered, this, [this, id] { this->share(id); });
    }
    // A club's module, by the club's Admins and Managers: to its partner clubs, or offered to another club.
    if (library_.knowsSharedModules() && m.canDelete() && m.owner.isClub()) {
        QAction* share = menu->addAction(tr("Share with Other Clubs…"));
        share->setObjectName(QStringLiteral("shareModule"));
        share->setToolTip(tr("Partner clubs get it straight away; any other club must accept it first."));
        connect(share, &QAction::triggered, this, [this, id] { this->share(id); });
    }
    if (m.credit.canTakeBack) {
        QAction* take = menu->addAction(tr("Take Back to Mine…"));
        take->setObjectName(QStringLiteral("takeBackModule"));
        take->setToolTip(tr("It becomes yours again; the club keeps its own copy, credited to you."));
        connect(take, &QAction::triggered, this, [this, id] { giveOrTakeBack(id, false); });
    }
    if (m.credit.canGiveBack) {
        QAction* give = menu->addAction(tr("Give Back to %1…").arg(m.credit.authorName));
        give->setObjectName(QStringLiteral("giveBackModule"));
        give->setToolTip(tr("It goes back to the person who made it; the club keeps its own copy."));
        connect(give, &QAction::triggered, this, [this, id] { giveOrTakeBack(id, true); });
    }
    QAction* del = menu->addAction(tr("Delete…"));
    del->setObjectName(QStringLiteral("deleteModule"));
    connect(del, &QAction::triggered, this, [this, id] { remove(id); });
    menu->setToolTipsVisible(true);
    more->setMenu(menu);
    top->addWidget(more, 0, Qt::AlignTop);
    return frame;
}

// Someone else's module shared with you: its owner, how it reached you
// ("via Riverside LUG"), and Add to layout. It has no menu: it isn't yours
// to change. A club's admins and managers can take it off their club.
QWidget* ServerModulesTab::makeSharedRow(const sync::ServerModule& m) {
    QFrame* frame = libraryRowFrame(listHost_);
    frame->setObjectName(QStringLiteral("moduleRow:") + m.id);
    auto* h = new QHBoxLayout(frame);
    h->setContentsMargins(6, 6, 6, 6);
    h->setSpacing(8);
    QLabel* pic = libraryRowPicture(frame);
    h->addWidget(pic, 0, Qt::AlignTop);
    if (const QString path = m.thumbnailPath(); !path.isEmpty())
        library_.picture(path + QStringLiteral("&size=small"), pic, [pic](const QImage& img) { showLibraryPicture(pic, img); });
    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* title = new QLabel(m.title, frame);
    title->setTextFormat(Qt::PlainText);
    title->setObjectName(QStringLiteral("rowTitle"));
    title->setProperty("rowTitle", true);
    title->setWordWrap(true);
    text->addWidget(title);
    QString sub = tr("v%1").arg(m.shownVersion());
    if (m.updatedAt.isValid()) sub += QStringLiteral(" · ") + QLocale().toString(m.updatedAt.date(), QLocale::ShortFormat);
    auto* subtitle = libraryMutedLabel(sub, frame);
    subtitle->setObjectName(QStringLiteral("rowSubtitle"));
    text->addWidget(subtitle);
    // Its places ("2 industries, 1 yard"), and its table and power ("MILS · 30¾″ · Power: 2 outlets").
    if (const QString line = placesLine(m); !line.isEmpty()) {
        auto* places = libraryMutedLabel(line, frame);
        places->setObjectName(QStringLiteral("rowPlaces"));
        text->addWidget(places);
    }
    if (const QString line = ModuleSetupText::setupLine(core::setupFromJson(m.setup), ModuleSetupText::heightUnit(nullptr)); !line.isEmpty()) {
        auto* setup = libraryMutedLabel(line, frame);
        setup->setObjectName(QStringLiteral("rowSetup"));
        text->addWidget(setup);
    }
    QStringList toClubs;
    for (const auto& c : m.sharedClubs) toClubs << c.name;
    // Another club's: the header names that club; the line says which of yours has it.
    auto* via = libraryMutedLabel(QStringLiteral("🔗 ") + (ServerLibrary::fromAnotherClub(m)
                                                              ? tr("shared with %1").arg(toClubs.join(QStringLiteral(", ")))
                                                              : m.sharedViaText()),
                                  frame);
    via->setObjectName(QStringLiteral("rowSharedVia"));
    text->addWidget(via);
    const bool inModule = !library_.editingModule().isEmpty();
    auto* add = new QPushButton(library_.inserting() == m.id ? tr("Adding…") : tr("Add to layout"), frame);
    add->setObjectName(QStringLiteral("insertModule"));
    add->setEnabled(library_.inserting().isEmpty() && !m.empty && !inModule);
    if (inModule) add->setToolTip(tr("A shared module goes in a layout, not inside another module."));
    else if (m.empty) add->setToolTip(tr("No parts yet"));
    const QString id = m.id;
    connect(add, &QPushButton::clicked, this, [this, id] { emit library_.insertRequested(id); });
    text->addWidget(add, 0, Qt::AlignLeft);
    for (const auto& club : m.sharedClubs) {
        if (!library_.mayRemoveFromClub(club.slug)) continue;
        auto* remove = new QPushButton(tr("Remove from %1…").arg(club.name), frame);
        remove->setObjectName(QStringLiteral("removeClubShare"));
        remove->setFlat(true);
        remove->setToolTip(tr("Take this module off the club's list. Copies already placed stay as they are."));
        connect(remove, &QPushButton::clicked, this, [this, id, club] { removeFromClub(id, club); });
        text->addWidget(remove, 0, Qt::AlignLeft);
    }
    h->addLayout(text, 1);
    return frame;
}

ModuleShareDialog* ServerModulesTab::shareDialog() const { return qobject_cast<ModuleShareDialog*>(shareDialog_); }

void ServerModulesTab::share(const QString& id) {
    const sync::ServerModule* m = library_.module(id);
    if (!m) return;
    if (QDialog* old = shareDialog_) {
        shareDialog_ = nullptr;
        old->close();
    }
    if (!dialogGone_) dialogGone_ = new QObject(this);
    auto* dialog = new ModuleShareDialog(library_, *m, this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    // (Heard through a child made before the dialog: when this tab itself
    // goes, that child goes first, and nothing is told to a tab half gone.)
    connect(dialog, &QObject::destroyed, dialogGone_, [this, dialog] {
        if (shareDialog_ == dialog) shareDialog_ = nullptr;
    });
    shareDialog_ = dialog;
    shareDialog_->open();
}

void ServerModulesTab::removeFromClub(const QString& id, const sync::ClubRef& club) {
    // (A copy: the list may be read again while the question is open.)
    const sync::ServerModule* found = library_.sharedModule(id);
    const auto m = found ? std::make_optional(*found) : std::nullopt;
    if (!m || !confirmRemoveFromClub(*m, club)) return;
    const QString title = m->title;
    library_.api().stopClubShare(id, club.id, sync::whileAlive(this, [this, title, club] {
        emit library_.message(tr("“%1” is off %2's list.").arg(title, club.name));
        library_.refresh();
    }), sync::whileAlive(this, [this, title](const sync::ServerRefusal& r) {
        // (Someone else took it off meanwhile: the list just catches up.)
        if (r.code != QLatin1String("not_shared"))
            QMessageBox::warning(this, tr("Remove from club"),
                                 tr("Couldn't remove “%1”: %2").arg(title, ServerLibrary::refusalText(r)));
        library_.refresh();
    }));
}

void ServerModulesTab::rename(const QString& id) {
    const sync::ServerModule* found = library_.module(id);
    const auto m = found ? std::make_optional(*found) : std::nullopt;
    if (!m || !askName) return;
    const QString title = askName(*m);
    if (title.isEmpty() || title == m->title) return;
    library_.api().renameModule(id, title, sync::whileAlive(this, [this, title] {
        emit library_.message(tr("Renamed to \"%1\"").arg(title));
        library_.refresh();
    }), sync::whileAlive(this, [this](const sync::ServerRefusal& r) {
        QMessageBox::warning(this, tr("Rename module"), ServerLibrary::refusalText(r));
    }));
}

void ServerModulesTab::editSetup(const QString& id) {
    const sync::ServerModule* m = library_.module(id);
    if (!m) return;
    // What the window shows: the server's, then each change as it is sent.
    editingSetup_ = core::setupFromJson(m->setup);
    ModuleSetupDialog dlg(
        m->title, ModuleSetupText::heightUnit(nullptr), [this]() -> std::optional<core::ModuleSetup> { return editingSetup_; },
        [this, id](const core::ModuleSetup& changed, const QString&) {
            editingSetup_ = changed;
            if (setupDialog_) setupDialog_->setError({});
            library_.api().setModuleSetup(id, core::setupJson(changed), sync::whileAlive(this, [this] { library_.refresh(); }),
                                          sync::whileAlive(this, [this](const sync::ServerRefusal& r) {
                                              if (setupDialog_)
                                                  setupDialog_->setError(tr("Not saved: %1").arg(ServerLibrary::refusalText(r)));
                                          }));
        },
        this);
    dlg.setNote(tr("Saved in the Module library. Layouts get it when they add this module or update it from the Module library."));
    setupDialog_ = &dlg;
    dlg.exec();
    setupDialog_ = nullptr;
}

void ServerModulesTab::giveOrTakeBack(const QString& id, bool give) {
    const sync::ServerModule* found = library_.module(id);
    const auto m = found ? std::make_optional(*found) : std::nullopt;
    if (!m || !(give ? m->credit.canGiveBack : m->credit.canTakeBack)) return;
    if (!confirmReturn || !confirmReturn(*m, give)) return;
    const QString title = m->title;
    const QString author = m->credit.authorName;
    library_.api().returnToAuthor(
        QStringLiteral("modules"), id, give,
        sync::whileAlive(this, [this, title, author, give](const QString&) {
            emit library_.message(give ? tr("Gave \"%1\" back to %2").arg(title, author)
                                       : tr("\"%1\" is yours again").arg(title));
            library_.refresh();
        }),
        sync::whileAlive(this, [this, give](const sync::ServerRefusal& r) {
            QMessageBox::warning(this, give ? tr("Give back") : tr("Take back"),
                                 ServerLibrary::refusalText(r));
        }));
}

void ServerModulesTab::remove(const QString& id) {
    const sync::ServerModule* found = library_.module(id);
    const auto m = found ? std::make_optional(*found) : std::nullopt;
    if (!m || !confirmDelete || !confirmDelete(*m)) return;
    const QString title = m->title;
    library_.api().deleteModule(id, sync::whileAlive(this, [this, title] {
        emit library_.message(tr("Deleted \"%1\"").arg(title));
        library_.refresh();
    }), sync::whileAlive(this, [this](const sync::ServerRefusal& r) {
        QMessageBox::warning(this, tr("Delete module"), ServerLibrary::refusalText(r));
    }));
}

// ---------- CatalogTab -----------------------------------------------------

QString itemsText(int n) { return n == 1 ? QObject::tr("1 item") : QObject::tr("%1 items").arg(n); }
QString usesText(int n) { return n == 1 ? QObject::tr("1 use") : QObject::tr("%1 uses").arg(n); }

// "960 × 480 studs (7.7 × 3.8 m) · 1,204 parts" for a layout or venue; empty when the server said nothing.
QString sizeText(const sync::CatalogItem& it) {
    QStringList out;
    if (const QString size = studsSizeText(it.widthStuds, it.heightStuds); !size.isEmpty()) out << size;
    if (it.partCount >= 0) out << (it.partCount == 1 ? QObject::tr("1 part") : QObject::tr("%1 parts").arg(QLocale().toString(it.partCount)));
    return out.join(QStringLiteral(" · "));
}

QString collectionAddText(const sync::CollectionAddResult& r) {
    QStringList parts;
    parts << (r.added == 0 ? QObject::tr("Nothing new to add") : QObject::tr("Added %1").arg(itemsText(r.added)));
    if (r.skipped) parts << QObject::tr("already had %1").arg(r.skipped);
    if (r.failed) parts << QObject::tr("%1 couldn't be added").arg(r.failed);
    return parts.join(QStringLiteral(" · "));
}

CatalogTab::CatalogTab(ServerLibrary& library, QWidget* parent, bool loadWhenShown)
    : QWidget(parent), library_(library), loadWhenShown_(loadWhenShown) {
    setObjectName(QStringLiteral("catalogTab"));
    auto* col = new QVBoxLayout(this);
    col->setContentsMargins(2, 4, 2, 2);
    col->setSpacing(4);
    status_ = new LibraryStatusLine(library_, this);
    col->addWidget(status_);

    auto* seg = new QFrame(this);
    seg->setObjectName(QStringLiteral("Segmented"));
    kinds_ = seg;
    auto* segRow = new QHBoxLayout(seg);
    segRow->setContentsMargins(2, 2, 2, 2);
    segRow->setSpacing(2);
    const QList<std::pair<Kind, QString>> kinds{ { Kind::Modules, tr("Modules") },
                                                  { Kind::Parts, tr("Parts") },
                                                  { Kind::Layouts, tr("Layouts") },
                                                  { Kind::Venues, tr("Venues") },
                                                  { Kind::Collections, tr("Collections") } };
    for (const auto& [k, label] : kinds) {
        auto* b = new QPushButton(label, seg);
        b->setCheckable(true);
        b->setObjectName(QStringLiteral("catalogKind%1").arg(static_cast<int>(k)));
        b->setProperty("catalogKind", static_cast<int>(k));
        const Kind kind = k;
        connect(b, &QPushButton::clicked, this, [this, kind] { setKind(kind); });
        segRow->addWidget(b);
        kindButtons_ << b;
    }
    col->addWidget(seg);

    search_ = new QLineEdit(this);
    search_->setObjectName(QStringLiteral("catalogSearch"));
    search_->setPlaceholderText(tr("Search the catalog"));
    search_->setClearButtonEnabled(true);
    col->addWidget(search_);
    back_ = new QPushButton(tr("‹ All collections"), this);
    back_->setObjectName(QStringLiteral("catalogBack"));
    back_->setFlat(true);
    back_->setVisible(false);
    col->addWidget(back_, 0, Qt::AlignLeft);
    note_ = libraryMutedLabel(QString(), this);
    note_->setObjectName(QStringLiteral("catalogNote"));
    col->addWidget(note_);

    auto* scroll = new QScrollArea(this);
    scroll_ = scroll;
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    auto* host = new QWidget(scroll);
    list_ = new QVBoxLayout(host);
    list_->setContentsMargins(0, 0, 0, 0);
    list_->setSpacing(4);
    list_->addStretch(1);
    scroll->setWidget(host);
    QScroller::grabGesture(scroll->viewport(), QScroller::TouchGesture);
    col->addWidget(scroll, 1);

    chooseOwner = [this](const QString& title, const QList<sync::OrgEntry>& clubs,
                         const QString& leftOut) -> std::optional<QString> {
        QStringList names{ tr("Me") };
        QStringList slugs{ QString() };
        for (const auto& o : clubs) {
            names << o.name;
            slugs << o.slug;
        }
        QInputDialog ask(this);
        ask.setWindowTitle(title);
        ask.setComboBoxItems(names);
        ask.setComboBoxEditable(false);
        // Each club's logo beside its name.
        if (auto* box = ask.findChild<QComboBox*>()) {
            for (int i = 1; i < box->count() && i < slugs.size(); ++i) box->setItemData(i, slugs.at(i));
            sync::showClubLogos(box, [this] { return library_.server(); });
        }
        // A club left out says why, under the choice (wrapped, it can be long).
        ask.setLabelText(leftOut.isEmpty() ? tr("Add to") : tr("Add to (%1)").arg(leftOut));
        if (auto* label = ask.findChild<QLabel*>()) label->setWordWrap(true);
        if (ask.exec() != QDialog::Accepted) return std::nullopt;
        const auto i = names.indexOf(ask.textValue());
        return i <= 0 ? QString() : slugs.at(i);
    };

    connect(search_, &QLineEdit::textChanged, this, [this] { reload(); });
    connect(back_, &QPushButton::clicked, this, [this] {
        openCollection_.clear();
        reload();
    });
    connect(&library_, &ServerLibrary::stateChanged, this, [this] { reload(); });
    connect(&library_, &ServerLibrary::changed, this, [this] {
        // The catalog settings may have changed: the kinds that are on.
        status_->showState();
        reload();
    });
    setKind(Kind::Modules);
}

QWidget* CatalogTab::row(const QString& id) const { return rows_.value(id); }

void CatalogTab::setKind(Kind kind) {
    kind_ = kind;
    openCollection_.clear();
    added_.clear();
    addedItems_.clear();
    for (QPushButton* b : std::as_const(kindButtons_)) b->setChecked(b->property("catalogKind").toInt() == static_cast<int>(kind));
    reload();
}

void CatalogTab::setKinds(const QList<Kind>& kinds) {
    kinds_on_ = kinds;
    if (!kinds_on_.isEmpty() && !kinds_on_.contains(kind_)) setKind(kinds_on_.front());
    else reload();
}

void CatalogTab::showEvent(QShowEvent* e) {
    QWidget::showEvent(e);
    if (stale_) reload();
}

bool CatalogTab::kindOn(Kind k) const {
    if (!kinds_on_.contains(k)) return false;
    const auto& on = library_.catalog();
    switch (k) {
    case Kind::Modules: return on.modules;
    case Kind::Parts: return on.parts;
    case Kind::Layouts: return on.layouts;
    case Kind::Venues: return on.venues;
    case Kind::Collections: return on.modules || on.parts || on.layouts || on.venues;
    }
    return false;
}

void CatalogTab::clearRows() {
    while (list_->count() > 1) {
        QLayoutItem* it = list_->takeAt(0);
        if (QWidget* w = it->widget()) {
            w->hide();
            w->deleteLater();
        }
        delete it;
    }
    rows_.clear();
}

void CatalogTab::reload() {
    status_->showState();
    stale_ = loadWhenShown_ && !isVisible();
    if (stale_) return;
    const bool ready = library_.state() == ServerLibrary::State::Ready;
    // The same list again (a live change, back in the window, after an
    // Add): keep the rows and the place until the new one is in, rather
    // than blanking it and jumping back to the top.
    const QString view = QString::number(static_cast<int>(kind_)) + QLatin1Char('|') + openCollection_ + QLatin1Char('|') +
                         (kind_ == Kind::Collections ? QString() : search_->text());
    const bool same = ready && view == shown_ && !rows_.isEmpty();
    keepScroll_ = same ? scroll_->verticalScrollBar()->value() : -1;
    if (!same) {
        clearRows();
        shown_.clear();
    }
    const int gen = ++generation_;
    int kindsShown = 0;
    for (QPushButton* b : std::as_const(kindButtons_)) {
        const bool on = kindOn(static_cast<Kind>(b->property("catalogKind").toInt()));
        b->setVisible(on);
        kindsShown += on ? 1 : 0;
    }
    kinds_->setVisible(ready && kindsShown > 1);
    search_->setVisible(ready && kind_ != Kind::Collections);
    back_->setVisible(ready && !openCollection_.isEmpty());
    note_->clear();
    if (!ready) return;
    const sync::CatalogSettings& cat = library_.catalog();
    if (!cat.modules && !cat.parts && !cat.layouts && !cat.venues) {
        note_->setText(tr("This server's catalog is turned off. Its admins can turn it on."));
        return;
    }
    if (!kindOn(kind_)) {
        for (Kind k : { Kind::Modules, Kind::Parts, Kind::Layouts, Kind::Venues }) {
            if (kindOn(k)) {
                setKind(k);
                return;
            }
        }
        return;
    }
    if (added_.isEmpty() && !same) note_->setText(tr("Loading…"));
    shown_ = view;
    auto failed = sync::whileAlive(this, [this, gen](const sync::ServerRefusal& r) {
        if (gen != generation_) return;
        note_->setText(ServerLibrary::refusalText(r));
    });
    if (!openCollection_.isEmpty()) {
        library_.api().collectionItems(openCollection_, sync::whileAlive(this, [this, gen](const QList<sync::CatalogItem>& items) {
            if (gen == generation_) showItems(items);
        }), failed);
    } else if (kind_ == Kind::Collections) {
        library_.api().collections(sync::whileAlive(this, [this, gen](const QList<sync::CatalogCollection>& list) {
            if (gen == generation_) showCollections(list);
        }), failed);
    } else {
        const QString kind = kind_ == Kind::Modules  ? QStringLiteral("module")
                             : kind_ == Kind::Parts  ? QStringLiteral("part")
                             : kind_ == Kind::Layouts ? QStringLiteral("layout")
                                                      : QStringLiteral("venue");
        library_.api().catalogItems(kind,
                                    search_->text(), sync::whileAlive(this, [this, gen](const QList<sync::CatalogItem>& items) {
            if (gen == generation_) showItems(items);
        }), failed);
    }
}

void CatalogTab::showItems(const QList<sync::CatalogItem>& items) {
    clearRows();
    note_->setText(items.isEmpty() ? (search_->text().trimmed().isEmpty() ? tr("Nothing in the catalog yet.")
                                                                         : tr("Nothing matches."))
                   : kind_ == Kind::Modules && openCollection_.isEmpty()
                       ? tr("Adding copies it into your modules first.")
                   : kind_ == Kind::Layouts && openCollection_.isEmpty()
                       ? tr("Open a copy: it's yours (or your club's) to change. The shared one stays as it is.")
                   : kind_ == Kind::Venues && openCollection_.isEmpty()
                       ? tr("Use this venue: a copy goes to your venues, and a new layout starts in it.")
                       : QString());
    int at = 0;
    for (const auto& it : items) {
        QWidget* r = itemRow(it);
        rows_.insert(it.id, r);
        list_->insertWidget(at++, r);
    }
    restoreScroll();
}

void CatalogTab::restoreScroll() {
    if (keepScroll_ < 0) return;
    const int to = keepScroll_;
    keepScroll_ = -1;
    // Once the new rows are laid out.
    QTimer::singleShot(0, this, [this, to] { scroll_->verticalScrollBar()->setValue(to); });
}

void CatalogTab::showCollections(const QList<sync::CatalogCollection>& list) {
    clearRows();
    // What Add all did stays in sight while the list comes again.
    note_->setText(!added_.isEmpty() ? added_ : list.isEmpty() ? tr("No collections yet.") : QString());
    int at = 0;
    for (const auto& c : list) {
        QWidget* r = collectionRow(c);
        rows_.insert(c.id, r);
        list_->insertWidget(at++, r);
    }
    restoreScroll();
}

QWidget* CatalogTab::itemRow(const sync::CatalogItem& it) {
    QFrame* frame = libraryRowFrame(this);
    frame->setObjectName(QStringLiteral("catalogRow:") + it.id);
    auto* h = new QHBoxLayout(frame);
    h->setContentsMargins(6, 6, 6, 6);
    h->setSpacing(8);
    QLabel* pic = libraryRowPicture(frame);
    h->addWidget(pic, 0, Qt::AlignTop);
    library_.picture(it.picturePath(), pic, [pic](const QImage& img) { showLibraryPicture(pic, img); });
    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* title = new QLabel(it.title, frame);
    title->setTextFormat(Qt::PlainText);
    title->setProperty("rowTitle", true);
    title->setWordWrap(true);
    text->addWidget(title);
    text->addWidget(libraryMutedLabel(tr("by %1 · %2").arg(it.by, usesText(it.uses)), frame));
    if (const QString size = sizeText(it); !size.isEmpty()) text->addWidget(libraryMutedLabel(size, frame));
    if (!it.description.isEmpty()) {
        title->setToolTip(it.description);
        pic->setToolTip(it.description);
    }
    const bool isModule = it.kind == QLatin1String("module");
    if (isModule) {
        auto* insert = new QPushButton(tr("Add and insert"), frame);
        insert->setObjectName(QStringLiteral("catalogInsert"));
        insert->setProperty("accent", true);
        insert->setAccessibleName(tr("Add and insert %1").arg(it.title));
        connect(insert, &QPushButton::clicked, this, [this, item = it] { emit library_.catalogInsertRequested(item); });
        text->addWidget(insert, 0, Qt::AlignLeft);
    }
    const bool isLayout = it.kind == QLatin1String("layout");
    const bool isVenue = it.kind == QLatin1String("venue");
    auto* add = new QPushButton(isModule  ? tr("Add to my modules")
                                : isLayout ? tr("Open a copy")
                                : isVenue  ? tr("Use this venue")
                                           : tr("Add to my parts"),
                                frame);
    add->setObjectName(QStringLiteral("catalogAdd"));
    if (isLayout || isVenue) {
        add->setProperty("accent", true);
        add->setAccessibleName(isLayout ? tr("Open a copy of %1").arg(it.title) : tr("Use the venue %1").arg(it.title));
    }
    if (const auto done = addedItems_.constFind(it.id); done != addedItems_.cend()) {
        add->setText(*done);
        // A layout or venue can be copied again (each copy is a new one).
        add->setEnabled(isLayout || isVenue);
    }
    connect(add, &QPushButton::clicked, this, [this, item = it, add] { addItem(item, add); });
    if (isLayout || isVenue) {
        auto* buttons = new QHBoxLayout();
        buttons->setSpacing(4);
        buttons->addWidget(add);
        auto* web = new QPushButton(tr("View on the web"), frame);
        web->setObjectName(QStringLiteral("catalogWeb"));
        web->setFlat(true);
        connect(web, &QPushButton::clicked, this, [this, id = it.id] { QDesktopServices::openUrl(library_.api().catalogItemWebUrl(id)); });
        buttons->addWidget(web);
        buttons->addStretch(1);
        text->addLayout(buttons);
    } else {
        text->addWidget(add, 0, Qt::AlignLeft);
    }
    h->addLayout(text, 1);
    return frame;
}

QWidget* CatalogTab::collectionRow(const sync::CatalogCollection& c) {
    QFrame* frame = libraryRowFrame(this);
    frame->setObjectName(QStringLiteral("collectionRow:") + c.id);
    auto* h = new QHBoxLayout(frame);
    h->setContentsMargins(6, 6, 6, 6);
    h->setSpacing(8);
    QLabel* pic = libraryRowPicture(frame);
    h->addWidget(pic, 0, Qt::AlignTop);
    if (!c.coverPath.isEmpty())
        library_.picture(c.coverPath, pic, [pic](const QImage& img) { showLibraryPicture(pic, img); });
    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    if (c.featured) {
        auto* pill = new QLabel(tr("Featured"), frame);
        pill->setProperty("pill", true);
        text->addWidget(pill, 0, Qt::AlignLeft);
    }
    auto* title = new QLabel(c.title, frame);
    title->setTextFormat(Qt::PlainText);
    title->setProperty("rowTitle", true);
    title->setWordWrap(true);
    text->addWidget(title);
    text->addWidget(libraryMutedLabel(tr("by %1 · %2").arg(c.by, itemsText(c.itemCount)), frame));
    if (!c.description.isEmpty()) text->addWidget(libraryMutedLabel(c.description, frame));
    auto* buttons = new QHBoxLayout();
    buttons->setSpacing(4);
    auto* addAllBtn = new QPushButton(tr("Add all"), frame);
    addAllBtn->setObjectName(QStringLiteral("collectionAddAll"));
    addAllBtn->setProperty("accent", true);
    addAllBtn->setToolTip(tr("A copy of each of its %1 goes to your modules and parts. Ones already there are skipped.")
                              .arg(itemsText(c.itemCount)));
    const sync::CatalogCollection coll = c;
    connect(addAllBtn, &QPushButton::clicked, this, [this, coll] { addAll(coll); });
    auto* open = new QPushButton(tr("Open"), frame);
    open->setObjectName(QStringLiteral("collectionOpen"));
    connect(open, &QPushButton::clicked, this, [this, coll] { openCollection(coll); });
    buttons->addWidget(addAllBtn);
    buttons->addWidget(open);
    buttons->addStretch(1);
    text->addLayout(buttons);
    h->addLayout(text, 1);
    return frame;
}

void CatalogTab::openCollection(const sync::CatalogCollection& c) {
    openCollection_ = c.id;
    reload();
}

std::optional<QString> CatalogTab::owner(const QString& title, const QList<sync::AddKind>& kinds) {
    // Only the clubs whose roles let you add all of it.
    QList<sync::OrgEntry> clubs = library_.orgs();
    QStringList leftOut;
    for (const sync::AddKind kind : kinds) {
        const QString note = sync::leftOutNote(clubs, kind);
        if (!note.isEmpty()) leftOut << note;
        clubs = sync::clubsThatTake(clubs, kind);
    }
    if (clubs.isEmpty() || !chooseOwner) return QString();
    return chooseOwner(title, clubs, leftOut.join(QLatin1Char(' ')));
}

void CatalogTab::addItem(const sync::CatalogItem& it, QPushButton* button) {
    const bool isModule = it.kind == QLatin1String("module");
    const bool isLayout = it.kind == QLatin1String("layout");
    const bool isVenue = it.kind == QLatin1String("venue");
    const auto dest = owner(isModule   ? tr("Add to my modules")
                            : isLayout ? tr("Open a copy")
                            : isVenue  ? tr("Use this venue")
                                       : tr("Add to my parts"),
                            { isModule   ? sync::AddKind::Module
                              : isLayout ? sync::AddKind::Layout
                              : isVenue  ? sync::AddKind::Venue
                                         : sync::AddKind::Part });
    if (!dest) return;
    button->setEnabled(false);
    auto alive = std::make_shared<bool>(true);
    connect(button, &QObject::destroyed, this, [alive] { *alive = false; });
    QPushButton* b = button;
    const QString kind = it.kind;
    library_.api().addCatalogItem(it.id, *dest, sync::whileAlive(this, [this, b, alive, kind, itemId = it.id, title = it.title](const QString&, const QString& id) {
        const bool copy = kind == QLatin1String("layout") || kind == QLatin1String("venue");
        addedItems_.insert(itemId, copy ? tr("Copied") : tr("Added"));
        if (*alive) {
            // A layout or venue can be copied again (each copy is a new one).
            b->setText(copy ? tr("Copied") : tr("Added"));
            b->setEnabled(copy);
        }
        if (kind == QLatin1String("layout")) {
            emit library_.message(tr("Copied \"%1\" to your layouts").arg(title));
            emit library_.catalogLayoutCopied(id, title);
        } else if (kind == QLatin1String("venue")) {
            emit library_.message(tr("Copied \"%1\" to your venues").arg(title));
            emit library_.catalogVenueCopied(id, title);
        } else if (kind == QLatin1String("module")) {
            emit library_.message(tr("Added \"%1\" to your modules").arg(title));
            library_.refresh();
        } else {
            emit library_.message(tr("Added \"%1\" to your parts").arg(title));
            emit library_.partsAdded();
        }
    }), sync::whileAlive(this, [this, b, alive](const sync::ServerRefusal& r) {
        if (*alive) b->setEnabled(true);
        QMessageBox::warning(this, tr("Catalog"), ServerLibrary::refusalText(r));
    }));
}

void CatalogTab::addAll(const sync::CatalogCollection& c) {
    QList<sync::AddKind> kinds;
    if (c.modules > 0) kinds << sync::AddKind::Module;
    if (c.parts > 0) kinds << sync::AddKind::Part;
    const auto dest = owner(tr("Add all"), kinds);
    if (!dest) return;
    const bool parts = c.parts > 0;
    library_.api().addCollection(c.id, *dest, sync::whileAlive(this, [this, parts](const sync::CollectionAddResult& r) {
        added_ = collectionAddText(r);
        note_->setText(added_);
        emit library_.message(collectionAddText(r));
        library_.refresh();
        if (parts && r.added > 0) emit library_.partsAdded();
    }), sync::whileAlive(this, [this](const sync::ServerRefusal& r) {
        QMessageBox::warning(this, tr("Add all"), ServerLibrary::refusalText(r));
    }));
}

}  // namespace bld::ui
