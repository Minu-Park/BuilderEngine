cmake_minimum_required(VERSION 3.21)
project(BuilderEnginePolicyViolation LANGUAGES CXX)
set(BUILDER_ENGINE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(${BUILDER_ENGINE_SOURCE} builder-engine)
find_package(Qt6 REQUIRED COMPONENTS Gui)
target_link_libraries(BuilderEngineEngine PRIVATE Qt6::Gui)  # forbidden
