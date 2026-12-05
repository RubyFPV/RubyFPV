/*
 * ruby_player_android: Android replacement for ruby_player_* (the video
 * streamer process of a Pi/Radxa controller).
 *
 * Reads the H264/H265 Annex-B stream that ruby_rt_station writes into the
 * SM_STREAMER_NAME shared memory ring (same protocol as ruby_player_radxa's
 * "-sm" mode), splits it into access units and decodes them with the NDK
 * MediaCodec straight onto the video surface handed over by the app.
 *
 * Runs as a Ruby component (thread) of the app; built with
 * -Dmain=ruby_component_main.
 */

#include "base/config_hw.h"
#include "base/base.h"
#include "base/config_obj_names.h"
#include "ruby_android_bridge.h"

#include <android/log.h>
#include <android/native_window.h>
#include <media/NdkMediaCodec.h>
#include <media/NdkMediaFormat.h>

#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <thread>
#include <vector>

#define LOG_TAG "RubyPlayer"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

static volatile bool g_bQuit = false;

static void handle_sigint(int)
{
   g_bQuit = true;
}

static uint64_t now_us()
{
   struct timespec ts;
   clock_gettime(CLOCK_MONOTONIC, &ts);
   return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

namespace {

// ---------------------------------------------------------------------------
// Annex-B stream -> NAL units -> access units

class AccessUnitAssembler
{
public:
   explicit AccessUnitAssembler(bool bH265) : m_bH265(bH265) {}

   // Feeds raw stream bytes; complete access units are passed to onAU.
   template <typename F>
   void feed(const uint8_t* pData, size_t uLength, F&& onAU)
   {
      m_Pending.insert(m_Pending.end(), pData, pData + uLength);
      size_t uStart = findStartCode(0);
      if ( uStart == npos )
      {
         // Keep a little tail in case a start code is split across feeds.
         if ( m_Pending.size() > 4 )
            m_Pending.erase(m_Pending.begin(), m_Pending.end() - 4);
         return;
      }
      for (;;)
      {
         size_t uNext = findStartCode(uStart + 3);
         if ( uNext == npos )
            break;
         onNal(&m_Pending[uStart], uNext - uStart, onAU);
         uStart = uNext;
      }
      m_Pending.erase(m_Pending.begin(), m_Pending.begin() + uStart);
      if ( m_Pending.size() > 4*1024*1024 )
         m_Pending.clear();   // garbage, resync on the next start code
   }

   bool hasConfig() const
   {
      return m_bH265 ? (!m_VPS.empty() && !m_SPS.empty() && !m_PPS.empty()) : (!m_SPS.empty() && !m_PPS.empty());
   }

   std::vector<uint8_t> config() const
   {
      std::vector<uint8_t> v;
      v.insert(v.end(), m_VPS.begin(), m_VPS.end());
      v.insert(v.end(), m_SPS.begin(), m_SPS.end());
      v.insert(v.end(), m_PPS.begin(), m_PPS.end());
      return v;
   }

   uint32_t configGeneration() const { return m_uConfigGeneration; }

private:
   static const size_t npos = (size_t)-1;

   size_t findStartCode(size_t uFrom) const
   {
      const size_t n = m_Pending.size();
      for( size_t i = uFrom; i + 3 <= n; i++ )
      {
         if ( m_Pending[i] == 0 && m_Pending[i+1] == 0 && m_Pending[i+2] == 1 )
         {
            // Prefer the 4-byte form so the leading zero stays with this NAL.
            if ( i > uFrom && m_Pending[i-1] == 0 )
               return i - 1;
            return i;
         }
      }
      return npos;
   }

   static size_t headerOffset(const uint8_t* p, size_t n)
   {
      if ( n >= 4 && p[0] == 0 && p[1] == 0 && p[2] == 0 && p[3] == 1 )
         return 4;
      return 3;
   }

   void storeParam(std::vector<uint8_t>& dst, const uint8_t* p, size_t n)
   {
      if ( dst.size() == n && 0 == memcmp(dst.data(), p, n) )
         return;
      dst.assign(p, p + n);
      m_uConfigGeneration++;
   }

   template <typename F>
   void onNal(const uint8_t* p, size_t n, F&& onAU)
   {
      size_t h = headerOffset(p, n);
      if ( n <= h + 1 )
         return;
      const uint8_t* pPayload = p + h;
      bool bVCL = false;
      bool bStartsAU = false;
      if ( m_bH265 )
      {
         int iType = (pPayload[0] >> 1) & 0x3F;
         if ( iType <= 31 )
         {
            bVCL = true;
            bStartsAU = (n > h + 2) && (pPayload[2] & 0x80);   // first_slice_segment_in_pic_flag
         }
         else if ( iType == 32 ) { storeParam(m_VPS, p, n); bStartsAU = true; }
         else if ( iType == 33 ) { storeParam(m_SPS, p, n); bStartsAU = true; }
         else if ( iType == 34 ) { storeParam(m_PPS, p, n); bStartsAU = true; }
         else if ( iType == 35 || iType == 39 ) bStartsAU = true;   // AUD, prefix SEI
      }
      else
      {
         int iType = pPayload[0] & 0x1F;
         if ( iType >= 1 && iType <= 5 )
         {
            bVCL = true;
            bStartsAU = (pPayload[1] & 0x80) != 0;   // first_mb_in_slice == 0
         }
         else if ( iType == 7 ) { storeParam(m_SPS, p, n); bStartsAU = true; }
         else if ( iType == 8 ) { storeParam(m_PPS, p, n); bStartsAU = true; }
         else if ( iType == 6 || iType == 9 ) bStartsAU = true;   // SEI, AUD
      }

      if ( bStartsAU && m_bAUHasVCL )
      {
         onAU(m_AU.data(), m_AU.size());
         m_AU.clear();
         m_bAUHasVCL = false;
      }
      m_AU.insert(m_AU.end(), p, p + n);
      if ( bVCL )
         m_bAUHasVCL = true;
      if ( m_AU.size() > 4*1024*1024 )
      {
         m_AU.clear();
         m_bAUHasVCL = false;
      }
   }

   bool m_bH265;
   std::vector<uint8_t> m_Pending;
   std::vector<uint8_t> m_AU;
   bool m_bAUHasVCL = false;
   std::vector<uint8_t> m_VPS, m_SPS, m_PPS;
   uint32_t m_uConfigGeneration = 0;
};

// ---------------------------------------------------------------------------
// MediaCodec wrapper

class Decoder
{
public:
   ~Decoder() { stop(); }

   bool start(ANativeWindow* pWindow, bool bH265, const std::vector<uint8_t>& config)
   {
      stop();
      const char* szMime = bH265 ? "video/hevc" : "video/avc";
      m_pCodec = AMediaCodec_createDecoderByType(szMime);
      if ( NULL == m_pCodec )
      {
         LOGW("No decoder for %s", szMime);
         return false;
      }
      AMediaFormat* pFormat = AMediaFormat_new();
      AMediaFormat_setString(pFormat, AMEDIAFORMAT_KEY_MIME, szMime);
      AMediaFormat_setInt32(pFormat, AMEDIAFORMAT_KEY_WIDTH, 1920);
      AMediaFormat_setInt32(pFormat, AMEDIAFORMAT_KEY_HEIGHT, 1080);
      AMediaFormat_setInt32(pFormat, "low-latency", 1);
      AMediaFormat_setInt32(pFormat, "priority", 0);
      // Vendor low latency hints; ignored where unknown.
      AMediaFormat_setInt32(pFormat, "vendor.qti-ext-dec-low-latency.enable", 1);
      AMediaFormat_setInt32(pFormat, "vendor.rtc-ext-dec-low-latency.enable", 1);
      media_status_t st = AMediaCodec_configure(m_pCodec, pFormat, pWindow, NULL, 0);
      AMediaFormat_delete(pFormat);
      if ( st != AMEDIA_OK || AMEDIA_OK != AMediaCodec_start(m_pCodec) )
      {
         LOGW("Failed to configure/start %s decoder (%d)", szMime, (int)st);
         AMediaCodec_delete(m_pCodec);
         m_pCodec = NULL;
         return false;
      }
      m_bH265 = bH265;
      m_uFrames = 0;
      m_bOutputRun = true;
      m_OutputThread = std::thread(&Decoder::outputLoop, this);
      queue(config.data(), config.size(), AMEDIACODEC_BUFFER_FLAG_CODEC_CONFIG);
      LOGI("Started %s decoder", szMime);
      return true;
   }

   void stop()
   {
      m_bOutputRun = false;
      if ( m_OutputThread.joinable() )
         m_OutputThread.join();
      if ( NULL != m_pCodec )
      {
         AMediaCodec_stop(m_pCodec);
         AMediaCodec_delete(m_pCodec);
         m_pCodec = NULL;
      }
   }

   bool running() const { return NULL != m_pCodec; }

   void queue(const uint8_t* p, size_t n, uint32_t uFlags = 0)
   {
      if ( NULL == m_pCodec || 0 == n )
         return;
      // Never stall the reader for long: a late frame is better dropped.
      ssize_t idx = AMediaCodec_dequeueInputBuffer(m_pCodec, 20000);
      if ( idx < 0 )
         return;
      size_t uCap = 0;
      uint8_t* pBuf = AMediaCodec_getInputBuffer(m_pCodec, (size_t)idx, &uCap);
      if ( NULL == pBuf || uCap < n )
      {
         AMediaCodec_queueInputBuffer(m_pCodec, (size_t)idx, 0, 0, now_us(), 0);
         return;
      }
      memcpy(pBuf, p, n);
      AMediaCodec_queueInputBuffer(m_pCodec, (size_t)idx, 0, n, now_us(), uFlags);
   }

private:
   void outputLoop()
   {
      int iWidth = 0, iHeight = 0;
      while ( m_bOutputRun )
      {
         AMediaCodecBufferInfo info;
         ssize_t idx = AMediaCodec_dequeueOutputBuffer(m_pCodec, &info, 20000);
         if ( idx >= 0 )
         {
            AMediaCodec_releaseOutputBuffer(m_pCodec, (size_t)idx, info.size > 0);
            m_uFrames++;
            ruby_android_bridge_set_video_info(iWidth, iHeight, m_bH265 ? 2 : 1, m_uFrames);
         }
         else if ( idx == AMEDIACODEC_INFO_OUTPUT_FORMAT_CHANGED )
         {
            AMediaFormat* pFormat = AMediaCodec_getOutputFormat(m_pCodec);
            if ( NULL != pFormat )
            {
               AMediaFormat_getInt32(pFormat, AMEDIAFORMAT_KEY_WIDTH, &iWidth);
               AMediaFormat_getInt32(pFormat, AMEDIAFORMAT_KEY_HEIGHT, &iHeight);
               AMediaFormat_delete(pFormat);
               LOGI("Decoder output format: %d x %d", iWidth, iHeight);
               ruby_android_bridge_set_video_info(iWidth, iHeight, m_bH265 ? 2 : 1, m_uFrames);
            }
         }
      }
   }

   AMediaCodec* m_pCodec = NULL;
   bool m_bH265 = false;
   std::atomic<bool> m_bOutputRun{false};
   std::thread m_OutputThread;
   uint32_t m_uFrames = 0;
};

}  // namespace

int main(int argc, char* argv[])
{
   bool bH265 = false;
   bool bSM = false;
   for( int i=1; i<argc; i++ )
   {
      if ( 0 == strcmp(argv[i], "-ver") )
      {
         printf("%d.%d (b-%d)", SYSTEM_SW_VERSION_MAJOR, SYSTEM_SW_VERSION_MINOR, SYSTEM_SW_BUILD_NUMBER);
         return 0;
      }
      if ( 0 == strcmp(argv[i], "-h265") )
         bH265 = true;
      if ( 0 == strcmp(argv[i], "-sm") )
         bSM = true;
   }
   if ( !bSM )
      LOGW("Only the shared memory stream mode is supported on Android; using it.");

   g_bQuit = false;
   signal(SIGINT, handle_sigint);
   signal(SIGTERM, handle_sigint);
   signal(SIGQUIT, handle_sigint);

   sem_t* pSem = sem_open(SEMAPHORE_SM_VIDEO_DATA_AVAILABLE, O_RDONLY);
   if ( NULL == pSem || SEM_FAILED == pSem )
   {
      LOGW("Failed to open semaphore %s", SEMAPHORE_SM_VIDEO_DATA_AVAILABLE);
      return -1;
   }
   int fd = shm_open(SM_STREAMER_NAME, O_RDONLY, S_IRUSR | S_IWUSR);
   if ( fd < 0 )
   {
      LOGW("Failed to open shared memory %s: %s", SM_STREAMER_NAME, strerror(errno));
      sem_close(pSem);
      return -1;
   }
   uint8_t* pSM = (uint8_t*)mmap(NULL, SM_STREAMER_SIZE, PROT_READ, MAP_SHARED, fd, 0);
   close(fd);
   if ( MAP_FAILED == pSM || NULL == pSM )
   {
      LOGW("Failed to map shared memory: %s", strerror(errno));
      sem_close(pSem);
      return -1;
   }
   LOGI("Video player started (%s)", bH265 ? "H265" : "H264");

   AccessUnitAssembler assembler(bH265);
   Decoder decoder;
   ANativeWindow* pWindow = NULL;
   uint32_t uWindowIdentity = 0;
   uint32_t uDecoderConfigGeneration = 0;
   bool bWaitKeyframe = true;

   std::vector<uint8_t> chunk(256*1024);
   uint32_t uReadPos = 2*sizeof(uint32_t);
   const volatile uint32_t* pWrite1 = (const volatile uint32_t*)pSM;
   const volatile uint32_t* pWrite2 = (const volatile uint32_t*)(pSM + sizeof(uint32_t));
   uint64_t uLastStats = now_us();
   uint64_t uBytes = 0;

   while ( !g_bQuit )
   {
      // Track the video surface: (re)create the decoder when it changes.
      uint32_t uIdentity = 0;
      ANativeWindow* pNow = ruby_android_bridge_acquire_video_window(NULL, &uIdentity);
      // Only a different window needs a new decoder; a size change of the same
      // one is handled by the decoder output itself.
      if ( (pNow != pWindow) || (uIdentity != uWindowIdentity) )
      {
         uWindowIdentity = uIdentity;
         decoder.stop();
         if ( NULL != pWindow )
            ANativeWindow_release(pWindow);
         pWindow = pNow;
         pNow = NULL;
         uDecoderConfigGeneration = 0;
         bWaitKeyframe = true;
      }
      if ( NULL != pNow )
         ANativeWindow_release(pNow);

      uint32_t w1 = *pWrite1;
      uint32_t w2 = *pWrite2;
      if ( (w1 == uReadPos) || (w1 != w2) || (w1 < 2*sizeof(uint32_t)) || (w1 > SM_STREAMER_SIZE) )
      {
         struct timespec ts;
         clock_gettime(CLOCK_REALTIME, &ts);
         ts.tv_nsec += 10*1000*1000;
         if ( ts.tv_nsec >= 1000000000L ) { ts.tv_sec++; ts.tv_nsec -= 1000000000L; }
         sem_timedwait(pSem, &ts);
         continue;
      }

      size_t uRead = 0;
      if ( w1 > uReadPos )
      {
         uRead = w1 - uReadPos;
         if ( uRead > chunk.size() ) uRead = chunk.size();
         memcpy(chunk.data(), pSM + uReadPos, uRead);
         uReadPos += uRead;
      }
      else
      {
         uRead = SM_STREAMER_SIZE - uReadPos;
         if ( uRead > chunk.size() ) uRead = chunk.size();
         memcpy(chunk.data(), pSM + uReadPos, uRead);
         uReadPos += uRead;
      }
      if ( uReadPos >= SM_STREAMER_SIZE )
         uReadPos = 2*sizeof(uint32_t);
      uBytes += uRead;

      assembler.feed(chunk.data(), uRead, [&](const uint8_t* pAU, size_t uAU)
      {
         if ( NULL == pWindow || !assembler.hasConfig() )
            return;
         if ( !decoder.running() || uDecoderConfigGeneration != assembler.configGeneration() )
         {
            if ( !decoder.start(pWindow, bH265, assembler.config()) )
               return;
            uDecoderConfigGeneration = assembler.configGeneration();
            bWaitKeyframe = true;
         }
         if ( bWaitKeyframe )
         {
            // Start decoding at an access unit that carries parameter sets
            // (Ruby sends them with every keyframe).
            size_t h = (uAU > 3 && pAU[2] == 0) ? 4 : 3;
            if ( uAU <= h )
               return;
            int iType = bH265 ? ((pAU[h] >> 1) & 0x3F) : (pAU[h] & 0x1F);
            bool bParam = bH265 ? (iType >= 32 && iType <= 35) : (iType == 7 || iType == 9);
            if ( !bParam )
               return;
            bWaitKeyframe = false;
         }
         decoder.queue(pAU, uAU);
      });

      uint64_t t = now_us();
      if ( t - uLastStats > 4000000ull )
      {
         LOGI("Video input %llu kbit/s", (unsigned long long)(uBytes * 8 / 4000));
         uBytes = 0;
         uLastStats = t;
      }
   }

   decoder.stop();
   if ( NULL != pWindow )
      ANativeWindow_release(pWindow);
   munmap(pSM, SM_STREAMER_SIZE);
   sem_close(pSem);
   LOGI("Video player stopped.");
   return 0;
}
