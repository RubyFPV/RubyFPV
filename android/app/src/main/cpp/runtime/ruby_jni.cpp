// JNI entry points of librubycompat.so, used by com.rubyfpv.android.RubyNative.
//
// Startup order (driven by RubyService):
//   nativeInit(filesDir, cacheDir)  -> working dir, folders, logcat, components
//   nativeAttachRadio(fd, ...)      -> once per USB radio the user allowed
//   nativeStart()                   -> ruby_android_start, then ruby_central
//   nativeStop()                    -> stops every component

#include <jni.h>
#include <android/log.h>
#include <android/native_window_jni.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ftw.h>
#include <sys/stat.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <thread>

#include "android_compat.h"
#include "ruby_android_runtime.h"
#include "ruby_android_bridge.h"

#define LOG_TAG "RubyRuntime"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace {

std::atomic<bool> g_bInitDone{false};
std::atomic<bool> g_bStarting{false};
std::string g_sRubyRoot;

std::string jstring_to_string(JNIEnv* env, jstring s)
{
   if ( NULL == s )
      return std::string();
   const char* p = env->GetStringUTFChars(s, NULL);
   std::string r = (NULL != p) ? p : "";
   if ( NULL != p )
      env->ReleaseStringUTFChars(s, p);
   return r;
}

void make_dirs(const std::string& sPath)
{
   std::string sCur;
   for( size_t i=0; i<sPath.size(); i++ )
   {
      sCur.push_back(sPath[i]);
      if ( sPath[i] == '/' || i == sPath.size()-1 )
         mkdir(sCur.c_str(), 0770);
   }
}

// Ruby components print a lot to stdout/stderr; an app's stdio goes nowhere,
// so forward it to logcat.
void start_stdio_to_logcat()
{
   static bool s_bStarted = false;
   if ( s_bStarted )
      return;
   int fds[2];
   if ( 0 != pipe(fds) )
      return;
   setvbuf(stdout, NULL, _IOLBF, 0);
   setvbuf(stderr, NULL, _IONBF, 0);
   dup2(fds[1], STDOUT_FILENO);
   dup2(fds[1], STDERR_FILENO);
   close(fds[1]);
   int iReadFd = fds[0];
   std::thread([iReadFd]()
   {
      char szBuf[1024];
      std::string sLine;
      for (;;)
      {
         ssize_t n = read(iReadFd, szBuf, sizeof(szBuf));
         if ( n <= 0 )
         {
            if ( n < 0 && errno == EINTR )
               continue;
            break;
         }
         for( ssize_t i=0; i<n; i++ )
         {
            if ( szBuf[i] == '\n' )
            {
               if ( !sLine.empty() )
                  __android_log_write(ANDROID_LOG_DEBUG, "Ruby", sLine.c_str());
               sLine.clear();
            }
            else if ( sLine.size() < 1000 )
               sLine.push_back(szBuf[i]);
         }
      }
   }).detach();
   s_bStarted = true;
}

int remove_entry(const char* szPath, const struct stat*, int iFlag, struct FTW* pFtw)
{
   if ( pFtw->level == 0 )
      return 0;   // keep the directory itself
   if ( iFlag == FTW_DP )
      rmdir(szPath);
   else
      unlink(szPath);
   return 0;
}

void clear_dir_contents(const char* szDir)
{
   nftw(szDir, remove_entry, 16, FTW_DEPTH | FTW_PHYS);
}

void define_components()
{
   // name, as Ruby launches/looks it up -> library holding its main()
   ruby_android_component_define("ruby_android_start", "libruby_android_start.so");
   ruby_android_component_define("ruby_start", "libruby_android_start.so");
   ruby_android_component_define("ruby_central", "libruby_central.so");
   ruby_android_component_define("ruby_rt_station", "libruby_rt_station.so");
   ruby_android_component_define("ruby_rx_telemetry", "libruby_rx_telemetry.so");
   ruby_android_component_define("ruby_tx_rc", "libruby_tx_rc.so");
   ruby_android_component_define("ruby_player_android", "libruby_player_android.so");
}

void wait_component_finished(const char* szName, int iTimeoutMs)
{
   for( int i=0; i<iTimeoutMs/20; i++ )
   {
      if ( 0 == ruby_android_component_is_running(szName) )
         return;
      usleep(20000);
   }
   LOGW("%s still running after %d ms", szName, iTimeoutMs);
}

}  // namespace

extern "C" {

JNIEXPORT jboolean JNICALL
Java_com_rubyfpv_android_RubyNative_nativeInit(JNIEnv* env, jclass, jstring jFilesDir, jstring jCacheDir)
{
   if ( g_bInitDone )
      return JNI_TRUE;
   start_stdio_to_logcat();

   std::string sFiles = jstring_to_string(env, jFilesDir);
   std::string sCache = jstring_to_string(env, jCacheDir);
   g_sRubyRoot = sFiles + "/ruby";

   make_dirs(g_sRubyRoot + "/");
   if ( 0 != chdir(g_sRubyRoot.c_str()) )
   {
      LOGW("chdir(%s) failed: %s", g_sRubyRoot.c_str(), strerror(errno));
      return JNI_FALSE;
   }
   const char* dirs[] = { "config/", "config/models/", "logs/", "media/", "res/", "plugins/osd/", "plugins/core/",
      "updates/", "tmp/", "tmp/memdisk/", "cal/", "drivers/", "systmp/", "systmp/ruby/" };
   for( const char* d : dirs )
      make_dirs(d);

   setenv("TMPDIR", (g_sRubyRoot + "/systmp").c_str(), 1);
   setenv("HOME", g_sRubyRoot.c_str(), 1);
   ruby_android_set_lock_dir(sCache.c_str());

   // Like /tmp after a reboot: nothing survives from a previous session.
   clear_dir_contents("systmp");
   clear_dir_contents("tmp");
   const char* tmpdirs[] = { "tmp/memdisk/", "systmp/ruby/" };
   for( const char* d : tmpdirs )
      make_dirs(d);
   define_components();
   g_bInitDone = true;
   LOGI("Runtime initialized, Ruby root: %s", g_sRubyRoot.c_str());
   return JNI_TRUE;
}

JNIEXPORT jint JNICALL
Java_com_rubyfpv_android_RubyNative_nativeAttachRadio(JNIEnv* env, jclass, jint iFd, jint iVid, jint iPid, jstring jPath)
{
   std::string sPath = jstring_to_string(env, jPath);
   return ruby_android_radio_attach(iFd, (uint16_t)iVid, (uint16_t)iPid, sPath.c_str());
}

JNIEXPORT void JNICALL
Java_com_rubyfpv_android_RubyNative_nativeDetachRadios(JNIEnv*, jclass)
{
   ruby_android_radio_detach_all();
}

JNIEXPORT jint JNICALL
Java_com_rubyfpv_android_RubyNative_nativeRadioCount(JNIEnv*, jclass)
{
   return ruby_android_radio_count();
}

JNIEXPORT jboolean JNICALL
Java_com_rubyfpv_android_RubyNative_nativeStart(JNIEnv*, jclass)
{
   if ( !g_bInitDone )
      return JNI_FALSE;
   if ( ruby_android_component_is_running("ruby_central") || g_bStarting.exchange(true) )
      return JNI_TRUE;
   std::thread([]()
   {
      LOGI("Starting Ruby controller...");
      ruby_android_component_start("ruby_android_start", NULL, 0, NULL, 0);
      wait_component_finished("ruby_android_start", 60000);
      ruby_android_component_start("ruby_central", NULL, 0, NULL, 0);
      g_bStarting = false;
   }).detach();
   return JNI_TRUE;
}

JNIEXPORT void JNICALL
Java_com_rubyfpv_android_RubyNative_nativeStop(JNIEnv*, jclass)
{
   // ruby_central stops the station components it launched when it quits;
   // stop_all catches whatever is left.
   ruby_android_component_stop("ruby_central", 5000);
   ruby_android_component_stop_all(3000);
}

JNIEXPORT jboolean JNICALL
Java_com_rubyfpv_android_RubyNative_nativeIsRunning(JNIEnv* env, jclass, jstring jName)
{
   std::string s = jstring_to_string(env, jName);
   return ruby_android_component_is_running(s.c_str()) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_com_rubyfpv_android_RubyNative_nativeSetOverlaySurface(JNIEnv* env, jclass, jobject jSurface)
{
   ANativeWindow* pWindow = (NULL != jSurface) ? ANativeWindow_fromSurface(env, jSurface) : NULL;
   ruby_android_bridge_set_overlay_window(pWindow);
   if ( NULL != pWindow )
      ANativeWindow_release(pWindow);   // the bridge holds its own reference
}

JNIEXPORT void JNICALL
Java_com_rubyfpv_android_RubyNative_nativeSetVideoSurface(JNIEnv* env, jclass, jobject jSurface)
{
   ANativeWindow* pWindow = (NULL != jSurface) ? ANativeWindow_fromSurface(env, jSurface) : NULL;
   ruby_android_bridge_set_video_window(pWindow);
   if ( NULL != pWindow )
      ANativeWindow_release(pWindow);
}

JNIEXPORT void JNICALL
Java_com_rubyfpv_android_RubyNative_nativeInput(JNIEnv*, jclass, jint iEvent)
{
   ruby_android_bridge_push_input((uint32_t)iEvent);
}

JNIEXPORT jintArray JNICALL
Java_com_rubyfpv_android_RubyNative_nativeVideoInfo(JNIEnv* env, jclass)
{
   int w = 0, h = 0, codec = 0;
   uint32_t frames = 0;
   ruby_android_bridge_get_video_info(&w, &h, &codec, &frames);
   jint values[4] = { w, h, codec, (jint)frames };
   jintArray arr = env->NewIntArray(4);
   if ( NULL != arr )
      env->SetIntArrayRegion(arr, 0, 4, values);
   return arr;
}

JNIEXPORT jstring JNICALL
Java_com_rubyfpv_android_RubyNative_nativeStatus(JNIEnv* env, jclass)
{
   std::string s;
   char szLine[256];
   int iCount = ruby_android_radio_count();
   if ( 0 == iCount )
      s += "No USB radio attached\n";
   for( int i=0; i<iCount; i++ )
   {
      ruby_android_radio_status_t st;
      if ( ! ruby_android_radio_get_status(i, &st) )
         continue;
      snprintf(szLine, sizeof(szLine), "%s: %s %s, %u MHz, rx %llu, tx %llu (err %llu), %d dBm\n",
         st.szName, st.szChip, st.szMAC, st.uFrequencyMhz,
         (unsigned long long)st.uRxPackets, (unsigned long long)st.uTxPackets, (unsigned long long)st.uTxErrors,
         st.iLastRssiDbm);
      s += szLine;
   }
   const char* comps[] = { "ruby_central", "ruby_rt_station", "ruby_rx_telemetry", "ruby_tx_rc", "ruby_player_android" };
   for( const char* c : comps )
   {
      snprintf(szLine, sizeof(szLine), "%s: %s\n", c, ruby_android_component_is_running(c) ? "running" : "stopped");
      s += szLine;
   }
   return env->NewStringUTF(s.c_str());
}

}  // extern "C"
