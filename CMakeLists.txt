cmake_minimum_required(VERSION 3.21)

project(BuilderEngine
    VERSION 1.0.0
    DESCRIPTION "Native authoring engine and Qt Quick editor for Playground processing scripts"
    LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# --- Release version and build identity (single version source of truth) ---
# The CMake project version above is the only version number; releases are
# the matching vX.Y.Z git tags. cmake/BuilderEngineVersion.cmake derives the
# build identity (version, plus the commit and a "-dirty" mark for tracked
# changes) and writes builder/version.hpp. It runs at configure time and
# again before every build, so the identity follows commits and checkouts
# without a reconfigure. CMAKE_CURRENT_SOURCE_DIR (not a parent's source
# dir) keeps it correct under add_subdirectory, where BuilderEngine is
# itself a submodule checkout.
find_program(BUILDER_ENGINE_GIT_EXECUTABLE NAMES git)
set(BUILDER_ENGINE_GENERATED_INCLUDE_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)
set(_be_version_args
    -DSOURCE_DIR=${CMAKE_CURRENT_SOURCE_DIR}
    -DVERSION=${PROJECT_VERSION}
    -DTEMPLATE=${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.hpp.in
    -DOUTPUT=${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}/builder/version.hpp
    -DGIT_EXECUTABLE=${BUILDER_ENGINE_GIT_EXECUTABLE})
set(SOURCE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(VERSION ${PROJECT_VERSION})
set(TEMPLATE ${CMAKE_CURRENT_SOURCE_DIR}/cmake/version.hpp.in)
set(OUTPUT ${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}/builder/version.hpp)
set(GIT_EXECUTABLE ${BUILDER_ENGINE_GIT_EXECUTABLE})
include(cmake/BuilderEngineVersion.cmake)
unset(SOURCE_DIR)
unset(VERSION)
unset(TEMPLATE)
unset(OUTPUT)
unset(GIT_EXECUTABLE)
# Always out of date: re-derives the identity before each build; the header
# changes (and dependents rebuild) only when the identity does.
add_custom_target(builder_engine_version
    COMMAND ${CMAKE_COMMAND} ${_be_version_args}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/BuilderEngineVersion.cmake
    BYPRODUCTS ${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}/builder/version.hpp
    COMMENT "Checking the BuilderEngine build identity"
    VERBATIM)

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

# --- Script wrapper headers, embedded as string constants -------------------
# In generated-source order; see src/engine/script/wrapper_codegen.hpp.
set(BUILDER_ENGINE_WRAPPER_HEADERS
    src/engine/script/wrapper/std_headers.hpp
    src/engine/script/wrapper/log_callback.hpp
    src/engine/include/builder/script/runtime_views.inc
    src/engine/script/wrapper/frame_views.hpp
    src/engine/script/wrapper/checkpoint.hpp
    src/engine/script/wrapper/log_stream.hpp
    src/engine/script/wrapper/borrow.hpp
    src/engine/script/wrapper/image.hpp
    src/engine/script/wrapper/geometry.hpp
    src/engine/script/wrapper/frame.hpp
    src/engine/script/wrapper/lifecycle_task.hpp
    src/engine/script/wrapper/exports.hpp
    src/engine/script/wrapper/lifecycle_entry_points.hpp)
set(_be_wrapper_source ${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}/wrapper_headers.cpp)
string(REPLACE ";" "," _be_wrapper_files "${BUILDER_ENGINE_WRAPPER_HEADERS}")
add_custom_command(OUTPUT ${_be_wrapper_source}
    COMMAND ${CMAKE_COMMAND}
        -DHEADERS=${_be_wrapper_files}
        -DOUTPUT=${_be_wrapper_source}
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/EmbedWrapperHeaders.cmake
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    DEPENDS ${BUILDER_ENGINE_WRAPPER_HEADERS} cmake/EmbedWrapperHeaders.cmake
    COMMENT "Embedding the script wrapper headers"
    VERBATIM)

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
    ${_be_wrapper_source})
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

add_dependencies(builder_engine_script builder_engine_version)
add_dependencies(builder_engine_runtime builder_engine_version)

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
install(TARGETS BuilderEngineContracts BuilderEngineRuntime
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
install(TARGETS BuilderEngineEngine
    EXPORT BuilderEngineNativeTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(EXPORT BuilderEngineNativeTargets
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
