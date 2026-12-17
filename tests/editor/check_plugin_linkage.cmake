# Gate 2 (#1053) static-plugin/linkage check:
# 1. The consumer test executable contains exactly one Playground.UI static
#    plugin registration/instance symbol (single Q_IMPORT_QML_PLUGIN).
# 2. libbuilder_editor.a contains no PlaygroundUI symbols: BuilderEditor does
#    not bundle the SDK; the host composition boundary links it once.
#
# Required:
#   -DNM=<nm executable> -DBINARY=<consumer test executable>
#   -DEDITOR_ARCHIVE=<builder_editor static archive>

if(NOT DEFINED NM OR "${NM}" STREQUAL "")
    set(NM nm)
endif()
foreach(required_var IN ITEMS BINARY EDITOR_ARCHIVE)
    if(NOT DEFINED ${required_var} OR "${${required_var}}" STREQUAL "")
        message(FATAL_ERROR "check_plugin_linkage: -D${required_var}=... is required")
    endif()
    if(NOT EXISTS "${${required_var}}")
        message(FATAL_ERROR "check_plugin_linkage: '${${required_var}}' does not exist")
    endif()
endforeach()

function(read_nm out_var file)
    execute_process(
        COMMAND "${NM}" "${file}"
        RESULT_VARIABLE _result
        OUTPUT_VARIABLE _stdout
        ERROR_VARIABLE _stderr)
    if(NOT _result EQUAL 0)
        message(FATAL_ERROR "check_plugin_linkage: nm failed for '${file}': ${_stderr}")
    endif()
    set(${out_var} "${_stdout}" PARENT_SCOPE)
endfunction()

read_nm(binary_symbols "${BINARY}")
string(REPLACE "\n" ";" binary_lines "${binary_symbols}")
set(static_plugin_count 0)
set(plugin_instance_count 0)
foreach(line IN LISTS binary_lines)
    # Defined text symbol lines only; nm formats the address then the type.
    if(line MATCHES "^[0-9a-fA-F]+[ \t]+[TtWw][ \t]+.*qt_static_plugin_Playground_UIPluginv?$")
        math(EXPR static_plugin_count "${static_plugin_count} + 1")
    endif()
    if(line MATCHES "^[0-9a-fA-F]+[ \t]+[TtWw][ \t]+.*qt_plugin_instance_Playground_UIPluginv?$")
        math(EXPR plugin_instance_count "${plugin_instance_count} + 1")
    endif()
endforeach()
message(STATUS "check_plugin_linkage: ${BINARY}: qt_static_plugin_Playground_UIPlugin=${static_plugin_count}, qt_plugin_instance_Playground_UIPlugin=${plugin_instance_count}")
if(NOT static_plugin_count EQUAL 1)
    message(FATAL_ERROR
        "check_plugin_linkage: expected exactly one qt_static_plugin_Playground_UIPlugin "
        "symbol in '${BINARY}', found ${static_plugin_count}")
endif()
if(NOT plugin_instance_count EQUAL 1)
    message(FATAL_ERROR
        "check_plugin_linkage: expected exactly one qt_plugin_instance_Playground_UIPlugin "
        "symbol in '${BINARY}', found ${plugin_instance_count}")
endif()

read_nm(editor_symbols "${EDITOR_ARCHIVE}")
string(FIND "${editor_symbols}" "Playground" _playground_found)
if(NOT _playground_found EQUAL -1)
    string(REPLACE "\n" ";" editor_lines "${editor_symbols}")
    set(_offenders "")
    foreach(line IN LISTS editor_lines)
        if(line MATCHES "Playground")
            list(APPEND _offenders "${line}")
        endif()
    endforeach()
    list(JOIN _offenders "\n  " _offender_text)
    message(FATAL_ERROR
        "check_plugin_linkage: BuilderEditor archive '${EDITOR_ARCHIVE}' bundles "
        "PlaygroundUI symbols:\n  ${_offender_text}")
endif()
message(STATUS "check_plugin_linkage: ${EDITOR_ARCHIVE}: no PlaygroundUI symbols")
