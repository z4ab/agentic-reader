cmake_minimum_required(VERSION 3.25)

# Before project(), so the vcpkg toolchain and MSVC's own default (Debug) see it. FORCE replaces the
# empty value that build folders made without this default have in their cache.
get_property(is_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT is_multi_config AND NOT CMAKE_CONFIGURATION_TYPES AND NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE RelWithDebInfo CACHE STRING "Debug, Release, RelWithDebInfo or MinSizeRel" FORCE)
endif()

# The oldest macOS that the bundled Claude CLI runs on. triplets/ builds the libraries for it too.
# Before project(), which starts vcpkg and checks the compiler.
if(CMAKE_HOST_APPLE)
    set(CMAKE_OSX_DEPLOYMENT_TARGET 13.0 CACHE STRING "Oldest macOS the app runs on")
    set(VCPKG_OVERLAY_TRIPLETS "${CMAKE_CURRENT_SOURCE_DIR}/triplets" CACHE STRING "Triplets that replace vcpkg's own")
endif()

project(agentic-reader VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# The sources are UTF-8. Without this MSVC reads them in the system code page. Not for .rc files:
# their compiler takes another set of options.
if(MSVC)
    add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:/utf-8>)
endif()

# Packages turn this off, because the tests need doctest.
option(BUILD_TESTING "Build the tests" ON)

add_subdirectory(app)
if(BUILD_TESTING)
    enable_testing()
    add_subdirectory(tests)
endif()
