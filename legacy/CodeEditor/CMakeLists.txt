cmake_minimum_required(VERSION 3.21)

project(CodeEditor
    VERSION 0.2.1
    DESCRIPTION "Reusable Qt C++ editor widget with completion, hover, and diagnostic chrome."
    LANGUAGES CXX
)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)

find_package(Qt6 6.4 REQUIRED COMPONENTS Widgets)
message(STATUS "[CodeEditor] Qt ${Qt6_VERSION} found at ${Qt6_DIR}")

option(CODEEDITOR_BUILD_TESTS "Build focused CodeEditor widget tests." OFF)
if(CODEEDITOR_BUILD_TESTS)
    find_package(Qt6 6.4 REQUIRED COMPONENTS Test)
    if(PROJECT_IS_TOP_LEVEL)
        enable_testing()
    endif()
    message(STATUS "[CodeEditor] CodeEditorTests enabled.")
else()
    message(STATUS "[CodeEditor] CodeEditorTests disabled; set CODEEDITOR_BUILD_TESTS=ON to build them.")
endif()

qt_add_library(CodeEditor STATIC
    src/CodeEditor/CodeEditor.cpp
    src/CodeEditor/LanguageService.h
    src/CodeEditor/QCodeEditor.h
    src/CodeEditor/LibraryRegistry.h
    src/CodeEditor/LibraryRegistry.cpp
    src/CodeEditor/ToolPaths.h
    src/CodeEditor/BuildService.h
    src/CodeEditor/BuildService.cpp
    src/CodeEditor/ClangdLanguageService.h
    src/CodeEditor/ClangdLanguageService.cpp
)
if(WIN32)
    target_sources(CodeEditor PRIVATE
        src/CodeEditor/WindowsToolchain.h
        src/CodeEditor/WindowsToolchain.cpp
    )
endif()
add_library(CodeEditor::CodeEditor ALIAS CodeEditor)

target_compile_features(CodeEditor PUBLIC cxx_std_17)
target_link_libraries(CodeEditor PUBLIC Qt6::Widgets)
target_include_directories(CodeEditor
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>
)

message(STATUS "[CodeEditor] CodeEditor::CodeEditor ${PROJECT_VERSION} enabled as a static widget library.")

find_program(CODEEDITOR_CLANGD_EXECUTABLE clangd
    HINTS
        "C:/Program Files/LLVM/bin"
        "/Library/Developer/CommandLineTools/usr/bin"
        "/usr/bin"
)
if(CODEEDITOR_CLANGD_EXECUTABLE)
    message(STATUS "[CodeEditor] clangd found: ${CODEEDITOR_CLANGD_EXECUTABLE}")
else()
    message(STATUS "[CodeEditor] clangd not found; analysis stays offline until a consumer bundles it.")
endif()
if(CMAKE_CXX_COMPILER)
    message(STATUS "[CodeEditor] C++ compiler for script builds: ${CMAKE_CXX_COMPILER}")
endif()

if(CODEEDITOR_BUILD_TESTS)
    qt_add_executable(CodeEditorTests
        tests/CodeEditorTests.cpp
    )
    target_link_libraries(CodeEditorTests PRIVATE CodeEditor::CodeEditor Qt6::Test Qt6::Widgets)
    set_target_properties(CodeEditorTests PROPERTIES WIN32_EXECUTABLE FALSE)
    set(codeeditor_qtest_dir "${CMAKE_BINARY_DIR}/Testing/QtTest")
    file(MAKE_DIRECTORY "${codeeditor_qtest_dir}")
    set(codeeditor_qtest_output -v1 -o "${codeeditor_qtest_dir}/CodeEditorTests.txt,txt" -o -,txt)
    if(WIN32)
        add_test(NAME CodeEditorTests
            COMMAND ${CMAKE_COMMAND} -E env
                "PATH=$<TARGET_FILE_DIR:Qt6::Core>;$ENV{PATH}"
                "QT_QPA_PLATFORM=offscreen"
                $<TARGET_FILE:CodeEditorTests> ${codeeditor_qtest_output})
    else()
        add_test(NAME CodeEditorTests COMMAND CodeEditorTests ${codeeditor_qtest_output})
        set_tests_properties(CodeEditorTests PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
    endif()
endif()
