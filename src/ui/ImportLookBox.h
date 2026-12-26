#pragma once

// "Stronger stud outlines" and "Shading for height", with their help: how an
// imported model's picture is drawn. In the import preview, the import of an
// engine or car, and Batch Import. The last choice is remembered.

#include "../import/look/ImportLook.h"

#include <QWidget>

class QCheckBox;
class QLabel;

namespace bld::ui {

struct PreparedPart;

class ImportLookBox : public QWidget {
    Q_OBJECT
public:
    explicit ImportLookBox(QWidget* parent = nullptr);

    // What was chosen last time (nothing, to begin with).
    static import::ImportLook remembered();
    // Keep this choice for next time. A box this model can't use stays as it was.
    void remember() const;

    // Only what `part` can have can be ticked, and a line says why not.
    void showFor(const PreparedPart& part);
    // Re-importing a part that had `look`: says so when it can't be kept.
    void setKept(const PreparedPart& part, import::ImportLook look);

    void setLook(import::ImportLook look);  // without changed()
    import::ImportLook look() const;

    // The names of what's on in `look`, as the boxes have them.
    static QString names(import::ImportLook look);

signals:
    void changed();

private:
    QCheckBox* outlines_ = nullptr;
    QCheckBox* shading_ = nullptr;
    QLabel* why_ = nullptr;
};

// `part`'s picture drawn again with `look`, with a progress window over
// `parent` when it takes a while. False when it was canceled.
bool redrawWithLook(QWidget* parent, PreparedPart& part, import::ImportLook look);

}  // namespace bld::ui
