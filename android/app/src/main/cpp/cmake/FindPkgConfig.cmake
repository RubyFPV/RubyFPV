# Stand-in for CMake's FindPkgConfig, used only while configuring devourer.
#
# devourer locates libusb with pkg_check_modules(libusb ... IMPORTED_TARGET
# libusb-1.0). An NDK cross-build has no pkg-config database for the target,
# so this module answers that one query with the in-tree usb-1.0 target
# (cmake/libusb.cmake) and leaves devourer's own CMakeLists untouched.
set(PKG_CONFIG_FOUND TRUE)
set(PkgConfig_FOUND TRUE)
set(PKG_CONFIG_EXECUTABLE "ruby-android-pkgconfig-stub")

macro(pkg_check_modules _prefix)
  if(NOT TARGET PkgConfig::${_prefix})
    add_library(PkgConfig::${_prefix} INTERFACE IMPORTED GLOBAL)
    set_target_properties(PkgConfig::${_prefix} PROPERTIES
        INTERFACE_LINK_LIBRARIES usb-1.0)
  endif()
  set(${_prefix}_FOUND TRUE)
endmacro()
