# Script editor host example (P4d): a minimal Qt Widgets host that mounts
# Builder.Editor's ScriptEditorView through QQuickWidget, for hand checks
# (IME, accessibility, HiDPI, MDI focus) that offscreen tests cannot cover.
# Built only with BUILDER_ENGINE_BUILD_EDITOR + BUILDER_ENGINE_BUILD_EXAMPLES;
# not installed. Like the editor tests, the example is host composition: it
# links the PlaygroundUI SDK once (single static plugin/theme authority).
find_package(Qt6 6.5 REQUIRED COMPONENTS Gui Qml Quick QuickWidgets Widgets)
set(CMAKE_AUTOMOC ON)

qt_add_executable(BuilderEngineScriptEditorHost main.cpp)
target_include_directories(BuilderEngineScriptEditorHost PRIVATE
    ${PROJECT_SOURCE_DIR}/tests/script/host)
target_compile_definitions(BuilderEngineScriptEditorHost PRIVATE
    BUILDER_ENGINE_SCRIPT_HOST_DIR="${PROJECT_SOURCE_DIR}/tests/script/host")
target_link_libraries(BuilderEngineScriptEditorHost PRIVATE
    BuilderEngine::Editor BuilderEngineEditorplugin
    Playground::UIQml Playground::UI
    Qt6::Widgets Qt6::QuickWidgets Qt6::Quick Qt6::Qml Qt6::Gui)
if(MSVC)
    target_compile_options(BuilderEngineScriptEditorHost PRIVATE /utf-8)
endif()

# Smoke: starts offscreen, opens one editor and quits after the first frames.
if(WIN32)
    add_test(NAME BuilderEngineScriptEditorHostSmoke
        COMMAND ${CMAKE_COMMAND} -E env
                "PATH=$<TARGET_FILE_DIR:Qt6::Core>;${_builder_engine_extra_path}$ENV{PATH}"
                "QT_QPA_PLATFORM=offscreen"
                $<TARGET_FILE:BuilderEngineScriptEditorHost> --smoke)
else()
    add_test(NAME BuilderEngineScriptEditorHostSmoke
        COMMAND BuilderEngineScriptEditorHost --smoke)
    set_tests_properties(BuilderEngineScriptEditorHostSmoke PROPERTIES
        ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
endif()
