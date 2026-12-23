#pragma once

// A row of buttons that goes on to the next line where the panel is too
// narrow, like words in a text: in a language with longer words a panel
// stays as narrow as in English instead of taking half the window.

#include <QLayout>
#include <QList>
#include <QStyle>
#include <QWidget>

#include <algorithm>

namespace bld::ui {

class FlowLayout : public QLayout {
public:
    explicit FlowLayout(int gap = 4) : gap_(gap) { setContentsMargins(0, 0, 0, 0); }
    ~FlowLayout() override { qDeleteAll(items_); }
    FlowLayout(const FlowLayout&) = delete;
    FlowLayout& operator=(const FlowLayout&) = delete;

    void addItem(QLayoutItem* item) override { items_ << item; }
    int count() const override { return static_cast<int>(items_.size()); }
    QLayoutItem* itemAt(int i) const override { return items_.value(i); }
    QLayoutItem* takeAt(int i) override { return i >= 0 && i < items_.size() ? items_.takeAt(i) : nullptr; }
    Qt::Orientations expandingDirections() const override { return {}; }
    bool hasHeightForWidth() const override { return true; }
    int heightForWidth(int width) const override { return arrange(QRect(0, 0, width, 0), false); }
    QSize minimumSize() const override {
        QSize s;
        for (const QLayoutItem* it : items_)
            if (!it->isEmpty()) s = s.expandedTo(it->minimumSize());
        return s;
    }
    QSize sizeHint() const override { return minimumSize(); }
    void setGeometry(const QRect& rect) override {
        QLayout::setGeometry(rect);
        arrange(rect, true);
    }

private:
    // The height the lines take in `rect`; `move`: put everything there.
    int arrange(const QRect& rect, bool move) const {
        const QWidget* parent = parentWidget();
        const Qt::LayoutDirection direction = parent ? parent->layoutDirection() : Qt::LeftToRight;
        int x = rect.x(), y = rect.y(), line = 0;
        for (QLayoutItem* it : items_) {
            if (it->isEmpty()) continue; // (hidden)
            const QSize size(std::min(it->sizeHint().width(), std::max(rect.width(), it->minimumSize().width())), it->sizeHint().height());
            if (x > rect.x() && x + size.width() > rect.x() + rect.width()) {
                x = rect.x();
                y += line + gap_;
                line = 0;
            }
            if (move) it->setGeometry(QStyle::visualRect(direction, rect, QRect(QPoint(x, y), size)));
            x += size.width() + gap_;
            line = std::max(line, size.height());
        }
        return y + line - rect.y();
    }

    QList<QLayoutItem*> items_;
    int gap_;
};

} // namespace bld::ui
