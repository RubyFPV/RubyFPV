# Builds libusb-1.0 (git submodule android/third_party/libusb) for Android.
# Device discovery is disabled at runtime (LIBUSB_OPTION_NO_DEVICE_DISCOVERY);
# the app hands devourer the file descriptor that android.hardware.usb gives it,
# and libusb_wrap_sys_device() wraps it. No root and no usbfs scanning needed.
set(LIBUSB_ROOT ${RUBY_ANDROID_ROOT}/third_party/libusb)

add_library(usb-1.0 STATIC
    ${LIBUSB_ROOT}/libusb/core.c
    ${LIBUSB_ROOT}/libusb/descriptor.c
    ${LIBUSB_ROOT}/libusb/hotplug.c
    ${LIBUSB_ROOT}/libusb/io.c
    ${LIBUSB_ROOT}/libusb/sync.c
    ${LIBUSB_ROOT}/libusb/strerror.c
    ${LIBUSB_ROOT}/libusb/os/linux_usbfs.c
    ${LIBUSB_ROOT}/libusb/os/linux_netlink.c
    ${LIBUSB_ROOT}/libusb/os/events_posix.c
    ${LIBUSB_ROOT}/libusb/os/threads_posix.c)
target_include_directories(usb-1.0
    PRIVATE ${LIBUSB_ROOT}/android ${LIBUSB_ROOT}/libusb/os
    PUBLIC ${LIBUSB_ROOT}/libusb)
target_compile_options(usb-1.0 PRIVATE -fPIC -Wno-unused-parameter)
target_link_libraries(usb-1.0 PUBLIC log)
set_target_properties(usb-1.0 PROPERTIES POSITION_INDEPENDENT_CODE ON)
