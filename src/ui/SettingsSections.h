#pragma once

// The parts of Edit > Settings… that used to be the separate Preferences
// window: editing defaults, the language, starting up, the map's labels,
// parts and folders, and bringing in models. Each control saves the moment
// it changes (as the rest of Settings does) and says what it changed, so
// the window can follow at once.

#include <QString>
#include <QStringList>

#include <functional>

class QFontMetrics;
class QWidget;
class QVBoxLayout;

namespace bld::ui::settings {

enum class Change {
    SnapStep,      // editing/snapStepStuds
    SnapMode,      // editing/snapMode
    StudGrid,      // view/studGrid
    TurnStep,      // editing/rotationStepDegrees
    PaintColor,    // editing/paintColor
    ZoomSpeed,     // general/wheelZoomFactor
    MapLook,       // connection points, module frames and names, venue labels: redraw
    ModuleFolder,  // modules/libraryPath
    PartsList,     // what the Parts panel lists
    Budget,        // budget/defaultInfinite: the counts in the Parts and Used Parts panels
    Notifications, // notifications/systemShow and systemBackgroundOnly
};
using Changed = std::function<void(Change)>;

// A choice's words over as many lines as the window's cards have room for:
// a radio button or a tick box doesn't break its line by itself, and one long
// one made every card wider than the window.
QString onLines(const QString& text, const QFontMetrics& fm);

// Each fills `into` (a Settings card) with its controls.
void addEditing(QVBoxLayout* into, QWidget* parent, const Changed& changed);
void addLanguage(QVBoxLayout* into, QWidget* parent);
void addStartingUp(QVBoxLayout* into, QWidget* parent);
// Saving: how many earlier saves of each file to keep (FileBackups.h).
void addSaving(QVBoxLayout* into, QWidget* parent);
void addMapLabels(QVBoxLayout* into, QWidget* parent, const Changed& changed);
// `openPartsFolders` opens Parts Folders… (left out when empty).
void addParts(QVBoxLayout* into, QWidget* parent, const Changed& changed,
              const std::function<void()>& openPartsFolders);
void addImport(QVBoxLayout* into, QWidget* parent);

// The languages the picker offers: code and name. "" is Match my computer.
struct Language {
    QString code;
    QString name;
};
QList<Language> languages();

// The zoom speeds offered, as the factor one wheel notch zooms by.
inline constexpr double kZoomGentle = 1.1, kZoomNormal = 1.2, kZoomFast = 1.4;

}  // namespace bld::ui::settings
