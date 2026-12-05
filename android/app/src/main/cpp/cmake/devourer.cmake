# devourer (git submodule android/third_party/devourer), userspace Realtek
# driver. Only the RTL8812AU/8811AU/8814AU/8821AU Jaguar1 HAL plus the other
# Realtek USB generations are kept; PCIe and MediaTek backends are off.
set(DEVOURER_ROOT ${RUBY_ANDROID_ROOT}/third_party/devourer)

set(DEVOURER_PCIE OFF CACHE BOOL "" FORCE)
set(DEVOURER_MT7612U OFF CACHE BOOL "" FORCE)
set(DEVOURER_MT76X0U OFF CACHE BOOL "" FORCE)
set(DEVOURER_LOG_MAX_LEVEL "INFO" CACHE STRING "" FORCE)

set(_ruby_saved_module_path ${CMAKE_MODULE_PATH})
list(INSERT CMAKE_MODULE_PATH 0 ${CMAKE_CURRENT_LIST_DIR})
# EXCLUDE_FROM_ALL: only the `devourer` library is built, never its demos.
add_subdirectory(${DEVOURER_ROOT} ${CMAKE_BINARY_DIR}/devourer EXCLUDE_FROM_ALL)
set(CMAKE_MODULE_PATH ${_ruby_saved_module_path})
set_target_properties(devourer PROPERTIES POSITION_INDEPENDENT_CODE ON)
# NDK r28 ships LLVM 19 libc++, where std::jthread / std::stop_token (used by
# devourer's Jaguar1 TX path) are still gated behind -fexperimental-library.
target_compile_options(devourer PRIVATE -fexperimental-library)
target_link_options(devourer INTERFACE -fexperimental-library)
