#include "PanelFocus.h"

#include <QApplication>

#include <algorithm>

namespace bld::ui {

namespace {

bool isControl(const QWidget* w) { return (w->focusPolicy() & Qt::TabFocus) && !w->focusProxy(); }

// The controls Tab goes through in a box, in the order they were made.
QList<QWidget*> controlsOf(const QWidget* box) {
    QList<QWidget*> out;
    for (QWidget* w : box->findChildren<QWidget*>())
        if (isControl(w)) out << w;
    return out;
}

} // namespace

PanelFocus::PanelFocus(const QWidget* root) {
    const QWidget* f = QApplication::focusWidget();
    if (!root || !f || f == root || !root->isAncestorOf(f) || f->objectName().isEmpty()) return;
    name_ = f->objectName();
    const QWidget* box = f->parentWidget();
    while (box != root && box->objectName().isEmpty()) box = box->parentWidget();
    if (box != root) box_ = box->objectName();
    nth_ = box->findChildren<QWidget*>(name_).indexOf(f);
    place_ = controlsOf(box).indexOf(f);
}

QWidget* PanelFocus::restore(QWidget* root) const {
    if (name_.isEmpty() || !root) return nullptr;
    const QWidget* box = box_.isEmpty() ? root : root->findChild<QWidget*>(box_);
    if (!box) return nullptr;
    const auto put = [root](QWidget* w) {
        if (!w->isEnabled()) return false;
        // Hidden on purpose, or a new row its layout hasn't shown yet: that
        // one is shown now, as only what shows can take the focus.
        for (const QWidget* x = w; x && x != root; x = x->parentWidget())
            if (x->isHidden() && x->testAttribute(Qt::WA_WState_ExplicitShowHide)) return false;
        for (QWidget* x = w; x && x != root; x = x->parentWidget())
            if (x->isHidden()) x->show();
        w->setFocus(Qt::OtherFocusReason);
        return true;
    };
    const auto same = box->findChildren<QWidget*>(name_);
    if (nth_ >= 0 && nth_ < same.size() && put(same.at(nth_))) return same.at(nth_);
    // Off now (the first can't go further up), or gone: the one beside it.
    const auto all = controlsOf(box);
    for (qsizetype d = 0; d < all.size() + std::max<qsizetype>(0, place_); ++d)
        for (const qsizetype i : { place_ + d, place_ - d })
            if (i >= 0 && i < all.size() && put(all.at(i))) return all.at(i);
    return nullptr;
}

} // namespace bld::ui
