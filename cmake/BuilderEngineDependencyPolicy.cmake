# Forbidden-dependency policy (Minu-Park/Playground#1053 §2).
#   ALL : no Qt at all (document/language core, contracts)
#   GUI : no Qt GUI/Widgets/Quick/QML (Engine aggregate)
#   EDITOR : Qt Quick presentation; no Qt Widgets and no PlaygroundUI link
#            (the host owns the single Playground.UI plugin) (BuilderEditor)
# Every policy also forbids Playground targets, the GraphicsViewer, VTK and
# the legacy CodeEditor widget; ALL and GUI also forbid the BuilderEditor.
# Checked once all targets exist, over the transitive
# LINK_LIBRARIES/INTERFACE_LINK_LIBRARIES closure.

function(_builder_engine_collect target out_var)
    set(seen "")
    set(queue "${target}")
    while(queue)
        list(POP_FRONT queue current)
        if(current IN_LIST seen)
            continue()
        endif()
        list(APPEND seen "${current}")
        if(NOT TARGET "${current}")
            continue()
        endif()
        foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
            get_target_property(links "${current}" ${property})
            if(links)
                foreach(link IN LISTS links)
                    string(REGEX REPLACE "^\\$<LINK_ONLY:(.*)>$" "\\1" link "${link}")
                    if(NOT link MATCHES "^\\$<")
                        list(APPEND queue "${link}")
                    endif()
                endforeach()
            endif()
        endforeach()
    endwhile()
    list(REMOVE_ITEM seen "${target}")
    set(${out_var} "${seen}" PARENT_SCOPE)
endfunction()

function(_builder_engine_check target level)
    _builder_engine_collect(${target} deps)
    # Patterns live here: the deferred call runs in the top-level directory
    # scope, where variables of this file's including directory are not set.
    set(patterns "^Playground" "GraphicsViewer" "^VTK::" "^vtk" "^CodeEditor(::|$)")
    set(editor_patterns "BuilderEngineEditor" "^BuilderEngine::Editor$")
    if(level STREQUAL "ALL")
        # An ALL target may also not pull in any other engine object/static
        # library: each Qt-free core stands alone (in particular the
        # Runtime target's closure contains no document/script/platform
        # objects and no Engine archive).
        list(APPEND patterns ${editor_patterns} "^Qt6?::"
            "^builder_engine_(document|script|platform|runtime)$"
            "^BuilderEngineEngine$" "^BuilderEngine::Engine$")
    elseif(level STREQUAL "GUI")
        list(APPEND patterns ${editor_patterns}
            "^Qt6?::(Gui|Widgets|Quick|Qml|QuickWidgets|QuickControls2|OpenGL|OpenGLWidgets)$")
    elseif(level STREQUAL "EDITOR")
        list(APPEND patterns "^Qt6?::(Widgets|QuickWidgets|OpenGLWidgets)$")
    else()
        message(FATAL_ERROR "Unknown dependency policy level '${level}'")
    endif()
    foreach(dep IN LISTS deps)
        foreach(pattern IN LISTS patterns)
            if(dep MATCHES "${pattern}")
                message(FATAL_ERROR "Dependency policy (${level}): ${target} must not depend on ${dep}")
            endif()
        endforeach()
    endforeach()
    # No Qt include directory may leak into a Qt-free target.
    if(level STREQUAL "ALL")
        foreach(property INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES)
            get_target_property(dirs ${target} ${property})
            if(dirs MATCHES "[Qq]t6")
                message(FATAL_ERROR "Dependency policy (ALL): ${target} has a Qt include directory")
            endif()
        endforeach()
    endif()
endfunction()

function(builder_engine_forbid target level)
    # Deferred arguments are evaluated when the call runs, so bind them now.
    cmake_language(EVAL CODE
        "cmake_language(DEFER DIRECTORY [[${CMAKE_SOURCE_DIR}]] CALL _builder_engine_check [[${target}]] [[${level}]])")
endfunction()
