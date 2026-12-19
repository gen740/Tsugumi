cmake_minimum_required(VERSION 3.22)
project(TsugumiQt LANGUAGES CXX)

find_package(Qt6 6.9 REQUIRED COMPONENTS Quick QuickControls2 Svg)
find_package(FlatBuffers CONFIG REQUIRED)
find_package(LibArchive REQUIRED)
qt_standard_project_setup(REQUIRES 6.9)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(MSVC)
  add_compile_options(/utf-8)
endif()

set(schema "${CMAKE_CURRENT_SOURCE_DIR}/../../protocol/layout_document.fbs")
set(layout "${CMAKE_CURRENT_BINARY_DIR}/layout_document_generated.h")
add_custom_command(OUTPUT "${layout}"
  COMMAND flatbuffers::flatc --cpp --no-warnings -o "${CMAKE_CURRENT_BINARY_DIR}" "${schema}"
  DEPENDS "${schema}" VERBATIM)

set(wire_geometry "${CMAKE_CURRENT_SOURCE_DIR}/../../util/src/wire_geometry.cc")
if(MSVC)
  set_source_files_properties("${wire_geometry}" PROPERTIES COMPILE_OPTIONS "/fp:strict")
else()
  set_source_files_properties("${wire_geometry}" PROPERTIES COMPILE_OPTIONS "-ffp-contract=off")
endif()

add_library(desktop OBJECT "${wire_geometry}" requests.cc artifacts.cc art.cc library.cc session.cc session.hh workflow.cc workflow.hh "${layout}")
target_include_directories(desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}" ../../util/include)
target_link_libraries(desktop PUBLIC Qt6::Quick Qt6::QuickControls2 Qt6::Svg flatbuffers::flatbuffers LibArchive::LibArchive)
qt_add_resources(desktop screens PREFIX "/" FILES Main.qml Home.qml Sidebar.qml Strip.qml Workflow.qml Chat.qml Panels.qml
    ProjectActions.qml CardNode.qml CanvasBar.qml Ports.qml ActionButton.qml KindIcon.qml AppMenu.qml ResizeHandles.qml Wiring.qml SettingsSheet.qml HostSettings.qml CardFiles.qml CardLog.qml Artifacts.qml grid.svg)
qt_add_resources(desktop translation PREFIX "/" BASE "../shared/i18n" FILES ../shared/i18n/en.json)
qt_add_resources(desktop icon PREFIX "/" BASE "../../docs/assets" FILES ../../docs/assets/tsugumi-icon.svg)
qt_add_executable(tsugumi-qt MACOSX_BUNDLE main.cc)
set_target_properties(tsugumi-qt PROPERTIES
  MACOSX_BUNDLE_BUNDLE_NAME Tsugumi
  MACOSX_BUNDLE_GUI_IDENTIFIER app.tsugumi.Tsugumi.qt)
target_link_libraries(tsugumi-qt PRIVATE desktop)
if(APPLE)
  enable_language(OBJCXX)
  target_sources(tsugumi-qt PRIVATE titlebar.mm)
  target_link_libraries(tsugumi-qt PRIVATE "-framework AppKit")
  set_source_files_properties(titlebar.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
endif()
install(TARGETS tsugumi-qt RUNTIME DESTINATION bin BUNDLE DESTINATION Applications)

option(BUILD_TESTING "Build the offscreen desktop checks" OFF)
if(BUILD_TESTING)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  qt_add_executable(tsugumi-qt-check tests.cc)
  target_link_libraries(tsugumi-qt-check PRIVATE desktop Qt6::Test)
endif()
