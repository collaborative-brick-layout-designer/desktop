#pragma once

// Models of whole LEGO sets for bld-hd-render: LDraw .mpd and .ldr files,
// such as those of LDraw's Official Model Repository. The old pictures often
// show one building or wagon of a set, so a submodel can be drawn by itself,
// and others (minifigures, a car the old picture doesn't have) left out.
// The files are somebody's download: only read, never written, and bounded.

#include "geom/Mesh.h"
#include "import/ldraw/LDrawLibrary.h"
#include "import/ldraw/LDrawMeshLoader.h"
#include "import/ldraw/LDrawPalette.h"

#include <QByteArray>
#include <QString>
#include <QStringList>

#include <optional>

namespace bld::hdrender {

inline constexpr qint64 kMaxModelBytes = 64LL * 1024 * 1024;

// Who made a model and under which license, as the file's header says.
struct ModelCredit {
    QString file;
    QString author;
    QString license;  // empty when the file doesn't state one
};
ModelCredit creditOf(const QByteArray& model);

// The model's text with the "0 FILE" block `submodel` as the one drawn (the
// first one when empty), and without the lines that place a submodel or part
// named in `without`; with `only`, nothing but what is named there, each where
// the model has it. "name#2" is the second line of the file that places it.
// Nothing, with the reason in *error, when a name isn't in the file: a typo
// must not go unnoticed.
std::optional<QByteArray> pickSubmodels(const QByteArray& model, const QString& submodel, const QStringList& without,
                                        QString* error = nullptr, const QStringList& only = {});

// The model as one mesh in raw LDraw coordinates, as LDrawMeshLoader gives a
// part, so it is placed the same way. Parts too dark for black outlines get
// gray ones. `color` is for what the model leaves to whoever places it (LDraw's
// color 16). Nothing, with the reason in *error, when it can't be read or
// LDraw doesn't have one of its parts.
std::optional<geom::Mesh> meshFromModel(const QByteArray& model, const import::LDrawLibrary& library, import::LDrawMeshLoader& loader,
                                        const import::LDrawPalette& palette, std::optional<int> color = {}, QString* error = nullptr);

}  // namespace bld::hdrender
