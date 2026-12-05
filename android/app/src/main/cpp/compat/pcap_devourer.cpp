// libpcap subset over devourer radios (see compat/pcap/pcap.h).

#define RUBY_COMPAT_IMPL
#include "android_compat.h"
#include "pcap/pcap.h"
#include "devourer_radio.h"

#include <android/log.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/eventfd.h>
#include <sys/time.h>

#include <deque>
#include <mutex>
#include <string>
#include <vector>

#define LOG_TAG "RubyPcap"
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

using ruby_android::RadioDevice;

namespace {

// One clause of the filters Ruby builds: ether[offset:size] == value, where
// `ether` is the 802.11 header that follows the radiotap header and multi-byte
// values compare in network byte order (libpcap semantics).
struct FilterClause
{
   unsigned int uOffset;
   unsigned int uSize;
   uint32_t uValue;
};

const size_t kMaxQueuedFrames = 4096;

bool parse_filter(const char* szFilter, std::vector<FilterClause>& clauses)
{
   clauses.clear();
   if ( NULL == szFilter )
      return true;
   const char* p = szFilter;
   while ( *p )
   {
      while ( *p == ' ' || *p == '\t' )
         p++;
      if ( 0 == *p )
         break;
      unsigned int uOffset = 0, uSize = 0;
      unsigned long uValue = 0;
      int iConsumed = 0;
      if ( 3 != sscanf(p, "ether[%i:%u] == %li%n", (int*)&uOffset, &uSize, (long*)&uValue, &iConsumed) || iConsumed <= 0 )
         return false;
      if ( uSize != 1 && uSize != 2 && uSize != 4 )
         return false;
      clauses.push_back(FilterClause{uOffset, uSize, (uint32_t)uValue});
      p += iConsumed;
      while ( *p == ' ' || *p == '\t' )
         p++;
      if ( 0 == *p )
         break;
      if ( p[0] != '&' || p[1] != '&' )
         return false;
      p += 2;
   }
   return true;
}

}  // namespace

struct pcap : public ruby_android::RxListener
{
   std::string sName;
   RadioDevice* pRadio = nullptr;
   int iSnapLen = 4096;
   int iEventFd = -1;
   bool bListening = false;
   char szErr[PCAP_ERRBUF_SIZE] = {0};

   std::mutex mutex;
   std::vector<FilterClause> filter;
   bool bFilterValid = true;
   std::deque<std::vector<uint8_t>> queue;
   std::vector<uint8_t> current;    // frame returned by the last pcap_next
   struct pcap_pkthdr currentHeader;
   uint64_t uDropped = 0;

   void startListening()
   {
      if ( bListening || NULL == pRadio )
         return;
      bListening = true;
      pRadio->addListener(this);
   }

   bool matches(const uint8_t* pFrame, size_t uLength)
   {
      if ( uLength < 4 )
         return false;
      size_t uRadiotap = pFrame[2] | (pFrame[3] << 8);
      if ( uRadiotap >= uLength )
         return false;
      const uint8_t* p80211 = pFrame + uRadiotap;
      size_t u80211 = uLength - uRadiotap;
      for( const FilterClause& c : filter )
      {
         if ( c.uOffset + c.uSize > u80211 )
            return false;
         uint32_t v = 0;
         for( unsigned int i=0; i<c.uSize; i++ )
            v = (v << 8) | p80211[c.uOffset + i];
         if ( v != c.uValue )
            return false;
      }
      return true;
   }

   void onFrame(const uint8_t* pFrame, size_t uLength) override
   {
      std::lock_guard<std::mutex> lock(mutex);
      if ( !matches(pFrame, uLength) )
         return;
      if ( queue.size() >= kMaxQueuedFrames )
      {
         // Reader fell behind: drop the oldest, like a full socket buffer.
         queue.pop_front();
         uDropped++;
      }
      bool bWasEmpty = queue.empty();
      queue.emplace_back(pFrame, pFrame + uLength);
      if ( bWasEmpty )
      {
         uint64_t one = 1;
         (void)write(iEventFd, &one, sizeof(one));
      }
   }
};

extern "C" {

pcap_t* pcap_create(const char* szSource, char* szErrBuf)
{
   RadioDevice* pRadio = ruby_android::radio_by_name(szSource);
   if ( NULL == pRadio )
   {
      if ( NULL != szErrBuf )
         snprintf(szErrBuf, PCAP_ERRBUF_SIZE, "No devourer radio named %s", (NULL != szSource) ? szSource : "(null)");
      return NULL;
   }
   pcap_t* p = new pcap();
   p->sName = szSource;
   p->pRadio = pRadio;
   p->iEventFd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
   if ( p->iEventFd < 0 )
   {
      if ( NULL != szErrBuf )
         snprintf(szErrBuf, PCAP_ERRBUF_SIZE, "eventfd failed: %s", strerror(errno));
      delete p;
      return NULL;
   }
   return p;
}

pcap_t* pcap_open_live(const char* szSource, int iSnapLen, int iPromisc, int iTimeoutMs, char* szErrBuf)
{
   (void)iPromisc; (void)iTimeoutMs;
   pcap_t* p = pcap_create(szSource, szErrBuf);
   if ( NULL != p )
   {
      p->iSnapLen = iSnapLen;
      p->startListening();
   }
   return p;
}

int pcap_activate(pcap_t* p) { return (NULL != p) ? 0 : PCAP_ERROR; }

void pcap_close(pcap_t* p)
{
   if ( NULL == p )
      return;
   if ( p->bListening && NULL != p->pRadio )
      p->pRadio->removeListener(p);
   if ( p->iEventFd >= 0 )
      close(p->iEventFd);
   delete p;
}

int pcap_set_snaplen(pcap_t* p, int iSnapLen)
{
   if ( NULL == p ) return PCAP_ERROR;
   p->iSnapLen = iSnapLen;
   return 0;
}
int pcap_snapshot(pcap_t* p) { return (NULL != p) ? p->iSnapLen : PCAP_ERROR; }
int pcap_set_promisc(pcap_t* p, int) { return (NULL != p) ? 0 : PCAP_ERROR; }
int pcap_set_timeout(pcap_t* p, int) { return (NULL != p) ? 0 : PCAP_ERROR; }
int pcap_set_immediate_mode(pcap_t* p, int) { return (NULL != p) ? 0 : PCAP_ERROR; }
int pcap_setnonblock(pcap_t* p, int, char*) { return (NULL != p) ? 0 : PCAP_ERROR; }
int pcap_setdirection(pcap_t* p, pcap_direction_t) { return (NULL != p) ? 0 : PCAP_ERROR; }
int pcap_datalink(pcap_t* p) { return (NULL != p) ? DLT_IEEE802_11_RADIO : PCAP_ERROR; }
int pcap_get_selectable_fd(pcap_t* p) { return (NULL != p) ? p->iEventFd : -1; }
char* pcap_geterr(pcap_t* p) { return (NULL != p) ? p->szErr : (char*)"invalid pcap handle"; }

int pcap_compile(pcap_t* p, struct bpf_program* pProgram, const char* szFilter, int, bpf_u_int32)
{
   if ( NULL == p || NULL == pProgram )
      return PCAP_ERROR;
   // The "program" is the filter text itself; pcap_setfilter parses it.
   pProgram->bf_len = 0;
   pProgram->bf_insns = (struct bpf_insn*)strdup((NULL != szFilter) ? szFilter : "");
   return 0;
}

int pcap_setfilter(pcap_t* p, struct bpf_program* pProgram)
{
   if ( NULL == p || NULL == pProgram )
      return PCAP_ERROR;
   const char* szFilter = (const char*)pProgram->bf_insns;
   {
      std::lock_guard<std::mutex> lock(p->mutex);
      p->bFilterValid = parse_filter(szFilter, p->filter);
      if ( !p->bFilterValid )
      {
         p->filter.clear();
         snprintf(p->szErr, sizeof(p->szErr), "Unsupported filter expression: %s", (NULL != szFilter) ? szFilter : "");
      }
   }
   p->startListening();
   if ( !p->bFilterValid )
   {
      LOGW("%s", p->szErr);
      return PCAP_ERROR;
   }
   return 0;
}

void pcap_freecode(struct bpf_program* pProgram)
{
   if ( NULL == pProgram )
      return;
   free(pProgram->bf_insns);
   pProgram->bf_insns = NULL;
}

const u_char* pcap_next(pcap_t* p, struct pcap_pkthdr* pHeader)
{
   if ( NULL == p )
      return NULL;
   p->startListening();
   std::lock_guard<std::mutex> lock(p->mutex);
   if ( p->queue.empty() )
      return NULL;
   p->current.swap(p->queue.front());
   p->queue.pop_front();
   if ( p->queue.empty() )
   {
      uint64_t uCount = 0;
      (void)read(p->iEventFd, &uCount, sizeof(uCount));
   }
   gettimeofday(&p->currentHeader.ts, NULL);
   p->currentHeader.len = (bpf_u_int32)p->current.size();
   p->currentHeader.caplen = (bpf_u_int32)((int)p->current.size() < p->iSnapLen ? p->current.size() : p->iSnapLen);
   if ( NULL != pHeader )
      *pHeader = p->currentHeader;
   return p->current.data();
}

int pcap_next_ex(pcap_t* p, struct pcap_pkthdr** ppHeader, const u_char** ppData)
{
   if ( NULL == p )
      return PCAP_ERROR;
   const u_char* pData = pcap_next(p, NULL);
   if ( NULL == pData )
      return 0;
   if ( NULL != ppHeader )
      *ppHeader = &p->currentHeader;
   if ( NULL != ppData )
      *ppData = pData;
   return 1;
}

int pcap_inject(pcap_t* p, const void* pData, size_t uSize)
{
   if ( NULL == p || NULL == p->pRadio )
      return PCAP_ERROR;
   if ( !p->pRadio->send((const uint8_t*)pData, uSize) )
   {
      snprintf(p->szErr, sizeof(p->szErr), "devourer send_packet failed");
      return PCAP_ERROR;
   }
   return (int)uSize;
}

int pcap_sendpacket(pcap_t* p, const u_char* pData, int iSize)
{
   return (pcap_inject(p, pData, (size_t)iSize) == iSize) ? 0 : PCAP_ERROR;
}

}  // extern "C"
