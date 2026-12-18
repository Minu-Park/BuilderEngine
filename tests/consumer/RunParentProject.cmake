# Configure, build and discover tests in a throwaway parent project that
# add_subdirectory()s BuilderEngine with its tests ON. The parent also owns
# a `document_tests` target of its own: configure fails if any BuilderEngine
# target or ctest name collides with it (all are BuilderEngine-prefixed).
file(REMOVE_RECURSE "${WORK}")
set(src "${WORK}/src")
set(build "${WORK}/build")
file(MAKE_DIRECTORY "${src}")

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
if(GENERATOR)
    list(APPEND parent_configure -G "${GENERATOR}")
    if(BUILD_TYPE)
        list(APPEND parent_configure "-DCMAKE_BUILD_TYPE=${BUILD_TYPE}")
    endif()
endif()
execute_process(COMMAND ${parent_configure} RESULT_VARIABLE r)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "parent configure failed")
endif()
execute_process(COMMAND ${CMAKE_COMMAND} --build "${build}" --target document_tests RESULT_VARIABLE r)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "parent build failed")
endif()

# BuilderEngine's tests are discovered under the parent build, prefixed.
execute_process(COMMAND ${CMAKE_CTEST_COMMAND} --test-dir "${build}" -N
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

set(parent_exe "${build}/document_tests")
if(WIN32)
    set(parent_exe "${parent_exe}.exe")
endif()
execute_process(COMMAND "${parent_exe}" RESULT_VARIABLE r OUTPUT_VARIABLE out)
if(NOT r EQUAL 0)
    message(FATAL_ERROR "parent executable failed (${r}): ${out}")
endif()
message(STATUS "${out}")
