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

# Exactly one static Playground.UI plugin registration in the host binary,
# none inside the editor archive.
add_test(NAME editor_static_plugin_registration
    COMMAND ${CMAKE_COMMAND}
        -DNM=${CMAKE_NM}
        -DBINARY=$<TARGET_FILE:theme_authority_tests>
        -DEDITOR_ARCHIVE=$<TARGET_FILE:BuilderEngineEditor>
        -P ${CMAKE_CURRENT_SOURCE_DIR}/check_plugin_linkage.cmake)
