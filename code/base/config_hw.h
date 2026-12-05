#pragma once

//-------------------------------------------------------------
// The platform to build for can be forced by the makefile using the define below:

#if defined(RUBY_BUILD_HW_PLATFORM_OPENIPC)
#define HW_PLATFORM_OPENIPC_CAMERA
#elif defined(RUBY_BUILD_HW_PLATFORM_ANDROID) || defined(__ANDROID__)
#define HW_PLATFORM_ANDROID
#elif defined(RUBY_BUILD_HW_PLATFORM_RADXA)
#define HW_PLATFORM_RADXA
#else
#define HW_PLATFORM_RASPBERRY
#endif

// Select the default hw platform to build for
// Detected from make params (above)
//#define HW_PLATFORM_OPENIPC_CAMERA
//#define HW_PLATFORM_LINUX_GENERIC
//#define HW_PLATFORM_RADXA
//#define HW_PLATFORM_RASPBERRY


// Make sure one hardware platform is defined
#ifndef HW_PLATFORM_OPENIPC_CAMERA
#ifndef HW_PLATFORM_LINUX_GENERIC
#ifndef HW_PLATFORM_RASPBERRY
#ifndef HW_PLATFORM_RADXA
#ifndef HW_PLATFORM_ANDROID
#error "NO HARDWARE PLATFORM DEFINED!"
#endif
#endif
#endif
#endif
#endif


// System temporary folder. On Android there is no /tmp: the app chdir()s into
// <filesDir>/ruby at startup, so the relative "systmp/" lands there.
#ifdef HW_PLATFORM_ANDROID
#define RUBY_SYS_TMP "systmp/"
#else
#define RUBY_SYS_TMP "/tmp/"
#endif

// ------------------------------------------------------------
// Configuration customisations for individual hardware platforms: 

#ifdef HW_PLATFORM_RASPBERRY
#define HW_CAPABILITY_GPIO
#define HW_CAPABILITY_I2C
#define HW_CAPABILITY_IONICE
#endif

// Android phone/tablet ground station (controller only). No GPIO/I2C; the
// radio is a USB Realtek adapter driven in userspace by devourer, and the
// station components run as threads inside the app process (see android/).
#ifdef HW_PLATFORM_ANDROID
#include <android_compat.h>  // android/app/src/main/cpp/compat
#endif

#ifdef HW_PLATFORM_RADXA
#define HW_CAPABILITY_GPIO
#define HW_CAPABILITY_I2C
#endif
