qt_add_executable(bld_app
    main.cpp
)

target_link_libraries(bld_app PRIVATE bld_ui)
target_compile_definitions(bld_app PRIVATE BLD_VERSION="${PROJECT_VERSION}" BLD_CHANNEL="${BLD_CHANNEL}")

set_target_properties(bld_app PROPERTIES
    OUTPUT_NAME "brick-layout-designer"
    WIN32_EXECUTABLE ON
    MACOSX_BUNDLE ON
)

set(_bld_icons "${PROJECT_SOURCE_DIR}/packaging/icons")

if(WIN32)
    # Exe icon + VERSIONINFO (Explorer "Details" tab, SmartScreen, MSI).
    configure_file("${PROJECT_SOURCE_DIR}/packaging/windows/brick-layout-designer.rc.in"
                   "${CMAKE_CURRENT_BINARY_DIR}/brick-layout-designer.rc" @ONLY)
    target_sources(bld_app PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/brick-layout-designer.rc")
endif()

if(APPLE)
    # The .icns is rendered with the other icons (packaging/icons/source/build-icons.sh).
    set(_bld_icns "${_bld_icons}/brick-layout-designer.icns")
    target_sources(bld_app PRIVATE "${_bld_icns}")
    set_source_files_properties("${_bld_icns}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(bld_app PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST "${PROJECT_SOURCE_DIR}/packaging/macos/Info.plist.in"
        MACOSX_BUNDLE_BUNDLE_NAME "Collaborative Brick Layout Designer"
        MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.brick-layout-designer"
        MACOSX_BUNDLE_ICON_FILE "brick-layout-designer.icns"
        MACOSX_BUNDLE_BUNDLE_VERSION "${PROJECT_VERSION}"
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${PROJECT_VERSION_MAJOR}.${PROJECT_VERSION_MINOR}.${PROJECT_VERSION_PATCH}"
        MACOSX_BUNDLE_COPYRIGHT "GPL-3.0; derivative of BlueBrick (c) Alban Nanty and contributors")
endif()

install(TARGETS bld_app
    BUNDLE  DESTINATION .
    RUNTIME DESTINATION "${BLD_INSTALL_BINDIR}")

if(BLD_DEPLOY_QT)
    # Runs windeployqt / macdeployqt / Qt's Linux deployer against the
    # installed binary so the install tree runs without a Qt install.
    # On Windows the MSVC runtime DLLs go beside the app below
    # (InstallRequiredSystemLibraries); without --no-compiler-runtime,
    # windeployqt also added the 25 MB vc_redist.x64.exe, which nothing ran.
    set(_bld_deploy_options "")
    if(WIN32)
        set(_bld_deploy_options DEPLOY_TOOL_OPTIONS --no-compiler-runtime)
    endif()
    qt_generate_deploy_app_script(
        TARGET bld_app
        OUTPUT_SCRIPT _bld_deploy_script
        NO_UNSUPPORTED_PLATFORM_ERROR
        ${_bld_deploy_options})
    if(WIN32)
        # Qt's DLLs beside the .exe (the deploy script defaults to bin/,
        # where Windows doesn't look for them).
        install(CODE "set(QT_DEPLOY_BIN_DIR \"${BLD_INSTALL_BINDIR}\")")
    endif()
    install(SCRIPT "${_bld_deploy_script}")

    if(WIN32)
        # MSVC runtime DLLs app-local, so the zip runs on machines without
        # the VC++ redistributable installed.
        set(CMAKE_INSTALL_SYSTEM_RUNTIME_DESTINATION "${BLD_INSTALL_BINDIR}")
        include(InstallRequiredSystemLibraries)
    endif()
endif()

# Drop the Qt runtime next to the built .exe so double-clicking the
# dev binary works without putting Qt's bin/ on PATH. windeployqt is
# idempotent and incremental, so re-running it on every build is fine
# (and matches what packaging does in CI).
if(WIN32)
    find_program(WINDEPLOYQT_EXE windeployqt HINTS "${Qt6_DIR}/../../../bin")
    if(WINDEPLOYQT_EXE)
        add_custom_command(TARGET bld_app POST_BUILD
            COMMAND "${WINDEPLOYQT_EXE}"
                    --no-translations
                    --no-compiler-runtime
                    "$<TARGET_FILE:bld_app>"
            VERBATIM)
    endif()
endif()

# Headless CLI for dumping .bbm structure without requiring a GUI.
add_executable(bld_inspect bld_inspect.cpp)
target_link_libraries(bld_inspect PRIVATE bld_saveload bld_core Qt6::Core)

# Headless CLI that renders a .bbm to a PNG (uses QT_QPA_PLATFORM=offscreen).
add_executable(bld_render bld_render.cpp)
target_link_libraries(bld_render
    PRIVATE bld_rendering bld_import bld_edit bld_saveload bld_parts bld_core
            Qt6::Core Qt6::Gui Qt6::Widgets)

# Map conversion (.bbm / .ldr / .mpd / .tdl / .ncp) and comparison, as the
# app does it; scripts/bluebrick-oracle/compat.sh checks it against vanilla.
add_executable(bld_convert bld_convert.cpp)
target_link_libraries(bld_convert
    PRIVATE bld_import bld_edit bld_saveload bld_parts bld_core Qt6::Core Qt6::Gui)

# LDraw .ldr/.dat/.mpd -> .bbm importer.
add_executable(bld_ldraw_import bld_ldraw_import.cpp)
target_link_libraries(bld_ldraw_import
    PRIVATE bld_import bld_saveload bld_core Qt6::Core)

# External format (.ldr / .io / .lxf / .lxfml) -> top-down sprite PNG/GIF.
# Wraps the same render pipeline the UI's Tools → Import uses so CI
# pipelines and batch conversions can reach the sprite output without
# launching the desktop app.
add_executable(bld_sprite_gen bld_sprite_gen.cpp)
target_link_libraries(bld_sprite_gen
    PRIVATE bld_import bld_rendering bld_edit bld_parts bld_core
            Qt6::Core Qt6::Gui Qt6::Widgets)

# The website's LDraw / Studio / LDD import, headless (docs/import-server.md):
# exactly the app's Tools › Import and File › Open, in a locked-down process.
add_library(bld_import_server_lib STATIC
    importserver/ImportServer.cpp
    importserver/ImportServer.h
    importserver/Sandbox.cpp
    importserver/Sandbox.h)
target_include_directories(bld_import_server_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(bld_import_server_lib
    PUBLIC bld_import_pipeline bld_import bld_rendering bld_edit bld_saveload bld_parts bld_core
           Qt6::Core Qt6::Gui Qt6::Widgets)
add_executable(bld_import_server bld_import_server.cpp)
target_link_libraries(bld_import_server PRIVATE bld_import_server_lib)
target_compile_definitions(bld_import_server PRIVATE BLD_VERSION="${PROJECT_VERSION}")
set_target_properties(bld_import_server PROPERTIES OUTPUT_NAME "bld-import-server")
# Installed only into the server bundle (packaging/import-server), not with the app.

# Sharp pictures for the old part libraries, from LDraw
# (scripts/hd-parts/README.md). A maintainer's tool: not installed.
add_library(bld_hd_render_lib STATIC
    hdrender/ContactSheet.cpp
    hdrender/HdChecks.cpp
    hdrender/HdLab.h
    hdrender/HdRelief.cpp
    hdrender/HdRelief.h
    hdrender/HdStl.cpp
    hdrender/HdStl.h
    hdrender/HdStuds.cpp
    hdrender/HdStuds.h
    hdrender/HdSvg.cpp
    hdrender/HdSvg.h
    hdrender/HdRender.cpp
    hdrender/HdRender.h)
target_include_directories(bld_hd_render_lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/..)
target_link_libraries(bld_hd_render_lib
    PUBLIC bld_import_pipeline bld_import bld_parts bld_core Qt6::Core Qt6::Gui)
# Only this tool draws SVGs, so Qt SVG stays optional: without it, the parts
# drawn from one fail with that reason.
find_package(Qt6 6.8 QUIET COMPONENTS Svg)
if(TARGET Qt6::Svg)
    target_link_libraries(bld_hd_render_lib PRIVATE Qt6::Svg)
    target_compile_definitions(bld_hd_render_lib PUBLIC BLD_HD_SVG)
endif()
add_executable(bld_hd_render bld_hd_render.cpp)
target_link_libraries(bld_hd_render PRIVATE bld_hd_render_lib)
set_target_properties(bld_hd_render PROPERTIES OUTPUT_NAME "bld-hd-render")

# Headless live-sync client, driven by a script on stdin, for the
# end-to-end test with the web editor (web repo e2e/test/desktopLiveSync.spec.ts).
add_executable(bld_sync_driver bld_sync_driver.cpp)
target_link_libraries(bld_sync_driver PRIVATE bld_sync bld_edit bld_parts bld_track bld_core Qt6::Core Qt6::Gui)
