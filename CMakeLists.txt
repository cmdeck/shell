cmake_minimum_required(VERSION 3.21)
project(cmdeck_shell VERSION 0.1.0 LANGUAGES CXX)

option(CMDECK_SHELL_BUILD_TESTS "Build cmdeck_shell host unit tests" ${PROJECT_IS_TOP_LEVEL})
option(CMDECK_SHELL_WITH_HIGHWAY "Enable Highway SIMD in wc_presenter" ON)

set(CMDECK_SHELL_LIB_SOURCES
    src/deck_workbench.cpp
    src/input_keymap.cpp
    src/remote_server.cpp
    src/shell_utils.cpp
    src/wc_presenter.cpp
    src/views/chrome/deck_status_bar.cpp
    src/views/chrome/nav_rail.cpp
    src/views/modals/power_modal.cpp
    src/views/modals/script_run_modal.cpp
    src/views/modals/shortcut_editor_modal.cpp
    src/views/pages/commander_page.cpp
    src/views/pages/hardware_page.cpp
    src/views/pages/ide_page.cpp
    src/views/pages/inspector_page.cpp
    src/views/pages/processes_page.cpp
    src/views/pages/running_app_page.cpp
    src/views/pages/settings_page.cpp
    src/views/pages/shortcuts_page.cpp
    src/views/pages/terminal_page.cpp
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
target_include_directories(cmdeck_shell
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(cmdeck_shell PUBLIC
    guikit::core
    guikit::plot
    guikit::signal
    guikit::inspector
    guikit::sw
    guikit::gl
    cmdeck::inspector_core
    cmdeck::commander_core
    cmdeck::kernel
)
if(TARGET numkit::ide_core)
    target_link_libraries(cmdeck_shell PRIVATE numkit::ide_core)
    target_compile_definitions(cmdeck_shell PRIVATE CMDECK_SHELL_HAS_IDE=1)
endif()
if(_SHELL_HWY)
    target_link_libraries(cmdeck_shell PRIVATE hwy)
    target_compile_definitions(cmdeck_shell PRIVATE CMDECK_SHELL_WITH_HIGHWAY=1)
    if(MSVC AND NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
        set_source_files_properties(src/wc_presenter_highway.cpp PROPERTIES COMPILE_OPTIONS "/wd4127;/bigobj")
    endif()
endif()

if(TARGET numkit::m_lang AND TARGET numkit::os AND TARGET numkit::math AND TARGET numkit::str AND TARGET numkit::linalg)
    add_library(cmdeck_shell_m STATIC src/m_session_host.cpp)
    add_library(cmdeck::shell_m ALIAS cmdeck_shell_m)
    target_compile_features(cmdeck_shell_m PUBLIC cxx_std_20)
    target_include_directories(cmdeck_shell_m PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    )
    target_link_libraries(cmdeck_shell_m PUBLIC
        cmdeck::shell
        numkit::m_lang
        numkit::os
        numkit::math
        numkit::str
        numkit::linalg
    )
    if(TARGET numkit::ide_worker)
        target_link_libraries(cmdeck_shell_m PRIVATE
            numkit::ide_worker
            numkit::io
            numkit::hdf5
            numkit::table
            numkit::pkg
            numkit::dsp
            numkit::signal
        )
        if(TARGET numkit::audio)
            target_link_libraries(cmdeck_shell_m PRIVATE numkit::audio)
            target_compile_definitions(cmdeck_shell_m PRIVATE CMDECK_SHELL_HAS_AUDIO=1)
        endif()
        target_compile_definitions(cmdeck_shell_m PRIVATE CMDECK_SHELL_HAS_IDE_WORKER=1)
    endif()
    if(TARGET keel::hwinfo)
        target_link_libraries(cmdeck_shell_m PRIVATE keel::hwinfo)
    endif()
    if(CMAKE_SYSTEM_NAME STREQUAL "Generic" OR CMDECK_KERNEL_FREESTANDING)
        target_compile_options(cmdeck_shell_m PRIVATE -fexceptions -frtti)
        if(TARGET cmdeck::drivers)
            target_link_libraries(cmdeck_shell_m PRIVATE cmdeck::drivers)
        endif()
    elseif(COMMAND keel_enforce_guidelines)
        keel_enforce_guidelines(cmdeck_shell_m
            SCOPE ALL
            BAN_STL ON
            BAN_RAW_INTS ALL
            BAN_RAW_FLOATS ALL
            BAN_ARITHMETIC_STATIC_CAST ALL
            BAN_VOID_CAST ALL
            ALLOW_STDEXCEPT OFF
            ALLOWED_ANGLE_PREFIXES "numkit/" "keel/"
            SCAN_DIRS
                "${CMAKE_CURRENT_SOURCE_DIR}/include/cmdeck/shell/m_session_host.hpp"
                "${CMAKE_CURRENT_SOURCE_DIR}/src/m_session_host.cpp"
            WARNINGS ON
            WARNINGS_AS_ERRORS OFF
        )
    endif()
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Generic" OR CMDECK_KERNEL_FREESTANDING)
    if(COMMAND cmdeck_add_boot_image)
        set(_SHELL_EXTRA_LIBS cmdeck::shell cmdeck::drivers)
        set(_SHELL_BOOT_DEFS "")
        if(TARGET cmdeck_shell_m)
            list(APPEND _SHELL_EXTRA_LIBS cmdeck::shell_m)
            list(APPEND _SHELL_BOOT_DEFS CMDECK_SHELL_HAS_M=1)
        endif()
        if(TARGET cmdeck_kernel_ecosystem)
            list(APPEND _SHELL_EXTRA_LIBS cmdeck_kernel_ecosystem)
        endif()
        cmdeck_add_boot_image(cmdeck_os
            OUTPUT_NAME "cmdeck_os"
            SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/shell_main.cpp"
            LIBRARIES ${_SHELL_EXTRA_LIBS}
            COMPILE_DEFINITIONS ${_SHELL_BOOT_DEFS}
        )
    endif()
else()
    if(TARGET guikit::native AND TARGET cmdeck_shell_m)
        add_executable(cmdeck_shell_host src/host_preview_main.cpp)
        target_compile_features(cmdeck_shell_host PRIVATE cxx_std_20)
        target_link_libraries(cmdeck_shell_host PRIVATE cmdeck::shell cmdeck::shell_m guikit::native)
        if(TARGET keel::imagefile)
            target_link_libraries(cmdeck_shell_host PRIVATE keel::imagefile)
            target_compile_definitions(cmdeck_shell_host PRIVATE CMDECK_SHELL_HOST_HAS_IMAGEFILE=1)
        endif()
        if(COMMAND keel_enforce_guidelines)
            keel_enforce_guidelines(cmdeck_shell_host
                SCOPE ALL
                BAN_STL ON
                BAN_RAW_INTS ALL
                BAN_RAW_FLOATS ALL
                BAN_ARITHMETIC_STATIC_CAST ALL
                BAN_VOID_CAST ALL
                ALLOW_STDEXCEPT OFF
                ALLOWED_ANGLE_PREFIXES "numkit/" "keel/"
                SCAN_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/src/host_preview_main.cpp"
                WARNINGS ON
                WARNINGS_AS_ERRORS OFF
            )
        endif()
    endif()

    if(CMDECK_SHELL_BUILD_TESTS)
        enable_testing()
        add_executable(test_shell_host tests/test_shell_host.cpp)
        target_link_libraries(test_shell_host PRIVATE cmdeck::shell)
        if(TARGET cmdeck_shell_m)
            target_link_libraries(test_shell_host PRIVATE cmdeck::shell_m)
            target_compile_definitions(test_shell_host PRIVATE CMDECK_SHELL_HAS_M=1)
        endif()
        if(TARGET keel::ipc)
            target_link_libraries(test_shell_host PRIVATE keel::ipc)
        endif()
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
                ALLOWED_ANGLE_PREFIXES "numkit/" "keel/"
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
                ALLOWED_ANGLE_PREFIXES "numkit/" "keel/"
                SCAN_DIRS "${CMAKE_CURRENT_SOURCE_DIR}/tests"
                WARNINGS ON
                WARNINGS_AS_ERRORS OFF
            )
        endif()
    endif()
endif()
