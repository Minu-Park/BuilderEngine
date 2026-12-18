cmake_minimum_required(VERSION 3.21)

project(BuilderEngine
    VERSION 0.1.0
    DESCRIPTION "Native authoring engine and Qt Quick editor for Playground processing scripts"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# --- Release version and build identity (single version source of truth) ---
# The CMake project version above is the only version number; releases are
# the matching vX.Y.Z git tags. The build identity is that version plus,
# when this source tree is a git checkout at configure time, the first 12
# hex digits of the commit ("-dirty" appended when tracked files differ;
# untracked files such as in-tree build directories do not count); without
# git it is the plain version. CMAKE_CURRENT_SOURCE_DIR (not the project
# source dir of a parent) keeps this correct under add_subdirectory, where
# BuilderEngine is itself a submodule checkout.
set(BUILDER_ENGINE_VERSION ${PROJECT_VERSION})
set(BUILDER_ENGINE_BUILD_IDENTITY ${BUILDER_ENGINE_VERSION})
find_program(BUILDER_ENGINE_GIT_EXECUTABLE NAMES git)
if(BUILDER_ENGINE_GIT_EXECUTABLE)
    execute_process(
        COMMAND ${BUILDER_ENGINE_GIT_EXECUTABLE} -C ${CMAKE_CURRENT_SOURCE_DIR} rev-parse HEAD
        OUTPUT_VARIABLE _builder_engine_git_head
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _builder_engine_git_head_result)
    if(_builder_engine_git_head_result EQUAL 0 AND _builder_engine_git_head)
        string(SUBSTRING ${_builder_engine_git_head} 0 12 _builder_engine_git_short)
        execute_process(
            COMMAND ${BUILDER_ENGINE_GIT_EXECUTABLE} -C ${CMAKE_CURRENT_SOURCE_DIR} status --porcelain --untracked-files=no
            OUTPUT_VARIABLE _builder_engine_git_status
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
            RESULT_VARIABLE _builder_engine_git_status_result)
        set(BUILDER_ENGINE_BUILD_IDENTITY "${BUILDER_ENGINE_VERSION}+g${_builder_engine_git_short}")
        if(_builder_engine_git_status_result EQUAL 0 AND _builder_engine_git_status)
            string(APPEND BUILDER_ENGINE_BUILD_IDENTITY "-dirty")
        endif()
    endif()
endif()
set(BUILDER_ENGINE_GENERATED_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
configure_file(cmake/version.hpp.in
    ${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}/builder/version.hpp @ONLY)

option(BUILDER_ENGINE_BUILD_TESTS "Build BuilderEngine tests" ${PROJECT_IS_TOP_LEVEL})
option(BUILDER_ENGINE_BUILD_EDITOR
    "Build the BuilderEditor Qt Quick module (needs Qt Gui/Qml/Quick; its tests also need the PlaygroundUI SDK)" OFF)
option(BUILDER_ENGINE_BUILD_LEGACY
    "Build the imported legacy CodeEditor widget (reference only; not installed)" OFF)
option(BUILDER_ENGINE_BUILD_EXAMPLES
    "Build the script editor host example (needs BUILDER_ENGINE_BUILD_EDITOR; not installed)" OFF)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
include(cmake/BuilderEngineDependencyPolicy.cmake)

# Engine dependency boundary (Minu-Park/Playground#1053): Qt Core only, and
# only inside the private platform layer. No Qt GUI/Widgets/Quick/QML.
find_package(Qt6 6.5 REQUIRED COMPONENTS Core)
find_package(Threads REQUIRED)

# --- BuilderEngine::Contracts: std-only public value types -----------------
add_library(BuilderEngineContracts INTERFACE)
add_library(BuilderEngine::Contracts ALIAS BuilderEngineContracts)
set_target_properties(BuilderEngineContracts PROPERTIES EXPORT_NAME Contracts)
target_compile_features(BuilderEngineContracts INTERFACE cxx_std_17)
target_include_directories(BuilderEngineContracts INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/contracts/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)

# --- Document/language core: Qt-free (no Qt include path, no Qt link) ------
add_library(builder_engine_document OBJECT
    src/engine/document/utf.cpp
    src/engine/document/document.cpp
    src/engine/document/dialect.cpp
    src/engine/document/completion.cpp
    src/engine/document/tokenizer.cpp)
target_include_directories(builder_engine_document PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/engine/include>)
target_link_libraries(builder_engine_document PUBLIC BuilderEngineContracts)
if(MSVC)
    target_compile_options(builder_engine_document PRIVATE /utf-8)
endif()

# --- Script language/build core: Qt-free (no Qt include path, no Qt link) ---
add_library(builder_engine_script OBJECT
    src/engine/script/parameter_parser.cpp
    src/engine/script/script_document.cpp
    src/engine/script/script_catalog.cpp
    src/engine/script/script_analysis.cpp
    src/engine/script/script_build.cpp
    src/engine/script/workspace.cpp
    src/engine/script/build_log.cpp
    src/engine/script/wrapper_codegen.cpp
    src/engine/script/wrapper_image_codegen.cpp
    src/engine/script/wrapper_geometry_codegen.cpp
    src/engine/script/wrapper_frame_codegen.cpp)
target_include_directories(builder_engine_script PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/engine/include>
    $<BUILD_INTERFACE:${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/engine)
target_link_libraries(builder_engine_script PUBLIC BuilderEngineContracts)
if(MSVC)
    target_compile_options(builder_engine_script PRIVATE /utf-8)
endif()

# --- Script runtime: Qt-free generated-library loader/invocation -----------
# Links only Contracts, Threads and the platform loader (${CMAKE_DL_LIBS}).
# Isolation and transport stay with the host (see docs/architecture.md).
add_library(builder_engine_runtime OBJECT
    src/engine/runtime/runtime.cpp
    src/engine/runtime/library_loader.cpp)
target_include_directories(builder_engine_runtime PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/engine/include>
    $<BUILD_INTERFACE:${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}>
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src/engine)
target_link_libraries(builder_engine_runtime
    PUBLIC BuilderEngineContracts Threads::Threads ${CMAKE_DL_LIBS})
if(MSVC)
    target_compile_options(builder_engine_runtime PRIVATE /utf-8)
endif()

add_library(BuilderEngineRuntime STATIC
    $<TARGET_OBJECTS:builder_engine_runtime>)
add_library(BuilderEngine::Runtime ALIAS BuilderEngineRuntime)
set_target_properties(BuilderEngineRuntime PROPERTIES EXPORT_NAME Runtime OUTPUT_NAME BuilderEngineRuntime)
target_include_directories(BuilderEngineRuntime PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/engine/include>
    $<BUILD_INTERFACE:${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_link_libraries(BuilderEngineRuntime
    PUBLIC BuilderEngineContracts Threads::Threads ${CMAKE_DL_LIBS})

# --- Private platform layer: Qt Core behind std-only internal headers -------
add_library(builder_engine_platform OBJECT
    src/engine/platform/process.cpp
    src/engine/platform/lsp.cpp
    src/engine/platform/language_service.cpp
    src/engine/platform/library_registry.cpp
    src/engine/platform/toolchain_windows.cpp
    src/engine/platform/build.cpp)
target_include_directories(builder_engine_platform PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/engine>
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/engine/include>)
target_link_libraries(builder_engine_platform PRIVATE Qt6::Core PUBLIC BuilderEngineContracts Threads::Threads)
if(MSVC)
    target_compile_options(builder_engine_platform PRIVATE /utf-8)
endif()

# --- BuilderEngine::Engine: aggregate native consumer target ----------------
add_library(BuilderEngineEngine STATIC
    $<TARGET_OBJECTS:builder_engine_document>
    $<TARGET_OBJECTS:builder_engine_script>
    $<TARGET_OBJECTS:builder_engine_platform>)
add_library(BuilderEngine::Engine ALIAS BuilderEngineEngine)
set_target_properties(BuilderEngineEngine PROPERTIES EXPORT_NAME Engine OUTPUT_NAME BuilderEngine)
target_include_directories(BuilderEngineEngine PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src/engine/include>
    $<BUILD_INTERFACE:${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
# The runtime objects live only in BuilderEngine::Runtime; Engine links
# that target PUBLIC so Engine consumers also get the runtime without a
# second copy of its objects. Qt Core is a link-only dependency of the
# static archive; it never appears in the public include path.
target_link_libraries(BuilderEngineEngine
    PUBLIC BuilderEngineContracts BuilderEngineRuntime
    PRIVATE Qt6::Core Threads::Threads)

builder_engine_forbid(BuilderEngineContracts ALL)
builder_engine_forbid(builder_engine_document ALL)
builder_engine_forbid(builder_engine_script ALL)
builder_engine_forbid(builder_engine_runtime ALL)
builder_engine_forbid(BuilderEngineRuntime ALL)
builder_engine_forbid(BuilderEngineEngine GUI)

# --- BuilderEngine::Editor: Qt Quick presentation (optional) ---------------
# HEADLESS (the default) resolves neither Qt Quick nor the PlaygroundUI SDK.
if(BUILDER_ENGINE_BUILD_EDITOR)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Gui Qml Quick)
    qt_policy(SET QTP0001 NEW)
    add_subdirectory(src/editor)
endif()

# --- Install / export (relocatable) -----------------------------------------
install(TARGETS BuilderEngineContracts BuilderEngineEngine BuilderEngineRuntime
    EXPORT BuilderEngineTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(DIRECTORY src/contracts/include/builder src/engine/include/builder
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES ${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}/builder/version.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/builder)
install(EXPORT BuilderEngineTargets
    NAMESPACE BuilderEngine::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/BuilderEngine)
configure_package_config_file(cmake/BuilderEngineConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/BuilderEngineConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/BuilderEngine)
write_basic_package_version_file(${CMAKE_CURRENT_BINARY_DIR}/BuilderEngineConfigVersion.cmake
    COMPATIBILITY SameMinorVersion)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/BuilderEngineConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/BuilderEngineConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/BuilderEngine)

if(BUILDER_ENGINE_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()

# --- Script editor host example (opt-in, not installed) ---------------------
if(BUILDER_ENGINE_BUILD_EXAMPLES AND NOT BUILDER_ENGINE_BUILD_EDITOR)
    message(FATAL_ERROR
        "BUILDER_ENGINE_BUILD_EXAMPLES requires BUILDER_ENGINE_BUILD_EDITOR=ON "
        "(the example mounts the Builder.Editor QML module)")
endif()
if(BUILDER_ENGINE_BUILD_EXAMPLES)
    enable_testing()
    add_subdirectory(examples/script-editor-host)
endif()

# Legacy CodeEditor, imported verbatim (docs/provenance.md). It stays a
# separate Qt Widgets target outside the Engine boundary and is never
# installed; the dependency policy forbids the Engine from linking it.
if(BUILDER_ENGINE_BUILD_LEGACY)
    # A plain directory-scope variable (the legacy option() reads it), not a
    # cache entry forced into a parent build.
    set(CODEEDITOR_BUILD_TESTS ${BUILDER_ENGINE_BUILD_TESTS})
    add_subdirectory(legacy/CodeEditor)
endif()
