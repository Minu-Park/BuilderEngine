file(REMOVE_RECURSE "${WORK}")
execute_process(
    COMMAND ${CMAKE_COMMAND} -S "${SOURCE}/tests/policy/violation" -B "${WORK}"
            -DBUILDER_ENGINE_SOURCE=${SOURCE} -DQt6_DIR=${QT_DIR}
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(result EQUAL 0)
    message(FATAL_ERROR "Configure succeeded although BuilderEngine::Engine links Qt6::Gui")
endif()
if(NOT err MATCHES "Dependency policy \\(GUI\\): BuilderEngineEngine must not depend on Qt6::Gui")
    message(FATAL_ERROR "Configure failed for another reason:\n${err}")
endif()
message(STATUS "Policy violation rejected as expected")
