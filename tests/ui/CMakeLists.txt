# QTest drives the help buttons (keyboard focus, clicks, Esc).
find_package(Qt6 6.8 REQUIRED COMPONENTS Test)

add_executable(bld_ui_tests
    MapViewTest.cpp
    LiveRedrawTest.cpp
    RotateOracleTest.cpp
    ImportPipelineTest.cpp
    ImportReplaceTest.cpp
    ImportLookTest.cpp
    BackgroundPictureTest.cpp
    OriginalFilesTest.cpp
    ImportServerTest.cpp
    AddPartsFromZipTest.cpp
    LDrawMapTest.cpp
    BrickPlacementTest.cpp
    ConnectivityTest.cpp
    FlexMoveTest.cpp
    UpdateCheckTest.cpp
    QtCatalogsTest.cpp
    QtCatalogsShotsTest.cpp
    FuzzRegressionTest.cpp
    VenueLibraryPanelTest.cpp
    VenueDesignerDialogTest.cpp
    PartDifferencesDialogTest.cpp
    MainWindowFileTest.cpp
    ReviewShotsA7Test.cpp
    FileSafetyTest.cpp
    LanguageFitTest.cpp
    LayoutPicturesTest.cpp
    PartCountsTest.cpp
    DamagedFilesTest.cpp
    ReadmeShotsTest.cpp
    ThemeTest.cpp
    SettingsDialogTest.cpp
    HelpButtonTest.cpp
    HelpTextsTest.cpp
    SavedViewsTest.cpp
    ViewsPanelTest.cpp
    PanelDockingTest.cpp
    RenderParityTest.cpp
    LoadingCardTest.cpp
    LayerPanelTest.cpp
    ActiveSheetTest.cpp
    ActiveSheetShotsTest.cpp
    ThemeColorShotsTest.cpp
    ThemeSwitchTest.cpp
    StateColorsTest.cpp
    ToursTest.cpp
    RecentFilesTest.cpp
    FileBackupsTest.cpp
    DialogAnswersTest.cpp
    TouchTest.cpp
    PartsPacksTest.cpp
    HdPacksTest.cpp
    PartsIconSizeTest.cpp
    PartsTooltipTest.cpp
    UiWordingTest.cpp
    SnapFeelTest.cpp
    GridSnapTest.cpp
    SetDragTest.cpp
    SetUpdatesTest.cpp
    ModuleLookTest.cpp
    ModuleSetupTest.cpp
    ModuleEditTest.cpp
    SharedModulesTest.cpp
    SharedKeepTest.cpp
    ModuleSheetsTest.cpp
    ConfirmDialogTest.cpp
    NameMigrationTest.cpp
    BrandNameTest.cpp
    OwnSetsTest.cpp
    RulerDialogTest.cpp
    DialogKeyboardTest.cpp
    AppIconTest.cpp
    PlainWordsTest.cpp
    PlainWordsShotsTest.cpp
    MenuKeysTest.cpp
    ReviewShotsTest.cpp
    SettingsApplyTest.cpp
    SwitchesTest.cpp
    RunTrainsTest.cpp
    RoutesUiTest.cpp
    PlacesUiTest.cpp
    TrainsUiTest.cpp
    CarsUiTest.cpp
    LiveOpsUiTest.cpp
    OpsSessionUiTest.cpp
    SessionCopiesTest.cpp
    PaperworkUiTest.cpp
    StockImportUiTest.cpp
    ShellTest.cpp
    TranslationsTest.cpp
    AboutShotsTest.cpp
)

target_compile_definitions(bld_ui_tests PRIVATE
    BLD_SOURCE_DIR="${CMAKE_SOURCE_DIR}"
    BLD_BINARY_DIR="${CMAKE_BINARY_DIR}"
    BLD_BBM_CORPUS_DIR="${CMAKE_SOURCE_DIR}/fixtures/bbm-corpus"
    BLD_PARTS_LIBRARY_ROOT="${CMAKE_SOURCE_DIR}/parts/BlueBrickParts/parts"
)

target_link_libraries(bld_ui_tests
    PRIVATE
        bld_ui
        bld_import
        bld_edit
        bld_saveload
        bld_parts
        bld_core
        GTest::gtest
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Test
)

# The paperwork test reads its PDFs back with Qt PDF where it is installed
# (else it counts their pages and checks the laid-out boxes).
find_package(Qt6 6.8 QUIET COMPONENTS Pdf)
if(TARGET Qt6::Pdf)
    target_link_libraries(bld_ui_tests PRIVATE Qt6::Pdf)
    target_compile_definitions(bld_ui_tests PRIVATE BLD_HAVE_QT_PDF=1)
endif()

# The website's converter: its library, and the program itself (ImportServerTest).
target_link_libraries(bld_ui_tests PRIVATE bld_import_server_lib)
target_compile_definitions(bld_ui_tests PRIVATE BLD_IMPORT_SERVER_EXE="$<TARGET_FILE:bld_import_server>")
add_dependencies(bld_ui_tests bld_import_server)

gtest_discover_tests(bld_ui_tests
    PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    DISCOVERY_TIMEOUT 60
)
