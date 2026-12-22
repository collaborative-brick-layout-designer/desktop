#pragma once

// Keeps the keyboard's place in a panel that is drawn again after a change:
// where the focus was (the row's name, the control's name in it), and the
// same control in the new one. Without it every change made with the
// keyboard sent the focus out of the panel.

#include <QPointer>
#include <QString>
#include <QWidget>

namespace bld::ui {

class PanelFocus {
public:
    // Call before the old controls go. Nothing is kept when the focus is elsewhere.
    explicit PanelFocus(const QWidget* root);
    // The control in `root` as it is now; when it is gone or off, the
    // nearest one in its row. Null: there is none (or nothing was kept).
    QWidget* restore(QWidget* root) const;
    // The focused control's own name, empty when nothing is kept.
    const QString& name() const { return name_; }

private:
    QString box_;   // the nearest named widget around it
    QString name_;
    qsizetype nth_ = 0;     // of those with this name in the box
    qsizetype place_ = 0;   // among all the box's controls
};

} // namespace bld::ui
