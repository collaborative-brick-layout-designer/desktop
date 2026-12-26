#include "HdPacksSection.h"

#include "../parts/PartsLibrary.h"
#include "ConfirmDialog.h"
#include "help/HelpButton.h"

#include <QCheckBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QLocale>
#include <QMap>
#include <QMessageBox>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextBrowser>
#include <QVBoxLayout>

#include <algorithm>

namespace bld::ui {

namespace {
constexpr qint64 kMaxPackBytes = qint64(100) * 1024 * 1024;

// The list only scrolls up and down, so it's never narrower than its rows
// need: with wider letters or longer words the window grows instead.
class RowsArea : public QScrollArea {
public:
    using QScrollArea::QScrollArea;
    QSize minimumSizeHint() const override {
        QSize size = QScrollArea::minimumSizeHint();
        if (widget()) size.setWidth(widget()->minimumSizeHint().width() + verticalScrollBar()->sizeHint().width());
        return size;
    }
    QSize sizeHint() const override { return QScrollArea::sizeHint().expandedTo(minimumSizeHint()); }

protected:
    bool eventFilter(QObject* o, QEvent* e) override {
        if (o == widget() && e->type() == QEvent::LayoutRequest) updateGeometry();
        return QScrollArea::eventFilter(o, e);
    }
};
}

HdPacksSection::HdPacksSection(HdPackStore store, QUrl address, Hooks hooks, QWidget* parent)
    : QGroupBox(tr("HD pictures"), parent), store_(std::move(store)), address_(std::move(address)), hooks_(std::move(hooks)) {
    setObjectName(QStringLiteral("hdPacks"));
    auto* layout = new QVBoxLayout(this);
    auto* intro = new QLabel(tr("Sharper pictures for the parts you have. Your layouts don't change."), this);
    layout->addWidget(help::withHelp(intro, QStringLiteral("parts.hdPacks"), this));
    scroll_ = new RowsArea(this);
    scroll_->setWidgetResizable(true);
    scroll_->setFrameShape(QFrame::NoFrame);
    scroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    layout->addWidget(scroll_, 1);
    auto* foot = new QHBoxLayout();
    status_ = new QLabel(this);
    status_->setObjectName(QStringLiteral("hdStatus"));
    status_->setWordWrap(true);
    again_ = new QPushButton(tr("Try again"), this);
    connect(again_, &QPushButton::clicked, this, &HdPacksSection::fetchList);
    foot->addWidget(status_, 1);
    foot->addWidget(again_);
    layout->addLayout(foot);
    setVisible(false);
}

void HdPacksSection::load() {
    refresh();
    if (!address_.isEmpty()) fetchList();
}

void HdPacksSection::fetchList() {
    listFailed_ = false;
    again_->setVisible(false);
    say({});
    hooks_.fetch(address_.resolved(QUrl(QStringLiteral("hd-packs.json"))), [this](const std::optional<QByteArray>& json) {
        const auto list = json ? HdPackStore::parseList(*json, address_) : std::nullopt;
        listFailed_ = !list;
        if (list) offers_ = *list;
        refresh();
    });
}

void HdPacksSection::say(const QString& text) {
    status_->setText(text);
    status_->setVisible(!text.isEmpty());
}

void HdPacksSection::setBusy(bool busy) {
    rows_->setEnabled(!busy);
    again_->setEnabled(!busy);
}

void HdPacksSection::refresh() {
    const QList<parts::HdPack> installed = store_.installed();
    const QSet<QString> packages = hooks_.packages();
    struct Row {
        std::optional<parts::HdPack> have;
        std::optional<HdPackOffer> offer;
        QString name;
    };
    // By parent as people read it, then by pack.
    QMap<QString, QMap<QString, Row>> byParent;
    QHash<QString, QString> spelled;
    const auto rowOf = [&](const QString& parent, const QString& id) -> Row& {
        if (!spelled.contains(parent.toLower())) spelled.insert(parent.toLower(), parent);
        return byParent[parent.toLower()][id];
    };
    for (const parts::HdPack& p : installed) {
        Row& r = rowOf(p.parent, p.id);
        r.have = p;
        r.name = p.name;
    }
    for (const HdPackOffer& o : std::as_const(offers_)) {
        Row& r = rowOf(o.parent, o.id);
        r.offer = o;
        if (r.name.isEmpty()) r.name = o.name;
    }

    // Built anew each time: keep the place, and the keyboard's.
    const int at = scroll_->verticalScrollBar()->value();
    const QString focused = focusWidget() ? focusWidget()->objectName() : QString();
    rows_ = new QWidget(scroll_);
    auto* list = new QVBoxLayout(rows_);
    // Room for the scroll bar, so it never covers a button. As wide as the bar
    // itself says: a style can answer something else for one it doesn't see.
    list->setContentsMargins(0, 0, scroll_->verticalScrollBar()->sizeHint().width(), 0);
    int count = 0;
    for (auto parent = byParent.cbegin(); parent != byParent.cend(); ++parent) {
        const QString parentName = spelled.value(parent.key());
        const bool haveParent = packages.contains(parent.key());
        auto* heading = new QLabel(parentName, rows_);
        QFont bold = heading->font();
        bold.setBold(true);
        heading->setFont(bold);
        list->addWidget(heading);
        for (auto row = parent->cbegin(); row != parent->cend(); ++row) {
            const Row& r = row.value();
            const QString& id = row.key();
            ++count;
            auto* line = new QWidget(rows_);
            line->setObjectName(QStringLiteral("hdPack.") + id);
            auto* h = new QHBoxLayout(line);
            h->setContentsMargins(20, 0, 0, 0);
            auto* words = new QVBoxLayout();
            words->setSpacing(0);
            const bool usable = haveParent && r.have && HdPackStore::appCanUse(r.have->minDesktop);
            const bool update = r.have && r.offer
                                && parts::PartsLibrary::comparePackageVersions(r.offer->version, r.have->version) > 0;
            QString note;
            if (r.have) {
                auto* on = new QCheckBox(tr("Show %1").arg(r.name), line);
                on->setObjectName(QStringLiteral("hdOn.") + id);
                on->setToolTip(tr("Show these pictures on the map, in lists and in prints"));
                on->setChecked(usable && HdPackStore::isOn(id));
                on->setEnabled(usable);
                connect(on, &QCheckBox::toggled, this, [this, id](bool checked) {
                    HdPackStore::setOn(id, checked);
                    emit changed();
                });
                words->addWidget(on);
                note = tr("%n picture(s), version %1", nullptr, int(r.have->pictures.size())).arg(r.have->version);
                if (!haveParent) note = tr("Not used: you don't have the %1 parts any more.").arg(parentName);
                else if (!usable) note = tr("Not used: it needs a newer version of this app.");
                else if (r.offer && update) note = tr("Update %1 → %2").arg(r.have->version, r.offer->version);
            } else if (r.offer) {
                words->addWidget(new QLabel(r.name, line));
                note = tr("%n picture(s), %1", nullptr, r.offer->pictures).arg(QLocale().formattedDataSize(r.offer->size, 1));
                if (!haveParent) note += QLatin1Char('\n') + tr("Goes with the %1 parts, which you don't have yet.").arg(parentName);
            }
            const bool offerFits = r.offer && HdPackStore::appCanUse(r.offer->minDesktop);
            if (r.offer && !offerFits && (!r.have || update)) note += QLatin1Char('\n') + tr("It needs a newer version of this app.");
            auto* small = new QLabel(note, line);
            small->setObjectName(QStringLiteral("hdNote.") + id);
            small->setWordWrap(true);
            words->addWidget(small);
            h->addLayout(words, 1);
            const auto button = [&](const QString& text, const char* name, const QString& spoken) {
                auto* b = new QPushButton(text, line);
                b->setObjectName(QLatin1String(name) + QLatin1Char('.') + id);
                b->setAccessibleName(spoken);
                h->addWidget(b, 0, Qt::AlignVCenter);
                return b;
            };
            if (offerFits && (!r.have || update)) {
                const HdPackOffer offer = *r.offer;
                auto* get = button(!haveParent ? tr("Get both") : update ? tr("Update") : tr("Install"), "hdGet",
                                   update ? tr("Update %1").arg(r.name) : tr("Install %1").arg(r.name));
                if (!haveParent) get->setToolTip(tr("Get the %1 parts first, then these pictures").arg(parentName));
                connect(get, &QPushButton::clicked, this, [this, offer, haveParent] { getPack(offer, !haveParent); },
                        Qt::QueuedConnection);
            }
            if (r.have) {
                const parts::HdPack pack = *r.have;
                auto* details = button(tr("Details…"), "hdDetails", tr("Details of %1").arg(r.name));
                details->setToolTip(tr("Who made the pictures, and their licenses"));
                connect(details, &QPushButton::clicked, this, [this, pack] { showDetails(pack); });
                auto* gone = button(tr("Remove"), "hdRemove", tr("Remove %1").arg(r.name));
                connect(gone, &QPushButton::clicked, this, [this, pack] { removePack(pack); }, Qt::QueuedConnection);
            }
            list->addWidget(line);
        }
    }
    list->addStretch(1);
    scroll_->setWidget(rows_);
    rows_->show();
    scroll_->updateGeometry();
    const int wanted = std::min(rows_->sizeHint().height() + 4, 230);
    scroll_->setMinimumHeight(std::min(wanted, 150));
    scroll_->setVisible(count > 0);
    scroll_->verticalScrollBar()->setValue(at);
    if (!focused.isEmpty())
        if (auto* w = rows_->findChild<QWidget*>(focused)) w->setFocus();
    if (listFailed_) say(tr("Couldn't look for more HD pictures. Check your internet connection."));
    again_->setVisible(listFailed_);
    status_->setVisible(!status_->text().isEmpty());
    const bool show = count > 0 || listFailed_;
    if (show && isHidden()) window()->resize(window()->size().expandedTo(QSize(680, 640)));
    setVisible(show);
    // Wider rows than before: the window grows now, not a moment after they show.
    if (show && isVisible()) {
        layout()->activate();
        if (auto* outer = window()->layout()) outer->activate();
    }
}

void HdPacksSection::getPack(const HdPackOffer& offer, bool withParent) {
    say({});
    if (withParent) {
        const QString why = hooks_.getPackage(offer.parent);
        if (!why.isEmpty()) {
            refresh();
            say(why);
            return;
        }
    }
    QString error;
    const auto bytes = hooks_.download(offer.url, std::min(offer.size, kMaxPackBytes), offer.name, &error);
    const bool ok = bytes && store_.install(*bytes, offer, &error);
    refresh();
    if (ok) {
        say(tr("%1 is installed.").arg(offer.name));
        emit changed();
    } else {
        say(tr("%1 wasn't installed: %2").arg(offer.name, error));
    }
}

void HdPacksSection::removePack(const parts::HdPack& pack) {
    DeleteWording w;
    w.verb = tr("Remove");
    w.removes = tr("The parts show their usual pictures again.");
    w.keeps = tr("The parts themselves and your layouts stay as they are.");
    w.undo = address_.isEmpty() ? tr("This can’t be undone.") : tr("You can install it again here.");
    if (!ConfirmDialog::confirmDelete(this, pack.name, w)) return;
    const bool ok = store_.remove(pack.id);
    refresh();
    say(ok ? tr("%1 is removed.").arg(pack.name) : tr("Some files of %1 are in use and couldn't be removed.").arg(pack.name));
    emit changed();
}

void HdPacksSection::showDetails(const parts::HdPack& pack) {
    QDialog dialog(this);
    dialog.setWindowTitle(pack.name);
    dialog.resize(520, 420);
    auto* layout = new QVBoxLayout(&dialog);
    auto* text = new QTextBrowser(&dialog);
    text->setObjectName(QStringLiteral("hdCredits"));
    text->setOpenExternalLinks(true);
    text->setAccessibleName(tr("Who made the pictures"));
    // Each credit with the parts it is for.
    QMap<int, QStringList> partsOf;
    for (const parts::HdPicture& p : pack.pictures)
        for (const int c : p.credits) partsOf[c] << p.name;
    QString html = QStringLiteral("<p>%1</p><h3>%2</h3>")
                       .arg(tr("%n picture(s) for the %1 parts. Version %2.", nullptr, int(pack.pictures.size()))
                                .arg(pack.parent, pack.version)
                                .toHtmlEscaped(),
                            tr("Who made what the pictures were drawn from").toHtmlEscaped());
    for (auto it = partsOf.begin(); it != partsOf.end(); ++it) {
        const parts::HdCredit& c = pack.credits[it.key()];
        it->sort(Qt::CaseInsensitive);
        const QString author = c.author.toHtmlEscaped();
        html += QStringLiteral("<p><b>%1</b><br>%2")
                    .arg(c.source.isEmpty() ? author : QStringLiteral("<a href=\"%1\">%2</a>").arg(c.source.toHtmlEscaped(), author),
                         tr("License: %1").arg(c.license).toHtmlEscaped());
        if (!c.changes.isEmpty()) html += QStringLiteral("<br>") + tr("Changes: %1").arg(c.changes).toHtmlEscaped();
        html += QStringLiteral("<br>")
                + (it->size() == pack.pictures.size() && it->size() > 1
                       ? tr("For all the pictures")
                       : tr("For: %1").arg(it->join(QStringLiteral(", ")))).toHtmlEscaped()
                + QStringLiteral("</p>");
    }
    text->setHtml(html);
    layout->addWidget(text, 1);
    auto* close = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
    connect(close, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(close);
    dialog.exec();
}

}  // namespace bld::ui
