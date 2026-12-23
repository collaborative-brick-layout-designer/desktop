#include "ModulesPanel.h"
#include "FlowLayout.h"
#include "ModuleSetupText.h"
#include "PlacesText.h"
#include "help/HelpButton.h"
#include "tours/Tours.h"
#include "../core/PathPlace.h"
#include "../edit/ModuleSheets.h"

#include "../core/Map.h"
#include "../core/Module.h"
#include "../core/Sidecar.h"

#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDoubleSpinBox>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QListWidget>
#include <QListWidgetItem>
#include <QMenu>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>
#include <QWidget>

namespace bld::ui {

namespace {
// A row's module (none: the line saying there are no modules).
constexpr int kModuleId = Qt::UserRole + 10;
QString idOf(const QListWidgetItem* item) { return item->data(kModuleId).toString(); }
}  // namespace

ModulesPanel::ModulesPanel(QWidget* parent)
    : QDockWidget(tr("Modules"), parent) {
    auto* host = new QWidget(this);
    auto* col = new QVBoxLayout(host);
    col->setContentsMargins(2, 2, 2, 2);
    col->setSpacing(2);

    auto* row = new FlowLayout(2);
    auto* createBtn = new QPushButton(tr("Make a module"), host);
    createBtn->setObjectName(QStringLiteral("modulesMake"));
    createBtn->setToolTip(tr("Make the picked parts one module in this layout"));
    tours::tag(createBtn, QStringLiteral("module.make"));
    auto* importBtn = new QPushButton(tr("Import…"), host);
    importBtn->setToolTip(tr("Import a .bbm file as a module"));
    auto* saveLibBtn = new QPushButton(tr("Save to Module library…"), host);
    saveLibBtn->setObjectName(QStringLiteral("modulesSaveToLibrary"));
    saveLibBtn->setToolTip(tr("Save a copy of the selected module to your Module library or a club's, to use in other layouts"));
    saveLibBtn->setEnabled(false);
    auto* deleteBtn = new QPushButton(tr("Delete"), host);
    deleteBtn->setToolTip(tr("Delete the selected module"));
    deleteBtn->setEnabled(false);
    row->addWidget(createBtn);
    row->addWidget(importBtn);
    row->addWidget(saveLibBtn);
    row->addWidget(deleteBtn);
    more_ = new QToolButton(host);
    more_->setText(QStringLiteral("⋯"));
    more_->setToolTip(tr("More for the selected module"));
    more_->setAccessibleName(tr("More"));
    more_->setEnabled(false);
    tours::tag(more_, QStringLiteral("modules.more"));
    row->addWidget(more_);
    col->addLayout(row);

    list_ = new QListWidget(host);
    list_->setContextMenuPolicy(Qt::CustomContextMenu);
    col->addWidget(list_);

    // For the layout's coordinator: what all the modules need together.
    auto* summary = new QWidget(host);
    summary->setObjectName(QStringLiteral("moduleSetupSummary"));
    auto* summaryCol = new QVBoxLayout(summary);
    summaryCol->setContentsMargins(4, 2, 4, 2);
    summaryCol->setSpacing(1);
    auto* summaryHead = new QHBoxLayout();
    auto* summaryTitle = new QLabel(tr("Tables and power"), summary);
    QFont bold = summaryTitle->font();
    bold.setBold(true);
    summaryTitle->setFont(bold);
    summaryHead->addWidget(summaryTitle, 1);
    summaryHead->addWidget(new help::HelpButton(QStringLiteral("module.setupSummary"), summary));
    summaryCol->addLayout(summaryHead);
    summaryPower_ = new QLabel(summary);
    summaryPower_->setWordWrap(true);
    summaryPower_->setObjectName(QStringLiteral("moduleSetupPower"));
    summaryCol->addWidget(summaryPower_);
    summaryTables_ = new QLabel(summary);
    summaryTables_->setWordWrap(true);
    summaryTables_->setObjectName(QStringLiteral("moduleSetupTables"));
    summaryCol->addWidget(summaryTables_);
    tours::tag(summary, QStringLiteral("module.setupSummary"));
    col->addWidget(summary);

    setWidget(host);

    connect(createBtn, &QPushButton::clicked, this, &ModulesPanel::createModuleRequested);
    connect(importBtn, &QPushButton::clicked, this, &ModulesPanel::importBbmRequested);
    connect(deleteBtn, &QPushButton::clicked, this, [this]{
        auto* sel = list_->currentItem();
        if (!sel) return;
        const QString id = idOf(sel);
        if (!id.isEmpty()) emit moduleDeleteRequested(id);
    });
    connect(saveLibBtn, &QPushButton::clicked, this, [this]{
        auto* sel = list_->currentItem();
        if (!sel) return;
        const QString id = idOf(sel);
        if (!id.isEmpty()) emit libraryActionRequested(id, QStringLiteral("save"));
    });
    // Delete + Save-to-library buttons enable only when a valid module row
    // is selected.
    connect(list_, &QListWidget::currentItemChanged, this, [this, deleteBtn, saveLibBtn](QListWidgetItem* cur, QListWidgetItem*){
        const bool valid = cur && !idOf(cur).isEmpty();
        deleteBtn->setEnabled(valid);
        saveLibBtn->setEnabled(valid);
        more_->setEnabled(valid);
    });
    connect(more_, &QToolButton::clicked, this, [this] {
        auto* sel = list_->currentItem();
        if (!sel || idOf(sel).isEmpty()) return;
        showMenu(idOf(sel), more_->mapToGlobal(QPoint(0, more_->height())));
    });
    // itemClicked (not currentItemChanged) fires on EVERY click, including
    // repeat clicks on the already-current row. MainWindow treats this as
    // a toggle: first click selects the module's members, second click
    // deselects. The row still looks "current" in the list — toggling
    // doesn't change the list's current-item state, only the map's
    // scene selection.
    connect(list_, &QListWidget::itemClicked, this, [this](QListWidgetItem* item){
        if (!item) return;
        const QString id = idOf(item);
        if (!id.isEmpty()) emit selectMembersRequested(id);
    });

    connect(list_, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        auto* item = list_->itemAt(pos);
        if (!item) return;
        const QString id = idOf(item);
        if (id.isEmpty()) return;
        showMenu(id, list_->mapToGlobal(pos));
    });
}

void ModulesPanel::showMenu(const QString& id, const QPoint& globalPos) {
    QMenu menu(this);
    fillMenu(menu, id);
    menu.exec(globalPos);
}

void ModulesPanel::fillMenu(QMenu& menu, const QString& id) {

    const core::Module* mod = nullptr;
    if (map_)
        for (const auto& m : map_->sidecar.modules)
            if (m.id == id) mod = &m;
    const bool pinned = mod && mod->pinned;

    auto* selAct = menu.addAction(tr("Select Its Parts"));
    connect(selAct, &QAction::triggered, [this, id]{ emit selectMembersRequested(id); });
    auto* editAct = menu.addAction(editingId_ == id ? tr("Done editing") : tr("Edit module"));
    editAct->setObjectName(QStringLiteral("moduleEdit"));
    connect(editAct, &QAction::triggered, [this, id]{ emit editRequested(editingId_ == id ? QString() : id); });
    auto* pinAct = menu.addAction(pinned ? tr("Unpin") : tr("Pin in place"));
    pinAct->setObjectName(QStringLiteral("modulePin"));
    connect(pinAct, &QAction::triggered, [this, id, pinned]{ emit pinRequested(id, !pinned); });

    menu.addSeparator();
    auto* moveAct = menu.addAction(tr("Move…"));
    moveAct->setEnabled(!pinned);
    if (pinned) moveAct->setToolTip(tr("Pinned in place: unpin it to move it"));
    connect(moveAct, &QAction::triggered, [this, id]{
        QDialog dlg(this);
        dlg.setWindowTitle(tr("Move module"));
        auto* form = new QFormLayout(&dlg);
        auto* dx = new QDoubleSpinBox(&dlg);
        dx->setRange(-10000, 10000); dx->setDecimals(2);
        auto* dy = new QDoubleSpinBox(&dlg);
        dy->setRange(-10000, 10000); dy->setDecimals(2);
        form->addRow(tr("ΔX (studs):"), dx);
        form->addRow(tr("ΔY (studs):"), dy);
        auto* bb = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
        form->addRow(bb);
        connect(bb, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
        connect(bb, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
        if (dlg.exec() == QDialog::Accepted)
            emit moveRequested(id, dx->value(), dy->value());
    });
    auto* rotMenu = menu.addMenu(tr("Turn"));
    rotMenu->setEnabled(!pinned);
    for (double deg : { -90.0, -45.0, 45.0, 90.0, 180.0 }) {
        auto* a = rotMenu->addAction(tr("%1°").arg(deg > 0 ? QStringLiteral("+") + QString::number(deg)
                                                           : QString::number(deg)));
        connect(a, &QAction::triggered, [this, id, deg]{ emit rotateRequested(id, deg); });
    }

    menu.addSeparator();
    auto* renameAct = menu.addAction(tr("Rename…"));
    connect(renameAct, &QAction::triggered, [this, id]{ emit renameRequested(id); });
    auto* showName = menu.addAction(tr("Show name"));
    showName->setCheckable(true);
    showName->setChecked(!mod || mod->showName);
    connect(showName, &QAction::toggled, [this, id](bool on){ emit showNameRequested(id, on); });
    auto* look = menu.addAction(tr("Colors…"));
    connect(look, &QAction::triggered, [this, id]{ emit lookRequested(id); });
    auto* setup = menu.addAction(tr("Table and power…"));
    setup->setObjectName(QStringLiteral("moduleSetup"));
    connect(setup, &QAction::triggered, [this, id]{ emit setupRequested(id); });
    auto* places = menu.addAction(tr("Places…"));
    places->setObjectName(QStringLiteral("modulePlaces"));
    connect(places, &QAction::triggered, [this, id]{ emit placesRequested(id); });
    auto* cloneAct = menu.addAction(tr("Duplicate"));
    connect(cloneAct, &QAction::triggered, [this, id]{ emit cloneRequested(id); });

    menu.addSeparator();
    if (mod && libraryInfo_) {
        for (const auto& e : libraryInfo_(*mod).entries) {
            auto* a = menu.addAction(e.label);
            a->setObjectName(QStringLiteral("moduleLibrary_") + e.action);
            a->setEnabled(e.enabled);
            a->setToolTip(e.tip);
            const QString action = e.action;
            connect(a, &QAction::triggered, [this, id, action] { emit libraryActionRequested(id, action); });
        }
    }

    menu.addSeparator();
    auto* flatAct = menu.addAction(tr("Ungroup (keep the parts)"));
    connect(flatAct, &QAction::triggered, [this, id]{ emit flattenRequested(id); });

    menu.addSeparator();
    auto* del = menu.addAction(tr("Delete module"));
    connect(del, &QAction::triggered, [this, id]{ emit moduleDeleteRequested(id); });
}

QString ModulesPanel::summaryText() const {
    return summaryPower_->text() + QLatin1Char('\n') + summaryTables_->text();
}

void ModulesPanel::setMap(const core::Map* map) {
    map_ = map;
    // Filled again after every change: the module picked stays picked.
    const QString picked = list_->currentItem() ? idOf(list_->currentItem()) : QString();
    list_->clear();
    const std::vector<core::Module> none;
    const auto& modules = map ? map->sidecar.modules : none;
    const auto unit = ModuleSetupText::heightUnit(map);
    const core::SetupSummary sum = core::setupSummary(modules);
    summaryPower_->setText(ModuleSetupText::summaryPower(sum));
    const QStringList tables = ModuleSetupText::summaryTables(sum, unit);
    summaryTables_->setText(tables.isEmpty() ? tr("Tables: not set for any module") : tables.join(QLatin1Char('\n')));
    summaryPower_->parentWidget()->setVisible(!modules.empty());
    if (!map) return;
    for (const auto& m : map->sidecar.modules) {
        QString suffix;
        // Its Module library copy ("in the Module library v3 · v5 is newer"), else the file it came from.
        const QString note = libraryInfo_ ? libraryInfo_(m).note : QString();
        if (!note.isEmpty()) suffix = QStringLiteral(" — %1").arg(note);
        else if (!m.sourceFile.isEmpty()) suffix = QStringLiteral(" — %1").arg(core::paths::fileNameOf(m.sourceFile));
        // Some or all of its parts on hidden sheets: says so.
        const QString hidden = edit::hiddenSheetsNote(edit::moduleSheetsUsed(*map, m.memberIds));
        auto* item = new QListWidgetItem(
            QStringLiteral("%1 (%2%3)%4%5")
                .arg(m.name.isEmpty() ? tr("[unnamed]") : m.name)
                .arg(QCoreApplication::translate("bld::ui::VersionHistoryDialog", "%n part(s)", nullptr,
                                                 static_cast<int>(m.memberIds.size())))
                .arg(suffix)
                .arg(m.pinned ? QStringLiteral(" 📌") : QString())
                .arg(hidden.isEmpty() ? QString() : QStringLiteral(" — %1").arg(hidden)));
        // Its table and power, on a line of its own.
        const QString setupLine = ModuleSetupText::setupLine(core::setupOf(m), unit);
        if (!setupLine.isEmpty()) item->setText(item->text() + QLatin1Char('\n') + setupLine);
        // Its places: "2 industries, 1 yard".
        const QString placesLine = PlacesText::places(m.places);
        if (!placesLine.isEmpty()) item->setText(item->text() + QLatin1Char('\n') + placesLine);
        item->setData(Qt::UserRole + 9, placesLine);
        item->setData(Qt::UserRole + 7, hidden);
        item->setData(Qt::UserRole + 8, setupLine);
        item->setData(kModuleId, m.id);
        // A long name is cut off in a narrow panel.
        item->setToolTip(item->text());
        if (!m.outlineColor.isEmpty() || !m.nameColor.isEmpty()) {
            QPixmap dot(12, 12);
            dot.fill(Qt::transparent);
            QPainter p(&dot);
            p.setRenderHint(QPainter::Antialiasing);
            p.setPen(QColor(0, 0, 0, 80));
            p.setBrush(QColor(m.outlineColor.isEmpty() ? m.nameColor : m.outlineColor));
            p.drawEllipse(QRectF(1, 1, 10, 10));
            p.end();
            item->setIcon(QIcon(dot));
        }
        list_->addItem(item);
        if (m.id == picked) list_->setCurrentItem(item);
    }
    if (list_->count() == 0) {
        auto* empty = new QListWidgetItem(tr("(no modules)"));
        empty->setFlags(Qt::NoItemFlags);
        list_->addItem(empty);
    }
}

}
