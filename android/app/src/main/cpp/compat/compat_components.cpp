// Ruby "processes" as in-process components.
//
// Each Ruby executable (ruby_central, ruby_rt_station, ...) is built as its own
// shared library whose main() is renamed to ruby_component_main(). Starting a
// component dlopen()s its library and runs ruby_component_main on a new thread;
// when it returns, every thread the component created is joined (best effort)
// and the library is dlclose()d, so the next start gets freshly initialised
// globals - exactly what a new process would have had on Linux.
//
// Per-component state is carried in a thread-local pointer that is inherited
// by every thread the component creates (ruby_compat_pthread_create), so
// signal() registrations and exit() calls are attributed to the right one.

#define RUBY_COMPAT_IMPL
#include "android_compat.h"
#include "ruby_android_runtime.h"

#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define LOG_TAG "RubyComponents"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace {

typedef int (*component_main_t)(int, char**);

struct Component
{
   std::string sName;
   std::string sLibrary;
   int iPseudoPid = 0;

   // Runtime state, guarded by g_Mutex unless atomic.
   bool bRunning = false;
   bool bStopRequested = false;
   void* pLibHandle = nullptr;
   pthread_t mainThread;
   std::atomic<int> iLiveThreads{0};
   ruby_compat_sighandler_t pQuitHandler = nullptr;
   int iExitCode = 0;
   int iRunCount = 0;
};

std::mutex g_Mutex;
std::condition_variable g_Cond;
std::map<std::string, std::unique_ptr<Component>> g_Components;
int g_iNextPseudoPid = 20000;

thread_local Component* tl_pComponent = nullptr;

Component* find_by_name_locked(const char* szName)
{
   if ( NULL == szName )
      return nullptr;
   // Accept a path ("./ruby_rt_station") as the Linux code sometimes passes one.
   const char* szBase = strrchr(szName, '/');
   szBase = (NULL != szBase) ? szBase + 1 : szName;
   auto it = g_Components.find(szBase);
   return (it == g_Components.end()) ? nullptr : it->second.get();
}

struct ThreadStart
{
   Component* pComponent;
   void* (*pFunc)(void*);
   void* pArg;
};

void thread_finished(Component* pComponent)
{
   if ( NULL == pComponent )
      return;
   pComponent->iLiveThreads.fetch_sub(1);
   std::lock_guard<std::mutex> lock(g_Mutex);
   g_Cond.notify_all();
}

void cleanup_thread(void* pArg)
{
   thread_finished((Component*)pArg);
}

void* thread_trampoline(void* pArg)
{
   ThreadStart start = *(ThreadStart*)pArg;
   delete (ThreadStart*)pArg;
   tl_pComponent = start.pComponent;
   void* pResult = nullptr;
   pthread_cleanup_push(cleanup_thread, start.pComponent);
   pResult = start.pFunc(start.pArg);
   pthread_cleanup_pop(1);
   return pResult;
}

std::vector<std::string> split_args(const char* szParams)
{
   std::vector<std::string> args;
   if ( NULL == szParams )
      return args;
   std::string cur;
   bool bQuoted = false;
   for( const char* p = szParams; *p; p++ )
   {
      if ( *p == '"' )
      {
         bQuoted = !bQuoted;
         continue;
      }
      if ( !bQuoted && (*p == ' ' || *p == '\t' || *p == '\n') )
      {
         if ( !cur.empty() )
            args.push_back(cur);
         cur.clear();
         continue;
      }
      cur += *p;
   }
   if ( !cur.empty() )
      args.push_back(cur);
   // A trailing "&" means "run in background" to the shell; drop it.
   if ( !args.empty() && args.back() == "&" )
      args.pop_back();
   return args;
}

struct MainStart
{
   Component* pComponent;
   component_main_t pMain;
   std::vector<std::string> args;
};

void component_main_finished(void* pArg)
{
   Component* pComponent = (Component*)pArg;
   // Wait for the component's own worker threads, then unload its library.
   pComponent->iLiveThreads.fetch_sub(1);
   std::unique_lock<std::mutex> lock(g_Mutex);
   bool bAllDone = g_Cond.wait_for(lock, std::chrono::seconds(5), [pComponent] { return pComponent->iLiveThreads.load() <= 0; });
   if ( bAllDone )
   {
      if ( NULL != pComponent->pLibHandle )
         dlclose(pComponent->pLibHandle);
   }
   else
   {
      // Unloading code that still runs would crash the app. Keep the library
      // mapped; its next run starts with stale globals, which is logged.
      LOGW("Component %s ended with %d threads still running; library kept loaded.", pComponent->sName.c_str(), pComponent->iLiveThreads.load());
   }
   pComponent->pLibHandle = nullptr;
   pComponent->bRunning = false;
   pComponent->pQuitHandler = nullptr;
   LOGI("Component %s finished (exit code %d).", pComponent->sName.c_str(), pComponent->iExitCode);
   g_Cond.notify_all();
}

void* component_main_thread(void* pArg)
{
   std::unique_ptr<MainStart> start((MainStart*)pArg);
   Component* pComponent = start->pComponent;
   tl_pComponent = pComponent;

   std::vector<char*> argv;
   argv.push_back(const_cast<char*>(pComponent->sName.c_str()));
   for( auto& s : start->args )
      argv.push_back(const_cast<char*>(s.c_str()));
   argv.push_back(nullptr);

   pthread_setname_np(pthread_self(), pComponent->sName.substr(0, 15).c_str());
   LOGI("Component %s starting (run %d).", pComponent->sName.c_str(), pComponent->iRunCount);

   pthread_cleanup_push(component_main_finished, pComponent);
   pComponent->iExitCode = start->pMain((int)argv.size() - 1, argv.data());
   start.reset();
   pthread_cleanup_pop(1);
   return nullptr;
}

}  // namespace

extern "C" {

void ruby_android_component_define(const char* szName, const char* szLibrary)
{
   std::lock_guard<std::mutex> lock(g_Mutex);
   auto& slot = g_Components[szName];
   if ( !slot )
   {
      slot.reset(new Component());
      slot->sName = szName;
      slot->iPseudoPid = g_iNextPseudoPid;
      g_iNextPseudoPid += 10;
   }
   slot->sLibrary = szLibrary;
}

int ruby_android_component_is_running(const char* szName)
{
   std::lock_guard<std::mutex> lock(g_Mutex);
   Component* pComponent = find_by_name_locked(szName);
   return (NULL != pComponent && pComponent->bRunning) ? pComponent->iPseudoPid : 0;
}

const char* ruby_android_component_name_for_pid(int iPid)
{
   std::lock_guard<std::mutex> lock(g_Mutex);
   for( auto& it : g_Components )
      if ( it.second->iPseudoPid == iPid )
         return it.second->sName.c_str();
   return nullptr;
}

int ruby_android_component_start(const char* szName, const char* szParams, int iWait, char* szOutput, int iMaxOutput)
{
   if ( (NULL != szOutput) && (iMaxOutput > 0) )
      szOutput[0] = 0;

   std::unique_lock<std::mutex> lock(g_Mutex);
   Component* pComponent = find_by_name_locked(szName);
   if ( NULL == pComponent )
   {
      LOGW("Not starting %s: no such component in the Android build.", szName);
      return 0;
   }
   if ( pComponent->bRunning )
   {
      // One instance per component: its globals live in a single library copy.
      LOGW("Component %s is already running; ignoring start request [%s].", pComponent->sName.c_str(), (NULL != szParams) ? szParams : "");
      return pComponent->iPseudoPid;
   }

   void* pHandle = dlopen(pComponent->sLibrary.c_str(), RTLD_NOW | RTLD_LOCAL);
   if ( NULL == pHandle )
   {
      LOGW("Failed to load %s: %s", pComponent->sLibrary.c_str(), dlerror());
      return 0;
   }
   component_main_t pMain = (component_main_t)dlsym(pHandle, "ruby_component_main");
   if ( NULL == pMain )
   {
      LOGW("%s has no ruby_component_main.", pComponent->sLibrary.c_str());
      dlclose(pHandle);
      return 0;
   }

   MainStart* pStart = new MainStart{pComponent, pMain, split_args(szParams)};
   pComponent->pLibHandle = pHandle;
   pComponent->bRunning = true;
   pComponent->bStopRequested = false;
   pComponent->pQuitHandler = nullptr;
   pComponent->iLiveThreads = 1;
   pComponent->iRunCount++;

   pthread_attr_t attr;
   pthread_attr_init(&attr);
   pthread_attr_setstacksize(&attr, 8 * 1024 * 1024);  // Linux default main-thread stack
   pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
   int iRes = pthread_create(&pComponent->mainThread, &attr, component_main_thread, pStart);
   pthread_attr_destroy(&attr);
   if ( 0 != iRes )
   {
      LOGW("Failed to create thread for %s: %d", pComponent->sName.c_str(), iRes);
      delete pStart;
      dlclose(pHandle);
      pComponent->pLibHandle = nullptr;
      pComponent->bRunning = false;
      return 0;
   }

   if ( iWait )
      g_Cond.wait_for(lock, std::chrono::seconds(10), [pComponent] { return !pComponent->bRunning; });
   return pComponent->iPseudoPid;
}

int ruby_android_component_stop(const char* szName, int iTimeoutMs)
{
   ruby_compat_sighandler_t pHandler = nullptr;
   Component* pComponent = nullptr;
   {
      std::lock_guard<std::mutex> lock(g_Mutex);
      pComponent = find_by_name_locked(szName);
      if ( (NULL == pComponent) || !pComponent->bRunning )
         return 1;
      pComponent->bStopRequested = true;
      pHandler = pComponent->pQuitHandler;
   }
   LOGI("Stopping component %s...", pComponent->sName.c_str());
   // Calling the component's own SIGTERM handler is what `kill <pid>` did on
   // Linux: it flips that component's quit flag and its loops wind down.
   if ( NULL != pHandler && SIG_IGN != pHandler && SIG_DFL != pHandler )
      pHandler(SIGTERM);
   else
      LOGW("Component %s registered no quit handler.", pComponent->sName.c_str());

   std::unique_lock<std::mutex> lock(g_Mutex);
   bool bStopped = g_Cond.wait_for(lock, std::chrono::milliseconds(iTimeoutMs > 0 ? iTimeoutMs : 1), [pComponent] { return !pComponent->bRunning; });
   if ( !bStopped )
      LOGW("Component %s did not stop within %d ms.", pComponent->sName.c_str(), iTimeoutMs);
   return bStopped ? 1 : 0;
}

void ruby_android_component_stop_all(int iTimeoutMs)
{
   std::vector<std::string> names;
   {
      std::lock_guard<std::mutex> lock(g_Mutex);
      for( auto& it : g_Components )
         if ( it.second->bRunning )
            names.push_back(it.first);
   }
   for( auto& n : names )
      ruby_android_component_stop(n.c_str(), iTimeoutMs);
}

int ruby_android_component_stop_requested()
{
   Component* pComponent = tl_pComponent;
   if ( NULL == pComponent )
      return 0;
   std::lock_guard<std::mutex> lock(g_Mutex);
   return pComponent->bStopRequested ? 1 : 0;
}

ruby_compat_sighandler_t ruby_compat_signal(int iSignal, ruby_compat_sighandler_t pHandler)
{
   Component* pComponent = tl_pComponent;
   switch ( iSignal )
   {
      case SIGINT:
      case SIGTERM:
      case SIGQUIT:
      case SIGHUP:
      {
         // Never install these process-wide: the components would overwrite
         // each other's handlers, and SIGQUIT belongs to the Android runtime.
         if ( NULL == pComponent )
            return SIG_DFL;
         std::lock_guard<std::mutex> lock(g_Mutex);
         ruby_compat_sighandler_t pOld = pComponent->pQuitHandler;
         if ( pHandler != SIG_DFL && pHandler != SIG_IGN )
            pComponent->pQuitHandler = pHandler;
         return (NULL != pOld) ? pOld : SIG_DFL;
      }
      case SIGPIPE:
         // Ignoring SIGPIPE is harmless (and desirable) for the whole app.
         return signal(iSignal, pHandler);
      default:
         // Anything else (SIGSEGV handlers for crash logging, SIGUSR...) would
         // fight with the Android runtime's own handlers; record nothing.
         return SIG_DFL;
   }
}

int ruby_compat_pthread_create(pthread_t* pThread, const pthread_attr_t* pAttr, void* (*pFunc)(void*), void* pArg)
{
   Component* pComponent = tl_pComponent;
   if ( NULL == pComponent )
      return pthread_create(pThread, pAttr, pFunc, pArg);
   ThreadStart* pStart = new ThreadStart{pComponent, pFunc, pArg};
   pComponent->iLiveThreads.fetch_add(1);
   int iRes = pthread_create(pThread, pAttr, thread_trampoline, pStart);
   if ( 0 != iRes )
   {
      pComponent->iLiveThreads.fetch_sub(1);
      delete pStart;
   }
   return iRes;
}

int ruby_compat_pthread_cancel(pthread_t thread)
{
   (void)thread;
   Component* pComponent = tl_pComponent;
   LOGW("pthread_cancel requested by %s: not available on Android, thread left running.",
      (NULL != pComponent) ? pComponent->sName.c_str() : "app");
   return 0;
}

int ruby_compat_pthread_getaffinity_np(pthread_t thread, size_t uSize, cpu_set_t* pSet)
{
   if ( !pthread_equal(thread, pthread_self()) )
   {
      // Report "all CPUs" for other threads; bionic cannot query them.
      CPU_ZERO(pSet);
      long lCount = sysconf(_SC_NPROCESSORS_CONF);
      for( long i=0; i<lCount && i<CPU_SETSIZE; i++ )
         CPU_SET(i, pSet);
      return 0;
   }
   return (0 == sched_getaffinity(gettid(), uSize, pSet)) ? 0 : errno;
}

int ruby_compat_pthread_setaffinity_np(pthread_t thread, size_t uSize, const cpu_set_t* pSet)
{
   if ( !pthread_equal(thread, pthread_self()) )
      return 0;
   return (0 == sched_setaffinity(gettid(), uSize, pSet)) ? 0 : errno;
}

int ruby_compat_pthread_attr_setaffinity_np(pthread_attr_t* pAttr, size_t uSize, const cpu_set_t* pSet)
{
   (void)pAttr; (void)uSize; (void)pSet;
   return 0;
}

void ruby_compat_exit(int iCode)
{
   Component* pComponent = tl_pComponent;
   if ( NULL == pComponent )
   {
      // Not a component thread: behave like the real exit().
      exit(iCode);
   }
   LOGI("Component %s called exit(%d); ending its thread.", pComponent->sName.c_str(), iCode);
   pComponent->iExitCode = iCode;
   pthread_exit(nullptr);
}

}  // extern "C"
