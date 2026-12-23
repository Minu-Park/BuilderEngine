# Only the standalone editor tests and example mount the installed UI SDK.
# Its version identifies the C++ package, not the set of QML properties.
function(builder_engine_require_playground_ui)
    find_package(PlaygroundUI CONFIG REQUIRED)
    get_filename_component(_ui_qml "${PlaygroundUI_DIR}/../../../qml" ABSOLUTE)
    if(NOT EXISTS "${_ui_qml}/Playground/UI/qmldir")
        message(FATAL_ERROR
            "The selected PlaygroundUI SDK (${PlaygroundUI_DIR}) has no installed Playground.UI QML module. "
            "Install Playground's DesignSystem PluginSDK component.")
    endif()
    if(NOT TARGET Qt6::qmllint)
        message(FATAL_ERROR "The BuilderEditor SDK check needs qmllint from the selected Qt QML development kit.")
    endif()
    get_target_property(_qmllint Qt6::qmllint LOCATION)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E env --unset=QML_IMPORT_PATH --unset=QML2_IMPORT_PATH
            "${_qmllint}" --ignore-settings --bare
            --import error --unresolved-type error --missing-property error
            -I "${_ui_qml}" -I "${QT6_INSTALL_PREFIX}/${QT6_INSTALL_QML}"
            "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/BuilderEditorPlaygroundUI.qml"
        RESULT_VARIABLE _sdk_result
        OUTPUT_VARIABLE _sdk_output
        ERROR_VARIABLE _sdk_error
        TIMEOUT 20)
    if(NOT _sdk_result STREQUAL "0")
        message(FATAL_ERROR
            "The selected PlaygroundUI SDK (${PlaygroundUI_DIR}) cannot provide the QML required by BuilderEditor. "
            "Install a DesignSystem PluginSDK with Ui.SplitView.secondCollapsed and use the same Qt kit.\n"
            "${_sdk_output}${_sdk_error}")
    endif()
endfunction()
