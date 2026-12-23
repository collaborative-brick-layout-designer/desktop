#pragma once

#include <QDialog>

#include <functional>

class QLabel;
class QTableWidget;

namespace bld::core { class Map; }

namespace bld::ui {

class BudgetSession;

// Edits the layout's budget: every part the map uses or the budget lists,
// with its count and limit (blank = no limit). Over-budget rows are red.
// New / Import / Export / Remove live in the Budget menu.
class BudgetDialog : public QDialog {
    Q_OBJECT
public:
    // `map`: the layout open now. Asked each time: the window stays open
    // beside the map, where another layout (or someone's change to a live
    // one) replaces it.
    BudgetDialog(std::function<const core::Map*()> map, BudgetSession& budget, QWidget* parent = nullptr);

    // The layout changed: counts again (once a number being typed is done).
    void refresh();

private:
    void rebuildTable();

    std::function<const core::Map*()> map_;
    BudgetSession& budget_;
    QTableWidget* table_ = nullptr;
    QLabel* statusLabel_ = nullptr;
    bool editing_ = false;
    bool stale_ = false;  // changed while a number was being typed
};

}
