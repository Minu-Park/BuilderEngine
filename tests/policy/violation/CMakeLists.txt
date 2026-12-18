cmake_minimum_required(VERSION 3.21)
project(BuilderEnginePolicyViolation LANGUAGES CXX)
set(BUILDER_ENGINE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(BUILDER_ENGINE_BUILD_LEGACY OFF CACHE BOOL "" FORCE)
if(VIOLATION STREQUAL "engine-gui")
    add_subdirectory(${BUILDER_ENGINE_SOURCE} builder-engine)
    find_package(Qt6 REQUIRED COMPONENTS Gui)
    target_link_libraries(BuilderEngineEngine PRIVATE Qt6::Gui)  # forbidden
elseif(VIOLATION STREQUAL "editor-widgets")
    set(BUILDER_ENGINE_BUILD_EDITOR ON CACHE BOOL "" FORCE)
    add_subdirectory(${BUILDER_ENGINE_SOURCE} builder-engine)
    find_package(Qt6 REQUIRED COMPONENTS Widgets)
    target_link_libraries(BuilderEngineEditor PRIVATE Qt6::Widgets)  # forbidden
elseif(VIOLATION STREQUAL "runtime-qt")
    add_subdirectory(${BUILDER_ENGINE_SOURCE} builder-engine)
    find_package(Qt6 REQUIRED COMPONENTS Core)
    target_link_libraries(BuilderEngineRuntime PRIVATE Qt6::Core)  # forbidden
elseif(VIOLATION STREQUAL "editor-sdk")
    set(BUILDER_ENGINE_BUILD_EDITOR ON CACHE BOOL "" FORCE)
    add_subdirectory(${BUILDER_ENGINE_SOURCE} builder-engine)
    # Stand-in for the host-owned SDK target; only its name matters here.
    add_library(Playground::UIQml INTERFACE IMPORTED)
    target_link_libraries(BuilderEngineEditor PRIVATE Playground::UIQml)  # forbidden
else()
    message(FATAL_ERROR "Unknown VIOLATION '${VIOLATION}'")
endif()
