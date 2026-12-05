#pragma once

/*
 * Android compatibility layer for the RubyFPV ground station code.
 *
 * On a Pi/Radxa controller every Ruby component (ruby_central, ruby_rt_station,
 * ruby_rx_telemetry, ...) is its own Linux process, and they talk through POSIX
 * shared memory, named semaphores, SysV message queues and shell commands
 * (iw, ip, pidof, kill, ...).
 *
 * An Android app gets none of that: bionic has no shm_open, sem_open returns
 * ENOSYS, SysV IPC is blocked by SELinux, and an app cannot see or drive a
 * kernel Wi-Fi interface. So on Android every component runs as a thread of
 * the app process and this header reroutes the missing primitives to
 * in-process implementations in librubycompat.so (the compat sources):
 *
 *   shm_open/shm_unlink     -> named memfd registry (mmap MAP_SHARED still works)
 *   sem_open/close/unlink   -> named sem_t registry
 *   msgget/msgsnd/msgrcv/ctl-> in-process message queues
 *   ftok                    -> path hash (the hashed file need not exist)
 *   popen/pclose/system     -> command dispatcher: radio commands ("iw dev ...
 *                              set freq/txpower") go to the devourer radio,
 *                              process commands (pidof/kill) to the component
 *                              registry, Linux-only admin commands become
 *                              no-ops, the rest run in Android's /system/bin/sh
 *   signal(SIGINT/TERM/QUIT)-> recorded per component, so stopping one
 *                              component calls only its own quit handler
 *
 * The 802.11 monitor-mode radio itself is reached through a libpcap-compatible
 * API (compat/pcap/pcap.h) backed by the devourer userspace driver.
 *
 * Files that implement the shims define RUBY_COMPAT_IMPL before including this
 * header so they can still call the real libc functions.
 */

#ifdef __ANDROID__

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <signal.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/msg.h>

#ifdef __cplusplus
extern "C" {
#endif

int ruby_compat_shm_open(const char* szName, int iFlags, mode_t uMode);
int ruby_compat_shm_unlink(const char* szName);

sem_t* ruby_compat_sem_open(const char* szName, int iFlags, ...);
int ruby_compat_sem_close(sem_t* pSem);
int ruby_compat_sem_unlink(const char* szName);

int ruby_compat_msgget(key_t key, int iFlags);
int ruby_compat_msgsnd(int iQueueId, const void* pMsg, size_t uSize, int iFlags);
ssize_t ruby_compat_msgrcv(int iQueueId, void* pMsg, size_t uSize, long lType, int iFlags);
int ruby_compat_msgctl(int iQueueId, int iCmd, struct msqid_ds* pBuf);
key_t ruby_compat_ftok(const char* szPath, int iId);

FILE* ruby_compat_popen(const char* szCommand, const char* szMode);
int ruby_compat_pclose(FILE* pFile);
int ruby_compat_system(const char* szCommand);

typedef void (*ruby_compat_sighandler_t)(int);
ruby_compat_sighandler_t ruby_compat_signal(int iSignal, ruby_compat_sighandler_t pHandler);

// Threads created by a component are tracked so the component's library is
// only unloaded once all of them have finished (see compat_components.cpp).
int ruby_compat_pthread_create(pthread_t* pThread, const pthread_attr_t* pAttr, void* (*pFunc)(void*), void* pArg);

// exit()/_exit() from a component ends that component's thread, not the app.
void ruby_compat_exit(int iCode) __attribute__((noreturn));

// bionic has no pthread_cancel; Ruby only uses it as a last resort after a
// graceful stop timed out, so this logs and leaves the thread running.
int ruby_compat_pthread_cancel(pthread_t thread);

// CPU affinity: bionic lacks the pthread_*affinity_np helpers. Setting the
// calling thread's affinity maps to sched_setaffinity(gettid()); other
// threads and attribute-based affinity are not supported and are ignored.
int ruby_compat_pthread_getaffinity_np(pthread_t thread, size_t uSize, cpu_set_t* pSet);
int ruby_compat_pthread_setaffinity_np(pthread_t thread, size_t uSize, const cpu_set_t* pSet);
int ruby_compat_pthread_attr_setaffinity_np(pthread_attr_t* pAttr, size_t uSize, const cpu_set_t* pSet);

// Component (former process) registry, used by base/hardware_procs.cpp.
int ruby_android_component_is_running(const char* szName);   // returns pseudo-PID or 0
int ruby_android_component_start(const char* szName, const char* szParams, int iWait, char* szOutput, int iMaxOutput);
int ruby_android_component_stop(const char* szName, int iTimeoutMs);

// Name of the devourer-backed radio interface, as seen by the Ruby code.
#define RUBY_ANDROID_RADIO_IFNAME_PREFIX "wlanusb"

// Radio enumeration hook used by base/hardware_radio.c. Fills in up to
// iMaxCount entries; returns how many USB radios devourer currently drives.
typedef struct
{
   char szName[32];
   char szDriver[32];
   char szDescription[64];
   char szMAC[32];
   char szProductId[12];  // "vvvv:pppp"
   int  iChip;             // RUBY_ANDROID_CHIP_*
   int  iSupportsBand24;
   int  iSupportsBand58;
} ruby_android_radio_desc_t;

#define RUBY_ANDROID_CHIP_UNKNOWN 0
#define RUBY_ANDROID_CHIP_RTL8812AU 1
#define RUBY_ANDROID_CHIP_RTL8812EU 2
#define RUBY_ANDROID_CHIP_RTL8733BU 3
#define RUBY_ANDROID_CHIP_OTHER_REALTEK 4

int ruby_android_radio_enumerate(ruby_android_radio_desc_t* pOut, int iMaxCount);

#ifdef __cplusplus
}
#endif

#ifndef RUBY_COMPAT_IMPL

#define shm_open(n,f,m) ruby_compat_shm_open(n,f,m)
#define shm_unlink(n) ruby_compat_shm_unlink(n)
#define sem_open ruby_compat_sem_open
#define sem_close(s) ruby_compat_sem_close(s)
#define sem_unlink(n) ruby_compat_sem_unlink(n)
#define msgget(k,f) ruby_compat_msgget(k,f)
#define msgsnd(q,m,s,f) ruby_compat_msgsnd(q,m,s,f)
#define msgrcv(q,m,s,t,f) ruby_compat_msgrcv(q,m,s,t,f)
#define msgctl(q,c,b) ruby_compat_msgctl(q,c,b)
#define ftok(p,i) ruby_compat_ftok(p,i)
#define popen(c,m) ruby_compat_popen(c,m)
#define pclose(f) ruby_compat_pclose(f)
#define system(c) ruby_compat_system(c)
#define signal(s,h) ruby_compat_signal(s,h)
#define pthread_create(t,a,f,p) ruby_compat_pthread_create(t,a,f,p)
#define exit(c) ruby_compat_exit(c)
#define pthread_cancel(t) ruby_compat_pthread_cancel(t)
#define pthread_getaffinity_np(t,s,c) ruby_compat_pthread_getaffinity_np(t,s,c)
#define pthread_setaffinity_np(t,s,c) ruby_compat_pthread_setaffinity_np(t,s,c)
#define pthread_attr_setaffinity_np(a,s,c) ruby_compat_pthread_attr_setaffinity_np(a,s,c)

#endif // RUBY_COMPAT_IMPL

#endif // __ANDROID__
