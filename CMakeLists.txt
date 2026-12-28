cmake_minimum_required(VERSION 3.21)
project(cmdeck_shell VERSION 0.1.0 LANGUAGES CXX)

option(CMDECK_SHELL_BUILD_TESTS "Build cmdeck_shell host unit tests" ${PROJECT_IS_TOP_LEVEL})
option(CMDECK_SHELL_WITH_HIGHWAY "Enable Highway SIMD in wc_presenter" ON)

set(CMDECK_SHELL_LIB_SOURCES
    src/command_engine.cpp
    src/input_keymap.cpp
    src/remote_server.cpp
    src/wc_presenter.cpp
)
set(_SHELL_HWY OFF)
if(CMDECK_SHELL_WITH_HIGHWAY AND TARGET hwy)
    set(_SHELL_HWY ON)
    list(APPEND CMDECK_SHELL_LIB_SOURCES src/wc_presenter_highway.cpp)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Generic" OR CMDECK_KERNEL_FREESTANDING)
    list(APPEND CMDECK_SHELL_LIB_SOURCES
        src/ring0_platform_window.cpp
    )
endif()

add_library(cmdeck_shell STATIC ${CMDECK_SHELL_LIB_SOURCES})
add_library(cmdeck::shell ALIAS cmdeck_shell)
target_compile_features(cmdeck_shell PUBLIC cxx_std_20)
target_include_directories(cmdeck_shell PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
target_link_libraries(cmdeck_shell PUBLIC guikit::core guikit::sw guikit::gl cmdeck::kernel)
if(_SHELL_HWY)
    target_link_libraries(cmdeck_shell PRIVATE hwy)
    target_compile_definitions(cmdeck_shell PRIVATE CMDECK_SHELL_WITH_HIGHWAY=1)
    if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(src/wc_presenter_highway.cpp PROPERTIES COMPILE_OPTIONS "/wd4127;/bigobj")
    endif()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Generic" OR CMDECK_KERNEL_FREESTANDING)
    if(COMMAND cmdeck_add_boot_image)
        set(_SHELL_EXTRA_LIBS cmdeck::shell cmdeck::drivers)
        if(TARGET cmdeck_kernel_ecosystem)
            list(APPEND _SHELL_EXTRA_LIBS cmdeck_kernel_ecosystem)
        endif()
        cmdeck_add_boot_image(cmdeck_os
            OUTPUT_NAME "cmdeck_os"
            SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/shell_main.cpp"
            LIBRARIES ${_SHELL_EXTRA_LIBS}
        )
    endif()
else()
    if(CMDECK_SHELL_BUILD_TESTS)
        enable_testing()
        add_executable(test_shell_host tests/test_shell_host.cpp)
        target_link_libraries(test_shell_host PRIVATE cmdeck::shell)
        add_test(NAME test_shell_host COMMAND test_shell_host)
        if(COMMAND keel_enforce_guidelines)
            keel_enforce_guidelines(cmdeck_shell
                SCOPE ALL
                BAN_STL ON
                BAN_RAW_INTS ALL
                BAN_RAW_FLOATS ALL
                BAN_ARITHMETIC_STATIC_CAST ALL
                BAN_VOID_CAST ALL
                ALLOW_STDEXCEPT OFF
                HEADERS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/include"
                SCAN_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src"
                STANDALONE_HEADERS ON
                TEST_NAME test_shell_guidelines_headers
                WARNINGS ON
                WARNINGS_AS_ERRORS OFF
            )
            keel_enforce_guidelines(test_shell_host
                SCOPE ALL
                BAN_STL ON
                BAN_RAW_INTS ALL
                BAN_RAW_FLOATS ALL
                BAN_ARITHMETIC_STATIC_CAST ALL
                BAN_VOID_CAST ALL
                ALLOW_STDEXCEPT OFF
                SCAN_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/tests"
                WARNINGS ON
                WARNINGS_AS_ERRORS OFF
            )
        endif()
    endif()
endif()
