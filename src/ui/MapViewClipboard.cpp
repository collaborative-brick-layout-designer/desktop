// MapView clipboard operations (copy / cut / paste / duplicate) split out
// of MapView.cpp so the main file can focus on construction and event
// handlers. These all touch MapView's private state via the class
// declaration in MapView.h.

#include "MapView.h"
#include "../core/SharedModule.h"

#include "../core/Groups.h"
#include "BudgetSession.h"

#include "../core/Brick.h"
#include "../core/GridSnap.h"
#include "../core/Ids.h"
#include "../core/LayerBrick.h"
#include "../core/Map.h"
#include "../edit/EditCommands.h"
#include "../edit/LayerCommands.h"
#include "../edit/ModuleCommands.h"
#include "../parts/BrickPlacement.h"
#include "../rendering/SceneBuilder.h"
#include "MapViewInternal.h"

#include <QCursor>

#include <algorithm>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QHash>
#include <QSet>
#include <QStringList>
#include <QUndoStack>

namespace bld::ui {

using detail::kBrickDataGuid;
using detail::isBrickItem;

bool MapView::copySelection() {
    if (!map_) return false;
    // selectedItems() returns items in no particular order. Copying in
    // that order would scramble back-to-front z-ordering within the
    // source layer on paste. Collect the selected guids, then walk each
    // brick layer's vector in order so within-layer z-order (earlier in
    // the vector = further back) survives copy-paste.
    QSet<QString> selectedGuids;
    for (QGraphicsItem* it : scene()->selectedItems()) {
        if (isBrickItem(it)) selectedGuids.insert(it->data(kBrickDataGuid).toString());
    }
    // Only parts go on the clipboard: said, and what was copied before stays.
    const auto picked = scene()->selectedItems();
    if (std::any_of(picked.begin(), picked.end(), [](QGraphicsItem* it) { return !isBrickItem(it); }))
        showStatus(tr("Only parts can be copied: text, rulers and labels stay where they are."), 5000);
    if (selectedGuids.isEmpty()) return false;
    clipboard_.clear();
    clipboardGroups_.clear();
    clipboardModule_.reset();
    // Exactly one whole module (outside Edit module): a paste copies the module too.
    if (editingModuleId_.isEmpty())
        if (const core::Module* m = core::wholeModule(map_->sidecar.modules, selectedGuids))
            clipboardModule_ = *m;
    // A placed custom set's anchor part brings its link, so a pasted copy keeps track too.
    QHash<QString, core::PlacedSet> anchors;
    for (const core::PlacedSet& s : map_->sidecar.sets)
        if (!s.anchorBrick.isEmpty()) anchors.insert(s.anchorBrick, s);
    for (const auto& L : map_->layers()) {
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks) {
            if (selectedGuids.contains(b.guid)) {
                clipboard_.push_back(
                    { L->name, b,
                      anchors.contains(b.guid) ? std::optional(anchors.value(b.guid)) : std::nullopt });
            }
        }
        // Keep the sets (and groups) the copied parts are in.
        const auto& BL = static_cast<const core::LayerBrick&>(*L);
        auto& groups = clipboardGroups_[L->name];
        for (const auto& g : BL.groups)
            if (std::none_of(groups.cbegin(), groups.cend(), [&](const core::Group& k) { return k.guid == g.guid; }))
                groups.push_back(g);
    }
    return true;
}

void MapView::cutSelection() {
    if (!copySelection()) return;
    // What isn't on the clipboard stays: it couldn't be pasted back.
    for (QGraphicsItem* it : scene()->selectedItems())
        if (!isBrickItem(it)) it->setSelected(false);
    deleteSelected();
}

void MapView::pasteClipboard() {
    if (!map_ || clipboard_.empty()) return;
    {
        QStringList keys;
        for (const auto& src : clipboard_) keys << src.brick.partNumber;
        if (placementRefused(keys, PlacingPaste)) return;
    }

    // Compute the clipboard group's own centre across every entry regardless
    // of source layer, so the paste group stays rigid.
    const double pxPerStud = rendering::SceneBuilder::kPixelsPerStud;
    QPoint viewPos = viewport()->mapFromGlobal(QCursor::pos());
    QPointF targetSceneCentrePx = viewport()->rect().contains(viewPos)
        ? mapToScene(viewPos)
        : mapToScene(viewport()->rect().center());
    const QPointF targetCentreStuds(targetSceneCentrePx.x() / pxPerStud,
                                    targetSceneCentrePx.y() / pxPerStud);
    QPointF srcCentre;
    for (const auto& src : clipboard_) srcCentre += src.brick.displayArea.center();
    srcCentre /= clipboard_.size();
    QPointF translation = targetCentreStuds - srcCentre;
    // On the grid, the lead part's snap corner lands on the nearest grid
    // point, as a module put down does.
    if (snapStepStuds_ > 0.0 && snapMode_ == gridsnap::SnapMode::Steps) {
        // Moving in steps: whole steps from the copied parts.
        translation += gridsnap::stepShift(translation, snapStepStuds_);
    } else if (snapStepStuds_ > 0.0) {
        std::vector<core::Brick> all;
        all.reserve(clipboard_.size());
        for (const auto& src : clipboard_) all.push_back(src.brick);
        if (const core::Brick* lead = parts::placement::snapLead(all, parts_))
            translation += gridsnap::gridShift(parts::placement::snapCorner(*lead, parts_) + translation, snapStepStuds_);
    }

    // Group clipboard entries by source layer name so each group lands on
    // a matching layer in the current map (creating one if none exists).
    // Preserves the original layering — a multi-layer copy pastes back as
    // a multi-layer set.
    QHash<QString, std::vector<core::Brick>> byLayer;
    QStringList layerOrder;
    QSet<QString> newGuids;
    QHash<QString, QString> pastedAs; // each copied part's new id (for a module's places)
    QHash<QString, core::PlacedSet> copiedAnchors; // new anchor part -> its original's link
    // With Use Budget Limitation, bricks beyond their budget are left out
    // (as BlueBrick's duplicate does).
    const bool limited = budget_ && budget_->exists() && budget_->useBudgetLimitation();
    auto usage = limited ? edit::countPartUsage(*map_) : QHash<QString, int>{};
    int refused = 0;
    for (const auto& src : clipboard_) {
        if (limited) {
            const QString id = src.brick.partNumber.toUpper();
            const int limit = budget_->limit(src.brick.partNumber);
            if (limit >= 0 && usage.value(id, 0) + 1 > limit) { ++refused; continue; }
            ++usage[id];
        }
        core::Brick b = src.brick;
        b.guid = core::newBbmId();
        pastedAs.insert(src.brick.guid, b.guid);
        if (src.placedSet) copiedAnchors.insert(b.guid, *src.placedSet);
        // Its own connections: new ids, joined again where it lands.
        for (auto& c : b.connections) {
            c.guid = core::newBbmId();
            c.linkedToId.clear();
        }
        newGuids.insert(b.guid);
        b.displayArea.translate(translation);
        const QString key = src.sourceLayerName.isEmpty()
            ? QStringLiteral("Bricks") : src.sourceLayerName;
        if (!byLayer.contains(key)) layerOrder << key;
        byLayer[key].push_back(std::move(b));
    }

    auto findOrCreateLayer = [this](const QString& name) -> int {
        for (int i = 0; i < static_cast<int>(map_->layers().size()); ++i) {
            auto* L = map_->layers()[i].get();
            if (L && L->kind() == core::LayerKind::Brick && L->name == name) return i;
        }
        // Part of the paste's own undo step.
        const int idx = static_cast<int>(map_->layers().size());
        undoStack_->push(new edit::AddLayerCommand(*map_, core::LayerKind::Brick, -1,
                                                   name.isEmpty() ? QStringLiteral("Bricks") : name));
        return idx;
    };

    if (refused > 0) reportBudgetRefusal();
    if (layerOrder.isEmpty()) return;

    undoStack_->beginMacro(tr("Paste (%1 parts on %n sheet(s))", nullptr, static_cast<int>(layerOrder.size()))
                               .arg(clipboard_.size()));
    QList<int> pastedOn;
    for (const QString& name : layerOrder) {
        const int li = findOrCreateLayer(name);
        if (li < 0) continue;
        if (!pastedOn.contains(li)) pastedOn.append(li);
        auto& bricks = byLayer[name];
        // Pasted sets stay sets: their groups come along under new ids.
        core::LayerBrick source;
        source.groups = clipboardGroups_.value(name == QStringLiteral("Bricks") && !clipboardGroups_.contains(name)
                                                   ? QString() : name);
        auto groups = core::cloneGroups(source, bricks, [] { return core::newBbmId(); });
        undoStack_->push(new edit::AddBricksCommand(*map_, li, std::move(bricks), std::move(groups)));
    }
    // Copies of placed custom sets keep track of their version too.
    std::vector<core::PlacedSet> links;
    for (const auto& L : map_->layers()) {
        if (!L || L->kind() != core::LayerKind::Brick || copiedAnchors.isEmpty()) continue;
        const auto& B = static_cast<const core::LayerBrick&>(*L);
        for (const auto& b : B.bricks) {
            const auto it = copiedAnchors.constFind(b.guid);
            if (it == copiedAnchors.cend()) continue;
            const QString group = core::topNamedGroup(B, b);
            if (group.isEmpty()) continue;
            core::PlacedSet link = *it;
            link.groupId = group;
            link.anchorBrick = b.guid;
            links.push_back(link);
        }
    }
    if (!links.empty()) undoStack_->push(new edit::AddPlacedSetsCommand(*map_, std::move(links)));
    // Editing a module, pasted parts join it. Otherwise a whole module copied
    // pastes as a module of its own: "X (copy)", its look, unlinked, unpinned.
    absorbIntoEditedModule(newGuids);
    // (A shared module's copy is another shared placement: its owner's name,
    // the same link and lock. Where it sits is worked out from its parts.)
    if (clipboardModule_ && refused == 0 && editingModuleId_.isEmpty() && !newGuids.isEmpty()) {
        core::Module copy = core::copyOfPlaced(*clipboardModule_, newGuids, core::newBbmId(), QPointF(), pastedAs);
        if (copy.shared) copy.shared->remove(QStringLiteral("placement"));
        undoStack_->push(new edit::AddModuleCommand(*map_, std::move(copy)));
    }
    undoStack_->endMacro();

    // endMacro fires indexChanged → scene rebuild → selection restore by
    // guid. Explicitly re-select only the pasted bricks so the user's
    // "pasted bricks are active" expectation survives any future restore.
    emit layersChanged();
    selectParts(newGuids);
    emit partsPlaced(pastedOn, map_->selectedLayerIndex, static_cast<int>(newGuids.size()), true);
}

void MapView::duplicateSelection() {
    if (copySelection()) pasteClipboard();
}

}  // namespace bld::ui
