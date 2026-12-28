add_library(bld_import STATIC
    # LDraw / Studio shared pipeline (parser, library scanner, palette,
    # subfile mesh resolver, top-down rasterizer, BlueBrick-format
    # rasterizer fallback for inline primitives).
    ldraw/LDrawReader.cpp
    StockModel.cpp
    StockModel.h
    ldraw/LDrawReader.h
    ldraw/LDrawColors.cpp
    ldraw/LDrawColors.h
    ldraw/LDrawLibrary.cpp
    ldraw/LDrawLibrary.h
    ldraw/LDrawMeshBuilder.cpp
    ldraw/LDrawMeshBuilder.h
    ldraw/LDrawMeshLoader.cpp
    ldraw/LDrawMeshLoader.h
    ldraw/LDrawPalette.cpp
    ldraw/LDrawPalette.h
    ldraw/LDrawRasterize.cpp
    ldraw/LDrawRasterize.h

    # Studio (.io) — wraps an LDraw model.ldr in a zip alongside thumbs.
    studio/StudioReader.cpp
    studio/StudioReader.h

    # LDD (LEGO Digital Designer) — LXFML reader, .g binary geometry
    # reader, and the ldraw.xml rosetta-stone for mapping LDD design
    # IDs to LDraw equivalents.
    ldd/LDDMatrix.h
    ldd/LDDReader.cpp
    ldd/LDDReader.h
    ldd/LDDGeomReader.cpp
    ldd/LDDGeomReader.h
    ldd/LDDLDrawMapping.cpp
    ldd/LDDLDrawMapping.h
    ldd/LDDAssets.cpp
    ldd/LDDAssets.h
    ldd/LDDMaterials.cpp
    ldd/LDDMaterials.h
    ldd/LDDMeshBuilder.cpp
    ldd/LDDMeshBuilder.h

    # LIF (LEGO Interchange Format) — LDD's packed asset archive.
    lif/LifReader.cpp
    lif/LifReader.h

    # Format-agnostic top-down rasterizer for bld::geom::Mesh.
    mesh/MeshRasterize.cpp
    mesh/MeshRasterize.h

    # What the import dialog can add to that picture: stronger stud outlines
    # and shading for height (the HD part pictures use them too).
    look/ImportLook.cpp
    look/ImportLook.h
    look/LabColor.cpp
    look/LabColor.h
    look/Relief.cpp
    look/Relief.h
    look/StudOutlines.cpp
    look/StudOutlines.h

    # Format-agnostic emission of a BlueBrick library part (sprite +
    # XML metadata + ConnexionList) — used by every importer above as
    # the final step.
    ImportToPart.cpp
    ImportToPart.h

    # GIF89a encoder (Qt only reads GIF) for vanilla-loadable sprites.
    GifWriter.cpp
    GifWriter.h

    # Free connection points of an imported model -> part ConnexionList.
    ImportConnections.cpp
    ImportConnections.h

    # Other layout programs' map formats (BlueBrick-compatible).
    mapformats/FourDBrixMap.cpp
    mapformats/FourDBrixMap.h
    mapformats/LDrawMap.cpp
    mapformats/LDrawMap.h
    mapformats/TrackDesignerMap.cpp
    mapformats/TrackDesignerMap.h

    # Entry and part names, shared by every reader.
    ArchivePath.cpp
    PartName.cpp
    PartName.h
    PartsZip.cpp
    PartsZip.h
    zip/SafeZip.cpp
    zip/ZipWriter.cpp
    zip/ZipWriter.h

    # The native layout file (.bld-layout).
    LayoutFile.cpp
    LayoutFile.h
    LayoutSource.h
    zip/SafeZip.h
    ArchivePath.h
)

target_include_directories(bld_import PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)

# puff.c is zlib's inflater, vendored unchanged: it keeps its own warnings
# (BLD_THIRD_PARTY skips our warning flags) and links into bld_import.
add_library(bld_puff OBJECT zip/puff.c zip/puff.h)
set_target_properties(bld_puff PROPERTIES BLD_THIRD_PARTY ON)
target_link_libraries(bld_import PRIVATE bld_puff)
target_link_libraries(bld_import PUBLIC bld_core bld_geom bld_parts bld_edit bld_saveload bld_track Qt6::Core Qt6::Gui)
