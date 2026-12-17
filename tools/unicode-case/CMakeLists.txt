cmake_minimum_required(VERSION 3.21)
project(BuilderEngineUnicodeCaseGenerator LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Qt6 6.5 REQUIRED COMPONENTS Core)

add_executable(unicode-case-generator main.cpp)
target_link_libraries(unicode-case-generator PRIVATE Qt6::Core)
