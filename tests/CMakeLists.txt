find_package(Qt6 6.5 REQUIRED COMPONENTS Core)

# On Windows the test executables and the tools they spawn (clangd, clang++)
# find their DLLs/executables through PATH.
if(WIN32)
    find_program(_builder_engine_clangd clangd HINTS "C:/Program Files/LLVM/bin")
    set(_builder_engine_extra_path "")
    if(_builder_engine_clangd)
        get_filename_component(_builder_engine_clangd_dir "${_builder_engine_clangd}" DIRECTORY)
        set(_builder_engine_extra_path "${_builder_engine_clangd_dir};")
    endif()
endif()

function(builder_engine_add_test target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8)
    endif()
    if(WIN32)
        add_test(NAME ${target}
            COMMAND ${CMAKE_COMMAND} -E env
                    "PATH=$<TARGET_FILE_DIR:Qt6::Core>;${_builder_engine_extra_path}$ENV{PATH}"
                    $<TARGET_FILE:${target}>)
    else()
        add_test(NAME ${target} COMMAND ${target})
    endif()
endfunction()

add_executable(BuilderEngineDocumentTests engine/document_tests.cpp)
target_link_libraries(BuilderEngineDocumentTests PRIVATE BuilderEngine::Engine)
builder_engine_add_test(BuilderEngineDocumentTests)

add_executable(BuilderEngineCompletionTests engine/completion_tests.cpp)
target_link_libraries(BuilderEngineCompletionTests PRIVATE BuilderEngine::Engine)
builder_engine_add_test(BuilderEngineCompletionTests)

add_executable(BuilderEngineWorkspaceTests engine/workspace_tests.cpp)
target_link_libraries(BuilderEngineWorkspaceTests PRIVATE BuilderEngine::Engine Threads::Threads)
builder_engine_add_test(BuilderEngineWorkspaceTests)

# Script tests compare the Qt-free implementation byte-for-byte against the
# PG goldens and compile the generated source with the real toolchain.
add_executable(BuilderEngineScriptTests engine/script_tests.cpp)
target_link_libraries(BuilderEngineScriptTests PRIVATE BuilderEngine::Engine Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(BuilderEngineScriptTests PRIVATE
    BUILDER_ENGINE_SCRIPT_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/script")
builder_engine_add_test(BuilderEngineScriptTests)
set_tests_properties(BuilderEngineScriptTests PROPERTIES TIMEOUT 900)

# Compile-only: reports wrapper header errors at their own file and line.
# C++20 like the script build itself.
add_library(BuilderEngineWrapperHeaders OBJECT script/wrapper_headers_tu.cpp)
target_include_directories(BuilderEngineWrapperHeaders PRIVATE
    ${PROJECT_SOURCE_DIR}/src/engine ${PROJECT_SOURCE_DIR}/src/engine/include)
target_compile_features(BuilderEngineWrapperHeaders PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(BuilderEngineWrapperHeaders PRIVATE /utf-8)
endif()

# Toolchain tests use only the public std API (no private headers, no Qt).
add_executable(BuilderEngineToolchainTests engine/toolchain_tests.cpp)
target_link_libraries(BuilderEngineToolchainTests PRIVATE BuilderEngine::Engine Threads::Threads)
if(UNIX)
    add_library(BuilderEngineToolchainArchiveFixture STATIC engine/toolchain_archive_fixture.cpp)
    set_target_properties(BuilderEngineToolchainArchiveFixture PROPERTIES
        OUTPUT_NAME buildertoolchainarchivefixture POSITION_INDEPENDENT_CODE ON)
    add_dependencies(BuilderEngineToolchainTests BuilderEngineToolchainArchiveFixture)
    target_compile_definitions(BuilderEngineToolchainTests PRIVATE
        BUILDER_ENGINE_TOOLCHAIN_ARCHIVE_DIR="$<TARGET_FILE_DIR:BuilderEngineToolchainArchiveFixture>")
    if(CMAKE_DL_LIBS)
        target_link_libraries(BuilderEngineToolchainTests PRIVATE ${CMAKE_DL_LIBS})
    endif()
endif()
builder_engine_add_test(BuilderEngineToolchainTests)
set_tests_properties(BuilderEngineToolchainTests PROPERTIES TIMEOUT 600)

# Language service tests use only the public std API (real clangd).
add_executable(BuilderEngineLanguageTests engine/language_tests.cpp)
target_link_libraries(BuilderEngineLanguageTests PRIVATE BuilderEngine::Engine Threads::Threads)
builder_engine_add_test(BuilderEngineLanguageTests)
set_tests_properties(BuilderEngineLanguageTests PROPERTIES TIMEOUT 300)

# Data-only frame metadata contracts: no runtime library or script execution.
add_executable(BuilderEngineRangeGeometryTests engine/range_geometry_tests.cpp
    engine/raster_coverage_value_proof.cpp)
target_include_directories(BuilderEngineRangeGeometryTests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/engine/include ${BUILDER_ENGINE_GENERATED_INCLUDE_DIR})
add_dependencies(BuilderEngineRangeGeometryTests builder_engine_version)
target_compile_features(BuilderEngineRangeGeometryTests PRIVATE cxx_std_17)
builder_engine_add_test(BuilderEngineRangeGeometryTests)

# The actual wrapper fragments use C++20; keep the public ABI/numeric test
# translation unit C++17. Both run in the one registered data-contract test.
add_library(BuilderEngineRangeGeometryWrapperTests OBJECT engine/range_geometry_wrapper_tests.cpp)
target_include_directories(BuilderEngineRangeGeometryWrapperTests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/engine/include ${PROJECT_SOURCE_DIR}/src/engine)
target_compile_features(BuilderEngineRangeGeometryWrapperTests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(BuilderEngineRangeGeometryWrapperTests PRIVATE /utf-8)
endif()
target_sources(BuilderEngineRangeGeometryTests PRIVATE $<TARGET_OBJECTS:BuilderEngineRangeGeometryWrapperTests>)

add_library(BuilderEngineRasterCoverageWrapperTests OBJECT engine/raster_coverage_wrapper_tests.cpp)
target_include_directories(BuilderEngineRasterCoverageWrapperTests PRIVATE
    ${PROJECT_SOURCE_DIR}/src/engine/include ${PROJECT_SOURCE_DIR}/src/engine)
target_compile_features(BuilderEngineRasterCoverageWrapperTests PRIVATE cxx_std_20)
if(MSVC)
    target_compile_options(BuilderEngineRasterCoverageWrapperTests PRIVATE /utf-8)
endif()
target_sources(BuilderEngineRangeGeometryTests PRIVATE $<TARGET_OBJECTS:BuilderEngineRasterCoverageWrapperTests>)

add_executable(BuilderEngineRuntimeTests engine/runtime_tests.cpp)
target_link_libraries(BuilderEngineRuntimeTests PRIVATE BuilderEngine::Engine BuilderEngine::Runtime Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(BuilderEngineRuntimeTests PRIVATE
    BUILDER_ENGINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    BUILDER_ENGINE_GENERATED_INCLUDE_DIR="${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}")
builder_engine_add_test(BuilderEngineRuntimeTests)
set_tests_properties(BuilderEngineRuntimeTests PROPERTIES TIMEOUT 900)

add_executable(BuilderEngineScriptLanguageTests engine/script_language_tests.cpp)
target_link_libraries(BuilderEngineScriptLanguageTests PRIVATE BuilderEngine::Engine Threads::Threads)
builder_engine_add_test(BuilderEngineScriptLanguageTests)
set_tests_properties(BuilderEngineScriptLanguageTests PROPERTIES TIMEOUT 300)

# Internal platform-layer tests (std-only TUs against private headers).
foreach(_be_pair "process_tests;BuilderEngineProcessTests" "lsp_tests;BuilderEngineLspTests")
    list(GET _be_pair 0 _be_source)
    list(GET _be_pair 1 _be_target)
    add_executable(${_be_target} engine/${_be_source}.cpp)
    target_include_directories(${_be_target} PRIVATE ${PROJECT_SOURCE_DIR}/src/engine)
    target_link_libraries(${_be_target} PRIVATE BuilderEngine::Engine Threads::Threads)
    builder_engine_add_test(${_be_target})
endforeach()
set_tests_properties(BuilderEngineLspTests PROPERTIES TIMEOUT 120)

# Public and platform headers compile with no Qt on the include path.
if(MSVC)
    set(_headers_args)
    foreach(_dir IN LISTS CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES)
        list(APPEND _headers_args "/I${_dir}")
    endforeach()
    add_test(NAME BuilderEnginePolicyHeadersQtFree
        COMMAND ${CMAKE_CXX_COMPILER} /std:c++17 /Zs
                /I${PROJECT_SOURCE_DIR}/src/contracts/include
                /I${PROJECT_SOURCE_DIR}/src/engine/include
                /I${PROJECT_SOURCE_DIR}/src/engine
                /I${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}
                ${_headers_args}
                ${CMAKE_CURRENT_SOURCE_DIR}/policy/headers_tu.cpp)
else()
    add_test(NAME BuilderEnginePolicyHeadersQtFree
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -fsyntax-only
                -I${PROJECT_SOURCE_DIR}/src/contracts/include
                -I${PROJECT_SOURCE_DIR}/src/engine/include
                -I${PROJECT_SOURCE_DIR}/src/engine
                -I${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/policy/headers_tu.cpp)
endif()

# Qt-free sources stay Qt-free (no Qt include, no Qt macro).
add_test(NAME BuilderEnginePolicySourcesQtFree
    COMMAND ${CMAKE_COMMAND} -DROOT=${PROJECT_SOURCE_DIR}
            -P ${CMAKE_CURRENT_SOURCE_DIR}/policy/CheckQtFreeSources.cmake)

# The dependency policy rejects a forbidden link at configure time.
function(builder_engine_add_policy_violation name violation expected)
    add_test(NAME ${name}
        COMMAND ${CMAKE_COMMAND} -DSOURCE=${PROJECT_SOURCE_DIR}
                -DWORK=${CMAKE_CURRENT_BINARY_DIR}/policy-${violation}
                -DVIOLATION=${violation}
                "-DEXPECTED=${expected}"
                "-DPREFIX_PATH=${CMAKE_PREFIX_PATH}" -DQT_DIR=${Qt6_DIR}
                -P ${CMAKE_CURRENT_SOURCE_DIR}/policy/ExpectPolicyViolation.cmake)
endfunction()
builder_engine_add_policy_violation(BuilderEnginePolicyRejectsGuiLink engine-gui
    "Dependency policy \\(GUI\\): BuilderEngineEngine must not depend on Qt6::Gui")
builder_engine_add_policy_violation(BuilderEnginePolicyRejectsRuntimeQtLink runtime-qt
    "Dependency policy \\(ALL\\): BuilderEngineRuntime must not depend on Qt6::Core")
if(BUILDER_ENGINE_BUILD_EDITOR)
    builder_engine_add_policy_violation(BuilderEnginePolicyRejectsEditorWidgets editor-widgets
        "Dependency policy \\(EDITOR\\): BuilderEngineEditor must not depend on Qt6::Widgets")
    builder_engine_add_policy_violation(BuilderEnginePolicyRejectsEditorSdkLink editor-sdk
        "Dependency policy \\(EDITOR\\): BuilderEngineEditor must not depend on Playground::UIQml")
endif()

# Relocated install consumed by a fresh project without source or build tree.
add_test(NAME BuilderEngineInstalledConsumer
    COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${PROJECT_BINARY_DIR}
            -DSOURCE=${PROJECT_SOURCE_DIR}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer
            -DQT_DIR=${Qt6_DIR}
            -DGENERATOR=${CMAKE_GENERATOR}
            -DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}
            -DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}
            -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
            -DCONFIG=$<CONFIG>
            -DCONSUMER=${CMAKE_CURRENT_SOURCE_DIR}/consumer
            -P ${CMAKE_CURRENT_SOURCE_DIR}/consumer/RunInstalledConsumer.cmake)
set_tests_properties(BuilderEngineInstalledConsumer PROPERTIES TIMEOUT 600)

# A throwaway parent project add_subdirectory()s BuilderEngine with its
# tests ON (which also proves no target/ctest name collides with the
# parent's own document_tests target).
add_test(NAME BuilderEngineParentProject
    COMMAND ${CMAKE_COMMAND} -DBE_SOURCE=${PROJECT_SOURCE_DIR}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/parent-project
            -DQT_DIR=${Qt6_DIR}
            -DGENERATOR=${CMAKE_GENERATOR}
            -DGENERATOR_PLATFORM=${CMAKE_GENERATOR_PLATFORM}
            -DGENERATOR_TOOLSET=${CMAKE_GENERATOR_TOOLSET}
            -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
            -DCONFIG=$<CONFIG>
            -P ${CMAKE_CURRENT_SOURCE_DIR}/consumer/RunParentProject.cmake)
set_tests_properties(BuilderEngineParentProject PROPERTIES TIMEOUT 600)

if(BUILDER_ENGINE_BUILD_EDITOR)
    add_subdirectory(editor)
endif()
