# BuilderEditor: Qt Quick presentation over the native Engine
# (Minu-Park/Playground#1053 §4). It owns layout and editor-specific rendering
# only; the Engine stays the single text, undo and language authority.
#
# The editor imports `Playground.UI` at run time but never links the
# PlaygroundUI SDK: the host composition owns the single static plugin and
# theme authority (the EDITOR dependency policy enforces this).
set(CMAKE_AUTOMOC ON)
set(QT_QML_OUTPUT_DIRECTORY ${PROJECT_BINARY_DIR}/qml)

qt_add_library(BuilderEngineEditor STATIC)
add_library(BuilderEngine::Editor ALIAS BuilderEngineEditor)
set_target_properties(BuilderEngineEditor PROPERTIES EXPORT_NAME Editor OUTPUT_NAME BuilderEditor)
qt_add_qml_module(BuilderEngineEditor
    URI Builder.Editor
    VERSION 1.0
    QML_FILES CodeEditorView.qml ScriptEditorView.qml ParameterSlider.qml
    SOURCES
        CodeDocumentBridge.h CodeDocumentBridge.cpp
        CodeGutter.h CodeGutter.cpp
        CodeHighlighter.h CodeHighlighter.cpp
        CodePalette.h CodePalette.cpp
        CodeDecorations.h CodeDecorations.cpp
        LanguageClient.h LanguageClient.cpp
        WorkerRetirement.h WorkerRetirement.cpp
        BuildClient.h BuildClient.cpp
        ScriptConsoleModel.h ScriptConsoleModel.cpp
        ScriptEditorModel.h ScriptEditorModel.cpp)
target_include_directories(BuilderEngineEditor PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>)
target_link_libraries(BuilderEngineEditor
    PUBLIC BuilderEngine::Engine Qt6::Core Qt6::Gui Qt6::Qml Qt6::Quick)
if(MSVC)
    target_compile_options(BuilderEngineEditor PRIVATE /utf-8)
endif()

builder_engine_forbid(BuilderEngineEditor EDITOR)
builder_engine_forbid(BuilderEngineEditorplugin EDITOR)
