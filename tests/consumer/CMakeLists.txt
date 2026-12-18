cmake_minimum_required(VERSION 3.21)
project(BuilderEngineConsumer LANGUAGES CXX)
find_package(BuilderEngine 0.1 CONFIG REQUIRED)
add_executable(builder_engine_consumer main.cpp)
target_link_libraries(builder_engine_consumer PRIVATE BuilderEngine::Engine)
# The consumer compile must see no Qt include directory.
get_target_property(_inc BuilderEngine::Engine INTERFACE_INCLUDE_DIRECTORIES)
if(_inc MATCHES "[Qq]t6")
    message(FATAL_ERROR "BuilderEngine::Engine exposes a Qt include directory: ${_inc}")
endif()

# The runtime alone: compiles and links against BuilderEngine::Runtime
# without BuilderEngine::Engine (and therefore without Qt at all).
add_executable(builder_engine_runtime_consumer main_runtime.cpp)
target_link_libraries(builder_engine_runtime_consumer PRIVATE BuilderEngine::Runtime)
get_target_property(_runtime_inc BuilderEngine::Runtime INTERFACE_INCLUDE_DIRECTORIES)
if(_runtime_inc MATCHES "[Qq]t6")
    message(FATAL_ERROR "BuilderEngine::Runtime exposes a Qt include directory: ${_runtime_inc}")
endif()
get_target_property(_runtime_links BuilderEngine::Runtime INTERFACE_LINK_LIBRARIES)
if(_runtime_links MATCHES "BuilderEngine::Engine|Qt6?::")
    message(FATAL_ERROR "BuilderEngine::Runtime must link alone, got interface links: ${_runtime_links}")
endif()
