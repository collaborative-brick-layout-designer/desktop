// A placed module and its Module library copy (edit/ModuleLibraryLink.h has the
// rules; the web's moduleLibrary.ts does the same):
//   - Make a module: the picked parts become a module in this layout only;
//     "Also save to my Module library" saves it there too.
//   - Save to Module library…: to you or a club on the signed-in server (or the
//     Module library folder on this computer), then linked.
//   - Update Module library version: the module's parts become the Module library's next
//     version (or are written over its library file).
//   - Update from Module library: a newer version comes in where the module sits,
//     each part on its sheet; it asks first when the module was changed here.

#include "../core/PathPlace.h"
#include "../core/Places.h"
#include "../saveload/SidecarIO.h"
#include "MainWindow.h"
#include "../core/ModuleSetup.h"

#include "ConfirmDialog.h"
#include "MapView.h"
#include "ModuleLibraryDialogs.h"
#include "ModuleLibraryMenu.h"
#include "ModulesPanel.h"
#include "SaveModuleDialog.h"
#include "LiveLayout.h"
#include "NoticeArea.h"
#include "SharedModuleWords.h"
#include "../edit/SharedMarks.h"
#include "ServerLibrary.h"
#include "SheetChoiceDialog.h"

#include "../core/LayerBrick.h"
#include "../core/Map.h"
#include "../core/ModuleEdit.h"
#include "../edit/ModuleCommands.h"
#include "../edit/ModuleLibraryLink.h"
#include "../edit/ModuleSheets.h"
#include "../parts/BrickPlacement.h"
#include "../saveload/BbmReader.h"
#include "../saveload/BbmWriter.h"
#include "ModuleDoc.h"
#include "WhileAlive.h"

#include <QFileDialog>
#include <QDateTime>
#include <QFileInfo>
#include <QGraphicsItem>
#include <QGraphicsScene>
#include <QMessageBox>
#include <QPushButton>
#include <QStatusBar>
#include <QUndoStack>

namespace bld::ui {

namespace {

// A module's parts as a library module: one parts sheet per layout sheet
// they are on (same name, fade, visibility), in sheet order.
std::optional<core::Map> moduleMapOf(const core::Map& map, const core::Module& mod) {
    core::Map out;
    out.author = map.author;
    out.lug = map.lug;
    out.event = mod.name.isEmpty() ? QStringLiteral("Module") : mod.name;
    int total = 0;
    for (const auto& L : map.layers()) {
        if (!L || L->kind() != core::LayerKind::Brick) continue;
        auto outL = std::make_unique<core::LayerBrick>();
        outL->guid = core::newBbmId();
        outL->name = L->name.isEmpty() ? QStringLiteral("Module") : L->name;
        outL->transparency = L->transparency;
        outL->visible = L->visible;
        outL->hull = L->hull;
        for (const auto& b : static_cast<const core::LayerBrick&>(*L).bricks)
            if (mod.memberIds.contains(b.guid)) outL->bricks.push_back(b);
        if (outL->bricks.empty()) continue;
        total += static_cast<int>(outL->bricks.size());
        out.layers().push_back(std::move(outL));
    }
    if (total == 0) return std::nullopt;
    out.nbItems = total;
    // Its places are the module's contents too, so each version has its own (core/Places.h).
    out.sidecar.layoutPlaces = core::places::forLibrary(mod.places, mod.memberIds);
    return out;
}

// Centred on the origin, as the web saves modules, so both apps place it alike.
void centre(core::Map& module) {
    QRectF box;
    for (const auto& layer : module.layers())
        if (layer && layer->kind() == core::LayerKind::Brick)
            for (const auto& b : static_cast<const core::LayerBrick&>(*layer).bricks)
                box = box.isNull() ? b.displayArea : box.united(b.displayArea);
    const QPointF shift = -box.center();
    for (auto& layer : module.layers())
        if (layer && layer->kind() == core::LayerKind::Brick)
            for (auto& b : static_cast<core::LayerBrick&>(*layer).bricks) b.displayArea.translate(shift);
}

bool isBbmFile(const core::Module& m) {
    return !m.sourceFile.contains(QLatin1String("://")) && m.sourceFile.endsWith(QLatin1String(".bbm"), Qt::CaseInsensitive);
}

// A module linked to a .bbm file (saved to this computer, or imported from one).
QString libraryFileOf(const core::Module& m) {
    return isBbmFile(m) && core::paths::exists(m.sourceFile) ? m.sourceFile : QString();
}

}  // namespace

void MainWindow::onMakeModule() {
    auto* map = mapView_->currentMap();
    if (!map) return;
    std::vector<edit::CreateModuleCommand::Member> members;
    for (QGraphicsItem* it : mapView_->scene()->selectedItems()) {
        if (it->data(2).toString() != QStringLiteral("brick")) continue;
        members.push_back({ it->data(0).toInt(), it->data(1).toString() });
    }
    const MapView::HoldUpdates hold(mapView_);
    if (members.empty()) {
        QMessageBox::information(this, tr("Make a module"), tr("Select one or more parts first, then choose Make a module."));
        return;
    }
    MakeModuleDialog dialog(serverLibrary_, QString(), static_cast<int>(members.size()), this);
    {
        core::Module picked;
        for (const auto& m : members) picked.memberIds.insert(m.guid);
        if (auto module = moduleMapOf(*map, picked)) dialog.setSheets(edit::moduleSheetNames(*module), edit::oneSheetName(*module));
    }
    if (dialog.exec() != QDialog::Accepted) return;
    const MakeModuleDialog::Choice c = dialog.choice();
    auto* cmd = new edit::CreateModuleCommand(*map, c.name, std::move(members));
    const QString id = cmd->moduleId();
    mapView_->undoStack()->push(cmd);
    modulesPanel_->setMap(map);
    if (!c.alsoSave) {
        statusBar()->showMessage(tr("“%1” is a module in this layout. To use it in other layouts, choose Save to "
                                    "Module library… from its menu.")
                                     .arg(c.name),
                                 8000);
        return;
    }
    const core::Module* made = core::findModule(map->sidecar.modules, id);
    auto module = made ? moduleMapOf(*map, *made) : std::nullopt;
    if (!module) return;
    if (c.oneSheet) edit::putOnOneSheet(*module);
    saveModuleMap(std::move(*module), id, c.name, c.onThisComputer, c.orgSlug, QString(), QString());
}

void MainWindow::saveModuleToLibrary(const QString& moduleId) {
    auto* map = mapView_->currentMap();
    const core::Module* mod = map ? core::findModule(map->sidecar.modules, moduleId) : nullptr;
    if (!mod) return;
    auto module = moduleMapOf(*map, *mod);
    if (!module) {
        QMessageBox::information(this, tr("Save to Module library"), tr("This module has no parts to save."));
        return;
    }
    const QString name = mod->name;
    // Signed in to a server: you, a club, or this computer.
    if (serverLibrary_ && serverLibrary_->state() == ServerLibrary::State::Ready) {
        SaveModuleDialog dialog(*serverLibrary_, QString(), this);
        dialog.setModuleName(name);
        dialog.setSheets(edit::moduleSheetNames(*module), edit::oneSheetName(*module));
        if (dialog.exec() != QDialog::Accepted) return;
        const SaveModuleDialog::Choice c = dialog.choice();
        if (c.oneSheet) edit::putOnOneSheet(*module);
        saveModuleMap(std::move(*module), moduleId, c.title, c.onThisComputer, c.orgSlug, c.updateId, c.note);
        return;
    }
    if (!SheetChoiceDialog::askModuleSheets(this, *module)) return;
    saveModuleMap(std::move(*module), moduleId, name, true, QString(), QString(), QString());
}

void MainWindow::saveModuleMap(core::Map module, const QString& moduleId, const QString& title, bool onThisComputer,
                               const QString& orgSlug, const QString& updateId, const QString& note, int baseDocVersion) {
    const int partCount = sync::partCount(module);
    if (onThisComputer) {
        const QString path = saveModuleLocally(module, partCount, title);
        if (!path.isEmpty()) linkModule(moduleId, QString(), 0, path);
        return;
    }
    centre(module);
    const auto linkSaved = sync::whileAlive(this, [this, moduleId](bool saved, const QString& id, int version) {
        if (saved) linkModule(moduleId, id, version, serverLibrary_->api().moduleWebUrl(id).toString());
    });
    // Update Module library version: the save names the version this copy was made from, so someone else's
    // save since then is asked about instead of written over.
    const auto changedElsewhere = baseDocVersion >= 0 && !updateId.isEmpty()
        ? std::function<void(const std::shared_ptr<core::Map>&, const QString&)>(sync::whileAlive(
              this, [this, moduleId, updateId, title](const std::shared_ptr<core::Map>& m, const QString& n) {
                  publishChangedElsewhere(moduleId, updateId, title, m, n);
              }))
        : std::function<void(const std::shared_ptr<core::Map>&, const QString&)>();
    uploadModule(serverLibrary_->api(), std::make_shared<core::Map>(std::move(module)), updateId, title, orgSlug, note,
                 linkSaved, baseDocVersion, changedElsewhere);
}

void MainWindow::publishChangedElsewhere(const QString& moduleId, const QString& libraryId, const QString& title,
                                         const std::shared_ptr<core::Map>& module, const QString& note) {
    const int choice = askModuleChanged ? askModuleChanged(title) : [&] {
        QMessageBox box(QMessageBox::Warning, tr("Someone saved this module"),
                        tr("Someone else saved “%1” while you were changing it, so your save was held back. "
                           "Nothing is lost.")
                            .arg(title),
                        QMessageBox::NoButton, this);
        box.setInformativeText(
            tr("Load theirs: their version replaces this module's parts in this layout, and your changes to it are dropped.\n"
               "Save mine as a new version: this layout's copy becomes the module; theirs stays in its version history."));
        auto* theirs = box.addButton(tr("Load Theirs"), QMessageBox::DestructiveRole);
        auto* mine = box.addButton(tr("Save Mine as a New Version"), QMessageBox::AcceptRole);
        box.addButton(tr("Not Now"), QMessageBox::RejectRole);
        box.setDefaultButton(mine);
        box.exec();
        return box.clickedButton() == theirs ? 1 : box.clickedButton() == mine ? 2 : 0;
    }();
    if (choice == 1) {
        // Theirs: the library's newest version, once the list says which that is.
        auto conn = std::make_shared<QMetaObject::Connection>();
        *conn = connect(serverLibrary_, &ServerLibrary::changed, this, [this, conn, moduleId] {
            disconnect(*conn);
            pullModule(moduleId, false);
        });
        serverLibrary_->refresh();
        return;
    }
    if (choice != 2) return;
    if (!serverLibrary_ || serverLibrary_->state() != ServerLibrary::State::Ready) return;
    // Mine, as a new version: no base, so it's taken; theirs stays in the history.
    uploadModule(serverLibrary_->api(), module, libraryId, title, QString(), note,
                 sync::whileAlive(this, [this, moduleId](bool saved, const QString& id, int version) {
                     if (saved) linkModule(moduleId, id, version, serverLibrary_->api().moduleWebUrl(id).toString());
                 }));
}

void MainWindow::linkModule(const QString& moduleId, const QString& libraryId, int version, const QString& sourceFile) {
    auto* map = mapView_->currentMap();
    const core::Module* mod = map ? core::findModule(map->sidecar.modules, moduleId) : nullptr;
    if (!mod) return;
    core::Module linked = *mod;
    if (!libraryId.isEmpty()) {
        linked.libraryModuleId = libraryId;
        linked.libraryVersion = std::max(0, version);
    }
    if (!sourceFile.isEmpty()) {
        linked.sourceFile = sourceFile;
        linked.importedAt = QDateTime::currentDateTimeUtc();
    }
    mapView_->undoStack()->push(new edit::UpdateModuleCommand(*map, linked, tr("Link module to the Module library")));
    modulesPanel_->setMap(map);
    // Its table and power go to the Module library with its parts; none set leaves the library's as they are.
    const core::ModuleSetup setup = core::setupOf(linked);
    if (!libraryId.isEmpty() && !setup.empty() && serverLibrary_ && serverLibrary_->state() == ServerLibrary::State::Ready)
        serverLibrary_->api().setModuleSetup(libraryId, core::setupJson(setup), sync::whileAlive(this, [this] { serverLibrary_->refresh(); }),
                                             [](const sync::ServerRefusal&) {
                                                 // The parts are saved; the table and power can be set again from the Module library.
                                             });
}

ModuleLibraryInfo MainWindow::moduleLibraryInfo(const core::Module& m) const {
    ModuleLibraryInfo info;
    // Shared, read-only: its state in words, and its owner's versions. (It
    // isn't yours to save or publish.)
    if (const auto shared = core::sharedPlaced(m)) {
        const sync::LayoutSharedModule* row = sharedRow(shared->placedId);
        sharedwords::Extra extra;
        extra.changedOutside = sharedChangedOutside_.contains(shared->placedId);
        extra.cantCheck = sharedCantCheck_ && !row;
        if (shared->review && mapView_->currentMap()) extra.marks = edit::sharedMarks(*mapView_->currentMap(), shared->members, parts_);
        info.note = QStringLiteral("🔗 ") + sharedwords::sharedNote(*shared, row, extra);
        const bool live = live_ && live_->active();
        const bool canUpdate = sharedRowsKnown_ && sharedRows_.canUpdate && !(live && live_->readOnly());
        const bool following = row && row->following();
        if (live)
            info.entries << ModuleLibraryEntry{ QStringLiteral("shared-versions"), tr("What Changed (Versions)…"), following,
                                                following ? QString()
                                                          : tr("It no longer follows its owner, so there is nothing new to see") };
        if (const int newer = sharedwords::newerVersion(*shared, row))
            info.entries << ModuleLibraryEntry{ QStringLiteral("shared-update"), tr("Update to Version %1").arg(newer), canUpdate,
                                                canUpdate ? QString() : tr("Someone who can change this layout can update it") };
        if (extra.changedOutside)
            info.entries << ModuleLibraryEntry{ QStringLiteral("shared-putback"),
                                                shared->by.isEmpty() ? tr("Put Back the Owner's Version") : tr("Put Back %1's Version").arg(shared->by),
                                                canUpdate, canUpdate ? QString() : tr("Someone who can change this layout can do this") };
        const bool canDetach = sharedRowsKnown_ ? sharedRows_.canDetach : !live;
        info.entries << ModuleLibraryEntry{ QStringLiteral("shared-detach"), tr("Make It Mine…"), canDetach,
                                            canDetach ? tr("Unlock this copy. It stops following its owner.")
                                                      : tr("Only the layout's owner can do this (in a club's layout, its admins and managers)") };
        return info;
    }
    const ModuleLibraryEntry save{ QStringLiteral("save"), tr("Save to Module library…"), true,
                                   tr("Save a copy to your Module library or a club's, to use in other layouts") };
    if (const auto link = edit::libraryLink(m)) {
        const bool ready = serverLibrary_ && serverLibrary_->state() == ServerLibrary::State::Ready;
        const sync::ServerModule* sm = ready ? serverLibrary_->module(link->id) : nullptr;
        if (!sm) {
            info.note = edit::libraryNote(link->version, -1);
            info.entries << save;
            return info;
        }
        const int latest = sm->latestVersion;
        info.note = edit::libraryNote(link->version, latest);
        info.entries << ModuleLibraryEntry{ QStringLiteral("publish"), tr("Update Module library version…"), sm->canEdit(),
                                            sm->canEdit() ? tr("Make this layout's copy version %1 of “%2”").arg(latest + 1).arg(sm->title)
                                                          : tr("You can't change “%1” in the Module library").arg(sm->title) };
        if (latest > 0 && (link->version == 0 || latest > link->version))
            info.entries << ModuleLibraryEntry{ QStringLiteral("pull"), tr("Update from Module library (v%1)").arg(latest), true,
                                                tr("Replace this module's parts with version %1 from the Module library").arg(latest) };
        if (!sm->canEdit()) info.entries << save;
        return info;
    }
    if (const QString file = libraryFileOf(m); !file.isEmpty()) {
        info.note = tr("from %1").arg(QFileInfo(file).fileName());
        info.entries << ModuleLibraryEntry{ QStringLiteral("publish"), tr("Update Module library file…"), true,
                                            tr("Write this layout's copy over %1").arg(QFileInfo(file).fileName()) }
                     << ModuleLibraryEntry{ QStringLiteral("pull"), tr("Update from Module library file"), true,
                                            tr("Replace this module's parts with what %1 holds now").arg(QFileInfo(file).fileName()) }
                     << save;
        return info;
    }
    // Its file is on another computer, or only its name is known: choosing it links the two.
    if (isBbmFile(m) && core::paths::isNameOnly(m.sourceFile)) {
        info.note = tr("from %1").arg(m.sourceFile);
        info.entries << ModuleLibraryEntry{ QStringLiteral("choose-file"), tr("Choose Its Module library File…"), true,
                                            tr("This module goes with %1. Choose it on this computer to update from it or write over it.")
                                                .arg(m.sourceFile) };
    }
    if (const auto there = core::paths::elsewhere(m.sourceFile); there && isBbmFile(m) && !core::paths::mayOpen(m.sourceFile)) {
        info.note = tr("from %1").arg(core::paths::fileNameOf(m.sourceFile));
        info.entries << ModuleLibraryEntry{ QStringLiteral("choose-file"), tr("Choose Its Module library File Again…"), true,
                                            tr("%1 is on another computer (%2). Choose it again to update from it or write over it.")
                                                .arg(core::paths::fileNameOf(m.sourceFile), there->name) };
    }
    info.entries << save;
    return info;
}

void MainWindow::chooseModuleFile(const QString& moduleId) {
    const QString title = tr("Choose the module's file");
    const QString path = askModuleFile ? askModuleFile(title)
                                       : QFileDialog::getOpenFileName(this, title, {}, tr("BlueBrick map (*.bbm)"));
    if (path.isEmpty()) return;
    core::paths::rememberChosen(path);
    const auto* map = mapView_->currentMap();
    const core::Module* mod = map ? core::findModule(map->sidecar.modules, moduleId) : nullptr;
    if (!mod) return;
    if (mod->sourceFile != path) linkModule(moduleId, QString(), 0, path);
    else modulesPanel_->setMap(map);
}

void MainWindow::onModuleLibraryAction(const QString& moduleId, const QString& action) {
    if (action == QLatin1String("save")) saveModuleToLibrary(moduleId);
    else if (action == QLatin1String("publish")) publishModule(moduleId);
    else if (action == QLatin1String("pull")) pullModule(moduleId);
    else if (action == QLatin1String("choose-file")) chooseModuleFile(moduleId);
    else if (action.startsWith(QLatin1String("shared-"))) sharedModuleAction(moduleId, action);
}

void MainWindow::publishModule(const QString& moduleId) {
    auto* map = mapView_->currentMap();
    const core::Module* mod = map ? core::findModule(map->sidecar.modules, moduleId) : nullptr;
    if (!mod) return;
    auto module = moduleMapOf(*map, *mod);
    if (!module) return;
    if (const auto link = edit::libraryLink(*mod)) {
        // (A copy: the library may be read again while the window is open.)
        const sync::ServerModule* found = serverLibrary_ ? serverLibrary_->module(link->id) : nullptr;
        const auto sm = found ? std::make_optional(*found) : std::nullopt;
        if (!sm) return;
        PublishModuleDialog dialog(sm->title, link->version, sm->latestVersion, sm->canEdit(), this);
        dialog.setSheets(edit::moduleSheetNames(*module), edit::oneSheetName(*module));
        if (dialog.exec() != QDialog::Accepted) return;
        if (dialog.oneSheet()) edit::putOnOneSheet(*module);
        // Names the version the dialog showed (its docVersion): someone else's save meanwhile is asked about.
        saveModuleMap(std::move(*module), moduleId, sm->title, false, QString(), sm->id, dialog.note(), sm->docVersion);
        return;
    }
    const QString file = libraryFileOf(*mod);
    if (file.isEmpty()) return;
    ConfirmOptions o;
    o.title = tr("Write over %1?").arg(QFileInfo(file).fileName());
    o.removes = tr("What the file holds now is replaced by this module's parts in this layout.");
    o.keeps = tr("Layouts that use it can then update to it.");
    o.confirmLabel = tr("Save");
    o.danger = false;
    if (!confirmModuleLibrary(o)) return;
    auto r = saveload::writeBbm(*module, file);
    if (r.ok) r.ok = saveload::writeModulePlaces(file, *module, &r.error);
    if (!r.ok) {
        QMessageBox::warning(this, tr("Update Module library file"), r.error);
        return;
    }
    linkModule(moduleId, QString(), 0, file);
    statusBar()->showMessage(tr("Saved “%1” over %2").arg(mod->name, QFileInfo(file).fileName()), 5000);
}

// Update from Module library on a live layout: the server puts the version
// in (LibraryApi::applySharedModule), in the layout's room, so everyone gets
// it once however many people pressed Update.
void MainWindow::pullThroughServer(const QString& moduleId, int version) {
    const core::Module* mod = mapView_->currentMap() ? core::findModule(mapView_->currentMap()->sidecar.modules, moduleId) : nullptr;
    if (!mod) return;
    const QString name = mod->name.isEmpty() ? tr("The module") : mod->name;
    sharedLiveApi().applySharedModule(liveLayoutId_, moduleId, version, false, sync::whileAlive(this, [this, moduleId, name](const sync::SharedModuleApplied& a) {
        if (!a.changed) {
            statusBar()->showMessage(tr("“%1” already matches the Module library.").arg(name), 5000);
            return;
        }
        QList<NoticeAction> actions;
        if (a.from > 0) {
            const int from = a.from;
            actions << NoticeAction{ tr("Go Back to Version %1").arg(from), [this, moduleId, from] { applySharedVersion(moduleId, from); }, false };
        }
        actions << NoticeAction{ tr("OK"), {}, true };
        notices_->showNotice(QStringLiteral("module-pulled"), tr("Updated from the Module library"),
                             tr("“%1” is now version %2, for everyone in this layout.").arg(name).arg(a.version), actions);
        notices_->addHelp(QStringLiteral("module-pulled"), QStringLiteral("module.sharedUpdates"));
    }), sync::whileAlive(this, [this](const sync::ServerRefusal& r) {
        QMessageBox::warning(this, tr("Update from Module library"),
                             tr("Couldn't update from the Module library: %1")
                                 .arg(sharedwords::stepRefusal(r, ServerLibrary::refusalText(r))));
    }));
}

bool MainWindow::confirmModuleLibrary(const ConfirmOptions& o) {
    return confirmModuleLibrary_ ? confirmModuleLibrary_(o) : ConfirmDialog::ask(this, o);
}

void MainWindow::pullModule(const QString& moduleId, bool askIfChanged) {
    auto* map = mapView_->currentMap();
    const core::Module* mod = map ? core::findModule(map->sidecar.modules, moduleId) : nullptr;
    if (!mod) return;
    const MapView::HoldUpdates hold(mapView_);
    const QString name = mod->name.isEmpty() ? tr("this module") : mod->name;
    const bool byServer = sharedByServer() && serverLibrary_
                          && liveServer_.toString(QUrl::StripTrailingSlash) == serverLibrary_->server().toString(QUrl::StripTrailingSlash);
    const auto ask = [this, name, askIfChanged, byServer](int version) {
        if (!askIfChanged) return true;
        ConfirmOptions o;
        o.title = version > 0 ? tr("Replace “%1” with version %2?").arg(name).arg(version)
                              : tr("Replace “%1” with the Module library file's parts?").arg(name);
        o.removes = tr("This module was changed in this layout. Those changes are replaced by the Module library's version.");
        // On a live layout the server puts the version in, for everyone at
        // once (two people pressing Update get the parts once). That isn't an
        // undo step: Go back puts the earlier version in again.
        o.keeps = byServer ? tr("Its name, colors and place on the map stay. You can go back to the version it has now.")
                           : tr("Its name, colors and place on the map stay. You can undo this.");
        o.confirmLabel = tr("Update");
        o.danger = false;
        return confirmModuleLibrary(o);
    };
    if (const auto link = edit::libraryLink(*mod)) {
        const sync::ServerModule* sm = serverLibrary_ ? serverLibrary_->module(link->id) : nullptr;
        if (!sm) return;
        const int latest = sm->latestVersion;
        const QString libraryId = link->id;
        const int was = link->version;
        const sync::LibraryApi::Fail failed = sync::whileAlive(this, [this](const sync::ServerRefusal& r) {
            QMessageBox::warning(this, tr("Update from Module library"),
                                 tr("Couldn't update from the Module library: %1").arg(ServerLibrary::refusalText(r)));
        });
        serverLibrary_->api().moduleSnapshot(libraryId, sync::whileAlive(this, [this, moduleId, libraryId, latest, was, ask, byServer](const QByteArray& bytes) {
            QString error;
            std::shared_ptr<core::Map> lib(sync::mapFromModuleSnapshot(bytes, &error).release());
            if (!lib) {
                QMessageBox::warning(this, tr("Update from Module library"), tr("The module from the Module library couldn't be read (%1).").arg(error));
                return;
            }
            auto apply = [this, moduleId, libraryId, latest, lib, byServer] {
                if (byServer && sharedByServer()) pullThroughServer(moduleId, latest);
                else replaceWithLibrary(moduleId, *lib, libraryId, latest);
            };
            if (was <= 0) {
                if (ask(latest)) apply();
                return;
            }
            // Changed in this layout? Compare with the version it was linked at.
            serverLibrary_->api().moduleVersionSnapshot(libraryId, was, sync::whileAlive(this, [this, moduleId, latest, ask, apply](const QByteArray& old) {
                std::unique_ptr<core::Map> then = sync::mapFromModuleSnapshot(old);
                auto* map = mapView_->currentMap();
                const core::Module* m = map ? core::findModule(map->sidecar.modules, moduleId) : nullptr;
                if (!m) return;
                bool changed = true;
                if (then) {
                    parts::placement::fixStaleAreas(*then, parts_);
                    changed = !edit::matchesVersion(edit::batchesOfModule(*then), edit::placedParts(*map, m->memberIds), parts_);
                }
                if (!changed || ask(latest)) apply();
            }), sync::whileAlive(this, [ask, apply, latest](const sync::ServerRefusal&) {
                if (ask(latest)) apply();
            }));
        }), failed);
        return;
    }
    const QString file = libraryFileOf(*mod);
    if (file.isEmpty()) return;
    auto res = saveload::readBbm(file);
    if (!res.ok()) {
        QMessageBox::warning(this, tr("Update from Module library file"), tr("Could not read %1: %2").arg(file, res.error));
        return;
    }
    saveload::readModulePlaces(file, *res.map);
    parts::placement::fixStaleAreas(*res.map, parts_);
    if (edit::matchesVersion(edit::batchesOfModule(*res.map), edit::placedParts(*map, mod->memberIds), parts_)) {
        statusBar()->showMessage(tr("“%1” already matches %2").arg(name, QFileInfo(file).fileName()), 5000);
        return;
    }
    if (!ask(0)) return;
    replaceWithLibrary(moduleId, *res.map, mod->libraryModuleId, mod->libraryVersion);
}

void MainWindow::replaceWithLibrary(const QString& moduleId, core::Map& library, const QString& libraryId, int version) {
    auto* map = mapView_->currentMap();
    const core::Module* mod = map ? core::findModule(map->sidecar.modules, moduleId) : nullptr;
    if (!mod) return;
    parts::placement::fixStaleAreas(library, parts_);
    auto batches = edit::batchesOfModule(library);
    if (batches.empty()) {
        QMessageBox::information(this, tr("Update from Module library"), tr("The Module library's version has no parts."));
        return;
    }
    const auto placed = edit::placedParts(*map, mod->memberIds);
    const edit::Placement placement = edit::alignToPlaced(batches, placed, parts_);
    batches = edit::placeVersion(std::move(batches), placement, parts_);
    const auto sheetFor = edit::sheetForUpdate(*map, mod->memberIds);
    for (auto& batch : batches) batch.targetLayerGuid = sheetFor(batch.layerName);
    const QString name = mod->name;
    // Its table and power come with the version, when the Module library has them.
    const sync::ServerModule* sm = serverLibrary_ && !libraryId.isEmpty() ? serverLibrary_->module(libraryId) : nullptr;
    const core::ModuleSetup setup = sm ? core::setupFromJson(sm->setup) : core::ModuleSetup{};
    if (!setup.empty()) mapView_->undoStack()->beginMacro(tr("Update from Module library"));
    mapView_->undoStack()->push(new edit::ReplaceModulePartsCommand(*map, moduleId, std::move(batches), libraryId, version));
    if (!setup.empty()) {
        if (const core::Module* now = core::findModule(map->sidecar.modules, moduleId))
            mapView_->undoStack()->push(new edit::UpdateModuleCommand(*map, core::withLibrarySetup(*now, setup), tr("Module table and power")));
        mapView_->undoStack()->endMacro();
    }
    mapView_->refreshScene();
    modulesPanel_->setMap(map);
    statusBar()->showMessage(tr("Updated “%1” from the Module library").arg(name), 5000);
}

}  // namespace bld::ui
