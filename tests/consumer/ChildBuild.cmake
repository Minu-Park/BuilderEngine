# Shared by the script-mode consumer tests (RunInstalledConsumer.cmake,
# RunParentProject.cmake): configure, build and locate a nested project with
# the outer build's generator and configuration. Inputs (from the add_test
# command): GENERATOR, GENERATOR_PLATFORM, GENERATOR_TOOLSET, BUILD_TYPE and
# CONFIG (the outer build's $<CONFIG>, empty for an unset single-config type).
#
# Multi-config generators (Visual Studio, Xcode, Ninja Multi-Config) ignore
# CMAKE_BUILD_TYPE, build Debug unless told otherwise and place executables in
# a <Config>/ subdirectory, so every build, install and ctest call passes the
# outer configuration and executables are looked up under it.

set(BE_CHILD_MULTI_CONFIG FALSE)
if(GENERATOR MATCHES "^(Visual Studio|Xcode|Ninja Multi-Config)")
    set(BE_CHILD_MULTI_CONFIG TRUE)
endif()

set(BE_CHILD_CONFIG_ARGS)
set(BE_CHILD_CTEST_CONFIG_ARGS)
if(CONFIG)
    set(BE_CHILD_CONFIG_ARGS --config "${CONFIG}")
    set(BE_CHILD_CTEST_CONFIG_ARGS -C "${CONFIG}")
endif()

# Appends the generator selection of the outer build to a configure command.
function(be_child_generator_args out_var)
    set(args)
    if(GENERATOR)
        list(APPEND args -G "${GENERATOR}")
        if(GENERATOR_PLATFORM)
            list(APPEND args -A "${GENERATOR_PLATFORM}")
        endif()
        if(GENERATOR_TOOLSET)
            list(APPEND args -T "${GENERATOR_TOOLSET}")
        endif()
        if(NOT BE_CHILD_MULTI_CONFIG AND BUILD_TYPE)
            list(APPEND args "-DCMAKE_BUILD_TYPE=${BUILD_TYPE}")
        endif()
    endif()
    set(${out_var} ${args} PARENT_SCOPE)
endfunction()

# Path of executable <name> built in <build_dir>, with the configuration
# subdirectory of a multi-config generator and the Windows suffix.
function(be_child_executable out_var build_dir name)
    set(dir "${build_dir}")
    if(BE_CHILD_MULTI_CONFIG AND CONFIG)
        set(dir "${dir}/${CONFIG}")
    endif()
    set(path "${dir}/${name}")
    if(WIN32)
        set(path "${path}.exe")
    endif()
    set(${out_var} "${path}" PARENT_SCOPE)
endfunction()
