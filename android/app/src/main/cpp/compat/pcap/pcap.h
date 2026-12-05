#pragma once

/*
 * Minimal libpcap-compatible API for RubyFPV on Android.
 *
 * Ruby's radio layer (code/radio/radiolink.c) opens monitor-mode interfaces
 * with libpcap and reads radiotap-framed 802.11 packets from them. Android has
 * neither libpcap nor a monitor-mode kernel interface, so this header provides
 * the subset of the libpcap API Ruby uses, implemented in compat/pcap_devourer.cpp
 * on top of the devourer userspace Realtek driver:
 *
 *  - pcap_create(name) opens the devourer radio registered under `name`;
 *  - pcap_next() returns the next received frame, re-wrapped in a radiotap
 *    header built from the chip's RX descriptor (rate/MCS, per-chain dBm, FCS);
 *  - pcap_inject() hands a radiotap + 802.11 frame to devourer for injection;
 *  - pcap_get_selectable_fd() returns an eventfd that becomes readable when
 *    frames are queued, so Ruby's select()-based RX threads work unchanged.
 *
 * pcap_compile/pcap_setfilter accept the only filter shape Ruby builds, a
 * conjunction of `ether[offset:len] == value` tests (frame type and the Ruby
 * port encoded in the address fields), and evaluate it in software on every
 * received frame; a filter in any other form is rejected with an error.
 */

#include <stdint.h>
#include <sys/types.h>
#include <sys/time.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PCAP_ERRBUF_SIZE 256
#define PCAP_ERROR -1
#define PCAP_D_INOUT 0
#define PCAP_D_IN 1
#define PCAP_D_OUT 2
#define DLT_IEEE802_11_RADIO 127
#define DLT_PRISM_HEADER 119

typedef struct pcap pcap_t;
typedef unsigned int bpf_u_int32;
typedef unsigned char u_char;
typedef int pcap_direction_t;

struct pcap_pkthdr
{
   struct timeval ts;
   bpf_u_int32 caplen;
   bpf_u_int32 len;
};

struct bpf_insn
{
   unsigned short code;
   unsigned char jt;
   unsigned char jf;
   bpf_u_int32 k;
};

struct bpf_program
{
   unsigned int bf_len;
   struct bpf_insn* bf_insns;
};

pcap_t* pcap_create(const char* szSource, char* szErrBuf);
pcap_t* pcap_open_live(const char* szSource, int iSnapLen, int iPromisc, int iTimeoutMs, char* szErrBuf);
int pcap_activate(pcap_t* p);
void pcap_close(pcap_t* p);

int pcap_set_snaplen(pcap_t* p, int iSnapLen);
int pcap_snapshot(pcap_t* p);
int pcap_set_promisc(pcap_t* p, int iPromisc);
int pcap_set_timeout(pcap_t* p, int iTimeoutMs);
int pcap_set_immediate_mode(pcap_t* p, int iImmediate);
int pcap_setnonblock(pcap_t* p, int iNonBlock, char* szErrBuf);
int pcap_setdirection(pcap_t* p, pcap_direction_t iDirection);
int pcap_datalink(pcap_t* p);
int pcap_get_selectable_fd(pcap_t* p);
char* pcap_geterr(pcap_t* p);

int pcap_compile(pcap_t* p, struct bpf_program* pProgram, const char* szFilter, int iOptimize, bpf_u_int32 uNetmask);
int pcap_setfilter(pcap_t* p, struct bpf_program* pProgram);
void pcap_freecode(struct bpf_program* pProgram);

const u_char* pcap_next(pcap_t* p, struct pcap_pkthdr* pHeader);
int pcap_next_ex(pcap_t* p, struct pcap_pkthdr** ppHeader, const u_char** ppData);
int pcap_inject(pcap_t* p, const void* pData, size_t uSize);
int pcap_sendpacket(pcap_t* p, const u_char* pData, int iSize);

#ifdef __cplusplus
}
#endif
