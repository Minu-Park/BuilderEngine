find_package(Qt6 6.5 REQUIRED COMPONENTS Core)

# On Windows the test executables and the tools they spawn (clangd, clang++)
# find their DLLs/executables through PATH. The legacy CodeEditor test uses
# the same cmake -E env wrapping.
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

add_executable(document_tests engine/document_tests.cpp)
target_link_libraries(document_tests PRIVATE BuilderEngine::Engine)
builder_engine_add_test(document_tests)

add_executable(completion_tests engine/completion_tests.cpp)
target_link_libraries(completion_tests PRIVATE BuilderEngine::Engine)
builder_engine_add_test(completion_tests)

add_executable(workspace_tests engine/workspace_tests.cpp)
target_link_libraries(workspace_tests PRIVATE BuilderEngine::Engine Threads::Threads)
builder_engine_add_test(workspace_tests)

# Script tests compare the Qt-free implementation byte-for-byte against the
# PG goldens and compile the generated source with the real toolchain.
add_executable(script_tests engine/script_tests.cpp)
target_link_libraries(script_tests PRIVATE BuilderEngine::Engine Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(script_tests PRIVATE
    BUILDER_ENGINE_SCRIPT_TEST_DIR="${CMAKE_CURRENT_SOURCE_DIR}/script")
builder_engine_add_test(script_tests)
set_tests_properties(script_tests PROPERTIES TIMEOUT 900)

# Toolchain tests use only the public std API (no private headers, no Qt).
add_executable(toolchain_tests engine/toolchain_tests.cpp)
target_link_libraries(toolchain_tests PRIVATE BuilderEngine::Engine Threads::Threads)
builder_engine_add_test(toolchain_tests)
set_tests_properties(toolchain_tests PROPERTIES TIMEOUT 600)

# Language service tests use only the public std API (real clangd).
add_executable(language_tests engine/language_tests.cpp)
target_link_libraries(language_tests PRIVATE BuilderEngine::Engine Threads::Threads)
builder_engine_add_test(language_tests)
set_tests_properties(language_tests PROPERTIES TIMEOUT 300)

add_executable(runtime_tests engine/runtime_tests.cpp)
target_link_libraries(runtime_tests PRIVATE BuilderEngine::Engine BuilderEngine::Runtime Threads::Threads ${CMAKE_DL_LIBS})
target_compile_definitions(runtime_tests PRIVATE
    BUILDER_ENGINE_SOURCE_DIR="${PROJECT_SOURCE_DIR}"
    BUILDER_ENGINE_GENERATED_INCLUDE_DIR="${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}")
builder_engine_add_test(runtime_tests)
set_tests_properties(runtime_tests PROPERTIES TIMEOUT 900)

add_executable(script_language_tests engine/script_language_tests.cpp)
target_link_libraries(script_language_tests PRIVATE BuilderEngine::Engine Threads::Threads)
builder_engine_add_test(script_language_tests)
set_tests_properties(script_language_tests PROPERTIES TIMEOUT 300)

# Internal platform-layer tests (std-only TUs against private headers).
foreach(t process_tests lsp_tests)
    add_executable(${t} engine/${t}.cpp)
    target_include_directories(${t} PRIVATE ${PROJECT_SOURCE_DIR}/src/engine)
    target_link_libraries(${t} PRIVATE BuilderEngine::Engine Threads::Threads)
    builder_engine_add_test(${t})
endforeach()
set_tests_properties(lsp_tests PROPERTIES TIMEOUT 120)

# Public and platform headers compile with no Qt on the include path.
if(MSVC)
    set(_headers_args)
    foreach(_dir IN LISTS CMAKE_CXX_IMPLICIT_INCLUDE_DIRECTORIES)
        list(APPEND _headers_args "/I${_dir}")
    endforeach()
    add_test(NAME policy_headers_qt_free
        COMMAND ${CMAKE_CXX_COMPILER} /std:c++17 /Zs
                /I${PROJECT_SOURCE_DIR}/src/contracts/include
                /I${PROJECT_SOURCE_DIR}/src/engine/include
                /I${PROJECT_SOURCE_DIR}/src/engine
                /I${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}
                ${_headers_args}
                ${CMAKE_CURRENT_SOURCE_DIR}/policy/headers_tu.cpp)
else()
    add_test(NAME policy_headers_qt_free
        COMMAND ${CMAKE_CXX_COMPILER} -std=c++17 -fsyntax-only
                -I${PROJECT_SOURCE_DIR}/src/contracts/include
                -I${PROJECT_SOURCE_DIR}/src/engine/include
                -I${PROJECT_SOURCE_DIR}/src/engine
                -I${BUILDER_ENGINE_GENERATED_INCLUDE_DIR}
                ${CMAKE_CURRENT_SOURCE_DIR}/policy/headers_tu.cpp)
endif()

# Qt-free sources stay Qt-free (no Qt include, no Qt macro).
add_test(NAME policy_sources_qt_free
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
builder_engine_add_policy_violation(policy_rejects_gui_link engine-gui
    "Dependency policy \\(GUI\\): BuilderEngineEngine must not depend on Qt6::Gui")
builder_engine_add_policy_violation(policy_rejects_runtime_qt_link runtime-qt
    "Dependency policy \\(ALL\\): BuilderEngineRuntime must not depend on Qt6::Core")
if(BUILDER_ENGINE_BUILD_EDITOR)
    builder_engine_add_policy_violation(policy_rejects_editor_widgets editor-widgets
        "Dependency policy \\(EDITOR\\): BuilderEngineEditor must not depend on Qt6::Widgets")
    builder_engine_add_policy_violation(policy_rejects_editor_sdk_link editor-sdk
        "Dependency policy \\(EDITOR\\): BuilderEngineEditor must not depend on Playground::UIQml")
endif()

# Relocated install consumed by a fresh project without source or build tree.
add_test(NAME installed_consumer
    COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${PROJECT_BINARY_DIR}
            -DSOURCE=${PROJECT_SOURCE_DIR}
            -DWORK=${CMAKE_CURRENT_BINARY_DIR}/installed-consumer
            -DQT_DIR=${Qt6_DIR}
            -DGENERATOR=${CMAKE_GENERATOR}
            -DBUILD_TYPE=${CMAKE_BUILD_TYPE}
            -DCONSUMER=${CMAKE_CURRENT_SOURCE_DIR}/consumer
            -P ${CMAKE_CURRENT_SOURCE_DIR}/consumer/RunInstalledConsumer.cmake)
set_tests_properties(installed_consumer PROPERTIES TIMEOUT 600)

# Differential parity against the legacy CodeEditor: only with the legacy
# target. Qt Widgets test target, not part of the Engine.
if(BUILDER_ENGINE_BUILD_LEGACY)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Widgets)
    add_executable(legacy_parity_tests engine/legacy_parity_tests.cpp
        ${PROJECT_SOURCE_DIR}/legacy/CodeEditor/src/CodeEditor/QCodeEditor.h)
    set_target_properties(legacy_parity_tests PROPERTIES AUTOMOC ON)
    target_include_directories(legacy_parity_tests PRIVATE ${PROJECT_SOURCE_DIR}/legacy/CodeEditor/src)
    target_link_libraries(legacy_parity_tests PRIVATE BuilderEngine::Engine Qt6::Widgets)
    builder_engine_add_test(legacy_parity_tests)
    set_tests_properties(legacy_parity_tests PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 300)
endif()

if(BUILDER_ENGINE_BUILD_EDITOR)
    add_subdirectory(editor)
endif()
