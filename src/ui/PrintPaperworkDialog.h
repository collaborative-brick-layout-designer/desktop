#pragma once

// Print… in the Live Ops panel (phase 5; the web's PrintPaperworkDialog.tsx
// says the same): car cards, waybills or switch lists, on Letter or A4,
// saved as a PDF (opened after, unless you say not to) or sent to a
// printer. A choice with nothing to print is off, with why and a way to
// where you'd make some.

#include "Paperwork.h"

#include <QDialog>

#include <functional>

class QButtonGroup;
class QCheckBox;
class QComboBox;
class QLabel;
class QPrinter;
class QPushButton;
class QRadioButton;

namespace bld::ui {

class PrintPaperworkDialog : public QDialog {
    Q_OBJECT
public:
    PrintPaperworkDialog(const Paperwork::Source& source, Paperwork::MapPainter map, bool feetInches, QWidget* parent = nullptr);

    // What it prints from (again after a change, so it stays up to date).
    void setSource(const Paperwork::Source& source);
    Paperwork::Kind kind() const;
    void setKind(Paperwork::Kind kind);
    bool hasKind() const;
    QString paper() const;  // letter or a4
    void setPaper(const QString& paper);
    bool openAfter() const;
    void setOpenAfter(bool on);
    bool canPrint(Paperwork::Kind kind) const;
    const Paperwork::Source& source() const { return source_; }

    // Where Save as PDF… saves (default: a file dialog; empty: cancelled).
    void setAskPath(std::function<QString(const QString& suggested)> f) { askPath_ = std::move(f); }
    // Opens a saved PDF (default: the system's viewer).
    void setOpen(std::function<void(const QString& path)> f) { open_ = std::move(f); }
    // Asks which printer (default: the system's print dialog); false: cancelled.
    void setAskPrinter(std::function<bool(QPrinter& printer)> f) { askPrinter_ = std::move(f); }

    // The buttons' work, callable directly; true when it was done.
    bool savePdf();
    bool printPages();

signals:
    // A disabled choice's way to where you'd make some.
    void openTrainsRequested();
    void openWaybillsRequested();
    void openJobsRequested();
    // Done (for the status line).
    void saved(const QString& path);
    void printed(int pages);

private:
    void refresh();
    QString suggestedName() const;

    Paperwork::Source source_;
    Paperwork::MapPainter map_;
    QButtonGroup* kinds_ = nullptr;
    struct Choice {
        QRadioButton* radio = nullptr;
        QLabel* what = nullptr;  // how many, on how many pages
        QWidget* why = nullptr;  // why it's off, and the way there
    };
    Choice choices_[3];
    QComboBox* paper_ = nullptr;
    QLabel* paperWhy_ = nullptr;
    QCheckBox* openAfter_ = nullptr;
    QLabel* error_ = nullptr;
    QPushButton* save_ = nullptr;
    QPushButton* print_ = nullptr;
    std::function<QString(const QString&)> askPath_;
    std::function<void(const QString&)> open_;
    std::function<bool(QPrinter&)> askPrinter_;
};

}  // namespace bld::ui
