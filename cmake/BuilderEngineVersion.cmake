# Writes builder/version.hpp: the release version plus the build identity.
#
# The identity is the version, plus "+g<first 12 hex of HEAD>" when SOURCE_DIR
# is a git checkout, plus "-dirty" when tracked files differ (untracked files
# such as in-tree build directories do not count); without git it is the
# plain version. configure_file rewrites OUTPUT only when the text changes,
# so an unchanged identity does not trigger rebuilds.
#
# Used twice: included at configure time, and run with `cmake -P` before
# every build (target builder_engine_version) so a checkout or commit
# without reconfiguring cannot leave a stale identity behind.
#
# Inputs: SOURCE_DIR, VERSION, TEMPLATE, OUTPUT, optional GIT_EXECUTABLE.
foreach(_be_required SOURCE_DIR VERSION TEMPLATE OUTPUT)
    if(NOT DEFINED ${_be_required})
        message(FATAL_ERROR "BuilderEngineVersion.cmake needs ${_be_required}")
    endif()
endforeach()

set(BUILDER_ENGINE_VERSION "${VERSION}")
set(BUILDER_ENGINE_BUILD_IDENTITY "${VERSION}")
if(NOT GIT_EXECUTABLE)
    find_program(GIT_EXECUTABLE NAMES git)
endif()
# An archive under a different repository must not inherit its identity.
# .git may be a directory or a file (submodules and linked worktrees).
if(GIT_EXECUTABLE AND EXISTS "${SOURCE_DIR}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" rev-parse HEAD
        OUTPUT_VARIABLE _be_git_head
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET
        RESULT_VARIABLE _be_git_head_result)
    if(_be_git_head_result EQUAL 0 AND _be_git_head)
        string(SUBSTRING "${_be_git_head}" 0 12 _be_git_short)
        set(BUILDER_ENGINE_BUILD_IDENTITY "${VERSION}+g${_be_git_short}")
        execute_process(
            COMMAND "${GIT_EXECUTABLE}" -C "${SOURCE_DIR}" status --porcelain --untracked-files=no
            OUTPUT_VARIABLE _be_git_status
            OUTPUT_STRIP_TRAILING_WHITESPACE
            ERROR_QUIET
            RESULT_VARIABLE _be_git_status_result)
        if(_be_git_status_result EQUAL 0 AND _be_git_status)
            string(APPEND BUILDER_ENGINE_BUILD_IDENTITY "-dirty")
        endif()
    endif()
endif()
configure_file("${TEMPLATE}" "${OUTPUT}" @ONLY)
