#include "PrintPaperworkDialog.h"

#include "SavePath.h"
#include "help/HelpButton.h"

#include <QButtonGroup>
#include <QCheckBox>
#include <QComboBox>
#include <QDesktopServices>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPrintDialog>
#include <QPrinter>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>
#include <QVBoxLayout>

namespace bld::ui {

namespace {

QLabel* note(const QString& text, QWidget* parent, const QString& name = {}) {
    auto* l = new QLabel(text, parent);
    l->setWordWrap(true);
    l->setTextFormat(Qt::PlainText);
    if (!name.isEmpty()) l->setObjectName(name);
    return l;
}

constexpr Paperwork::Kind kKinds[] = { Paperwork::Kind::CarCards, Paperwork::Kind::Waybills, Paperwork::Kind::SwitchLists };

}  // namespace

PrintPaperworkDialog::PrintPaperworkDialog(const Paperwork::Source& source, Paperwork::MapPainter map, bool feetInches, QWidget* parent)
    : QDialog(parent), source_(source), map_(std::move(map)) {
    setObjectName(QStringLiteral("opsPrintDialog"));
    setWindowTitle(tr("Print the paperwork"));
    auto* v = new QVBoxLayout(this);
    v->addWidget(help::headingWithHelp(tr("Print the paperwork"), QStringLiteral("ops.print"), this));

    kinds_ = new QButtonGroup(this);
    struct Spec {
        const char* name;
        const char* help;
        const char* go;
        QString title, why, fix;
    };
    const Spec specs[] = {
        { "opsPrintCards", "ops.carCard", "opsPrintNoCards", tr("Car cards"), tr("There are no cars on this layout yet."), tr("Open Trains") },
        { "opsPrintWaybills", "ops.waybillCard", "opsPrintNoWaybills", tr("Waybills"), tr("No waybills yet."), tr("Open Waybills") },
        { "opsPrintLists", "ops.switchList", "opsPrintNoJobs", tr("Switch lists"), tr("No jobs yet."), tr("Open Jobs") },
    };
    for (int i = 0; i < 3; ++i) {
        const Spec& sp = specs[i];
        auto* box = new QFrame(this);
        box->setFrameShape(QFrame::StyledPanel);
        auto* col = new QVBoxLayout(box);
        col->setContentsMargins(8, 6, 8, 6);
        auto* r = new QRadioButton(sp.title, box);
        r->setObjectName(QLatin1String(sp.name));
        QFont f = r->font();
        f.setBold(true);
        r->setFont(f);
        kinds_->addButton(r, i);
        col->addWidget(help::withHelp(r, QLatin1String(sp.help), box));
        auto* what = note(QString(), box, QLatin1String(sp.name) + QStringLiteral("What"));
        what->setContentsMargins(24, 0, 0, 0);
        col->addWidget(what);
        auto* why = new QWidget(box);
        why->setObjectName(QLatin1String(sp.go));
        auto* row = new QHBoxLayout(why);
        row->setContentsMargins(24, 0, 0, 0);
        row->addWidget(note(sp.why, why, QLatin1String(sp.go) + QStringLiteral("Why")), 1);
        auto* go = new QPushButton(sp.fix, why);
        go->setObjectName(QLatin1String(sp.go) + QStringLiteral("Go"));
        row->addWidget(go);
        connect(go, &QPushButton::clicked, this, [this, i] {
            reject();
            if (i == 0) emit openTrainsRequested();
            else if (i == 1) emit openWaybillsRequested();
            else emit openJobsRequested();
        });
        col->addWidget(why);
        choices_[i] = { r, what, why };
        v->addWidget(box);
    }
    connect(kinds_, &QButtonGroup::idClicked, this, [this] { refresh(); });

    auto* paperRow = new QHBoxLayout;
    paperRow->addWidget(note(tr("Paper"), this));
    paper_ = new QComboBox(this);
    paper_->setObjectName(QStringLiteral("opsPrintPaper"));
    paper_->setAccessibleName(tr("Paper"));
    paper_->addItem(tr("Letter (8.5 × 11 in)"), QStringLiteral("letter"));
    paper_->addItem(tr("A4 (210 × 297 mm)"), QStringLiteral("a4"));
    paper_->setCurrentIndex(feetInches ? 0 : 1);
    connect(paper_, &QComboBox::currentIndexChanged, this, [this] { refresh(); });
    paperRow->addStretch(1);
    paperRow->addWidget(paper_);
    v->addLayout(paperRow);
    paperWhy_ = note(QStringLiteral("%1 %2").arg(feetInches ? tr("Letter, because your units are feet and inches.") : tr("A4, because your units aren’t feet and inches."),
                                                tr("Change it here for this print.")),
                     this, QStringLiteral("opsPrintPaperWhy"));
    v->addWidget(paperWhy_);
    openAfter_ = new QCheckBox(tr("Open the PDF after saving it"), this);
    openAfter_->setObjectName(QStringLiteral("opsPrintOpenAfter"));
    openAfter_->setChecked(true);
    v->addWidget(openAfter_);
    error_ = note(QString(), this, QStringLiteral("opsPrintError"));
    error_->setStyleSheet(QStringLiteral("color: #b00020;"));
    error_->hide();
    v->addWidget(error_);

    auto* buttons = new QDialogButtonBox(this);
    auto* cancel = buttons->addButton(QDialogButtonBox::Cancel);
    cancel->setObjectName(QStringLiteral("opsPrintCancel"));
    print_ = buttons->addButton(tr("Print…"), QDialogButtonBox::ActionRole);
    print_->setObjectName(QStringLiteral("opsPrintPrint"));
    save_ = buttons->addButton(tr("Save as PDF…"), QDialogButtonBox::ActionRole);
    save_->setObjectName(QStringLiteral("opsPrintSave"));
    save_->setDefault(true);
    // (The buttons do their work and close the dialog once it is done.)
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    connect(save_, &QPushButton::clicked, this, [this] {
        if (savePdf()) accept();
    });
    connect(print_, &QPushButton::clicked, this, [this] {
        if (printPages()) accept();
    });
    v->addWidget(buttons);

    askPath_ = [this](const QString& suggested) {
        return QFileDialog::getSaveFileName(this, tr("Save the paperwork as a PDF"), suggested, tr("PDF (*.pdf)"));
    };
    open_ = [](const QString& path) { QDesktopServices::openUrl(QUrl::fromLocalFile(path)); };
    askPrinter_ = [this](QPrinter& printer) {
        QPrintDialog dlg(&printer, this);
        dlg.setWindowTitle(tr("Print the paperwork"));
        return dlg.exec() == QDialog::Accepted;
    };
    // The first there is something to print for: switch lists, car cards, waybills.
    for (const auto k : { Paperwork::Kind::SwitchLists, Paperwork::Kind::CarCards, Paperwork::Kind::Waybills })
        if (canPrint(k)) {
            choices_[static_cast<int>(k)].radio->setChecked(true);
            break;
        }
    refresh();
}

void PrintPaperworkDialog::setSource(const Paperwork::Source& source) {
    source_ = source;
    refresh();
}

bool PrintPaperworkDialog::canPrint(Paperwork::Kind kind) const { return Paperwork::count(kind, source_) > 0; }

void PrintPaperworkDialog::refresh() {
    const QString p = paper();
    const auto pages = [](int n) { return n == 1 ? tr("1 page") : tr("%1 pages").arg(n); };
    for (const auto k : kKinds) {
        Choice& c = choices_[static_cast<int>(k)];
        const int n = Paperwork::count(k, source_);
        const bool on = n > 0;
        c.radio->setEnabled(on);
        if (!on && c.radio->isChecked()) {
            kinds_->setExclusive(false);
            c.radio->setChecked(false);
            kinds_->setExclusive(true);
        }
        c.why->setVisible(!on);
        c.what->setVisible(on);
        if (!on) continue;
        const QString of = pages(Paperwork::pageCount(k, source_, p));
        switch (k) {
        case Paperwork::Kind::CarCards:
            c.what->setText((n == 1 ? tr("1 car, 8 to a page: %1") : tr("%1 cars, 8 to a page: %2").arg(n)).arg(of));
            break;
        case Paperwork::Kind::Waybills:
            c.what->setText((n == 1 ? tr("1 waybill, 4 to a page: %1") : tr("%1 waybills, 4 to a page: %2").arg(n)).arg(of));
            break;
        case Paperwork::Kind::SwitchLists:
            c.what->setText((n == 1 ? tr("1 job, a page or more each: %1") : tr("%1 jobs, a page or more each: %2").arg(n)).arg(of));
            break;
        }
    }
    // Nothing picked (what was picked has gone): the first there is.
    if (!kinds_->checkedButton())
        for (const auto k : { Paperwork::Kind::SwitchLists, Paperwork::Kind::CarCards, Paperwork::Kind::Waybills })
            if (canPrint(k)) {
                choices_[static_cast<int>(k)].radio->setChecked(true);
                break;
            }
    const bool any = hasKind();
    save_->setEnabled(any);
    print_->setEnabled(any);
    const QString off = tr("There is nothing to print yet: add cars, waybills or jobs first.");
    save_->setToolTip(any ? QString() : off);
    print_->setToolTip(any ? QString() : off);
    openAfter_->setEnabled(any);
}

bool PrintPaperworkDialog::hasKind() const { return kinds_->checkedButton() != nullptr; }

Paperwork::Kind PrintPaperworkDialog::kind() const { return static_cast<Paperwork::Kind>(std::max(0, kinds_->checkedId())); }

void PrintPaperworkDialog::setKind(Paperwork::Kind kind) {
    if (auto* b = choices_[static_cast<int>(kind)].radio; b->isEnabled()) b->setChecked(true);
    refresh();
}

QString PrintPaperworkDialog::paper() const { return paper_->currentData().toString(); }

void PrintPaperworkDialog::setPaper(const QString& paper) { paper_->setCurrentIndex(std::max(0, paper_->findData(paper))); }

bool PrintPaperworkDialog::openAfter() const { return openAfter_->isChecked(); }
void PrintPaperworkDialog::setOpenAfter(bool on) { openAfter_->setChecked(on); }

QString PrintPaperworkDialog::suggestedName() const {
    QString what;
    switch (kind()) {
    case Paperwork::Kind::CarCards:
        what = tr("Car cards");
        break;
    case Paperwork::Kind::Waybills:
        what = tr("Waybills");
        break;
    case Paperwork::Kind::SwitchLists:
        what = tr("Switch lists");
        break;
    }
    QString title = source_.title.isEmpty() ? tr("Layout") : source_.title;
    static const QRegularExpression bad(QStringLiteral("[\\\\/:*?\"<>|]"));
    title.replace(bad, QStringLiteral("-"));
    const QString dir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation);
    return QDir(dir).filePath(QStringLiteral("%1 - %2.pdf").arg(title, what));
}

bool PrintPaperworkDialog::savePdf() {
    if (!hasKind()) return false;
    QString path = askPath_ ? askPath_(suggestedName()) : QString();
    path = withEnding(this, path, QStringLiteral(".pdf"));
    if (path.isEmpty()) return false;
    QString why;
    if (!Paperwork::savePdf(path, kind(), paper(), source_, map_, &why)) {
        error_->setText(why);
        error_->show();
        return false;
    }
    error_->hide();
    if (openAfter() && open_) open_(path);
    emit saved(path);
    return true;
}

bool PrintPaperworkDialog::printPages() {
    if (!hasKind()) return false;
    QPrinter printer(QPrinter::HighResolution);
    Paperwork::setUpPrinter(printer, paper());
    if (!askPrinter_ || !askPrinter_(printer)) return false;
    if (!Paperwork::print(printer, kind(), paper(), source_, map_)) {
        error_->setText(tr("The printer couldn’t be started. Check that it is on, or save a PDF instead."));
        error_->show();
        return false;
    }
    error_->hide();
    emit printed(Paperwork::pageCount(kind(), source_, paper()));
    return true;
}

}  // namespace bld::ui
