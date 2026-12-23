add_library(bld_core STATIC
    Map.cpp
    DrawnLimits.h
    DrawnLimits.cpp
    Version.h
    Version.cpp
    QtCatalogs.h
    QtCatalogs.cpp
    NameMigration.h
    NameMigration.cpp
    Ids.h
    PathPlace.h
    PathPlace.cpp
    Geometry.h
    GridSnap.h
    Map.h
    Layer.h
    LayerItem.h
    LayerGrid.h
    LayerBrick.h
    LayerText.h
    LayerArea.h
    LayerRuler.h
    FontSpec.h
    ColorSpec.h
    Brick.h
    Group.h
    TextCell.h
    RulerItem.h
    AnchoredLabel.h
    Module.h
    Route.h
    Train.h
    ModuleLook.h
    ModuleEdit.h
    ModuleSetup.h
    ModuleSetup.cpp
    Places.h
    Places.cpp
    SharedModule.h
    SharedModule.cpp
    Venue.h
    Sidecar.h
    SavedView.h
)

target_include_directories(bld_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(bld_core PUBLIC Qt6::Core Qt6::Gui)
