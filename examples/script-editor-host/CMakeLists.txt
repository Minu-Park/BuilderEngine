# Script editor host example (P4d): a minimal Qt Widgets host that mounts
# Builder.Editor's ScriptEditorView through QQuickWidget, for hand checks
# (IME, accessibility, HiDPI, MDI focus) that offscreen tests cannot cover.
# Built only with BUILDER_ENGINE_BUILD_EDITOR + BUILDER_ENGINE_BUILD_EXAMPLES;
# not installed. Like the editor tests, the example is host composition: it
# links the PlaygroundUI SDK once (single static plugin/theme authority).
find_package(Qt6 6.5 REQUIRED COMPONENTS Gui Qml Quick QuickWidgets Widgets)
find_package(PlaygroundUI CONFIG REQUIRED)
set(CMAKE_AUTOMOC ON)

qt_add_executable(script-editor-host main.cpp)
target_link_libraries(script-editor-host PRIVATE
    BuilderEngine::Editor BuilderEngineEditorplugin
    Playground::UIQml Playground::UI
    Qt6::Widgets Qt6::QuickWidgets Qt6::Quick Qt6::Qml Qt6::Gui)
if(MSVC)
    target_compile_options(script-editor-host PRIVATE /utf-8)
endif()

# Smoke: starts offscreen, opens one editor and quits after the first frames.
if(WIN32)
    add_test(NAME script-editor-host-smoke
        COMMAND ${CMAKE_COMMAND} -E env
                "PATH=$<TARGET_FILE_DIR:Qt6::Core>;${_builder_engine_extra_path}$ENV{PATH}"
                "QT_QPA_PLATFORM=offscreen"
                $<TARGET_FILE:script-editor-host> --smoke)
else()
    add_test(NAME script-editor-host-smoke
        COMMAND script-editor-host --smoke)
    set_tests_properties(script-editor-host-smoke PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endif()
