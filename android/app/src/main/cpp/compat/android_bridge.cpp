// See ruby_android_bridge.h

#include "ruby_android_bridge.h"

#include <android/native_window.h>

#include <deque>
#include <mutex>

namespace {

struct WindowSlot
{
   std::mutex mutex;
   ANativeWindow* pWindow = nullptr;
   uint32_t uGeneration = 0;
   uint32_t uIdentity = 0;
   int iWidth = 0;
   int iHeight = 0;

   void set(ANativeWindow* p)
   {
      std::lock_guard<std::mutex> lock(mutex);
      // Same window again (e.g. surfaceChanged): only refresh its geometry,
      // the new generation makes users reconfigure their buffers.
      if ( p != pWindow )
      {
         if ( nullptr != p )
            ANativeWindow_acquire(p);
         if ( nullptr != pWindow )
            ANativeWindow_release(pWindow);
         pWindow = p;
         uIdentity++;
      }
      iWidth = (nullptr != p) ? ANativeWindow_getWidth(p) : 0;
      iHeight = (nullptr != p) ? ANativeWindow_getHeight(p) : 0;
      uGeneration++;
   }

   ANativeWindow* acquire(uint32_t* puGeneration, uint32_t* puIdentity)
   {
      std::lock_guard<std::mutex> lock(mutex);
      if ( nullptr != puGeneration )
         *puGeneration = uGeneration;
      if ( nullptr != puIdentity )
         *puIdentity = uIdentity;
      if ( nullptr != pWindow )
         ANativeWindow_acquire(pWindow);
      return pWindow;
   }
};

WindowSlot g_Overlay;
WindowSlot g_Video;

std::mutex g_InputMutex;
std::deque<uint32_t> g_Input;

std::mutex g_VideoInfoMutex;
int g_iVideoWidth = 0, g_iVideoHeight = 0, g_iVideoCodec = 0;
uint32_t g_uVideoFrames = 0;

}  // namespace

extern "C" {

void ruby_android_bridge_set_overlay_window(ANativeWindow* pWindow) { g_Overlay.set(pWindow); }
void ruby_android_bridge_set_video_window(ANativeWindow* pWindow) { g_Video.set(pWindow); }

ANativeWindow* ruby_android_bridge_acquire_overlay_window(uint32_t* puGeneration, uint32_t* puIdentity) { return g_Overlay.acquire(puGeneration, puIdentity); }
ANativeWindow* ruby_android_bridge_acquire_video_window(uint32_t* puGeneration, uint32_t* puIdentity) { return g_Video.acquire(puGeneration, puIdentity); }

void ruby_android_bridge_get_overlay_size(int* piWidth, int* piHeight)
{
   std::lock_guard<std::mutex> lock(g_Overlay.mutex);
   if ( nullptr != piWidth ) *piWidth = g_Overlay.iWidth;
   if ( nullptr != piHeight ) *piHeight = g_Overlay.iHeight;
}

void ruby_android_bridge_push_input(uint32_t uEvent)
{
   if ( 0 == uEvent )
      return;
   std::lock_guard<std::mutex> lock(g_InputMutex);
   if ( g_Input.size() > 64 )
      g_Input.pop_front();
   g_Input.push_back(uEvent);
}

uint32_t ruby_android_bridge_pop_input(void)
{
   std::lock_guard<std::mutex> lock(g_InputMutex);
   if ( g_Input.empty() )
      return 0;
   uint32_t u = g_Input.front();
   g_Input.pop_front();
   return u;
}

void ruby_android_bridge_set_video_info(int iWidth, int iHeight, int iCodec, uint32_t uFrames)
{
   std::lock_guard<std::mutex> lock(g_VideoInfoMutex);
   g_iVideoWidth = iWidth; g_iVideoHeight = iHeight; g_iVideoCodec = iCodec; g_uVideoFrames = uFrames;
}

void ruby_android_bridge_get_video_info(int* piWidth, int* piHeight, int* piCodec, uint32_t* puFrames)
{
   std::lock_guard<std::mutex> lock(g_VideoInfoMutex);
   if ( piWidth ) *piWidth = g_iVideoWidth;
   if ( piHeight ) *piHeight = g_iVideoHeight;
   if ( piCodec ) *piCodec = g_iVideoCodec;
   if ( puFrames ) *puFrames = g_uVideoFrames;
}

}  // extern "C"
