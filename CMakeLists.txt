cmake_minimum_required(VERSION 3.16)
project(nanodbc_c
    VERSION 1.0.0
    DESCRIPTION "C11 ABI wrapper around the nanodbc C++ ODBC library"
    LANGUAGES C CXX
)

include(GNUInstallDirs)

# Default to an optimized build; an empty build type means no optimization flags.
get_property(_nanodbc_c_multi_config GLOBAL PROPERTY GENERATOR_IS_MULTI_CONFIG)
if(NOT CMAKE_BUILD_TYPE AND NOT _nanodbc_c_multi_config AND CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
    message(STATUS "No build type given; defaulting to Release")
endif()

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(BUILD_SHARED_WRAPPER "Build nanodbc_c as a shared library instead of static" OFF)
option(BUILD_TESTING "Build and register tests with CTest" ON)
option(NANODBC_C_BUILD_EXAMPLES "Build the example programs" ON)
option(NANODBC_C_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)
if(CMAKE_SOURCE_DIR STREQUAL PROJECT_SOURCE_DIR)
    set(_nanodbc_c_top_level ON)
else()
    set(_nanodbc_c_top_level OFF)
endif()
option(NANODBC_C_INSTALL "Generate install rules" ${_nanodbc_c_top_level})
set(NANODBC_SOURCE_DIR "" CACHE PATH "Optional path to a vendored nanodbc source directory")
set(NANODBC_TEST_CONN_STR "" CACHE STRING "Optional ODBC connection string passed to test_nanodbc_c via CTest")

if(BUILD_SHARED_WRAPPER)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# ---------------------------------------------------------------------------
# nanodbc: vendored source tree, CMake package, or plain include dir + library
# ---------------------------------------------------------------------------
if(NANODBC_SOURCE_DIR)
    if(NOT EXISTS "${NANODBC_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "NANODBC_SOURCE_DIR does not contain a CMakeLists.txt: ${NANODBC_SOURCE_DIR}")
    endif()
    set(NANODBC_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    set(NANODBC_BUILD_TESTS OFF CACHE BOOL "" FORCE)
    # nanodbc defaults to libc++ when the compiler supports it, which would not
    # link with this wrapper built against the default standard library.
    if(NOT DEFINED NANODBC_FORCE_LIBCXX)
        set(NANODBC_FORCE_LIBCXX OFF CACHE BOOL "Force the use of libc++")
    endif()
    add_subdirectory("${NANODBC_SOURCE_DIR}" nanodbc_vendor_build EXCLUDE_FROM_ALL)
else()
    find_package(nanodbc CONFIG QUIET)
endif()

if(TARGET nanodbc::nanodbc)
    set(NANODBC_TARGET nanodbc::nanodbc)
elseif(TARGET nanodbc)
    set(NANODBC_TARGET nanodbc)
else()
    find_path(NANODBC_INCLUDE_DIR NAMES nanodbc/nanodbc.h)
    find_library(NANODBC_LIBRARY NAMES nanodbc)
    if(NOT NANODBC_INCLUDE_DIR OR NOT NANODBC_LIBRARY)
        message(FATAL_ERROR
            "Could not find nanodbc. Pass -DNANODBC_SOURCE_DIR=/path/to/nanodbc, "
            "-DCMAKE_PREFIX_PATH=/path/to/nanodbc-install, or "
            "-DNANODBC_INCLUDE_DIR=... -DNANODBC_LIBRARY=..."
        )
    endif()
    add_library(nanodbc_imported UNKNOWN IMPORTED)
    set_target_properties(nanodbc_imported PROPERTIES
        IMPORTED_LOCATION "${NANODBC_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${NANODBC_INCLUDE_DIR}"
    )
    set(NANODBC_TARGET nanodbc_imported)
endif()

if(BUILD_SHARED_WRAPPER AND TARGET nanodbc)
    get_target_property(_nanodbc_imported nanodbc IMPORTED)
    if(NOT _nanodbc_imported)
        set_target_properties(nanodbc PROPERTIES POSITION_INDEPENDENT_CODE ON)
    endif()
endif()

# ODBC driver manager (unixODBC / iODBC on POSIX, odbc32 on Windows)
find_package(ODBC QUIET)

# ---------------------------------------------------------------------------
# Library
# ---------------------------------------------------------------------------
if(BUILD_SHARED_WRAPPER)
    set(WRAPPER_LIB_TYPE SHARED)
else()
    set(WRAPPER_LIB_TYPE STATIC)
endif()

add_library(nanodbc_c ${WRAPPER_LIB_TYPE}
    nanodbc_c.h
    nanodbc_c.cpp
    nodbc_c_adapter.h
    nodbc_c_adapter.cpp
)
add_library(nanodbc_c::nanodbc_c ALIAS nanodbc_c)

set_target_properties(nanodbc_c PROPERTIES
    PUBLIC_HEADER nanodbc_c.h
    VERSION ${PROJECT_VERSION}
    SOVERSION ${PROJECT_VERSION_MAJOR}
)

target_include_directories(nanodbc_c
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

# The public header does not expose nanodbc or ODBC, so they are private
# dependencies. (For a static library CMake still propagates them as link-only.)
target_link_libraries(nanodbc_c PRIVATE ${NANODBC_TARGET})

if(TARGET ODBC::ODBC)
    target_link_libraries(nanodbc_c PRIVATE ODBC::ODBC)
elseif(WIN32)
    target_link_libraries(nanodbc_c PRIVATE odbc32)
else()
    target_link_libraries(nanodbc_c PRIVATE odbc)
endif()

if(BUILD_SHARED_WRAPPER)
    target_compile_definitions(nanodbc_c
        PUBLIC NANODBC_C_SHARED
        PRIVATE NANODBC_C_BUILDING
    )
    set_target_properties(nanodbc_c PROPERTIES
        C_VISIBILITY_PRESET hidden
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON
    )
    if(UNIX AND NOT APPLE)
        set(_nanodbc_c_map_file "${CMAKE_CURRENT_SOURCE_DIR}/nanodbc_c.map")
        target_link_options(nanodbc_c PRIVATE "-Wl,--version-script=${_nanodbc_c_map_file}")
        set_property(TARGET nanodbc_c APPEND PROPERTY LINK_DEPENDS "${_nanodbc_c_map_file}")
    endif()
endif()

function(nanodbc_c_set_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 $<$<BOOL:${NANODBC_C_WARNINGS_AS_ERRORS}>:/WX>)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic
            $<$<BOOL:${NANODBC_C_WARNINGS_AS_ERRORS}>:-Werror>)
    endif()
endfunction()

nanodbc_c_set_warnings(nanodbc_c)

# ---------------------------------------------------------------------------
# Install
# ---------------------------------------------------------------------------
if(NANODBC_C_INSTALL)
    # A CMake package export is only possible when nanodbc itself came from an
    # installed package; a vendored or hand-located nanodbc cannot be re-found
    # by consumers.
    set(_nanodbc_c_export_args "")
    get_target_property(_nanodbc_is_imported ${NANODBC_TARGET} IMPORTED)
    if(_nanodbc_is_imported AND NOT NANODBC_TARGET STREQUAL "nanodbc_imported")
        set(_nanodbc_c_export_args EXPORT nanodbc_c_targets)
    endif()

    install(TARGETS nanodbc_c ${_nanodbc_c_export_args}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        PUBLIC_HEADER DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )

    if(_nanodbc_c_export_args)
        include(CMakePackageConfigHelpers)
        set(_nanodbc_c_cmake_dir ${CMAKE_INSTALL_LIBDIR}/cmake/nanodbc_c)
        install(EXPORT nanodbc_c_targets
            NAMESPACE nanodbc_c::
            DESTINATION ${_nanodbc_c_cmake_dir}
        )
        configure_package_config_file(
            cmake/nanodbc_c-config.cmake.in
            ${CMAKE_CURRENT_BINARY_DIR}/nanodbc_c-config.cmake
            INSTALL_DESTINATION ${_nanodbc_c_cmake_dir}
        )
        write_basic_package_version_file(
            ${CMAKE_CURRENT_BINARY_DIR}/nanodbc_c-config-version.cmake
            COMPATIBILITY SameMajorVersion
        )
        install(FILES
            ${CMAKE_CURRENT_BINARY_DIR}/nanodbc_c-config.cmake
            ${CMAKE_CURRENT_BINARY_DIR}/nanodbc_c-config-version.cmake
            DESTINATION ${_nanodbc_c_cmake_dir}
        )
    endif()
endif()

# ---------------------------------------------------------------------------
# Examples
# ---------------------------------------------------------------------------
if(NANODBC_C_BUILD_EXAMPLES)
    add_executable(nanodbc_c_quickstart examples/quickstart.c)
    target_link_libraries(nanodbc_c_quickstart PRIVATE nanodbc_c)
    nanodbc_c_set_warnings(nanodbc_c_quickstart)
endif()

# ---------------------------------------------------------------------------
# Tests
# ---------------------------------------------------------------------------
if(BUILD_TESTING)
    include(CTest)

    add_executable(test_nanodbc_c test_nanodbc_c.c)
    target_link_libraries(test_nanodbc_c PRIVATE nanodbc_c)
    nanodbc_c_set_warnings(test_nanodbc_c)

    # With no connection string configured, the test binary falls back to the
    # NANODBC_TEST_CONN_STR / NODBC_TEST_CONN_STR environment variables, and
    # exits with 77 (reported as "skipped") if neither is set.
    if(NANODBC_TEST_CONN_STR)
        add_test(NAME test_nanodbc_c_odbc COMMAND test_nanodbc_c "${NANODBC_TEST_CONN_STR}")
    else()
        add_test(NAME test_nanodbc_c_odbc COMMAND test_nanodbc_c)
    endif()
    set_tests_properties(test_nanodbc_c_odbc PROPERTIES SKIP_RETURN_CODE 77)

    if(NANODBC_C_BUILD_EXAMPLES AND NANODBC_TEST_CONN_STR)
        add_test(NAME example_quickstart COMMAND nanodbc_c_quickstart "${NANODBC_TEST_CONN_STR}")
        set_tests_properties(example_quickstart PROPERTIES
            PASS_REGULAR_EXPRESSION "3 Linus +-1\\.00 \\(NULL\\)")
    endif()

    if(BUILD_SHARED_WRAPPER AND UNIX AND NOT APPLE)
        find_program(NM_EXECUTABLE NAMES nm)
        if(NM_EXECUTABLE)
            add_test(
                NAME test_nanodbc_c_exported_symbols
                COMMAND "${CMAKE_COMMAND}"
                    -DNM=${NM_EXECUTABLE}
                    -DLIB=$<TARGET_FILE:nanodbc_c>
                    -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/check_exports.cmake"
            )
        endif()
    endif()
endif()
