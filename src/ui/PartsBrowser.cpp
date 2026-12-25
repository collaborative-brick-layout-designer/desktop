#include "PartsBrowser.h"
#include "ConfirmDialog.h"
#include "LoadingCard.h"
#include "BudgetSession.h"

#include "../core/PathPlace.h"
#include "../core/Map.h"

#include "../parts/PartsLibrary.h"
#include "../saveload/PartListing.h"
#include "../saveload/SetIO.h"
#include "help/HelpButton.h"
#include "SaveSetDialog.h"
#include "theme/AppPrefs.h"
#include "ServerList.h"

#include <algorithm>
#include <QSettings>
#include <QApplication>
#include <QDateTime>
#include <QStyle>
#include <QStyleOption>
#include <QCheckBox>
#include <QClipboard>
#include <QComboBox>
#include <QContextMenuEvent>
#include <QDir>
#include <QFile>
#include <QMessageBox>
#include <QDrag>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QIcon>
#include <QPainter>
#include <QKeySequence>
#include <QLabel>
#include <QLineF>
#include <QNativeGestureEvent>
#include <QSlider>
#include <QWheelEvent>
#include <QLineEdit>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenu>
#include <QMimeData>
#include <QPixmap>
#include <QPushButton>
#include <QSet>
#include <QSize>
#include <QVBoxLayout>
#include <QElapsedTimer>
#include <QTimer>
#include <QScroller>
#include <QTouchEvent>
#include <cmath>
#include "TouchMode.h"
#include <QWidget>

#include <memory>
#include <optional>

namespace bld::ui {

namespace {

// Store the part key on each item so we can retrieve it on activation.
constexpr int kPartKeyRole  = Qt::UserRole + 1;
// Store the category (derived from parent folder) for filtering.
constexpr int kCategoryRole = Qt::UserRole + 2;
// A lowercased concatenation of everything searchable for fuzzy matching.
constexpr int kFuzzyHayRole = Qt::UserRole + 3;
// The caption without budget numbers.
constexpr int kCaptionRole  = Qt::UserRole + 4;
// The part is only used inside sets (<NotListedInLibrary>).
constexpr int kHiddenRole   = Qt::UserRole + 5;
// Only another server than the live layout's has the part: it can't be placed.
constexpr int kElsewhereRole = Qt::UserRole + 6;

// Local QListWidget that supplies a custom MIME payload on drag so MapView
// can identify a drop as a part-from-the-library rather than generic text.
class DraggablePartsList : public QListWidget {
public:
    using QListWidget::QListWidget;
protected:
    QMimeData* mimeData(const QList<QListWidgetItem*>& items) const override {
        auto* mime = new QMimeData();
        if (!items.isEmpty()) {
            const QString key = items.first()->data(kPartKeyRole).toString();
            mime->setData(QString::fromLatin1(PartsBrowser::kPartMimeType), key.toUtf8());
            mime->setText(key);  // fallback for targets that only read plain text
        }
        return mime;
    }
};

// Subsequence-based fuzzy match: every character in `needle` must appear in
// `hay` in order (not necessarily consecutive). Returns a score where higher
// is a better match; 0 means no match. The scorer rewards consecutive hits,
// start-of-string matches, and shorter overall match spans so that typing
// "plt" ranks "plate" above "specialist".
int fuzzyScore(const QString& needleLower, const QString& hayLower) {
    if (needleLower.isEmpty()) return 1;
    int hi = 0;
    int score = 0;
    int consecutive = 0;
    int firstHit = -1;
    int lastHit = -1;
    for (QChar nc : needleLower) {
        bool matched = false;
        while (hi < hayLower.size()) {
            if (hayLower[hi] == nc) {
                if (firstHit < 0) firstHit = hi;
                if (lastHit == hi - 1) consecutive++;
                else                   consecutive = 0;
                lastHit = hi;
                score += 10 + consecutive * 5;          // reward runs
                if (hi == 0) score += 15;                // reward start-of-string
                ++hi;
                matched = true;
                break;
            }
            ++hi;
        }
        if (!matched) return 0;
    }
    // Penalise how far in we had to reach to find the first hit and how
    // spread-out the matches were.
    const qsizetype nLen  = needleLower.size();
    const qsizetype spread = static_cast<qsizetype>(lastHit - firstHit) - (nLen - 1);
    if (firstHit > 0) score -= static_cast<int>(std::min<qsizetype>(firstHit, 10));
    score -= static_cast<int>(std::min<qsizetype>(spread, 10));
    return std::max(score, 1);
}

}

void PartsBrowser::setCatalogLinkVisible(bool visible) { catalogLink_->setVisible(visible); }

PartsBrowser::PartsBrowser(parts::PartsLibrary& lib, QWidget* parent)
    : QDockWidget(tr("Parts"), parent), lib_(lib) {
    auto* host = new QWidget(this);
    auto* col = new QVBoxLayout(host);
    col->setContentsMargins(4, 4, 4, 4);

    auto* row = new QHBoxLayout();
    category_ = new QComboBox(host);
    category_->setObjectName(QStringLiteral("partsCategory"));
    category_->setMinimumContentsLength(12);
    {
        // Wide enough for "All categories" in every language: the box sizes
        // itself before the categories arrive, and "Toutes les catégories"
        // was cut short.
        QStyleOptionComboBox opt;
        opt.initFrom(category_);
        const QFontMetrics fm = category_->fontMetrics();
        const QSize text(fm.horizontalAdvance(tr("All categories")), fm.height());
        const int needed = category_->style()->sizeFromContents(QStyle::CT_ComboBox, &opt, text, category_).width();
        category_->setMinimumWidth(std::max(category_->minimumSizeHint().width(), needed));
    }
    row->addWidget(category_, 1);

    filter_ = new QLineEdit(host);
    filter_->setPlaceholderText(tr("Search parts (name or number)"));
    filter_->setAccessibleName(tr("Search parts (name or number)"));
    row->addWidget(filter_, 2);
    col->addLayout(row);
    catalogLink_ = new QPushButton(tr("Browse the catalog on the web…"), host);
    catalogLink_->setObjectName(QStringLiteral("browseCatalog"));
    catalogLink_->setFlat(true);
    catalogLink_->setCursor(Qt::PointingHandCursor);
    catalogLink_->setToolTip(tr("Parts people shared for everyone, on your server's website"));
    catalogLink_->setVisible(false);
    connect(catalogLink_, &QPushButton::clicked, this, &PartsBrowser::browseCatalogRequested);
    col->addWidget(catalogLink_, 0, Qt::AlignLeft);

    // A set opened with Show Parts in This Set: its name, and the way back.
    openSetRow_ = new QWidget(host);
    openSetRow_->setObjectName(QStringLiteral("openSetRow"));
    auto* openRow = new QHBoxLayout(openSetRow_);
    openRow->setContentsMargins(0, 0, 0, 0);
    openSetText_ = new QLabel(openSetRow_);
    openSetText_->setObjectName(QStringLiteral("openSetText"));
    openSetText_->setWordWrap(true);
    openRow->addWidget(openSetText_, 1);
    auto* back = new QPushButton(tr("Back to all parts"), openSetRow_);
    back->setObjectName(QStringLiteral("openSetBack"));
    back->setFlat(true);
    back->setCursor(Qt::PointingHandCursor);
    openRow->addWidget(back);
    connect(back, &QPushButton::clicked, this, [this] { openSet({}); });
    openSetRow_->hide();
    col->addWidget(openSetRow_);

    // Parts only used inside sets: hidden unless asked for.
    auto* hiddenRow = new QHBoxLayout();
    showHidden_ = new QCheckBox(host);
    showHidden_->setObjectName(QStringLiteral("showHiddenParts"));
    showHidden_->setToolTip(tr("Parts that are only used inside a set (a building of a castle set, a flex track "
                               "half, a cut track piece). They’re listed grayed and aren’t placed by themselves."));
    showHidden_->setChecked(QSettings().value(QStringLiteral("parts/showHidden"), false).toBool());
    hiddenRow->addWidget(showHidden_);
    hiddenRow->addWidget(new help::HelpButton(QStringLiteral("part.hidden"), host, showHidden_));
    hiddenRow->addStretch(1);
    col->addLayout(hiddenRow);
    connect(showHidden_, &QCheckBox::toggled, this, [this](bool on) {
        QSettings().setValue(QStringLiteral("parts/showHidden"), on);
        rebuild();
    });

    grid_ = new DraggablePartsList(host);
    grid_->setViewMode(QListView::IconMode);
    grid_->setResizeMode(QListView::Adjust);
    grid_->setMovement(QListView::Static);
    grid_->setSpacing(6);
    // Enable drag so users can pick a part and drop it anywhere on the map.
    grid_->setDragEnabled(true);
    grid_->setDragDropMode(QAbstractItemView::DragOnly);
    grid_->setDefaultDropAction(Qt::CopyAction);
    grid_->setUniformItemSizes(true);
    grid_->setWordWrap(true);
    grid_->setTextElideMode(Qt::ElideRight);
    // Cell size: full icon footprint plus margin on the sides and a two-line
    // caption underneath. Uniform sizing is *off* so cells expand to whatever
    // size an individual thumbnail actually needs — extreme aspect-ratio parts
    // (e.g. 2x16 bricks) still show their full silhouette rather than getting
    // squished into a tall/thin letterbox inside a fixed square cell.
    grid_->setUniformItemSizes(false);
    loading_ = new LoadingCard(host);
    col->addWidget(loading_);
    col->addWidget(grid_);

    // Picture size: a slider under the list, Ctrl+wheel or a pinch over it.
    auto* sizeRow = new QHBoxLayout();
    auto* sizeLabel = new QLabel(tr("Picture size"), host);
    sizeRow->addWidget(sizeLabel);
    sizeSlider_ = new QSlider(Qt::Horizontal, host);
    sizeSlider_->setObjectName(QStringLiteral("partsIconSize"));
    sizeSlider_->setRange(theme::kPartsIconMin, theme::kPartsIconMax);
    sizeSlider_->setSingleStep(8);
    sizeSlider_->setPageStep(16);
    sizeSlider_->setAccessibleName(tr("Picture size"));
    sizeSlider_->setToolTip(tr("How big the part pictures are. %1+wheel or a pinch over the list also resizes them.")
                                .arg(QKeySequence(Qt::CTRL).toString(QKeySequence::NativeText).remove(QLatin1Char('+'))));
    sizeLabel->setBuddy(sizeSlider_);
    sizeRow->addWidget(sizeSlider_, 1);
    col->addLayout(sizeRow);
    connect(sizeSlider_, &QSlider::valueChanged, this, &PartsBrowser::chooseIconSize);
    saveSize_ = new QTimer(this);
    saveSize_->setSingleShot(true);
    saveSize_->setInterval(400);
    connect(saveSize_, &QTimer::timeout, this, &PartsBrowser::saveIconSize);
    iconTimer_ = new QTimer(this);
    iconTimer_->setInterval(0);
    connect(iconTimer_, &QTimer::timeout, this, &PartsBrowser::loadSomeIcons);

    setWidget(host);

    connect(category_, &QComboBox::currentTextChanged, this, [this](const QString&) { applyFilter(); });
    connect(filter_,   &QLineEdit::textChanged,        this, [this](const QString&) { applyFilter(); });
    connect(grid_, &QListWidget::itemActivated, this, [this](QListWidgetItem* it) {
        if (!it) return;
        const QString key = it->data(kPartKeyRole).toString();
        // The double-click that started with a click that already added it.
        if (key == clickPlacedKey_ && QDateTime::currentMSecsSinceEpoch() - clickPlacedAt_ < QApplication::doubleClickInterval() + 100) return;
        emit partActivated(key);
    });
    // On an empty map one click adds the part (where a click already
    // activates, the style's single-click setting, itemActivated does it).
    connect(grid_, &QListWidget::itemClicked, this, [this](QListWidgetItem* it) {
        if (!it || !mapIsEmpty || !mapIsEmpty()) return;
        if (grid_->style()->styleHint(QStyle::SH_ItemView_ActivateItemOnSingleClick, nullptr, grid_)) return;
        clickPlacedKey_ = it->data(kPartKeyRole).toString();
        clickPlacedAt_ = QDateTime::currentMSecsSinceEpoch();
        emit partActivated(clickPlacedKey_);
    });

    // Touch: tap a part, then the map; or drag it sideways out onto the
    // map; up and down flicks the grid (eventFilter).
    grid_->setProperty("bldNoTouchScroll", true);
    grid_->viewport()->setAttribute(Qt::WA_AcceptTouchEvents);
    grid_->viewport()->installEventFilter(this);
    QScroller::scroller(grid_->viewport());
    grid_->setVerticalScrollMode(QAbstractItemView::ScrollPerPixel);

    grid_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(grid_, &QWidget::customContextMenuRequested, this, &PartsBrowser::showPartMenu);
    holdTimer_ = new QTimer(this);
    holdTimer_->setSingleShot(true);
    holdTimer_->setInterval(kLongPressMs);
    connect(holdTimer_, &QTimer::timeout, this, [this] {
        if (touch_ != TouchState::Undecided || touchKey_.isEmpty()) return;
        touch_ = TouchState::Held;
        if (QListWidgetItem* it = grid_->itemAt(touchStart_.toPoint())) grid_->setCurrentItem(it);
        // Queued: the menu runs its own loop, outside this timer's signal.
        const QPoint at = touchStart_.toPoint();
        QMetaObject::invokeMethod(this, [this, at] { showPartMenu(at); }, Qt::QueuedConnection);
    });

    setPrefsStore(&theme::PrefsStore::instance());
    rebuild();
}

void PartsBrowser::setPrefsStore(theme::PrefsStore* store) {
    if (prefs_) prefs_->disconnect(this);
    prefs_ = store;
    if (!prefs_) return;
    // A size chosen on another device (or the web) shows here too.
    connect(prefs_, &theme::PrefsStore::changed, this, [this] { setIconSize(prefs_->prefs().partsIconSize); });
    setIconSize(prefs_->prefs().partsIconSize);
}

void PartsBrowser::chooseIconSize(int px) {
    setIconSize(px);
    saveSize_->start();
}

void PartsBrowser::saveIconSize() {
    if (!prefs_ || prefs_->prefs().partsIconSize == iconSize_) return;
    theme::AppPrefs p = prefs_->prefs();
    p.partsIconSize = iconSize_;
    prefs_->update(p);
}

void PartsBrowser::setIconSize(int px) {
    px = theme::clampPartsIconSize(px);
    if (px == iconSize_) return;
    const bool first = iconSize_ == 0;
    iconSize_ = px;
    grid_->setIconSize(QSize(px, px));
    updateGridSize();
    {
        const QSignalBlocker quiet(sizeSlider_);
        sizeSlider_->setValue(px);
    }
    if (first || grid_->count() == 0) return;
    // Read the pictures again at the new size, the ones in view first.
    const bool loading = !iconQueue_.isEmpty();
    iconQueue_.clear();
    iconItems_.clear();
    QStringList later;
    const QRect view = grid_->viewport()->rect();
    for (int i = 0; i < grid_->count(); ++i) {
        QListWidgetItem* item = grid_->item(i);
        const QString key = item->data(kPartKeyRole).toString();
        if (iconItems_.contains(key)) continue;
        iconItems_.insert(key, item);
        (!item->isHidden() && grid_->visualItemRect(item).intersects(view) ? iconQueue_ : later) << key;
    }
    iconQueue_ << later;
    iconsDone_ = 0;
    iconsTotal_ = static_cast<int>(iconQueue_.size());
    quietIcons_ = !loading;
    iconTimer_->start();
}

void PartsBrowser::updateGridSize() {
    // Room for a two-line caption, and the budget numbers when shown.
    grid_->setGridSize(QSize(iconSize_ + 32, iconSize_ + (budgetNumbers_ ? 68 : 52)));
}

void PartsBrowser::showPartMenu(const QPoint& pos) {
    auto* it = grid_->itemAt(pos);
    if (!it) return;
    QMenu menu(this);
    const QString key = it->data(kPartKeyRole).toString();
    auto* add = menu.addAction(tr("Add '%1' to map").arg(key));
    connect(add, &QAction::triggered, [this, key]{ emit partActivated(key); });
    // Only used inside sets: never placed by itself.
    if (it->data(kHiddenRole).toBool()) {
        add->setEnabled(false);
        add->setText(tr("Add '%1' to map (only used inside a set)").arg(key));
    } else if (it->data(kElsewhereRole).toBool()) {
        // Only another server has it: it can't go in this live layout.
        add->setEnabled(false);
        add->setText(tr("Add '%1' to map (it’s on another server)").arg(key));
    }
    if (const auto set = lib_.metadata(key); set && set->kind == parts::PartKind::Group && !set->subparts.isEmpty()) {
        auto* open = menu.addAction(tr("Show Its Parts"));
        open->setObjectName(QStringLiteral("act.set.showParts"));
        connect(open, &QAction::triggered, this, [this, key] { openSet(key); });
    }
    // Your own part: only used inside sets, or listed (BlueBrick's <NotListedInLibrary>).
    if (isOwnPart(key)) {
        auto* only = menu.addAction(tr("Only Used Inside Sets"));
        only->setObjectName(QStringLiteral("act.part.onlyInSets"));
        only->setCheckable(true);
        only->setChecked(it->data(kHiddenRole).toBool());
        only->setToolTip(tr("A part that only makes sense inside its sets isn’t listed or placed by itself."));
        connect(only, &QAction::toggled, this, [this, key](bool on) { setOnlyInSets(key, on); });
    }
    menu.addSeparator();
    auto* copy = menu.addAction(tr("Copy part number"));
    connect(copy, &QAction::triggered, [key]{
        QApplication::clipboard()->setText(key);
    });

    // Imports — installed by the LDraw / Studio / LDD importer
    // into a user-writable `imports/` subfolder of the configured
    // module library. Offer a delete that wipes the .xml + .gif
    // pair off disk and triggers a parts-library rescan. Skipping
    // this for vendored parts (read-only location) so users can't
    // accidentally delete BlueBrickParts entries.
    auto meta = lib_.metadata(key);
    if (meta && meta->importSource) {
        menu.addSeparator();
        // Moved or deleted, it still asks: the next step offers to find it.
        auto* again = menu.addAction(tr("Re-import from Original File…"));
        again->setObjectName(QStringLiteral("act.part.reimport"));
        const QString& original = meta->importSource->path;
        const bool there = core::paths::exists(original);
        const auto elsewhere = core::paths::elsewhere(original);
        again->setToolTip(there ? tr("Read %1 again").arg(QDir::toNativeSeparators(original))
                                : elsewhere && !core::paths::mayOpen(original)
                                    ? tr("The original file is on another computer (%1). You can choose it again.")
                                          .arg(elsewhere->name)
                                : tr("The original file has moved. You can choose where it is now."));
        connect(again, &QAction::triggered, this, [this, key]{ emit reimportRequested(key); });
        auto* other = menu.addAction(tr("Replace with Another File…"));
        other->setObjectName(QStringLiteral("act.part.replace"));
        other->setToolTip(tr("Use a different model for this part. Its number stays the same, so every "
                             "layout that uses it shows the new one."));
        connect(other, &QAction::triggered, this, [this, key]{ emit replaceRequested(key); });
    }
    // A set you made: rename it, or delete it (its own items, not the imported part's).
    const bool ownSet = isOwnSet(key);
    if (ownSet) addSetActions(menu, key);
    if (meta && !ownSet && !meta->xmlFilePath.isEmpty()
        && meta->xmlFilePath.contains(QStringLiteral("/imports/"))) {
        menu.addSeparator();
        auto* del = menu.addAction(tr("Delete imported part…"));
        del->setObjectName(QStringLiteral("act.part.delete"));
        connect(del, &QAction::triggered, this, [this, key, meta]{
            DeleteWording w = ConfirmDialog::customPartWording();
            w.removes = tr("The part’s files are deleted from this computer: %1").arg(meta->xmlFilePath);
            deleteHereAndThere(key, key, w, findServerPart, [this, meta] {
                if (!meta->xmlFilePath.isEmpty()) QFile::remove(meta->xmlFilePath);
                if (!meta->gifFilePath.isEmpty()) QFile::remove(meta->gifFilePath);
                // Also clear any sibling files the importer dropped
                // alongside (PNG fallback, README, etc.) so re-importing
                // the same model doesn't pick up stale companions.
                const QFileInfo fi(meta->xmlFilePath);
                const QString stem = fi.completeBaseName();
                const QDir dir = fi.absoluteDir();
                // (Its own only: "Loop_v1.5.xml" and "Loop_v1.set.xml" aren't Loop_v1's.)
                for (const QFileInfo& sibling :
                     dir.entryInfoList({ stem + QStringLiteral(".*") }, QDir::Files)) {
                    if (sibling.completeBaseName().compare(stem, Qt::CaseInsensitive) == 0)
                        QFile::remove(sibling.absoluteFilePath());
                }
                emit partDeleted();
            });
        });
    }

    menu.exec(grid_->mapToGlobal(pos));
}

void PartsBrowser::setOwnPartsRoots(std::function<QStringList()> roots) {
    ownRoots_ = std::move(roots);
}

bool PartsBrowser::isOwnPart(const QString& key) const {
    const auto meta = lib_.metadata(key);
    if (!meta || !ownRoots_ || meta->xmlFilePath.isEmpty()) return false;
    const QString path = QDir::cleanPath(QFileInfo(meta->xmlFilePath).absoluteFilePath());
    for (const QString& root : ownRoots_()) {
        const QString dir = QDir::cleanPath(QFileInfo(root).absoluteFilePath());
        if (!dir.isEmpty() && path.startsWith(dir + QLatin1Char('/'), Qt::CaseInsensitive)) return true;
    }
    return false;
}

void PartsBrowser::setOnlyInSets(const QString& key, bool onlyInSets) {
    const auto meta = lib_.metadata(key);
    if (!meta) return;
    QString error;
    if (!saveload::setNotListed(meta->xmlFilePath, onlyInSets, &error)) {
        QMessageBox::warning(this, tr("Parts"), error);
        return;
    }
    // Read it again, and show it listed or hidden at once.
    const QString path = meta->xmlFilePath;
    lib_.forget(key);
    lib_.scanFile(path);
    rebuild();
    emit ownSetsChanged();
}

void PartsBrowser::openSet(const QString& key) {
    openSet_.clear();
    openSetKeys_.clear();
    const auto set = key.isEmpty() ? std::nullopt : lib_.metadata(key);
    if (set && set->kind == parts::PartKind::Group) {
        openSet_ = key;
        // Its parts, and the parts of a set inside it (never itself again).
        QStringList pending{ key };
        QSet<QString> seen{ key.toLower() };
        while (!pending.isEmpty() && seen.size() < 4096) {
            const auto meta = lib_.metadata(pending.takeFirst());
            if (!meta) continue;
            for (const auto& sp : meta->subparts) {
                const QString sub = lib_.canonicalKey(sp.subKey);
                const QString k = sub.isEmpty() ? sp.subKey.toLower() : sub;
                if (seen.contains(k)) continue;
                seen.insert(k);
                openSetKeys_.insert(k);
                pending << k;
            }
        }
        QString name = key;
        for (const auto& d : set->descriptions)
            if (d.language == QLatin1String("en") && !d.text.isEmpty()) name = d.text;
        openSetText_->setText(tr("Parts in the set “%1”").arg(name));
    }
    openSetRow_->setVisible(!openSet_.isEmpty());
    showHidden_->setEnabled(openSet_.isEmpty());
    // All of its parts: the text filter starts again.
    if (!openSet_.isEmpty() && !filter_->text().isEmpty()) {
        const QSignalBlocker quiet(filter_);
        filter_->clear();
    }
    // Hidden parts are only in the grid while asked for.
    rebuild();
}

bool PartsBrowser::isListed(const QString& key) const {
    for (int i = 0; i < grid_->count(); ++i)
        if (grid_->item(i)->data(kPartKeyRole).toString().compare(key, Qt::CaseInsensitive) == 0)
            return !grid_->item(i)->isHidden();
    return false;
}

void PartsBrowser::refreshHiddenCount() {
    showHidden_->setText(tr("Show hidden parts (%1)").arg(hiddenCount_));
    showHidden_->setVisible(hiddenCount_ > 0);
}

bool PartsBrowser::listsHidden() const {
    return !openSet_.isEmpty() || (showHidden_ && showHidden_->isChecked());
}

bool PartsBrowser::isOwnSet(const QString& key) const {
    const auto meta = lib_.metadata(key);
    if (!meta || meta->kind != parts::PartKind::Group || !ownRoots_) return false;
    const QString path = QDir::cleanPath(QFileInfo(meta->xmlFilePath).absoluteFilePath());
    if (!path.endsWith(QLatin1String(".set.xml"), Qt::CaseInsensitive)) return false;
    for (const QString& root : ownRoots_()) {
        const QString dir = QDir::cleanPath(QFileInfo(root).absoluteFilePath());
        if (!dir.isEmpty() && path.startsWith(dir + QLatin1Char('/'), Qt::CaseInsensitive)) return true;
    }
    return false;
}

void PartsBrowser::addSetActions(QMenu& menu, const QString& key) {
    const auto meta = lib_.metadata(key);
    if (!meta) return;
    QString name;
    for (const auto& d : meta->descriptions)
        if (d.language == QLatin1String("en")) name = d.text;
    if (name.isEmpty()) name = key;
    const QString xmlPath = meta->xmlFilePath;
    const QString picture = meta->gifFilePath;
    menu.addSeparator();
    auto* rename = menu.addAction(tr("Rename set…"));
    rename->setObjectName(QStringLiteral("act.set.rename"));
    rename->setToolTip(tr("Give the set a new name. Layouts that use it don’t change."));
    connect(rename, &QAction::triggered, this, [this, key, name, xmlPath] {
        RenameSetDialog dialog(name, this);
        // On a server too? Looked for while the dialog is open.
        auto copy = std::make_shared<std::optional<ServerSetCopy>>();
        // The dialog while it's open (an answer after it closes changes nothing).
        auto open = std::make_shared<RenameSetDialog*>(&dialog);
        struct Closed {
            std::shared_ptr<RenameSetDialog*> open;
            ~Closed() { *open = nullptr; }
        } closed{ open };
        if (findServerSet)
            findServerSet(key, [copy, open](const ServerSetCopy& c) {
                if (*copy || !*open) return;
                *copy = c;
                (*open)->showServerOption(c.serverLabel);
            });
        if (!(runRenameSetDialog ? runRenameSetDialog(dialog) : dialog.exec() == QDialog::Accepted)) return;
        const QString typed = dialog.name();
        if (typed.isEmpty() || typed == name) return;
        QString error;
        if (!saveload::renameSetXml(xmlPath, typed, &error)) {
            QMessageBox::warning(this, tr("Rename set"), tr("The set couldn’t be renamed: %1").arg(error));
            return;
        }
        if (*copy && dialog.alsoOnServer() && (*copy)->rename) (*copy)->rename(typed);
        emit ownSetsChanged();
    });
    auto* del = menu.addAction(tr("Delete set…"));
    del->setObjectName(QStringLiteral("act.set.delete"));
    connect(del, &QAction::triggered, this, [this, key, name, xmlPath, picture] {
        deleteHereAndThere(key, name, ConfirmDialog::setWording(), findServerSet, [this, xmlPath, picture] {
            QFile::remove(xmlPath);
            // A picture made for it (a .set.gif beside it), if there is one.
            const QFileInfo set(xmlPath);
            const QFileInfo pic(picture);
            if (!picture.isEmpty() && pic.absolutePath() == set.absolutePath()
                && pic.completeBaseName().compare(set.completeBaseName(), Qt::CaseInsensitive) == 0)
                QFile::remove(picture);
            emit ownSetsChanged();
        });
    });
}

void PartsBrowser::deleteHereAndThere(const QString& key, const QString& name, const DeleteWording& wording,
                                      const FindServerCopy& find, const std::function<void()>& removeHere) {
    ConfirmDialog dialog(ConfirmDialog::deleteOptions(name, wording), this);
    // What the server said, and whether the dialog is still asking.
    struct State {
        ConfirmDialog* open = nullptr;
        std::optional<ServerSetCopy> copy;
        bool deleted = false;
    };
    auto state = std::make_shared<State>();
    state->open = &dialog;
    if (find)
        find(key, [state](const ServerSetCopy& c) {
            if (state->copy) return;
            state->copy = c;
            if (state->open) {
                if (c.deleteThere) state->open->showOption(tr("Also delete it from %1").arg(c.serverLabel));
            } else if (state->deleted && c.stillThere) {
                // Found after the dialog closed: say it's still there.
                c.stillThere();
            }
        });
    const bool yes = dialog.exec() == QDialog::Accepted;
    const bool there = dialog.optionChosen();
    state->open = nullptr;
    if (!yes) return;
    removeHere();
    state->deleted = true;
    const std::optional<ServerSetCopy> copy = state->copy;
    if (!copy.has_value()) return;
    if (copy->deleteThere) {
        if (there) copy->deleteThere(); // unticked: kept there, as asked
    } else if (copy->stillThere) {
        copy->stillThere();
    }
}

QString PartsBrowser::categoryForPath(const QString& absPath) const {
    const QFileInfo f(absPath);
    const QString parent = f.dir().dirName();
    return parent.isEmpty() ? tr("Other") : parent;
}

// The server folder (server-parts/<folder>/...) a part came from, or empty.
namespace {
QString serverFolderOfPath(const QString& xmlPath) {
    const QString path = QDir::fromNativeSeparators(xmlPath);
    const QString marker = QStringLiteral("/server-parts/");
    const qsizetype at = path.indexOf(marker);
    if (at < 0) return {};
    const qsizetype from = at + marker.size();
    return path.mid(from, path.indexOf(QLatin1Char('/'), from) - from);
}
}  // namespace

QString serverFolderOf(const parts::PartMetadata& meta) { return serverFolderOfPath(meta.xmlFilePath); }

QString otherServerOf(const parts::PartsLibrary& lib, const QString& key, const QString& liveFolder) {
    if (liveFolder.isEmpty()) return {};
    const auto meta = lib.metadata(key);
    if (!meta) return {};
    QString folder = serverFolderOf(*meta);
    if (folder.isEmpty() || folder == liveFolder) return {};
    // The part the library shows is another server's, but the live server may have it too.
    for (const QString& copy : lib.otherCopies(key))
        if (serverFolderOfPath(copy) == liveFolder) return {};
    return folder;
}

QString otherServerReason(const QString& serverLabel) {
    return PartsBrowser::tr("This part is on another server (%1). It can’t go in this live layout, because nobody else "
                            "here could see it.")
        .arg(serverLabel);
}

QString partTooltip(const parts::PartMetadata& meta, const QString& key, const QString& desc,
                    const QHash<QString, QString>& serverLabels) {
    QString tip = desc.isEmpty() ? key : QStringLiteral("%1\n(%2)").arg(desc, key);
    if (!meta.designer.isEmpty()) tip += QLatin1Char('\n') + PartsBrowser::tr("Designed by %1").arg(meta.designer);
    // .../server-parts/<folder>/...: that server's part.
    if (const QString folder = serverFolderOf(meta); !folder.isEmpty())
        tip += QLatin1Char('\n') + PartsBrowser::tr("From the server %1").arg(serverLabels.value(folder, folder));
    return tip;
}

bool PartsBrowser::listsOtherServers() {
    return QSettings().value(QStringLiteral("parts/showAllServers"), true).toBool();
}

QIcon PartsBrowser::partIcon(const QPixmap& picture, int size, qreal dpr, qreal opacity) {
    if (picture.isNull() || size <= 0) return {};
    dpr = std::max<qreal>(1.0, dpr);
    const QSize box = QSize(size, size) * dpr;
    const QPixmap scaled = picture.scaled(box, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    // Centred in a square of the full size, so every cell in the grid has its
    // picture in the same box and its name on the same line: a long thin part
    // no longer leaves its name high up and a gap under the row.
    QPixmap pm(box);
    pm.fill(Qt::transparent);
    {
        QPainter painter(&pm);
        painter.setOpacity(opacity);
        painter.drawPixmap((box.width() - scaled.width()) / 2, (box.height() - scaled.height()) / 2, scaled);
    }
    pm.setDevicePixelRatio(dpr);
    return QIcon(pm);
}

// Each server's parts folder (server-parts/<folder>) with the name it has in "Your servers".
QHash<QString, QString> serverPartLabels() {
    QHash<QString, QString> out;
    const sync::ServerList list = sync::ServerList::load();
    for (const sync::ServerEntry& e : list.servers()) out.insert(sync::ServerList::folderName(e.url), e.label());
    return out;
}

namespace {

void setPartIcon(parts::PartsLibrary& lib, const QString& key, QListWidgetItem* item, int size, qreal dpr) {
    // A part that can't be placed (another server's) is drawn faint.
    const QIcon icon = PartsBrowser::partIcon(lib.picture(key, qRound(size * dpr)), size, dpr, item->data(kElsewhereRole).toBool() ? 0.35 : 1.0);
    if (!icon.isNull()) item->setIcon(icon);
}

// Build one grid item from a library entry. Shared between rebuild()
// (which calls it for every key) and addOne() (single insert after an
// import). Returns nullptr if the key isn't in the library.
QListWidgetItem* makePartItem(parts::PartsLibrary& lib,
                              const QString& key,
                              const QString& cat,
                              const QHash<QString, QString>& serverLabels,
                              const QString& liveFolder,
                              int iconSize = 0, qreal dpr = 1.0) {
    auto meta = lib.metadata(key);
    if (!meta) return nullptr;

    QString desc;
    for (const auto& d : meta->descriptions) {
        if (d.language == QStringLiteral("en")) { desc = d.text; break; }
    }
    if (desc.isEmpty() && !meta->descriptions.isEmpty()) {
        desc = meta->descriptions.front().text;
    }

    QString descShort = desc;
    if (descShort.size() > 28) descShort = descShort.left(27) + QChar(0x2026);
    const QString caption = descShort.isEmpty() ? key : descShort;

    auto* item = new QListWidgetItem(caption);
    item->setToolTip(partTooltip(*meta, key, desc, serverLabels));
    item->setTextAlignment(Qt::AlignHCenter | Qt::AlignTop);
    if (const QString elsewhere = otherServerOf(lib, key, liveFolder); !elsewhere.isEmpty()) {
        // Grayed, not dragged out: the live layout's server doesn't have it.
        item->setData(kElsewhereRole, true);
        item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
        item->setForeground(QApplication::palette().color(QPalette::Disabled, QPalette::Text));
        item->setToolTip(item->toolTip() + QStringLiteral("\n") + otherServerReason(serverLabels.value(elsewhere, elsewhere)));
    }

    // Go through PartsLibrary::pixmap() rather than loading meta->gifFilePath
    // directly — sets without a companion image (BrickTracks/4DBrix/TrixBrix
    // and any user-saved set) get a composite synthesized from their subparts.
    if (iconSize > 0) setPartIcon(lib, key, item, iconSize, dpr);

    if (meta->notListed) {
        // Greyed, not dragged out: it's only placed inside its sets.
        item->setData(kHiddenRole, true);
        item->setFlags(item->flags() & ~Qt::ItemIsDragEnabled);
        item->setForeground(QApplication::palette().color(QPalette::Disabled, QPalette::Text));
        item->setToolTip(item->toolTip() + QStringLiteral("\n")
                         + QCoreApplication::translate("bld::ui::PartsBrowser",
                                                       "Only used inside a set: place its set instead."));
    }
    item->setData(kCaptionRole,  caption);
    item->setData(kPartKeyRole,  key);
    item->setData(kCategoryRole, cat);
    item->setData(kFuzzyHayRole, (key + QLatin1Char(' ') + desc).toLower());
    return item;
}

}  // namespace

void PartsBrowser::setLiveServerFolder(const QString& folder) {
    if (folder == liveServerFolder_) return;
    liveServerFolder_ = folder;
    rebuild();
}

void PartsBrowser::rebuild() {
    iconTimer_->stop();
    iconQueue_.clear();
    iconItems_.clear();
    iconsDone_ = iconsTotal_ = 0;
    quietIcons_ = false;
    loading_->finish();
    grid_->clear();
    const QString previousCat = category_->currentText();
    category_->blockSignals(true);
    category_->clear();
    category_->addItem(tr("All categories"));
    QSet<QString> cats;

    const auto keys = lib_.keys();
    const auto serverLabels = serverPartLabels();
    // Live on a server: parts only another server has can't be placed (nobody
    // else there could see them). They're listed grayed, or left out when
    // the setting says so.
    const bool listOthers = listsOtherServers();
    hiddenCount_ = 0;
    const bool withHidden = listsHidden();
    for (const QString& key : keys) {
        auto meta = lib_.metadata(key);
        if (!meta) continue;
        // Only used inside sets: counted, and listed only when asked for.
        if (meta->notListed) {
            ++hiddenCount_;
            if (!withHidden) continue;
        }
        if (!listOthers && !otherServerOf(lib_, key, liveServerFolder_).isEmpty()) continue;
        const QString cat = categoryForPath(meta->xmlFilePath);
        cats.insert(cat);
        if (auto* item = makePartItem(lib_, key, cat, serverLabels, liveServerFolder_)) {
            grid_->addItem(item);
        }
    }

    // Sort category list and re-select what was active.
    QStringList sortedCats = cats.values();
    std::sort(sortedCats.begin(), sortedCats.end());
    category_->addItems(sortedCats);
    const int restoreIdx = category_->findText(previousCat);
    category_->setCurrentIndex(restoreIdx > 0 ? restoreIdx : 0);
    category_->blockSignals(false);

    grid_->sortItems(Qt::AscendingOrder);
    refreshHiddenCount();
    refreshBudget();

    // Thumbnails next, a few at a time, in the order the grid shows them.
    for (int i = 0; i < grid_->count(); ++i) {
        QListWidgetItem* item = grid_->item(i);
        const QString key = item->data(kPartKeyRole).toString();
        if (iconItems_.contains(key)) continue;
        iconItems_.insert(key, item);
        iconQueue_ << key;
    }
    iconsTotal_ = static_cast<int>(iconQueue_.size());
    if (iconsTotal_ > 0) iconTimer_->start();
}

void PartsBrowser::loadSomeIcons() {
    QElapsedTimer clock;
    clock.start();
    while (!iconQueue_.isEmpty() && clock.elapsed() < 15) {
        const QString key = iconQueue_.takeFirst();
        if (QListWidgetItem* item = iconItems_.take(key)) setPartIcon(lib_, key, item, iconSize_, grid_->devicePixelRatioF());
        ++iconsDone_;
    }
    if (iconQueue_.isEmpty()) {
        iconTimer_->stop();
        loading_->finish();
        quietIcons_ = false;
    } else if (!quietIcons_) {
        loading_->showProgress(tr("Loading part pictures…"), iconsDone_, iconsTotal_);
    }
}

void PartsBrowser::showPart(const QString& text) {
    category_->setCurrentIndex(0);
    filter_->setText(text);
    applyFilter();
    // The part itself, when it is one, is picked and shown (Use as Model).
    for (int i = 0; i < grid_->count(); ++i) {
        QListWidgetItem* it = grid_->item(i);
        if (it->isHidden() || it->data(kPartKeyRole).toString().compare(text, Qt::CaseInsensitive) != 0) continue;
        grid_->setCurrentItem(it);
        grid_->scrollToItem(it);
        break;
    }
}

void PartsBrowser::addOne(const QString& key) {
    auto meta = lib_.metadata(key);
    if (!meta) return;
    // Replace an existing entry for this key (a re-imported part gets a
    // new sprite) rather than listing it twice.
    for (int i = 0; i < grid_->count(); ++i) {
        if (grid_->item(i)->data(kPartKeyRole).toString() == key) {
            iconItems_.remove(key);
            delete grid_->takeItem(i);
            break;
        }
    }
    if (meta->notListed && !listsHidden()) {
        ++hiddenCount_;
        refreshHiddenCount();
        return;
    }
    if (!listsOtherServers() && !otherServerOf(lib_, key, liveServerFolder_).isEmpty()) return;
    const QString cat = categoryForPath(meta->xmlFilePath);
    // Add the category to the dropdown if it's new. blockSignals so the
    // category-changed handler doesn't trigger applyFilter() mid-add.
    if (category_->findText(cat) < 0) {
        category_->blockSignals(true);
        category_->addItem(cat);
        // Keep the dropdown sorted (alphabetical, with "All categories"
        // sticky at index 0).
        QStringList items;
        for (int i = 1; i < category_->count(); ++i) items << category_->itemText(i);
        std::sort(items.begin(), items.end());
        const QString prev = category_->currentText();
        while (category_->count() > 1) category_->removeItem(1);
        category_->addItems(items);
        const int restoreIdx = category_->findText(prev);
        category_->setCurrentIndex(restoreIdx >= 0 ? restoreIdx : 0);
        category_->blockSignals(false);
    }
    if (auto* item = makePartItem(lib_, key, cat, serverPartLabels(), liveServerFolder_, iconSize_, grid_->devicePixelRatioF())) {
        grid_->addItem(item);
        grid_->sortItems(Qt::AscendingOrder);
        refreshBudget();
    }
}

void PartsBrowser::setBudget(BudgetSession* budget, std::function<const core::Map*()> map) {
    budget_ = budget;
    map_ = std::move(map);
    connect(budget_, &BudgetSession::changed, this, &PartsBrowser::refreshBudget);
    refreshBudget();
}

void PartsBrowser::refreshBudget() {
    const bool numbers = budget_ && budget_->exists() && budget_->showBudgetNumbers();
    const core::Map* map = map_ ? map_() : nullptr;
    const auto usage = numbers && map ? edit::countPartUsage(*map) : QHash<QString, int>{};
    budgetNumbers_ = numbers;
    updateGridSize();
    for (int i = 0; i < grid_->count(); ++i) {
        auto* it = grid_->item(i);
        const QString caption = it->data(kCaptionRole).toString();
        if (!numbers) {
            if (it->text() != caption) it->setText(caption);
            it->setData(Qt::BackgroundRole, QVariant());
            continue;
        }
        const QString key = it->data(kPartKeyRole).toString();
        const int used = usage.value(key.toUpper(), 0);
        const int limit = budget_->limit(key);
        it->setText(QStringLiteral("%1\n%2/%3").arg(caption).arg(used)
                        .arg(limit >= 0 ? QString::number(limit) : QStringLiteral("?")));
        if (limit >= 0 && used > limit) it->setBackground(QColor(255, 120, 120));
        else it->setData(Qt::BackgroundRole, QVariant());
    }
    applyFilter();
}

void PartsBrowser::applyFilter() {
    const QString needle = filter_->text().trimmed().toLower();
    const QString cat = category_->currentText();
    const bool allCats = (category_->currentIndex() <= 0);

    // First pass: filter by category and compute a fuzzy score. An empty filter
    // keeps every item visible with score 1. Items with score 0 get hidden.
    std::vector<std::pair<int, QListWidgetItem*>> scored;  // (score, item)
    const bool opened = !openSet_.isEmpty();
    const bool showHidden = showHidden_ && showHidden_->isChecked();
    for (int i = 0; i < grid_->count(); ++i) {
        auto* it = grid_->item(i);
        if (opened) {
            // A set opened: its parts only, hidden ones too.
            if (!openSetKeys_.contains(it->data(kPartKeyRole).toString().toLower())) { it->setHidden(true); continue; }
        } else {
            const QString itemCat = it->data(kCategoryRole).toString();
            const bool catOk = allCats || (itemCat == cat);
            if (!catOk) { it->setHidden(true); continue; }
            if (it->data(kHiddenRole).toBool() && !showHidden) { it->setHidden(true); continue; }  // (not listed then)
        }
        const int score = fuzzyScore(needle, it->data(kFuzzyHayRole).toString());
        if (score <= 0) { it->setHidden(true); continue; }
        if (budget_ && budget_->exists() && budget_->showOnlyBudgetedParts()
            && !budget_->isBudgeted(it->data(kPartKeyRole).toString())) { it->setHidden(true); continue; }
        it->setHidden(false);
        scored.emplace_back(score, it);
    }

    // Sort the visible items so best fuzzy matches show first; within equal
    // scores keep alphabetical order by part key for stability.
    if (!needle.isEmpty() && !scored.empty()) {
        grid_->setSortingEnabled(false);
        std::stable_sort(scored.begin(), scored.end(),
            [](const auto& a, const auto& b) {
                if (a.first != b.first) return a.first > b.first;
                return a.second->data(kPartKeyRole).toString()
                     < b.second->data(kPartKeyRole).toString();
            });
        // Re-order by removing and reinserting in score order.
        for (size_t i = 0; i < scored.size(); ++i) {
            const int currentRow = grid_->row(scored[i].second);
            if (currentRow != static_cast<int>(i)) {
                auto* taken = grid_->takeItem(currentRow);
                grid_->insertItem(static_cast<int>(i), taken);
            }
        }
    } else {
        // Re-enable alphabetical ordering when the filter is empty.
        grid_->setSortingEnabled(true);
        grid_->sortItems(Qt::AscendingOrder);
    }
}

bool PartsBrowser::eventFilter(QObject* obj, QEvent* ev) {
    if (grid_ && obj == grid_->viewport()) {
        switch (ev->type()) {
        case QEvent::TouchBegin:
        case QEvent::TouchUpdate:
        case QEvent::TouchEnd:
        case QEvent::TouchCancel:
            if (handleTouch(static_cast<QTouchEvent*>(ev))) return true;
            break;
        case QEvent::Wheel: {
            // Ctrl (⌘ on a Mac)+wheel resizes the pictures; 8 px a notch.
            auto* w = static_cast<QWheelEvent*>(ev);
            if (!(w->modifiers() & Qt::ControlModifier)) break;
            wheelSteps_ += w->angleDelta().y() / 120.0;
            const int notches = static_cast<int>(wheelSteps_);
            if (notches != 0) {
                wheelSteps_ -= notches;
                chooseIconSize(iconSize_ + notches * 8);
            }
            return true;
        }
        case QEvent::NativeGesture: {
            // A trackpad pinch.
            auto* g = static_cast<QNativeGestureEvent*>(ev);
            if (g->gestureType() != Qt::ZoomNativeGesture) break;
            chooseIconSize(static_cast<int>(std::lround(iconSize_ * (1.0 + g->value()))));
            return true;
        }
        default:
            break;
        }
    }
    return QDockWidget::eventFilter(obj, ev);
}

bool PartsBrowser::handleTouch(QTouchEvent* e) {
    if (!TouchMode::fromTouchScreen(e) || e->points().isEmpty()) return false;
    e->accept();
    // Two fingers: pinch the pictures bigger or smaller.
    if (e->points().size() >= 2 && e->type() != QEvent::TouchEnd && e->type() != QEvent::TouchCancel) {
        const qreal dist = QLineF(e->points().at(0).position(), e->points().at(1).position()).length();
        if (touch_ != TouchState::Pinch) {
            holdTimer_->stop();
            QScroller::scroller(grid_->viewport())->stop();
            if (touch_ == TouchState::Drag) emit touchDragCancelled();
            touch_ = TouchState::Pinch;
            pinchStartDist_ = dist;
            pinchStartSize_ = iconSize_;
        } else if (pinchStartDist_ > 1) {
            chooseIconSize(static_cast<int>(std::lround(pinchStartSize_ * dist / pinchStartDist_)));
        }
        return true;
    }
    if (touch_ == TouchState::Pinch) {
        // One finger left of the pinch: nothing until they all lift.
        if (e->type() == QEvent::TouchEnd || e->type() == QEvent::TouchCancel) touch_ = TouchState::None;
        return true;
    }
    const QEventPoint& p = e->points().first();
    const QPointF pos = p.position();
    QScroller* scroller = QScroller::scroller(grid_->viewport());
    const auto ts = static_cast<qint64>(e->timestamp());
    switch (e->type()) {
    case QEvent::TouchBegin: {
        touch_ = TouchState::Undecided;
        touchStart_ = pos;
        QListWidgetItem* it = grid_->itemAt(pos.toPoint());
        touchKey_ = it ? it->data(kPartKeyRole).toString() : QString();
        scroller->stop();
        if (!touchKey_.isEmpty()) holdTimer_->start();
        return true;
    }
    case QEvent::TouchUpdate: {
        const QPointF d = pos - touchStart_;
        if (touch_ == TouchState::Undecided && d.manhattanLength() > 12) {
            holdTimer_->stop();
            // Sideways off a part: take the part along; otherwise scroll.
            if (!touchKey_.isEmpty() && std::abs(d.x()) > std::abs(d.y())) {
                touch_ = TouchState::Drag;
            } else {
                touch_ = TouchState::Scroll;
                scroller->handleInput(QScroller::InputPress, touchStart_, ts);
            }
        }
        if (touch_ == TouchState::Drag) emit touchDragMoved(touchKey_, p.globalPosition().toPoint());
        else if (touch_ == TouchState::Scroll) scroller->handleInput(QScroller::InputMove, pos, ts);
        return true;
    }
    case QEvent::TouchEnd:
        holdTimer_->stop();
        if (touch_ == TouchState::Drag) {
            emit touchDragDropped(touchKey_, p.globalPosition().toPoint());
        } else if (touch_ == TouchState::Scroll) {
            scroller->handleInput(QScroller::InputRelease, pos, ts);
        } else if (touch_ == TouchState::Undecided && !touchKey_.isEmpty()) {
            if (QListWidgetItem* it = grid_->itemAt(touchStart_.toPoint())) grid_->setCurrentItem(it);
            emit partTapped(touchKey_);
        }
        touch_ = TouchState::None;
        return true;
    default:  // TouchCancel
        holdTimer_->stop();
        if (touch_ == TouchState::Drag) emit touchDragCancelled();
        touch_ = TouchState::None;
        return true;
    }
}

}
