# Standalone golden generator for the BuilderEngine script layer.
#
# This project is NOT part of the normal BuilderEngine build: it compiles
# the original Playground sources (from -DPLAYGROUND_SOURCE_DIR=<checkout>)
# plus BuilderEngine's legacy CodeEditor, runs them over the fixtures in
# tests/script/fixtures and writes the expected outputs to
# tests/script/golden. See tests/script/golden/README.md.
cmake_minimum_required(VERSION 3.21)

project(BuilderEngineScriptGolden LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)

if(NOT DEFINED PLAYGROUND_SOURCE_DIR OR PLAYGROUND_SOURCE_DIR STREQUAL "")
    message(FATAL_ERROR "Set -DPLAYGROUND_SOURCE_DIR=<Playground checkout> (see tests/script/golden/README.md)")
endif()
get_filename_component(PLAYGROUND_SOURCE_DIR "${PLAYGROUND_SOURCE_DIR}" ABSOLUTE)
get_filename_component(BUILDER_ENGINE_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core Gui Widgets)

set(CODEEDITOR_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${BUILDER_ENGINE_ROOT}/legacy/CodeEditor
                 ${CMAKE_CURRENT_BINARY_DIR}/legacy-codeeditor)

add_executable(script-golden
    main.cpp
    pg_completion_filter_probe.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ParameterParser.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ParameterParser.h
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ScriptWrapperCodegen.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ScriptWrapperCodegen.h
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ScriptWrapperImageCodegen.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ScriptWrapperGeometryCodegen.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ScriptWrapperFrameCodegen.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ScriptBuildLog.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/ScriptBuildLog.h
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/DynamicProcessingCompiler.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Compile/DynamicProcessingCompiler.h
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Language/ScriptDocument.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Language/ScriptDocument.h
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Language/ScriptEditorCatalog.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Language/ScriptEditorCatalog.h
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Language/PlaygroundEditorCapabilities.h
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Language/ScriptLanguageService.cpp
    ${PLAYGROUND_SOURCE_DIR}/src/Script/Language/ScriptLanguageService.h)

target_include_directories(script-golden PRIVATE ${PLAYGROUND_SOURCE_DIR}/src)
target_link_libraries(script-golden PRIVATE CodeEditor::CodeEditor Qt6::Core Qt6::Gui Qt6::Widgets)

if(MSVC)
    target_compile_options(script-golden PRIVATE /utf-8)
endif()
