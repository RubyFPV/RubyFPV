#pragma once

/*
 * Bridge between the Android app (JNI side) and the Ruby components running
 * as threads inside the app process. Lives in librubycompat.so so that every
 * dlopen'ed component library sees the same state.
 *
 *  - overlay window: translucent surface the OSD/menus are rendered into
 *  - video window:   surface the video decoder renders into
 *  - input queue:    Ruby button events (INPUT_EVENT_PRESS_*) from touch,
 *                    keys and gamepads
 */

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ANativeWindow;

// Ruby input event codes (same values as r_central/keyboard.h)
#define RUBY_ANDROID_INPUT_MENU    1
#define RUBY_ANDROID_INPUT_BACK    2
#define RUBY_ANDROID_INPUT_MINUS   4
#define RUBY_ANDROID_INPUT_PLUS    8
#define RUBY_ANDROID_INPUT_QA1     16
#define RUBY_ANDROID_INPUT_QA2     32
#define RUBY_ANDROID_INPUT_QA3     64
#define RUBY_ANDROID_INPUT_QAPLUS  128
#define RUBY_ANDROID_INPUT_QAMINUS 256

// Set (or clear with NULL) the windows. The bridge holds its own reference.
void ruby_android_bridge_set_overlay_window(struct ANativeWindow* pWindow);
void ruby_android_bridge_set_video_window(struct ANativeWindow* pWindow);

// Returns an acquired reference (release with ANativeWindow_release) or NULL.
// *puGeneration changes every time the window is set (new window or new size);
// *puIdentity only when a different window (or none) was set. Either may be NULL.
struct ANativeWindow* ruby_android_bridge_acquire_overlay_window(uint32_t* puGeneration, uint32_t* puIdentity);
struct ANativeWindow* ruby_android_bridge_acquire_video_window(uint32_t* puGeneration, uint32_t* puIdentity);

// Current overlay surface size in pixels (0 if unknown).
void ruby_android_bridge_get_overlay_size(int* piWidth, int* piHeight);

void ruby_android_bridge_push_input(uint32_t uEvent);
uint32_t ruby_android_bridge_pop_input(void);   // 0 when empty

// Video decoder status, for the app UI.
void ruby_android_bridge_set_video_info(int iWidth, int iHeight, int iCodec, uint32_t uFrames);
void ruby_android_bridge_get_video_info(int* piWidth, int* piHeight, int* piCodec, uint32_t* puFrames);

#ifdef __cplusplus
}
#endif
