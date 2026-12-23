#include "VenueLibraryPanel.h"
#include "ConfirmDialog.h"
#include "FlowLayout.h"
#include "../edit/venue/VenueDesign.h"
#include "../edit/venue/VenueUnits.h"
#include "venue/VenueDesignerDialog.h"

#include "../saveload/VenueIO.h"

#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMessageBox>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QStandardPaths>
#include <QVBoxLayout>
#include <QWidget>

namespace bld::ui {

namespace {

constexpr const char* kSettingsKey = "venue/libraryPath";

QString defaultVenueLibraryPath() {
    const QString base = QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
    return base.isEmpty() ? QString() : base + QStringLiteral("/venues");
}

QString sanitize(QString n) {
    static const QRegularExpression bad(QStringLiteral(R"([<>:"/\\|?*\x00-\x1F])"));
    n.replace(bad, QStringLiteral("_"));
    while (n.startsWith(QLatin1Char('.')) || n.startsWith(QLatin1Char(' '))) n.remove(0, 1);
    while (n.endsWith(QLatin1Char('.'))  || n.endsWith(QLatin1Char(' ')))  n.chop(1);
    if (n.isEmpty()) n = QStringLiteral("Venue");
    return n;
}

QString detailText(const bld::core::Venue& v) {
    const auto sides = [&v](bld::core::EdgeKind kind) {
        return static_cast<int>(std::count_if(v.edges.begin(), v.edges.end(), [kind](const auto& e) { return e.kind == kind; }));
    };
    // In the Venue Designer's words, and in the length unit chosen in Settings.
    const auto count = [](const QString& what, const QString& value) { return QStringLiteral("%1: %2").arg(what, value); };
    return (v.name.isEmpty() ? QObject::tr("(unnamed)") : v.name) + QLatin1Char('\n')
         + QStringList{
               count(VenueDesignerDialog::tr("Wall"), QString::number(sides(bld::core::EdgeKind::Wall))),
               count(VenueDesignerDialog::tr("Door"), QString::number(sides(bld::core::EdgeKind::Door))),
               count(VenueDesignerDialog::tr("Obstacles"), QString::number(v.obstacles.size())),
               count(VenueDesignerDialog::tr("Minimum walkway"),
                     bld::edit::venue::formatLength(v.minWalkwayStuds, bld::edit::venue::accountLengthUnit())),
           }.join(QStringLiteral(" · "));
}

}  // namespace

VenueLibraryPanel::VenueLibraryPanel(QWidget* parent)
    : QDockWidget(tr("Venue library"), parent) {
    auto* host = new QWidget(this);
    auto* col  = new QVBoxLayout(host);
    col->setContentsMargins(4, 4, 4, 4);
    col->setSpacing(4);

    // Header row: path label + Folder… button
    auto* headerRow = new QHBoxLayout();
    pathLabel_ = new QLabel(host);
    pathLabel_->setWordWrap(true);
    pathLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    auto* folderBtn = new QPushButton(tr("Folder…"), host);
    folderBtn->setToolTip(tr("Choose the folder to scan for venue .bld-venue files"));
    auto* refreshBtn = new QPushButton(tr("Refresh"), host);
    headerRow->addWidget(pathLabel_, 1);
    headerRow->addWidget(folderBtn);
    headerRow->addWidget(refreshBtn);
    col->addLayout(headerRow);

    // Venue list
    list_ = new QListWidget(host);
    list_->setSelectionMode(QAbstractItemView::SingleSelection);
    col->addWidget(list_, 1);

    // Detail area (name, stats)
    detailLabel_ = new QLabel(host);
    detailLabel_->setWordWrap(true);
    detailLabel_->setAlignment(Qt::AlignTop | Qt::AlignLeft);
    detailLabel_->setMinimumHeight(50);
    detailLabel_->setStyleSheet(QStringLiteral("QLabel { color: palette(mid); }"));
    col->addWidget(detailLabel_);

    // Action buttons
    auto* btnRow = new FlowLayout();
    loadBtn_   = new QPushButton(tr("Use in This Layout"), host);
    startBtn_  = new QPushButton(tr("Start Layout"), host);
    startBtn_->setObjectName(QStringLiteral("venueStartLayout"));
    startBtn_->setToolTip(tr("Start a new layout in this venue"));
    newBtn_ = new QPushButton(tr("New Venue…"), host);
    newBtn_->setObjectName(QStringLiteral("venueNew"));
    newBtn_->setToolTip(tr("Design a new venue"));
    designBtn_ = new QPushButton(tr("Design…"), host);
    designBtn_->setObjectName(QStringLiteral("venueDesign"));
    designBtn_->setToolTip(tr("Open this venue in the designer"));
    saveBtn_   = new QPushButton(tr("Save This Layout’s Venue…"), host);
    deleteBtn_ = new QPushButton(tr("Delete"), host);
    renameBtn_ = new QPushButton(tr("Rename…"), host);
    btnRow->addWidget(loadBtn_);
    btnRow->addWidget(startBtn_);
    btnRow->addWidget(saveBtn_);
    btnRow->addWidget(renameBtn_);
    btnRow->addWidget(deleteBtn_);
    col->addLayout(btnRow);
    btnRow->addWidget(newBtn_);
    btnRow->addWidget(designBtn_);
    // The other way from the Server window's Venues: this venue onto a server.
    sendBtn_ = new QPushButton(tr("Save to Server…"), host);
    sendBtn_->setObjectName(QStringLiteral("venueSaveToServer"));
    sendBtn_->setToolTip(tr("Put a copy of this venue on your server, yours or a club's"));
    sendBtn_->setVisible(false);
    btnRow->addWidget(sendBtn_);

    setWidget(host);

    QSettings s;
    const QString stored = s.value(QString::fromLatin1(kSettingsKey)).toString();
    path_ = stored.isEmpty() ? defaultVenueLibraryPath() : stored;
    refresh();

    connect(folderBtn,  &QPushButton::clicked, this, &VenueLibraryPanel::onChooseFolder);
    connect(refreshBtn, &QPushButton::clicked, this, &VenueLibraryPanel::refresh);
    connect(loadBtn_,   &QPushButton::clicked, this, &VenueLibraryPanel::onLoad);
    connect(startBtn_,  &QPushButton::clicked, this, &VenueLibraryPanel::onStartLayout);
    connect(newBtn_, &QPushButton::clicked, this, &VenueLibraryPanel::onNewVenue);
    connect(designBtn_, &QPushButton::clicked, this, &VenueLibraryPanel::onDesign);
    connect(saveBtn_,   &QPushButton::clicked, this, [this]{ emit venueSaveRequested(); });
    connect(deleteBtn_, &QPushButton::clicked, this, &VenueLibraryPanel::onDelete);
    connect(renameBtn_, &QPushButton::clicked, this, &VenueLibraryPanel::onRename);
    connect(sendBtn_, &QPushButton::clicked, this, [this] {
        if (!sendToServer_) return;
        const QString p = selectedPath();
        if (auto v = readSelected(tr("Save to Server"))) {
            if (v->name.trimmed().isEmpty()) v->name = QFileInfo(p).completeBaseName();
            sendToServer_(*v);
        }
    });
    connect(list_, &QListWidget::itemSelectionChanged, this, &VenueLibraryPanel::onSelectionChanged);
    connect(list_, &QListWidget::itemActivated, this, [this](QListWidgetItem*){ onLoad(); });
}

QString VenueLibraryPanel::libraryPath() const { return path_; }

void VenueLibraryPanel::setLibraryPath(const QString& dir) {
    path_ = dir;
    QSettings().setValue(QString::fromLatin1(kSettingsKey), path_);
    refresh();
}

void VenueLibraryPanel::refresh() {
    const QString sel = selectedPath();
    list_->clear();
    detailLabel_->clear();

    if (path_.isEmpty() || !QDir(path_).exists()) {
        pathLabel_->setText(tr("No folder set. Click \"Folder…\" to choose one."));
        updateButtons();
        return;
    }

    QDir().mkpath(path_);
    pathLabel_->setText(path_);

    QDir d(path_);
    const QStringList files = d.entryList({ QStringLiteral("*.bld-venue") },
                                            QDir::Files, QDir::Name | QDir::IgnoreCase);
    for (const QString& f : files) {
        const QString absPath = d.absoluteFilePath(f);
        auto* item = new QListWidgetItem(QFileInfo(f).completeBaseName());
        item->setData(Qt::UserRole, absPath);
        item->setToolTip(absPath);
        list_->addItem(item);
        if (absPath == sel)
            list_->setCurrentItem(item);
    }

    if (files.isEmpty()) {
        auto* e = new QListWidgetItem(tr("(no saved venues)"));
        e->setFlags(Qt::NoItemFlags);
        list_->addItem(e);
    }

    updateButtons();
}

void VenueLibraryPanel::saveVenue(const std::optional<core::Venue>& venue) {
    if (!venue) {
        QMessageBox::information(this, tr("Save venue"),
            tr("This layout has no venue yet. Draw one first (Map ▸ Venue)."));
        return;
    }

    QDir().mkpath(path_);

    const QString defName = venue->name.isEmpty() ? tr("Venue") : venue->name;
    bool ok = false;
    const QString raw = QInputDialog::getText(this, tr("Save venue to the Venue library"),
        tr("Name for this venue:"), QLineEdit::Normal, defName, &ok);
    if (!ok || raw.trimmed().isEmpty()) return;

    const QString filename = sanitize(raw.trimmed()) + QStringLiteral(".bld-venue");
    const QString target   = QDir(path_).filePath(filename);

    if (QFile::exists(target)) {
        const auto btn = QMessageBox::question(this, tr("Save venue"),
            tr("%1 already exists. Overwrite?").arg(QFileInfo(target).completeBaseName()));
        if (btn != QMessageBox::Yes) return;
    }

    // Under the name typed, in the file too: it is what a layout made from it shows.
    core::Venue named = *venue;
    named.name = raw.trimmed();
    QString err;
    if (!saveload::writeVenueFile(target, named, &err)) {
        QMessageBox::warning(this, tr("Save venue"),
            tr("Could not write file: %1").arg(err));
        return;
    }

    refresh();

    // Re-select the just-saved item.
    for (int i = 0; i < list_->count(); ++i) {
        if (list_->item(i)->data(Qt::UserRole).toString() == target) {
            list_->setCurrentRow(i);
            break;
        }
    }
}

QString VenueLibraryPanel::addVenueFile(const QString& name, const QByteArray& bytes) {
    QDir().mkpath(path_);
    QString base = sanitize(name.trimmed());
    if (base.isEmpty()) base = tr("Venue");
    QString target = QDir(path_).filePath(base + QStringLiteral(".bld-venue"));
    for (int n = 2; QFile::exists(target); ++n)
        target = QDir(path_).filePath(QStringLiteral("%1 (%2).bld-venue").arg(base).arg(n));
    QFile f(target);
    if (!f.open(QIODevice::WriteOnly) || f.write(bytes) != bytes.size()) return {};
    f.close();
    refresh();
    return target;
}

void VenueLibraryPanel::onChooseFolder() {
    const QString dir = QFileDialog::getExistingDirectory(
        this, tr("Venue library folder"), path_,
        QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
    if (!dir.isEmpty()) setLibraryPath(dir);
}

std::optional<core::Venue> VenueLibraryPanel::readSelected(const QString& title) {
    const QString p = selectedPath();
    if (p.isEmpty()) return std::nullopt;
    QString err;
    auto v = saveload::readVenueFile(p, &err);
    if (!v) {
        QMessageBox::warning(this, title,
            tr("Could not read %1: %2").arg(QFileInfo(p).fileName(), err));
    }
    return v;
}

void VenueLibraryPanel::onLoad() {
    if (auto v = readSelected(tr("Load venue"))) emit venueLoadRequested(*v);
}

void VenueLibraryPanel::onNewVenue() {
    design(edit::venue::emptyVenue(tr("New venue")), QString());
}

void VenueLibraryPanel::onDesign() {
    const QString p = selectedPath();
    if (auto v = readSelected(tr("Design venue"))) design(*v, p);
}

void VenueLibraryPanel::design(core::Venue venue, QString path) {
    VenueDesignerDialog dlg(
        std::move(venue), tr("Venue in the Venue library folder %1").arg(path_), tr("Save Venue"),
        [this, &path](const core::Venue& v) {
            QDir().mkpath(path_);
            if (path.isEmpty()) {
                // A new venue: a new file named after it, never over another.
                QString base = sanitize(v.name.trimmed());
                path = QDir(path_).filePath(base + QStringLiteral(".bld-venue"));
                for (int n = 2; QFile::exists(path); ++n)
                    path = QDir(path_).filePath(QStringLiteral("%1 (%2).bld-venue").arg(base).arg(n));
            }
            QString err;
            if (!saveload::writeVenueFile(path, v, &err)) return tr("Could not save %1: %2").arg(path, err);
            refresh();
            return QString();
        },
        this);
    if (sendToServer_) dlg.setSendToServer(sendToServer_);
    dlg.exec();
}

void VenueLibraryPanel::onStartLayout() {
    if (auto v = readSelected(tr("Start layout"))) emit newLayoutRequested(*v);
}

void VenueLibraryPanel::onDelete() {
    const QString p = selectedPath();
    if (p.isEmpty()) return;
    const QString name = QFileInfo(p).completeBaseName();
    if (!ConfirmDialog::confirmDelete(this, name, ConfirmDialog::venueWording())) return;
    if (!QFile::remove(p)) {
        QMessageBox::warning(this, tr("Delete venue"),
            tr("Could not delete %1.").arg(name));
        return;
    }
    refresh();
}

void VenueLibraryPanel::onRename() {
    const QString p = selectedPath();
    if (p.isEmpty()) return;
    const QString oldName = QFileInfo(p).completeBaseName();
    bool ok = false;
    const QString raw = QInputDialog::getText(this, tr("Rename venue"),
        tr("New name:"), QLineEdit::Normal, oldName, &ok);
    if (!ok || raw.trimmed().isEmpty() || sanitize(raw.trimmed()) == oldName) return;
    const QString newPath = QDir(QFileInfo(p).dir()).filePath(
        sanitize(raw.trimmed()) + QStringLiteral(".bld-venue"));
    if (QFile::exists(newPath)) {
        QMessageBox::warning(this, tr("Rename venue"),
            tr("\"%1\" already exists.").arg(sanitize(raw.trimmed())));
        return;
    }
    if (!QFile::rename(p, newPath)) {
        QMessageBox::warning(this, tr("Rename venue"), tr("Could not rename the file."));
        return;
    }
    // The venue in it goes by its new name too: a layout made from it shows that.
    QString err;
    if (!saveload::renameVenueFile(newPath, raw.trimmed(), &err))
        QMessageBox::warning(this, tr("Rename venue"), tr("Could not write file: %1").arg(err));
    refresh();
    for (int i = 0; i < list_->count(); ++i) {
        if (list_->item(i)->data(Qt::UserRole).toString() == newPath) {
            list_->setCurrentRow(i);
            break;
        }
    }
}

void VenueLibraryPanel::onSelectionChanged() {
    const QString p = selectedPath();
    if (p.isEmpty()) {
        detailLabel_->clear();
    } else {
        QString err;
        const auto v = saveload::readVenueFile(p, &err);
        detailLabel_->setText(v ? detailText(*v) : tr("(could not read file)"));
    }
    updateButtons();
}

void VenueLibraryPanel::updateButtons() {
    const bool has = !selectedPath().isEmpty();
    loadBtn_->setEnabled(has);
    startBtn_->setEnabled(has);
    designBtn_->setEnabled(has);
    deleteBtn_->setEnabled(has);
    renameBtn_->setEnabled(has);
    sendBtn_->setEnabled(has);
}

void VenueLibraryPanel::setSendToServer(std::function<void(const core::Venue&)> send) {
    sendToServer_ = std::move(send);
    sendBtn_->setVisible(static_cast<bool>(sendToServer_));
}

QString VenueLibraryPanel::selectedPath() const {
    const auto* item = list_->currentItem();
    if (!item) return {};
    return item->data(Qt::UserRole).toString();
}

}  // namespace bld::ui
