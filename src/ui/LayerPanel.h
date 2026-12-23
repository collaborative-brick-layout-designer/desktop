#pragma once

#include "../core/Layer.h"  // for core::LayerKind

#include <QDockWidget>

#include <functional>
#include <memory>

class QIcon;
class QListWidget;

namespace bld::core { class Map; }
namespace bld::rendering { class SceneBuilder; }

namespace bld::ui {

// Dockable panel listing the current map's layers, with a per-layer visibility
// checkbox that forwards to the SceneBuilder. Also emits signals for layer
// lifecycle operations so MainWindow can route them through the undo stack.
//
// Upstream-parity extras:
//   - Clicking a row selects it as the "active" layer — new bricks / text /
//     rulers added via MapView land on this layer, matching BlueBrick's
//     selectedLayerIndex semantics.
//   - Each row shows the sheet's name; an icon shows its kind, and the
//     tooltip has the kind, its number and its transparency.
//   - Layer Options... (double-click or context menu) opens a property
//     editor that edits name + transparency in-place. (Per-type extras
//     like grid size / area cell size land next.)
class LayerPanel : public QDockWidget {
    Q_OBJECT
public:
    explicit LayerPanel(QWidget* parent = nullptr);

    void setMap(core::Map* map, rendering::SceneBuilder* builder);

    // Currently-selected layer row, or -1 if none.
    // The current sheet's layer index (not its row: the list shows the top sheet first).
    int currentRow() const;

    // The kind in plain words, e.g. "Parts sheet" for a brick layer.
    static QString friendlyKindName(core::LayerKind kind);
    // The kind's mark as an icon, in `w`'s text color (light / dark).
    static QIcon kindIcon(core::LayerKind kind, const QWidget* w);

    // Make row `index` the active sheet, as a click on it does.
    void setActiveRow(int index);
    // Show or hide a sheet, as its checkbox does.
    void setSheetVisible(int index, bool visible);
    // Light up a sheet's row for a few seconds: where parts just went
    // when that wasn't the sheet that was picked.
    void flashRow(int index);
    // The row lit up by flashRow, or -1.
    int flashingRow() const { return flashRow_; }

    // Item data roles the row painter reads (tests too).
    static constexpr int kActiveRole = Qt::UserRole + 2;
    static constexpr int kFlashRole = Qt::UserRole + 3;

    // Kept while its menu, and a window opened from it, are open (MapView::HoldUpdates).
    std::function<std::shared_ptr<void>()> holdUpdates;

signals:
    // MainWindow handles these by pushing the corresponding undo commands.
    void addLayerRequested(core::LayerKind kind);
    void deleteLayerRequested(int index);
    void moveLayerRequested(int index, int delta);
    void renameLayerRequested(int index, const QString& newName);
    void activeLayerChanged(int index);
    void layerOptionsRequested(int index);
    // A sheet was shown or hidden from its checkbox (Show all, Solo too).
    void layerVisibilityChanged(int index, bool visible);
    // The rows were rebuilt from the map (any change to the sheets, or to
    // which one is active): what names the active sheet reads it again.
    void refreshed();

protected:
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    // List row <-> layer index (the list shows the top sheet first).
    int indexOfRow(int row) const;
    int rowOfIndex(int index) const;
    QListWidget* list_ = nullptr;
    rendering::SceneBuilder* builder_ = nullptr;
    core::Map* map_ = nullptr;
    int flashRow_ = -1;
    int flashSeq_ = 0;
};

}
