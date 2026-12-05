// See fbg_android.h

#include "fbg_android.h"
#include "ruby_android_bridge.h"

#include <android/log.h>
#include <android/native_window.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define LOG_TAG "RubyFbg"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

#define FBG_ANDROID_RENDER_HEIGHT 720

struct _fbg_android_context
{
   ANativeWindow* pWindow;
   uint32_t uGeneration;
};

static void _fbg_android_release(struct _fbg_android_context* pCtx)
{
   if ( NULL != pCtx->pWindow )
      ANativeWindow_release(pCtx->pWindow);
   pCtx->pWindow = NULL;
}

static void fbg_androidDraw(struct _fbg* fbg)
{
   struct _fbg_android_context* pCtx = (struct _fbg_android_context*)fbg->user_context;

   uint32_t uGeneration = 0;
   ANativeWindow* pWindow = ruby_android_bridge_acquire_overlay_window(&uGeneration, NULL);
   if ( (pWindow != pCtx->pWindow) || (uGeneration != pCtx->uGeneration) )
   {
      _fbg_android_release(pCtx);
      pCtx->pWindow = pWindow;
      pCtx->uGeneration = uGeneration;
      if ( NULL != pWindow )
      {
         ANativeWindow_acquire(pWindow);
         // The compositor scales our fixed-size buffer to the surface.
         ANativeWindow_setBuffersGeometry(pWindow, fbg->width, fbg->height, WINDOW_FORMAT_RGBA_8888);
         LOGI("Overlay surface attached, render buffer %d x %d", fbg->width, fbg->height);
      }
   }
   if ( NULL != pWindow )
      ANativeWindow_release(pWindow);
   if ( NULL == pCtx->pWindow )
      return;

   ANativeWindow_Buffer buffer;
   if ( 0 != ANativeWindow_lock(pCtx->pWindow, &buffer, NULL) )
      return;

   int iWidth = (buffer.width < fbg->width) ? buffer.width : fbg->width;
   int iHeight = (buffer.height < fbg->height) ? buffer.height : fbg->height;
   for( int y=0; y<iHeight; y++ )
   {
      const unsigned char* pSrc = fbg->back_buffer + y * fbg->line_length;
      unsigned char* pDst = (unsigned char*)buffer.bits + y * buffer.stride * 4;
      // Android composes translucent surfaces with premultiplied alpha.
      for( int x=0; x<iWidth; x++ )
      {
         unsigned int a = pSrc[3];
         if ( a == 255 )
         {
            memcpy(pDst, pSrc, 4);
         }
         else if ( a == 0 )
         {
            pDst[0] = pDst[1] = pDst[2] = pDst[3] = 0;
         }
         else
         {
            pDst[0] = (unsigned char)((pSrc[0] * a + 127) / 255);
            pDst[1] = (unsigned char)((pSrc[1] * a + 127) / 255);
            pDst[2] = (unsigned char)((pSrc[2] * a + 127) / 255);
            pDst[3] = (unsigned char)a;
         }
         pSrc += 4;
         pDst += 4;
      }
   }
   ANativeWindow_unlockAndPost(pCtx->pWindow);
}

static void fbg_androidFlip(struct _fbg* fbg)
{
   // Single back buffer: it was already copied to the surface in draw().
   (void)fbg;
}

static void fbg_androidFree(struct _fbg* fbg)
{
   struct _fbg_android_context* pCtx = (struct _fbg_android_context*)fbg->user_context;
   if ( NULL == pCtx )
      return;
   _fbg_android_release(pCtx);
   free(pCtx);
   fbg->user_context = NULL;
}

struct _fbg* fbg_androidSetup(void)
{
   // Wait (bounded) for the app to hand over the overlay surface so that the
   // UI is laid out for the real aspect ratio.
   int iSurfaceW = 0, iSurfaceH = 0;
   for( int i=0; i<300; i++ )
   {
      ruby_android_bridge_get_overlay_size(&iSurfaceW, &iSurfaceH);
      if ( (iSurfaceW > 0) && (iSurfaceH > 0) )
         break;
      usleep(10000);
   }
   int iHeight = FBG_ANDROID_RENDER_HEIGHT;
   int iWidth = 1280;
   if ( (iSurfaceW > 0) && (iSurfaceH > 0) )
   {
      if ( iSurfaceH < iHeight )
         iHeight = iSurfaceH;
      iWidth = (int)(((long)iSurfaceW * iHeight) / iSurfaceH);
      iWidth &= ~1;
   }
   if ( iWidth < 640 )
      iWidth = 640;

   struct _fbg_android_context* pCtx = (struct _fbg_android_context*)calloc(1, sizeof(struct _fbg_android_context));
   if ( NULL == pCtx )
      return NULL;
   struct _fbg* fbg = fbg_customSetup(iWidth, iHeight, 4, 1, 0, pCtx, fbg_androidDraw, fbg_androidFlip, NULL, fbg_androidFree);
   if ( NULL == fbg )
   {
      free(pCtx);
      return NULL;
   }
   LOGI("Android fbg backend: %d x %d (surface %d x %d)", iWidth, iHeight, iSurfaceW, iSurfaceH);
   return fbg;
}
