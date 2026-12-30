find_package(md4c CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(Threads REQUIRED)

# Only the vcpkg port has a CMake package. Poppler itself installs .pc files.
if(DEFINED VCPKG_TOOLCHAIN)
    find_package(unofficial-poppler CONFIG REQUIRED)
    set(POPPLER_TARGET unofficial::poppler::poppler-cpp)
else()
    find_package(PkgConfig REQUIRED)
    # `poppler` gives the core library and, if installed, its headers.
    pkg_check_modules(POPPLER REQUIRED IMPORTED_TARGET poppler-cpp poppler)
    set(POPPLER_TARGET PkgConfig::POPPLER)
endif()

find_package(wxWidgets CONFIG REQUIRED)

# The vcpkg poppler target exports include/poppler. poppler-cpp headers live in
# include/poppler/cpp and are included as <poppler-document.h> (poppler-cpp.pc layout).
find_path(POPPLER_CPP_INCLUDE_DIR poppler-document.h PATH_SUFFIXES poppler/cpp REQUIRED)

# Everything in app/src except main.cpp. Tests link this library too.
add_library(reader_core STATIC
    src/MainFrame.cpp
    src/PathText.cpp
    src/agent/Protocol.cpp
    src/agent/SidecarClient.cpp
    src/chat/ChatList.cpp
    src/chat/ChatPanel.cpp
    src/chat/Citations.cpp
    src/chat/ContextChip.cpp
    src/chat/Markdown.cpp
    src/chat/PermissionDialog.cpp
    src/chat/ReaderContext.cpp
    src/chat/SetupBanner.cpp
    src/chat/ToolFormat.cpp
    src/chat/UsageFormat.cpp
    src/pdf/FindBar.cpp
    src/pdf/HighlightShape.cpp
    src/pdf/LayoutDetect.cpp
    src/pdf/OpenPdf.cpp
    src/pdf/PageCache.cpp
    src/pdf/PageLayout.cpp
    src/pdf/PdfBytes.cpp
    src/pdf/PdfDocument.cpp
    src/pdf/PdfLinks.cpp
    src/pdf/PdfView.cpp
    src/pdf/RenderWorker.cpp
    src/pdf/SearchWorker.cpp
    src/pdf/Selection.cpp
    src/pdf/SelectionLoader.cpp
    src/pdf/TextLayer.cpp
    src/pdf/ViewNav.cpp
    src/project/DownloadDialog.cpp
    src/project/Highlights.cpp
    src/project/Instructions.cpp
    src/project/InstructionsDialog.cpp
    src/project/LinkDownload.cpp
    src/project/Project.cpp
    src/project/ProjectPanel.cpp
    src/project/ProjectTree.cpp
    src/project/SafeFile.cpp
    src/settings/KeyTester.cpp
    src/settings/Settings.cpp
    src/settings/SettingsDialog.cpp
)
target_include_directories(reader_core PUBLIC src)
target_include_directories(reader_core SYSTEM PUBLIC ${POPPLER_CPP_INCLUDE_DIR})
target_compile_definitions(reader_core PRIVATE READER_VERSION="${PROJECT_VERSION}")
target_compile_features(reader_core PUBLIC cxx_std_20)
target_link_libraries(reader_core PUBLIC md4c::md4c-html nlohmann_json::nlohmann_json Threads::Threads ${POPPLER_TARGET} wx::core wx::base wx::html wx::net)

# WIN32: wxIMPLEMENT_APP defines WinMain, not main, on Windows. MACOSX_BUNDLE: macOS gives menus,
# a Dock icon and documents from Finder only to a bundle. Both are ignored elsewhere.
add_executable(agentic-reader WIN32 MACOSX_BUNDLE src/main.cpp)
set_target_properties(agentic-reader PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST ${PROJECT_SOURCE_DIR}/packaging/macos/Info.plist.in)
target_link_libraries(agentic-reader PRIVATE reader_core)
# CMake gives a .manifest source to the linker, which embeds one manifest for all.
if(WIN32)
    target_sources(agentic-reader PRIVATE
        windows/agentic-reader.manifest
        windows/agentic-reader.rc
    )
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    install(TARGETS agentic-reader RUNTIME DESTINATION bin)
endif()
