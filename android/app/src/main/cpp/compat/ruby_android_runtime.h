#pragma once

// Interface between the Android app runtime (JNI, runtime/*.cpp) and the
// compatibility layer (librubycompat.so). Not seen by the Ruby sources.

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// --- components (compat_components.cpp)
void ruby_android_component_define(const char* szName, const char* szLibrary);
const char* ruby_android_component_name_for_pid(int iPid);
void ruby_android_component_stop_all(int iTimeoutMs);
int ruby_android_component_stop_requested();

// --- devourer radios (devourer_radio.cpp)
// Takes ownership of nothing: `iUsbFd` stays owned by the Java
// UsbDeviceConnection, which must stay open until detach.
// Returns the radio index (>= 0) or -1 on failure.
int ruby_android_radio_attach(int iUsbFd, uint16_t uVendorId, uint16_t uProductId, const char* szUsbPath);
void ruby_android_radio_detach_all();
int ruby_android_radio_count();

// Status for the app UI.
typedef struct
{
   char szName[32];
   char szChip[48];
   char szMAC[24];
   uint32_t uFrequencyMhz;
   uint64_t uRxPackets;
   uint64_t uTxPackets;
   uint64_t uTxErrors;
   int iLastRssiDbm;
} ruby_android_radio_status_t;
int ruby_android_radio_get_status(int iIndex, ruby_android_radio_status_t* pStatus);

// Directory for devourer's per-adapter lock files (app cache dir).
void ruby_android_set_lock_dir(const char* szDir);

#ifdef __cplusplus
}
#endif
