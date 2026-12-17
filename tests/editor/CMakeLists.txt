# BuilderEditor tests act as the host composition: they link the installed
# PlaygroundUI SDK once (find_package(PlaygroundUI CONFIG REQUIRED)) next to
# the editor, as Playground or the Workbench will.
find_package(Qt6 6.5 REQUIRED COMPONENTS Gui Qml Quick QuickWidgets Widgets Test)
find_package(PlaygroundUI CONFIG REQUIRED)
set(CMAKE_AUTOMOC ON)

function(builder_editor_add_test target)
    qt_add_executable(${target} ${target}.cpp)
    target_link_libraries(${target} PRIVATE
        BuilderEngine::Editor BuilderEngineEditorplugin
        Playground::UIQml Playground::UI
        Qt6::Widgets Qt6::Quick Qt6::QuickWidgets Qt6::Qml Qt6::Test)
    builder_engine_add_test(${target})
    set_tests_properties(${target} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
endfunction()

# Reconciliation between the QML TextEdit projection and the native document.
builder_editor_add_test(bridge_tests)
# Deterministic per-keystroke work counters (no wall-clock thresholds).
builder_editor_add_test(work_counter_tests)
# One Playground.UI theme authority shared by several QML engines.
builder_editor_add_test(theme_authority_tests)
# Language presentation (P4b2): diagnostics, semantic tokens, decorations,
# palette, member-access/directive keys and clangd teardown (real clangd).
builder_editor_add_test(language_presentation_tests)
# Assistance presentation (P4b3): completion popup, signature help and hover
# tooltips over the engine assistance functions (real clangd).
builder_editor_add_test(assist_presentation_tests)
# Host-owned documents in the bridge (P4c2): attach/detach, coreEdited
# counts, build-diagnostic merging (real clangd for the client slot).
builder_editor_add_test(bridge_attached_tests)
# Script editor model (P4c2): workspace attachment, persistence, console,
# parameters; build slots use a real toolchain and skip without one.
builder_editor_add_test(script_editor_model_tests)
# BuildClient and the model build flow (P4c2) with a real toolchain.
builder_editor_add_test(build_client_tests)
# ScriptEditorView composition (P4c2b): toolbar, tabs, combo, status bar,
# console and the parameters grid over a real build where needed.
builder_editor_add_test(script_editor_view_tests)
# Mount proof (P4d): ScriptEditorView in a Widgets host through QQuickWidget
# (MDI focus/Tab/shortcuts, resize, shutdown, theme, accessibility, large
# documents). Real-build/LanguageClient slots skip without toolchain/clangd.
builder_editor_add_test(mount_tests)
set_tests_properties(mount_tests PROPERTIES TIMEOUT 600)
# Same binary, one slot, QT_SCALE_FACTOR set before QApplication.
if(WIN32)
    add_test(NAME mount_tests_hidpi
        COMMAND ${CMAKE_COMMAND} -E env
                "PATH=$<TARGET_FILE_DIR:Qt6::Core>;${_builder_engine_extra_path}$ENV{PATH}"
                "QT_QPA_PLATFORM=offscreen" "QT_SCALE_FACTOR=2"
                $<TARGET_FILE:mount_tests> hidpiRendersAtDoubleScale)
else()
    add_test(NAME mount_tests_hidpi
        COMMAND mount_tests hidpiRendersAtDoubleScale)
    set_tests_properties(mount_tests_hidpi PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen;QT_SCALE_FACTOR=2" TIMEOUT 120)
endif()

# Exactly one static Playground.UI plugin registration in the host binary,
# none inside the editor archive. On Windows CMAKE_NM is empty and a linked
# executable carries no COFF symbol table, so count the linked definitions
# in the MSVC linker map (every public symbol pulled from the static
# archives) and inspect the editor archive with llvm-nm instead.
set(_builder_engine_plugin_nm "${CMAKE_NM}")
set(_builder_engine_plugin_binary_map "")
if(MSVC)
    find_program(_builder_engine_llvm_nm NAMES llvm-nm
        HINTS "C:/Program Files/LLVM/bin")
    if(_builder_engine_llvm_nm)
        set(_builder_engine_plugin_nm "${_builder_engine_llvm_nm}")
    endif()
    if(NOT _builder_engine_plugin_nm)
        message(FATAL_ERROR
            "editor_static_plugin_registration needs llvm-nm on Windows "
            "(install LLVM or set CMAKE_NM) to inspect the editor archive")
    endif()
    set(_builder_engine_plugin_binary_map
        "-DBINARY_MAP=$<TARGET_FILE_DIR:theme_authority_tests>/theme_authority_tests.map")
    target_link_options(theme_authority_tests PRIVATE
        "/MAP:$<TARGET_FILE_DIR:theme_authority_tests>/theme_authority_tests.map")
endif()
add_test(NAME editor_static_plugin_registration
    COMMAND ${CMAKE_COMMAND}
        -DNM=${_builder_engine_plugin_nm}
        ${_builder_engine_plugin_binary_map}
        -DBINARY=$<TARGET_FILE:theme_authority_tests>
        -DEDITOR_ARCHIVE=$<TARGET_FILE:BuilderEngineEditor>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_plugin_linkage.cmake)
