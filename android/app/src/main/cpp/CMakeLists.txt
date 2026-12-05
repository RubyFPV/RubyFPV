cmake_minimum_required(VERSION 3.22)
project(rubyfpv_android C CXX)

# Native part of the RubyFPV Android controller app.
#
#   librubycompat.so       compat layer (IPC/process emulation, devourer radios,
#                          libpcap shim, display/input bridge) + JNI runtime.
#                          Loaded by the app with System.loadLibrary.
#   libruby_<name>.so      one library per Ruby component (ruby_central,
#                          ruby_rt_station, ...). Each one is the former Linux
#                          process: its main() is renamed ruby_component_main
#                          and it is dlopen'ed and run as a thread by the
#                          component registry, with private copies of all the
#                          Ruby globals, exactly like separate processes had.

set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 20)        # devourer needs C++20; Ruby code builds as C++20 too
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

get_filename_component(RUBY_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
get_filename_component(RUBY_ANDROID_ROOT "${RUBY_ROOT}/android" ABSOLUTE)
set(CPP_DIR ${CMAKE_CURRENT_SOURCE_DIR})

if(NOT EXISTS ${RUBY_ANDROID_ROOT}/third_party/devourer/CMakeLists.txt)
   message(FATAL_ERROR "android/third_party/devourer is missing: run 'git submodule update --init --recursive'")
endif()

include(cmake/libusb.cmake)
include(cmake/devourer.cmake)
include(cmake/ruby_sources.cmake)

find_library(LOG_LIB log)
find_library(ANDROID_LIB android)
find_library(MEDIANDK_LIB mediandk)

# ---------------------------------------------------------------------------
# librubycompat.so

add_library(rubycompat SHARED
   compat/compat_ipc.cpp
   compat/compat_components.cpp
   compat/compat_shell.cpp
   compat/devourer_radio.cpp
   compat/pcap_devourer.cpp
   compat/android_bridge.cpp
   runtime/ruby_jni.cpp
)
target_include_directories(rubycompat PRIVATE compat compat/pcap)
target_compile_definitions(rubycompat PRIVATE _GNU_SOURCE)
target_compile_options(rubycompat PRIVATE -Wall -Wno-unused-parameter -fexperimental-library)
target_link_libraries(rubycompat PRIVATE devourer usb-1.0 ${ANDROID_LIB} ${LOG_LIB} dl)

# ---------------------------------------------------------------------------
# Ruby components

set(RUBY_COMMON_DEFINES
   RUBY_BUILD_HW_PLATFORM_ANDROID
   _GNU_SOURCE=1
   _REENTRANT
)
set(RUBY_COMMON_INCLUDES
   ${CPP_DIR}/compat
   ${CPP_DIR}/compat/pcap
   ${CPP_DIR}/ruby
   ${RUBY_ROOT}/code
   ${RUBY_ROOT}/code/renderer
)
# Ruby is written for gcc on 32/64 bit ARM Linux; keep clang quiet about the
# idioms it relies on instead of patching hundreds of files.
set(RUBY_COMMON_OPTIONS
   -O2
   -fdata-sections -ffunction-sections
   -Wno-everything
   -fno-strict-aliasing
   -fexperimental-library
   $<$<COMPILE_LANGUAGE:CXX>:-Wno-register -fpermissive>
)

# Only ruby_component_main is exported; everything else is bound inside the
# component library, so each component keeps its own globals.
set(RUBY_COMPONENT_VERSION_SCRIPT ${CPP_DIR}/ruby/component.map)

function(ruby_component NAME MAIN)
   add_library(${NAME} SHARED ${MAIN} ${ARGN})
   set_source_files_properties(${MAIN} TARGET_DIRECTORY ${NAME} PROPERTIES
      COMPILE_DEFINITIONS "main=ruby_component_main"
      COMPILE_OPTIONS "-include;${CPP_DIR}/ruby/component_main.h")
   target_compile_definitions(${NAME} PRIVATE ${RUBY_COMMON_DEFINES})
   target_include_directories(${NAME} PRIVATE ${RUBY_COMMON_INCLUDES})
   target_compile_options(${NAME} PRIVATE ${RUBY_COMMON_OPTIONS})
   target_link_options(${NAME} PRIVATE
      -Wl,--version-script=${RUBY_COMPONENT_VERSION_SCRIPT}
      -Wl,--gc-sections
      -Wl,-Bsymbolic
      -Wl,--no-undefined)
   set_target_properties(${NAME} PROPERTIES LINK_DEPENDS ${RUBY_COMPONENT_VERSION_SCRIPT})
   target_link_libraries(${NAME} PRIVATE rubycompat ${ANDROID_LIB} ${LOG_LIB} m dl)
endfunction()

ruby_component(ruby_rt_station ${RUBY_RT_STATION_MAIN} ${RUBY_RT_STATION_SOURCES})
ruby_component(ruby_rx_telemetry ${RUBY_RX_TELEMETRY_MAIN} ${RUBY_RX_TELEMETRY_SOURCES})
ruby_component(ruby_tx_rc ${RUBY_TX_RC_MAIN} ${RUBY_TX_RC_SOURCES})

ruby_component(ruby_central ${RUBY_CENTRAL_MAIN} ${RUBY_CENTRAL_SOURCES} ${CPP_DIR}/ruby/fbg_android.c)
target_include_directories(ruby_central PRIVATE
   ${RUBY_ROOT}/code/r_central
   ${RUBY_ROOT}/code/r_central/menu
   ${RUBY_ROOT}/code/r_central/osd)

# Android replacements for ruby_start and ruby_player_*.
ruby_component(ruby_android_start ${CPP_DIR}/ruby/ruby_android_start.cpp ${RUBY_RX_TELEMETRY_SOURCES})
ruby_component(ruby_player_android ${CPP_DIR}/ruby/ruby_player_android.cpp)
target_link_libraries(ruby_player_android PRIVATE ${MEDIANDK_LIB})
