cmake_minimum_required(VERSION 3.25)

project(visnotepad VERSION 0.0.27 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.10 REQUIRED COMPONENTS Widgets Gui Network PrintSupport)
find_package(KF6SyntaxHighlighting 6.31 REQUIRED)

# Hardening, for the app and the C++ it builds with it (MicroTeX): a memory
# error in a parser is stopped where it would be exploited.
if(MSVC)
    add_compile_options(/guard:cf)
    add_link_options(/guard:cf)
else()
    add_compile_options(-fstack-protector-strong)
    # Checked string and memory calls; they need an optimised build.
    add_compile_options($<$<NOT:$<CONFIG:Debug>>:-U_FORTIFY_SOURCE>
                        $<$<NOT:$<CONFIG:Debug>>:-D_FORTIFY_SOURCE=3>)
    if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_compile_options(-fstack-clash-protection)
        # The tables of function addresses are read-only once the app has started.
        add_link_options(-Wl,-z,relro -Wl,-z,now -Wl,-z,noexecstack)
    endif()
endif()

include(FetchContent)
FetchContent_Declare(
    Corrosion
    GIT_REPOSITORY https://github.com/corrosion-rs/corrosion.git
    # v0.6.1, by commit: a tag can be moved to other code.
    GIT_TAG 1499b14e4906a2890f5cee1547c8848db261753d
)
FetchContent_MakeAvailable(Corrosion)

include(cmake/MicroTeX.cmake)

corrosion_import_crate(MANIFEST_PATH core/Cargo.toml CRATES vn-core CRATE_TYPES staticlib)
corrosion_add_cxxbridge(vn_core_bridge CRATE vn_core FILES lib.rs)

# Everything except main() lives in a static library so tests can link it.
# Encoding guessing is optional: without ICU files that are not UTF-8 open
# in the legacy encoding.
find_package(ICU COMPONENTS uc i18n)

add_library(vn_app STATIC
    src/Commands.cpp
    src/Commands.h
    src/CustomizeColorsDialog.cpp
    src/CustomizeColorsDialog.h
    src/DocumentTab.cpp
    src/DocumentTab.h
    src/Encodings.cpp
    src/Encodings.h
    src/EditorGroup.cpp
    src/EditorGroup.h
    src/EvenSplitter.cpp
    src/EvenSplitter.h
    src/ExternalFiles.cpp
    src/ExternalFiles.h
    src/FigureLightbox.cpp
    src/FigureLightbox.h
    src/InstanceChannel.cpp
    src/InstanceChannel.h
    src/ItemTab.cpp
    src/ItemTab.h
    src/MainWindow.cpp
    src/MainWindow.h
    src/PlainText.cpp
    src/PlainText.h
    src/PreferencesDialog.cpp
    src/PreferencesDialog.h
    src/PrefWidgets.cpp
    src/PrefWidgets.h
    src/TouchScrollArea.cpp
    src/TouchScrollArea.h
    src/SafeWrite.cpp
    src/SafeWrite.h
    src/Session.cpp
    src/Session.h
    src/Settings.cpp
    src/Settings.h
    src/TextFile.cpp
    src/TextFile.h
    src/Theme.cpp
    src/DesktopSettings.cpp
    src/Theme.h
    src/TouchContextMenu.cpp
    src/TouchContextMenu.h
    src/WelcomeView.cpp
    src/WelcomeView.h
    src/editor/DocumentLayout.cpp
    src/editor/DocumentLayout.h
    src/editor/FindBar.cpp
    src/editor/Highlighter.cpp
    src/editor/Highlighter.h
    src/editor/Indentation.cpp
    src/editor/Indentation.h
    src/editor/LineLayout.cpp
    src/editor/LineLayout.h
    src/editor/FindBar.h
    src/editor/ReadControls.cpp
    src/editor/ReadControls.h
    src/editor/Search.cpp
    src/editor/Search.h
    src/editor/TextView.cpp
    src/editor/TextViewTouch.cpp
    src/editor/TextViewFormat.cpp
    src/editor/TableSizePicker.cpp
    src/editor/TableSizePicker.h
    src/editor/TextViewColumns.cpp
    src/editor/TextViewColumns.h
    src/editor/TextViewFollow.cpp
    src/editor/TextViewTable.cpp
    src/editor/TextView.h
    src/layouts/LayoutFolder.cpp
    src/layouts/LayoutFolder.h
    src/layouts/LayoutMenu.cpp
    src/layouts/LayoutMenu.h
    src/layouts/PrintRecords.cpp
    src/layouts/PrintRecords.h
    src/layouts/ReadingLayouts.cpp
    src/layouts/ReadingLayouts.h
    src/pack/Pack.cpp
    src/pack/PackDocument.cpp
    src/pack/Pack.h
    src/pack/PackDocument.h
    src/markdown/BareAlgorithms.cpp
    src/markdown/BareAlgorithms.h
    src/markdown/BlockRenderer.cpp
    src/markdown/BlockRenderer.h
    src/markdown/BlockSpacing.h
    src/markdown/BlockViewer.cpp
    src/markdown/BlockViewer.h
    src/markdown/CodeBar.cpp
    src/markdown/CodeBar.h
    src/markdown/DiagramDrawing.cpp
    src/markdown/DiagramDrawing.h
    src/markdown/FigureBar.cpp
    src/markdown/FigureBar.h
    src/markdown/FigureIndex.cpp
    src/markdown/FigureIndex.h
    src/markdown/PictureLayout.cpp
    src/markdown/PictureLayout.h
    src/markdown/Folding.cpp
    src/markdown/Folding.h
    src/markdown/ImageViewer.cpp
    src/markdown/ViewerTouch.cpp
    src/markdown/ViewerTouch.h
    src/markdown/ImageViewer.h
    src/markdown/Justify.cpp
    src/markdown/Justify.h
    src/markdown/JustifiedText.cpp
    src/markdown/JustifiedText.h
    src/markdown/TableText.cpp
    src/markdown/TableText.h
    src/markdown/MarkdownEditing.cpp
    src/markdown/MarkdownEditing.h
    src/markdown/MarkdownModel.cpp
    src/markdown/MarkdownModel.h
    src/markdown/MathMl.cpp
    src/markdown/MathMl.h
    src/markdown/MathObject.cpp
    src/markdown/MathObject.h
    src/markdown/MathRenderer.cpp
    src/markdown/MathRenderer.h
    src/markdown/ReadFlow.cpp
    src/markdown/ReadFlow.h
    src/markdown/RemoteImages.cpp
    src/markdown/RemoteImages.h
    src/markdown/TableLayout.cpp
    src/markdown/TableLayout.h
    src/markdown/TableCellEditor.cpp
    src/markdown/TableCellEditor.h
    src/markdown/TableToolbar.cpp
    src/markdown/TableToolbar.h
    src/markdown/ZoomBar.cpp
    src/markdown/ZoomBar.h
    src/markdown/VisualView.cpp
    src/markdown/VisualViewCopy.cpp
    src/markdown/VisualViewPictures.cpp
    src/markdown/VisualViewRead.cpp
    src/markdown/VisualView.h
    src/print/MarkdownPrint.cpp
    src/print/MarkdownPrint.h
    src/print/PagePreview.cpp
    src/print/PagePreview.h
    src/print/PrintDialog.cpp
    src/print/PrintDialog.h
    src/print/PrintDialogGroups.cpp
    src/print/PrintDialogParts.h
    src/print/PrintLayout.cpp
    src/print/PrintLayout.h
    src/print/PrintSetCards.cpp
    src/print/PrintSetCards.h
    src/print/PrintSettings.cpp
    src/print/PrintSettings.h
    src/print/ReplacingFile.cpp
    src/print/ReplacingFile.h
)
target_include_directories(vn_app PUBLIC src)

file(GLOB vn_icons RELATIVE ${PROJECT_SOURCE_DIR} CONFIGURE_DEPENDS resources/icons/*.svg)
qt_add_resources(vn_app vn_resources
    PREFIX /vn
    BASE resources
    FILES resources/themes/light-grey-warm.theme resources/app/visnotepad.svg ${vn_icons}
        resources/fonts/Selawik-Regular.ttf resources/fonts/Selawik-Semibold.ttf resources/fonts/Selawik-Bold.ttf
        resources/fonts/Inconsolata-SemiExpanded.ttf resources/fonts/Inconsolata-SemiExpandedBold.ttf
        resources/fonts/lmroman10-regular.otf resources/fonts/lmroman10-bold.otf
        resources/fonts/lmroman10-italic.otf resources/fonts/lmroman10-bolditalic.otf
        resources/fonts/lmmono10-regular.otf
        resources/fonts/VisualNotepadDepth.ttf
)
target_compile_definitions(vn_app PUBLIC VN_VERSION="${PROJECT_VERSION}")
target_link_libraries(vn_app PUBLIC
    Qt6::Widgets
    Qt6::Network
    Qt6::PrintSupport
    KF6::SyntaxHighlighting
    vn_core_bridge
    microtex
)

if(WIN32)
    # SHOpenFolderAndSelectItems and friends (Reveal in File Explorer);
    # the math worker's AppContainer (DeriveAppContainerSidFromAppContainerName).
    target_link_libraries(vn_app PRIVATE shell32 ole32 userenv advapi32)
endif()

if(ICU_FOUND)
    target_compile_definitions(vn_app PUBLIC VN_HAVE_ICU)
    target_link_libraries(vn_app PUBLIC ICU::i18n ICU::uc)
endif()

if(WIN32)
    enable_language(RC)
    set(VN_WIN_RC packaging/windows/visnotepad.rc)
endif()
qt_add_executable(visnotepad WIN32 MACOSX_BUNDLE src/main.cpp ${VN_WIN_RC})
target_link_libraries(visnotepad PRIVATE vn_app)
if(WIN32)
    # Let Qt synthesize mouse events only for unhandled touchscreen input.
    qt_add_resources(visnotepad vn_windows_touch PREFIX "/qt/etc"
                     BASE "packaging/windows" FILES "packaging/windows/qt.conf")
endif()
if(APPLE)
    # A bundle (visnotepad.app); scripts/package_macos.py fills in Qt, the
    # libraries and resources, and makes the disk image.
    set_target_properties(visnotepad PROPERTIES
        MACOSX_BUNDLE_INFO_PLIST ${PROJECT_SOURCE_DIR}/packaging/macos/Info.plist.in
        MACOSX_BUNDLE_BUNDLE_NAME "Visual Notepad"
        MACOSX_BUNDLE_GUI_IDENTIFIER io.github.busfred.visnotepad
        MACOSX_BUNDLE_BUNDLE_VERSION ${PROJECT_VERSION}
        MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION})
endif()

include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()

install(TARGETS visnotepad RUNTIME DESTINATION bin BUNDLE DESTINATION .)
install(DIRECTORY ${VN_MICROTEX_RES_BUILD}/ DESTINATION share/visnotepad/microtex/res)
