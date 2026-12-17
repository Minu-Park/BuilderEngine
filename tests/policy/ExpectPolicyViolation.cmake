# Configures tests/policy/violation with one forbidden link (VIOLATION) and
# expects the dependency policy to reject it with EXPECTED.
file(REMOVE_RECURSE "${WORK}")
execute_process(
    COMMAND ${CMAKE_COMMAND} -S "${SOURCE}/tests/policy/violation" -B "${WORK}"
            -DBUILDER_ENGINE_SOURCE=${SOURCE} -DVIOLATION=${VIOLATION}
            "-DCMAKE_PREFIX_PATH=${PREFIX_PATH}" -DQt6_DIR=${QT_DIR}
    RESULT_VARIABLE result OUTPUT_VARIABLE out ERROR_VARIABLE err)
if(result EQUAL 0)
    message(FATAL_ERROR "Configure succeeded although the project contains violation '${VIOLATION}'")
endif()
# CMake wraps long messages; compare with whitespace collapsed.
string(REGEX REPLACE "[ \t\r\n]+" " " flat_err "${err}")
if(NOT flat_err MATCHES "${EXPECTED}")
    message(FATAL_ERROR "Configure failed for another reason:\n${err}")
endif()
message(STATUS "Policy violation '${VIOLATION}' rejected as expected")
