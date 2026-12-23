include(FetchContent)
include(${CMAKE_SOURCE_DIR}/cmake/BldDownload.cmake)

bld_download(_bld_googletest_archive
    https://github.com/google/googletest/archive/refs/tags/v1.14.0.tar.gz
    SHA256=8ad598c73ad796e0d8280b082cebd82a630d73e73cd3c70057938a6501bba5d7)
FetchContent_Declare(
    googletest
    URL      ${_bld_googletest_archive}
    URL_HASH SHA256=8ad598c73ad796e0d8280b082cebd82a630d73e73cd3c70057938a6501bba5d7
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    # Third-party: its headers are system headers to our tests (no warnings
    # from them), and its own sources build without warnings below.
    SYSTEM
)
set(INSTALL_GTEST OFF CACHE BOOL "" FORCE)
set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(googletest)
if(NOT MSVC)
    foreach(_t gtest gtest_main gmock gmock_main)
        target_compile_options(${_t} PRIVATE -w)
    endforeach()
endif()

include(GoogleTest)
# Enumerate tests when ctest runs rather than as a post-build step, so the
# build doesn't need the Qt DLLs on PATH (Windows) or a sanitizer-clean
# discovery run to succeed.
set(CMAKE_GTEST_DISCOVER_TESTS_DISCOVERY_MODE PRE_TEST)

add_subdirectory(saveload)
add_subdirectory(parts)
add_subdirectory(rendering)
add_subdirectory(track)
add_subdirectory(edit)
add_subdirectory(import)
add_subdirectory(sync)
add_subdirectory(ui)

# ----- End-to-end binaries ------------------------------------------------------
# The shipped GUI binary starts, constructs QApplication and reports the
# configured version (the same check CI runs against every package).
add_test(NAME App.Version COMMAND bld_app --version)
set_tests_properties(App.Version PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_COMMAND_LINE_PARSER_NO_GUI_MESSAGE_BOXES=1"
    PASS_REGULAR_EXPRESSION "^Collaborative Brick Layout Designer ${PROJECT_VERSION}")

# Headless load + render of a real corpus map through the CLI.
if(EXISTS "${CMAKE_SOURCE_DIR}/fixtures/bbm-corpus/tight-corner.bbm")
    add_test(NAME Cli.RenderTightCorner
        COMMAND bld_render
                "${CMAKE_SOURCE_DIR}/fixtures/bbm-corpus/tight-corner.bbm"
                "${CMAKE_CURRENT_BINARY_DIR}/cli-render-tight-corner.png"
                800
                "${CMAKE_SOURCE_DIR}/parts/BlueBrickParts/parts")
    set_tests_properties(Cli.RenderTightCorner PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
        PASS_REGULAR_EXPRESSION "Rendered .* \\(800x[0-9]+\\)")
endif()

# The connection check on a Brick Track Designer export: its set's joints
# pair up and its four track ends are left open.
add_test(NAME Cli.CheckConnectionsYard
    COMMAND bld_render --check-connections "${CMAKE_SOURCE_DIR}/fixtures/btd-layout-parts/Yard.zip")
set_tests_properties(Cli.CheckConnectionsYard PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    PASS_REGULAR_EXPRESSION "21 pairs, 4 open ends, 0 rough pairs")
