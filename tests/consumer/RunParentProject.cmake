# Configure, build and discover tests in a throwaway parent project that
# add_subdirectory()s BuilderEngine with its tests ON. The parent also owns
# a `document_tests` target of its own: configure fails if any BuilderEngine
# target or ctest name collides with it (all are BuilderEngine-prefixed).
include("${CMAKE_CURRENT_LIST_DIR}/ChildBuild.cmake")
file(REMOVE_RECURSE "${WORK}")
set(src "${WORK}/src")
set(build "${WORK}/build")
file(MAKE_DIRECTORY "${src}")

# Source archives embedded in an unrelated Git project must not inherit that
# project's commit SHA. A linked worktree has a .git file, not a directory.
find_program(_be_test_git NAMES git REQUIRED)
set(_be_fixture "${WORK}/parent-repo")
set(_be_archive "${_be_fixture}/vendor/BuilderEngine")
set(_be_worktree "${WORK}/linked-worktree")
file(MAKE_DIRECTORY "${_be_archive}")
function(_be_fixture_git)
    execute_process(COMMAND "${_be_test_git}" -C "${_be_fixture}" ${ARGV}
        COMMAND_ERROR_IS_FATAL ANY OUTPUT_QUIET)
endfunction()
_be_fixture_git(init -q)
_be_fixture_git(-c user.name=Fixture -c user.email=fixture@example.invalid
    -c commit.gpgSign=false commit -q --allow-empty -m fixture)
_be_fixture_git(worktree add -qd "${_be_worktree}")
execute_process(COMMAND "${_be_test_git}" -C "${_be_fixture}" rev-parse HEAD
    OUTPUT_VARIABLE _be_fixture_sha OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(SUBSTRING "${_be_fixture_sha}" 0 12 _be_fixture_sha)
file(WRITE "${WORK}/identity.in" "@BUILDER_ENGINE_BUILD_IDENTITY@")
function(_be_expect_identity source expected)
    execute_process(COMMAND "${CMAKE_COMMAND}" "-DSOURCE_DIR=${source}" -DVERSION=0.1.2
        "-DTEMPLATE=${WORK}/identity.in" "-DOUTPUT=${WORK}/identity.txt"
        "-DGIT_EXECUTABLE=${_be_test_git}" -P "${BE_SOURCE}/cmake/BuilderEngineVersion.cmake"
        COMMAND_ERROR_IS_FATAL ANY)
    file(READ "${WORK}/identity.txt" actual)
    string(STRIP "${actual}" actual)
    if(NOT actual STREQUAL expected)
        message(FATAL_ERROR "Build identity for ${source}: got '${actual}', expected '${expected}'")
    endif()
endfunction()
_be_expect_identity("${_be_archive}" "0.1.2")
_be_expect_identity("${_be_fixture}" "0.1.2+g${_be_fixture_sha}")
_be_expect_identity("${_be_worktree}" "0.1.2+g${_be_fixture_sha}")

set(parent_cmake [=[
cmake_minimum_required(VERSION 3.21)
project(BuilderEngineParentCheck LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
enable_testing()
set(BUILDER_ENGINE_BUILD_TESTS ON CACHE BOOL "" FORCE)
add_subdirectory("__BE_SOURCE__" builder-engine)
add_executable(document_tests main.cpp)
target_link_libraries(document_tests PRIVATE BuilderEngine::Runtime)
add_test(NAME parent_document_tests_smoke COMMAND document_tests)
]=])
# Not an @VAR@ placeholder: under script-mode CMP0053 OLD, "@BE_SOURCE@" in
# the match argument would itself be expanded and never match.
string(REPLACE "__BE_SOURCE__" "${BE_SOURCE}" parent_cmake "${parent_cmake}")
file(WRITE "${src}/CMakeLists.txt" "${parent_cmake}")
file(WRITE "${src}/main.cpp" [=[
#include "builder/script/runtime.hpp"
#include "builder/version.hpp"

#include <cstdio>
#include <string>

int main() {
    if (!builder::script::isCompatible(builder::kVersion, builder::kBuildIdentity,
                                       builder::kVersion, builder::kBuildIdentity)) {
        return 1;
    }
    builder::script::Runtime runtime;
    if (runtime.isLoaded()) return 2;
    std::printf("parent ok %s %s\n", builder::kVersion, builder::kBuildIdentity);
    return 0;
}
]=])

set(parent_configure ${CMAKE_COMMAND} -S "${src}" -B "${build}" -DQt6_DIR=${QT_DIR})
be_child_generator_args(_generator_args)
list(APPEND parent_configure ${_generator_args})
execute_process(COMMAND ${parent_configure} RESULT_VARIABLE r)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "parent configure failed")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --build "${build}" --target document_tests ${BE_CHILD_CONFIG_ARGS}
    RESULT_VARIABLE r)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "parent build failed")
endif()

# BuilderEngine's tests are discovered under the parent build, prefixed.
execute_process(COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${build}" -N ${BE_CHILD_CTEST_CONFIG_ARGS}
    RESULT_VARIABLE r OUTPUT_VARIABLE listing)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "parent ctest discovery failed")
endif()
foreach(expected BuilderEngineDocumentTests BuilderEngineRuntimeTests BuilderEngineInstalledConsumer parent_document_tests_smoke)
    string(FIND "${listing}" "${expected}" at)
    if(at EQUAL -1)
        message(FATAL_ERROR "parent ctest listing misses ${expected}:\n${listing}")
    endif()
endforeach()

be_child_executable(parent_exe "${build}" document_tests)
execute_process(COMMAND "${parent_exe}" RESULT_VARIABLE r OUTPUT_VARIABLE out)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "parent executable failed (${r}): ${out}")
endif()
message(STATUS "${out}")
