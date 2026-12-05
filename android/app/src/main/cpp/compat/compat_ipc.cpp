// In-process replacements for POSIX shared memory, named semaphores and SysV
// message queues (see android_compat.h for why). All Ruby components live in
// one process on Android, so a process-wide registry keyed by name/key gives
// exactly the semantics the multi-process Linux build relies on.

#define RUBY_COMPAT_IMPL
#include "android_compat.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <time.h>

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace {

// ---------------------------------------------------------------- shared memory

std::mutex g_ShmMutex;
std::map<std::string, int> g_ShmByName;  // name -> memfd (kept open as the "file")

int create_memfd(const char* szName)
{
   // memfd_create is in every kernel Android 8+ ships with (>= 3.18); call the
   // syscall directly because the libc wrapper only appeared in API 30.
   int fd = (int)syscall(__NR_memfd_create, szName, MFD_CLOEXEC);
   return fd;
}

// ---------------------------------------------------------------- semaphores

std::mutex g_SemMutex;
struct NamedSem
{
   sem_t* pSem;
   int iOpenCount;
   bool bUnlinked;
};
std::map<std::string, NamedSem> g_SemByName;
std::map<sem_t*, std::string> g_SemNameByPtr;

// ---------------------------------------------------------------- message queues

struct MsgQueue
{
   key_t key;
   std::deque<std::vector<uint8_t>> messages;  // each: [long mtype][payload]
   size_t uBytes = 0;
};

const size_t kMsgQueueMaxBytes = 2 * 1024 * 1024;  // generous vs Linux MSGMNB (16K)
std::mutex g_MsgMutex;
std::map<int, MsgQueue> g_MsgQueues;
std::map<key_t, int> g_MsgIdByKey;
int g_iNextMsgId = 1;

}  // namespace

extern "C" {

int ruby_compat_shm_open(const char* szName, int iFlags, mode_t)
{
   if ( (NULL == szName) || (0 == szName[0]) )
   {
      errno = EINVAL;
      return -1;
   }
   std::lock_guard<std::mutex> lock(g_ShmMutex);
   auto it = g_ShmByName.find(szName);
   if ( it == g_ShmByName.end() )
   {
      if ( !(iFlags & O_CREAT) )
      {
         errno = ENOENT;
         return -1;
      }
      int fd = create_memfd(szName);
      if ( fd < 0 )
         return -1;
      it = g_ShmByName.emplace(szName, fd).first;
   }
   else if ( (iFlags & O_CREAT) && (iFlags & O_EXCL) )
   {
      errno = EEXIST;
      return -1;
   }
   // Hand out a private dup so the caller may close() it freely.
   return fcntl(it->second, F_DUPFD_CLOEXEC, 0);
}

int ruby_compat_shm_unlink(const char* szName)
{
   if ( NULL == szName )
   {
      errno = EINVAL;
      return -1;
   }
   std::lock_guard<std::mutex> lock(g_ShmMutex);
   auto it = g_ShmByName.find(szName);
   if ( it == g_ShmByName.end() )
   {
      errno = ENOENT;
      return -1;
   }
   // Existing mappings stay valid after the fd is closed, as on Linux.
   close(it->second);
   g_ShmByName.erase(it);
   return 0;
}

sem_t* ruby_compat_sem_open(const char* szName, int iFlags, ...)
{
   unsigned int uValue = 0;
   if ( iFlags & O_CREAT )
   {
      va_list args;
      va_start(args, iFlags);
      (void)va_arg(args, int);  // mode
      uValue = va_arg(args, unsigned int);
      va_end(args);
   }
   if ( (NULL == szName) || (0 == szName[0]) )
   {
      errno = EINVAL;
      return SEM_FAILED;
   }

   std::lock_guard<std::mutex> lock(g_SemMutex);
   // sem_unlink() renames or frees the entry, so a name found here is live.
   auto it = g_SemByName.find(szName);
   if ( it != g_SemByName.end() )
   {
      if ( (iFlags & O_CREAT) && (iFlags & O_EXCL) )
      {
         errno = EEXIST;
         return SEM_FAILED;
      }
      it->second.iOpenCount++;
      return it->second.pSem;
   }
   if ( !(iFlags & O_CREAT) )
   {
      errno = ENOENT;
      return SEM_FAILED;
   }
   sem_t* pSem = new sem_t;
   if ( 0 != sem_init(pSem, 0, uValue) )
   {
      delete pSem;
      return SEM_FAILED;
   }
   g_SemByName[szName] = NamedSem{pSem, 1, false};
   g_SemNameByPtr[pSem] = szName;
   return pSem;
}

static void _release_sem_if_unused(std::map<std::string, NamedSem>::iterator it)
{
   if ( it->second.bUnlinked && it->second.iOpenCount <= 0 )
   {
      sem_destroy(it->second.pSem);
      g_SemNameByPtr.erase(it->second.pSem);
      delete it->second.pSem;
      g_SemByName.erase(it);
   }
}

int ruby_compat_sem_close(sem_t* pSem)
{
   std::lock_guard<std::mutex> lock(g_SemMutex);
   auto itName = g_SemNameByPtr.find(pSem);
   if ( itName == g_SemNameByPtr.end() )
   {
      errno = EINVAL;
      return -1;
   }
   auto it = g_SemByName.find(itName->second);
   if ( it != g_SemByName.end() )
   {
      it->second.iOpenCount--;
      _release_sem_if_unused(it);
   }
   return 0;
}

int ruby_compat_sem_unlink(const char* szName)
{
   if ( NULL == szName )
   {
      errno = EINVAL;
      return -1;
   }
   std::lock_guard<std::mutex> lock(g_SemMutex);
   auto it = g_SemByName.find(szName);
   if ( it == g_SemByName.end() || it->second.bUnlinked )
   {
      errno = ENOENT;
      return -1;
   }
   it->second.bUnlinked = true;
   if ( it->second.iOpenCount > 0 )
   {
      // Detach the name so a later sem_open(O_CREAT) makes a fresh semaphore,
      // while current holders keep using theirs until they sem_close it.
      std::string sAnon = std::string("\x01unlinked:") + szName + ":" + std::to_string((uintptr_t)it->second.pSem);
      NamedSem ns = it->second;
      g_SemByName.erase(it);
      g_SemByName[sAnon] = ns;
      g_SemNameByPtr[ns.pSem] = sAnon;
      return 0;
   }
   _release_sem_if_unused(it);
   return 0;
}

key_t ruby_compat_ftok(const char* szPath, int iId)
{
   // FNV-1a over the path; low 24 bits + project id, like glibc's layout.
   uint32_t h = 2166136261u;
   for( const char* p = (NULL != szPath) ? szPath : ""; *p; p++ )
   {
      h ^= (uint8_t)*p;
      h *= 16777619u;
   }
   return (key_t)(((uint32_t)(iId & 0xFF) << 24) | (h & 0x00FFFFFF));
}

int ruby_compat_msgget(key_t key, int iFlags)
{
   std::lock_guard<std::mutex> lock(g_MsgMutex);
   if ( key != IPC_PRIVATE )
   {
      auto it = g_MsgIdByKey.find(key);
      if ( it != g_MsgIdByKey.end() )
      {
         if ( (iFlags & IPC_CREAT) && (iFlags & IPC_EXCL) )
         {
            errno = EEXIST;
            return -1;
         }
         return it->second;
      }
      if ( !(iFlags & IPC_CREAT) )
      {
         errno = ENOENT;
         return -1;
      }
   }
   int id = g_iNextMsgId++;
   g_MsgQueues[id].key = key;
   if ( key != IPC_PRIVATE )
      g_MsgIdByKey[key] = id;
   return id;
}

int ruby_compat_msgsnd(int iQueueId, const void* pMsg, size_t uSize, int iFlags)
{
   if ( NULL == pMsg )
   {
      errno = EFAULT;
      return -1;
   }
   const long lType = *(const long*)pMsg;
   if ( lType <= 0 )
   {
      errno = EINVAL;
      return -1;
   }
   std::lock_guard<std::mutex> lock(g_MsgMutex);
   auto it = g_MsgQueues.find(iQueueId);
   if ( it == g_MsgQueues.end() )
   {
      errno = EINVAL;
      return -1;
   }
   if ( it->second.uBytes + uSize > kMsgQueueMaxBytes )
   {
      // Ruby always sends with IPC_NOWAIT; blocking senders are not needed.
      (void)iFlags;
      errno = EAGAIN;
      return -1;
   }
   std::vector<uint8_t> buf(sizeof(long) + uSize);
   memcpy(buf.data(), pMsg, sizeof(long) + uSize);
   it->second.uBytes += uSize;
   it->second.messages.emplace_back(std::move(buf));
   return 0;
}

ssize_t ruby_compat_msgrcv(int iQueueId, void* pMsg, size_t uSize, long lType, int iFlags)
{
   if ( NULL == pMsg )
   {
      errno = EFAULT;
      return -1;
   }
   std::lock_guard<std::mutex> lock(g_MsgMutex);
   auto it = g_MsgQueues.find(iQueueId);
   if ( it == g_MsgQueues.end() )
   {
      errno = EINVAL;
      return -1;
   }
   auto& q = it->second.messages;
   auto itMsg = q.end();
   for( auto i = q.begin(); i != q.end(); ++i )
   {
      long t = *(const long*)i->data();
      if ( (lType == 0) || (lType > 0 && t == lType) || (lType < 0 && t <= -lType) )
      {
         itMsg = i;
         break;
      }
   }
   if ( itMsg == q.end() )
   {
      // Ruby reads with IPC_NOWAIT; a blocking read would need a condvar.
      (void)iFlags;
      errno = ENOMSG;
      return -1;
   }
   size_t uPayload = itMsg->size() - sizeof(long);
   if ( uPayload > uSize )
   {
      if ( !(iFlags & MSG_NOERROR) )
      {
         errno = E2BIG;
         return -1;
      }
      uPayload = uSize;
   }
   memcpy(pMsg, itMsg->data(), sizeof(long) + uPayload);
   it->second.uBytes -= itMsg->size() - sizeof(long);
   q.erase(itMsg);
   return (ssize_t)uPayload;
}

int ruby_compat_msgctl(int iQueueId, int iCmd, struct msqid_ds* pBuf)
{
   std::lock_guard<std::mutex> lock(g_MsgMutex);
   auto it = g_MsgQueues.find(iQueueId);
   if ( it == g_MsgQueues.end() )
   {
      errno = EINVAL;
      return -1;
   }
   switch ( iCmd )
   {
      case IPC_RMID:
         if ( it->second.key != IPC_PRIVATE )
            g_MsgIdByKey.erase(it->second.key);
         g_MsgQueues.erase(it);
         return 0;
      case IPC_STAT:
         if ( NULL != pBuf )
         {
            memset(pBuf, 0, sizeof(*pBuf));
            pBuf->msg_perm.__key = it->second.key;
            pBuf->msg_qnum = it->second.messages.size();
            pBuf->msg_qbytes = kMsgQueueMaxBytes;
            pBuf->msg_cbytes = it->second.uBytes;
         }
         return 0;
      case IPC_SET:
         return 0;
      default:
         errno = EINVAL;
         return -1;
   }
}

}  // extern "C"
