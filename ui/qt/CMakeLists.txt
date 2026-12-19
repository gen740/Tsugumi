cmake_minimum_required(VERSION 3.22)
project(TsugumiQt LANGUAGES CXX)

find_package(Qt6 6.5 REQUIRED COMPONENTS Quick QuickControls2)
find_package(FlatBuffers CONFIG REQUIRED)
qt_standard_project_setup(REQUIRES 6.5)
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

add_library(desktop OBJECT session.cc session.hh workflow.cc workflow.hh "${layout}")
target_include_directories(desktop PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(desktop PUBLIC Qt6::Quick Qt6::QuickControls2 flatbuffers::flatbuffers)
qt_add_resources(desktop screens PREFIX "/" FILES Main.qml Workflow.qml ActionButton.qml KindIcon.qml grid.svg)
qt_add_resources(desktop translation PREFIX "/" BASE "../shared/i18n" FILES ../shared/i18n/en.json)
qt_add_resources(desktop icon PREFIX "/" BASE "../../docs/assets" FILES ../../docs/assets/tsugumi-icon.svg)
qt_add_executable(tsugumi-qt main.cc)
target_link_libraries(tsugumi-qt PRIVATE desktop)
install(TARGETS tsugumi-qt RUNTIME DESTINATION bin)

option(BUILD_TESTING "Build the offscreen desktop checks" OFF)
if(BUILD_TESTING)
  find_package(Qt6 REQUIRED COMPONENTS Test)
  qt_add_executable(tsugumi-qt-check tests.cc)
  target_link_libraries(tsugumi-qt-check PRIVATE desktop Qt6::Test)
endif()
