// Devourer userspace driver glue: opens a Realtek USB adapter from the file
// descriptor Android's UsbManager hands the app, keeps it in monitor mode, and
// turns devourer's parsed RX packets back into radiotap frames for Ruby.

#define RUBY_COMPAT_IMPL
#include "android_compat.h"
#include "devourer_radio.h"
#include "ruby_android_runtime.h"

#include <android/log.h>
#include <string.h>

#include <libusb.h>

#include "IRadio.h"
#include "RxPacket.h"
#include "UsbDeviceLock.h"
#include "UsbOpen.h"
#include "WiFiDriver.h"
#include "ieee80211_radiotap.h"

#define LOG_TAG "RubyRadio"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGW(...) __android_log_print(ANDROID_LOG_WARN, LOG_TAG, __VA_ARGS__)

namespace ruby_android {

namespace {

std::mutex g_RadiosMutex;
std::vector<std::unique_ptr<RadioDevice>> g_Radios;
std::string g_sLockDir;

// Legacy rates of Realtek descriptor codes 0x00..0x0B, in 500 kbps units.
const uint8_t kLegacyRates500k[12] = {2, 4, 11, 22, 12, 18, 24, 36, 48, 72, 96, 108};

}  // namespace

int decode_realtek_rate(uint16_t uRate, bool bAxCode, int* pOut)
{
   if ( uRate < 12 )
   {
      *pOut = kLegacyRates500k[uRate];
      return 1;
   }
   if ( bAxCode )
   {
      // 802.11ax-generation 9-bit code: HT 0x80+, VHT 0x100+, HE 0x180+,
      // with the spatial stream in bits 4..5 for VHT/HE.
      if ( uRate >= 0x80 && uRate < 0x100 )
         *pOut = uRate - 0x80;
      else
         *pOut = (uRate & 0x0F) + 8 * ((uRate >> 4) & 0x03);
      return 2;
   }
   // Jaguar/HalMAC descriptor code: HT MCS0..31 at 0x0C, VHT 1-4SS MCS0..9 at 0x2C.
   if ( uRate < 0x2C )
      *pOut = uRate - 0x0C;
   else
   {
      int iVht = uRate - 0x2C;
      *pOut = (iVht % 10) + 8 * (iVht / 10);  // reported as the HT-equivalent index
   }
   return 2;
}

int channel_from_frequency_mhz(uint32_t uFreqMhz)
{
   if ( uFreqMhz == 2484 )
      return 14;
   if ( uFreqMhz >= 2412 && uFreqMhz <= 2472 )
      return (uFreqMhz - 2407) / 5;
   if ( uFreqMhz >= 5000 && uFreqMhz <= 5925 )
      return (uFreqMhz - 5000) / 5;
   return 0;
}

RadioDevice::RadioDevice() {}

RadioDevice::~RadioDevice()
{
   close();
}

// Realtek/MediaTek Wi-Fi adapters expose one vendor-specific interface with
// a bulk-IN endpoint and at least two bulk-OUT (per-queue) endpoints. USB
// ethernet chips from the same vendors have a single bulk-OUT endpoint, mass
// storage (ZeroCD) is class 0x08: both are rejected before anything is claimed.
static bool looks_like_wifi_interface(libusb_device_handle* pHandle, int iInterface)
{
   libusb_config_descriptor* pConfig = NULL;
   if ( libusb_get_active_config_descriptor(libusb_get_device(pHandle), &pConfig) != 0 || NULL == pConfig )
      return true; // unconfigured chip (config 0): let devourer decide
   bool bOk = false;
   for ( int i = 0; i < pConfig->bNumInterfaces && !bOk; i++ )
   {
      const libusb_interface* pIf = &pConfig->interface[i];
      for ( int a = 0; a < pIf->num_altsetting && !bOk; a++ )
      {
         const libusb_interface_descriptor* pAlt = &pIf->altsetting[a];
         if ( pAlt->bInterfaceNumber != iInterface || pAlt->bInterfaceClass != LIBUSB_CLASS_VENDOR_SPEC )
            continue;
         int iBulkIn = 0, iBulkOut = 0;
         for ( int e = 0; e < pAlt->bNumEndpoints; e++ )
         {
            const libusb_endpoint_descriptor* pEp = &pAlt->endpoint[e];
            if ( (pEp->bmAttributes & 0x03) != LIBUSB_TRANSFER_TYPE_BULK )
               continue;
            if ( pEp->bEndpointAddress & LIBUSB_ENDPOINT_IN )
               iBulkIn++;
            else
               iBulkOut++;
         }
         bOk = (iBulkIn >= 1) && (iBulkOut >= 2);
      }
   }
   libusb_free_config_descriptor(pConfig);
   return bOk;
}

bool RadioDevice::open(int iUsbFd, uint16_t uVid, uint16_t uPid, const std::string& sName, const std::string& sLockDir)
{
   m_sName = sName;
   m_uVid = uVid;
   m_uPid = uPid;

   Logger_t logger = std::make_shared<Logger>();

   // Android forbids enumerating /dev/bus/usb; the app only holds the fd it
   // was granted, so libusb must not scan and must accept a wrapped fd.
   libusb_set_option(NULL, LIBUSB_OPTION_NO_DEVICE_DISCOVERY);
   libusb_set_option(NULL, LIBUSB_OPTION_WEAK_AUTHORITY);
   int rc = libusb_init(&m_pContext);
   if ( rc < 0 )
   {
      LOGW("libusb_init failed: %d", rc);
      m_pContext = nullptr;
      return false;
   }
   rc = libusb_wrap_sys_device(m_pContext, (intptr_t)iUsbFd, &m_pHandle);
   if ( rc < 0 || NULL == m_pHandle )
   {
      LOGW("libusb_wrap_sys_device(fd=%d) failed: %d", iUsbFd, rc);
      close();
      return false;
   }

   m_iInterface = devourer::find_wifi_interface(m_pHandle);
   if ( ! looks_like_wifi_interface(m_pHandle, m_iInterface) )
   {
      // Claiming detaches any kernel driver; never do that to a device that
      // is not a Wi-Fi adapter (Realtek also makes USB ethernet/card readers).
      LOGW("USB device %04x:%04x interface %d does not look like a Wi-Fi adapter; not claiming it", uVid, uPid, m_iInterface);
      close();
      return false;
   }
   // No USB reset: the adapter was just enumerated by Android, and a reset
   // would re-enumerate it and invalidate the fd the app holds.
   rc = devourer::claim_interface_then_reset(m_pHandle, m_iInterface, logger, false, m_pLock, sLockDir, m_pContext);
   if ( rc != 0 )
   {
      LOGW("Claiming USB interface %d failed: %d", m_iInterface, rc);
      close();
      return false;
   }

   try
   {
      WiFiDriver driver(logger);
      m_pRadio = driver.CreateRadio(m_pHandle, m_pContext, m_pLock);
   }
   catch ( const std::exception& e )
   {
      LOGW("devourer CreateRadio threw: %s", e.what());
   }
   if ( !m_pRadio )
   {
      LOGW("devourer does not support adapter %04x:%04x", uVid, uPid);
      close();
      return false;
   }

   devourer::AdapterCaps caps = m_pRadio->GetAdapterCaps();
   m_sChip = (caps.marketing_names && caps.marketing_names[0]) ? caps.marketing_names : (caps.chip_name ? caps.chip_name : "Realtek");
   switch ( caps.generation )
   {
      case devourer::ChipGeneration::Jaguar1: m_iRubyChip = RUBY_ANDROID_CHIP_RTL8812AU; break;
      case devourer::ChipGeneration::Jaguar3: m_iRubyChip = (caps.chip_name && strstr(caps.chip_name, "8822E")) ? RUBY_ANDROID_CHIP_RTL8812EU : RUBY_ANDROID_CHIP_OTHER_REALTEK; break;
      case devourer::ChipGeneration::Rtl8733b: m_iRubyChip = RUBY_ANDROID_CHIP_RTL8733BU; break;
      default: m_iRubyChip = RUBY_ANDROID_CHIP_OTHER_REALTEK; break;
   }

   uint8_t mac[6] = {0};
   if ( !m_pRadio->GetPermanentMacAddress(mac) )
   {
      // Stable, locally administered fallback derived from the USB ids.
      mac[0] = 0x02; mac[1] = 0x52; mac[2] = (uint8_t)(uVid >> 8); mac[3] = (uint8_t)uVid;
      mac[4] = (uint8_t)(uPid >> 8); mac[5] = (uint8_t)uPid;
   }
   char szMac[24];
   snprintf(szMac, sizeof(szMac), "%02X:%02X:%02X:%02X:%02X:%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
   m_sMAC = szMac;

   // Bring the chip up for TX and RX on a placeholder channel; Ruby sets the
   // link frequency right after it opens the interface.
   SelectedChannel channel = {};
   channel.Channel = 36;
   channel.ChannelOffset = 0;
   channel.ChannelWidth = CHANNEL_WIDTH_20;
   try
   {
      m_pRadio->InitWrite(channel);
   }
   catch ( const std::exception& e )
   {
      LOGW("devourer InitWrite threw: %s", e.what());
      close();
      return false;
   }
   m_uFrequencyMhz = 5180;

   m_bRxRunning = true;
   m_RxThread = std::thread(&RadioDevice::rxLoop, this);
   LOGI("Radio %s ready: %s (%04x:%04x), MAC %s", m_sName.c_str(), m_sChip.c_str(), uVid, uPid, m_sMAC.c_str());
   return true;
}

void RadioDevice::close()
{
   if ( m_pRadio && m_bRxRunning )
   {
      m_bRxRunning = false;
      m_pRadio->StopRxLoop();
   }
   if ( m_RxThread.joinable() )
      m_RxThread.join();
   m_pRadio.reset();
   if ( NULL != m_pHandle )
   {
      libusb_release_interface(m_pHandle, m_iInterface);
      libusb_close(m_pHandle);
      m_pHandle = nullptr;
   }
   m_pLock.reset();
   if ( NULL != m_pContext )
   {
      libusb_exit(m_pContext);
      m_pContext = nullptr;
   }
}

size_t RadioDevice::buildRadiotap(const void* pAttribPtr, uint8_t* pOut, bool* pbHasFcs)
{
   const rx_pkt_attrib& a = *(const rx_pkt_attrib*)pAttribPtr;

   int iChains = 0;
   for( int i=0; i<4; i++ )
      if ( a.rssi[i] != 0 )
         iChains = i+1;

   // Presence words: word 0 = flags, rate|mcs, combined dBm; then one word per
   // RF chain (dBm + antenna index), linked with the EXT + radiotap-namespace
   // bits - the layout Linux mac80211 produces, which Ruby's parser expects.
   uint32_t uWords[5];
   int iWords = 0;
   int iRateValue = 0;
   int iRateKind = decode_realtek_rate(a.data_rate, a.ppdu_type != 0xff, &iRateValue);

   uint32_t w0 = (1u << IEEE80211_RADIOTAP_FLAGS);
   w0 |= (iRateKind == 1) ? (1u << IEEE80211_RADIOTAP_RATE) : (1u << IEEE80211_RADIOTAP_MCS);
   if ( iChains > 0 )
      w0 |= (1u << IEEE80211_RADIOTAP_DBM_ANTSIGNAL) | (1u << IEEE80211_RADIOTAP_RADIOTAP_NAMESPACE) | (1u << IEEE80211_RADIOTAP_EXT);
   uWords[iWords++] = w0;
   for( int i=0; i<iChains; i++ )
   {
      uint32_t w = (1u << IEEE80211_RADIOTAP_DBM_ANTSIGNAL) | (1u << IEEE80211_RADIOTAP_ANTENNA);
      if ( i < iChains-1 )
         w |= (1u << IEEE80211_RADIOTAP_RADIOTAP_NAMESPACE) | (1u << IEEE80211_RADIOTAP_EXT);
      uWords[iWords++] = w;
   }

   size_t pos = 8 + 4 * (iWords - 1);
   pOut[0] = 0;
   pOut[1] = 0;
   for( int i=0; i<iWords; i++ )
      memcpy(pOut + 4 + 4*i, &uWords[i], 4);

   // Every field below is u8-sized, so no alignment padding is needed.
   uint8_t uFlags = 0;
   *pbHasFcs = a.fcs_present;
   if ( a.fcs_present )
      uFlags |= IEEE80211_RADIOTAP_F_FCS;
   if ( a.crc_err )
      uFlags |= IEEE80211_RADIOTAP_F_BADFCS;
   if ( a.sgi && iRateKind == 1 )
      uFlags |= 0x80;  // IEEE80211_RADIOTAP_F_SHORTGI
   pOut[pos++] = uFlags;

   if ( iRateKind == 1 )
      pOut[pos++] = (uint8_t)iRateValue;
   else
   {
      pOut[pos++] = IEEE80211_RADIOTAP_MCS_HAVE_BW | IEEE80211_RADIOTAP_MCS_HAVE_MCS | IEEE80211_RADIOTAP_MCS_HAVE_GI;
      uint8_t uMcsFlags = (a.bw == 1) ? IEEE80211_RADIOTAP_MCS_BW_40 : IEEE80211_RADIOTAP_MCS_BW_20;
      if ( a.sgi )
         uMcsFlags |= IEEE80211_RADIOTAP_MCS_SGI;
      pOut[pos++] = uMcsFlags;
      pOut[pos++] = (uint8_t)iRateValue;
   }

   if ( iChains > 0 )
   {
      // Raw path PWDB -> dBm (devourer's convention, see RxQuality.h).
      int iBest = -127;
      for( int i=0; i<iChains; i++ )
         if ( a.rssi[i] != 0 && (int)a.rssi[i] - 110 > iBest )
            iBest = (int)a.rssi[i] - 110;
      pOut[pos++] = (uint8_t)(int8_t)iBest;
      m_iLastRssiDbm = iBest;
      for( int i=0; i<iChains; i++ )
      {
         int iDbm = (a.rssi[i] != 0) ? ((int)a.rssi[i] - 110) : -127;
         pOut[pos++] = (uint8_t)(int8_t)iDbm;
         pOut[pos++] = (uint8_t)i;
      }
   }

   pOut[2] = (uint8_t)(pos & 0xFF);
   pOut[3] = (uint8_t)(pos >> 8);
   return pos;
}

void RadioDevice::rxLoop()
{
   pthread_setname_np(pthread_self(), "devourer-rx");
   std::vector<uint8_t> frame;
   frame.reserve(4096);
   auto callback = [this, &frame](const Packet& packet)
   {
      if ( packet.Data.empty() )
         return;
      uint8_t header[64];
      bool bHasFcs = false;
      size_t uHeader = buildRadiotap(&packet.RxAtrib, header, &bHasFcs);
      frame.resize(uHeader + packet.Data.size());
      memcpy(frame.data(), header, uHeader);
      memcpy(frame.data() + uHeader, packet.Data.data(), packet.Data.size());
      m_uRxPackets.fetch_add(1);

      std::lock_guard<std::mutex> lock(m_ListenersMutex);
      for( RxListener* pListener : m_Listeners )
         pListener->onFrame(frame.data(), frame.size());
   };

   while ( m_bRxRunning )
   {
      try
      {
         m_pRadio->StartRxLoop(callback);
      }
      catch ( const std::exception& e )
      {
         LOGW("devourer RX loop on %s threw: %s", m_sName.c_str(), e.what());
      }
      if ( m_bRxRunning )
      {
         // Returned without being asked to: USB hiccup or adapter unplugged.
         // Back off briefly and restart; detach() will clear m_bRxRunning.
         LOGW("devourer RX loop on %s exited; restarting.", m_sName.c_str());
         std::this_thread::sleep_for(std::chrono::milliseconds(200));
      }
   }
}

bool RadioDevice::setFrequency(uint32_t uFreqMhz, int iWidthMhz, int iSecondaryAbove)
{
   int iChannel = channel_from_frequency_mhz(uFreqMhz);
   if ( 0 == iChannel || !m_pRadio )
   {
      LOGW("%s: unsupported frequency %u MHz", m_sName.c_str(), uFreqMhz);
      return false;
   }
   SelectedChannel channel = {};
   channel.Channel = (uint8_t)iChannel;
   channel.ChannelWidth = CHANNEL_WIDTH_20;
   channel.ChannelOffset = 0;
   if ( iWidthMhz == 40 )
   {
      channel.ChannelWidth = CHANNEL_WIDTH_40;
      // Realtek HAL_PRIME_CHNL_OFFSET: 1 = primary is the lower 20 MHz (HT40+).
      channel.ChannelOffset = iSecondaryAbove ? 1 : 2;
   }
   else if ( iWidthMhz == 10 )
      channel.ChannelWidth = CHANNEL_WIDTH_10;
   else if ( iWidthMhz == 5 )
      channel.ChannelWidth = CHANNEL_WIDTH_5;

   std::lock_guard<std::mutex> lock(m_ControlMutex);
   try
   {
      m_pRadio->SetMonitorChannel(channel);
   }
   catch ( const std::exception& e )
   {
      LOGW("%s: SetMonitorChannel(%d) threw: %s", m_sName.c_str(), iChannel, e.what());
      return false;
   }
   m_uFrequencyMhz = uFreqMhz;
   LOGI("%s tuned to %u MHz (channel %d, %d MHz wide)", m_sName.c_str(), uFreqMhz, iChannel, iWidthMhz);
   return true;
}

bool RadioDevice::setTxPowerIndex(int iIndex)
{
   if ( !m_pRadio )
      return false;
   std::lock_guard<std::mutex> lock(m_ControlMutex);
   devourer::TxPowerCaps caps = m_pRadio->GetTxPowerCaps();
   if ( !caps.supported )
   {
      LOGW("%s: TX power control not supported by this chip", m_sName.c_str());
      return false;
   }
   if ( caps.index_max > 0 && iIndex > caps.index_max )
      iIndex = caps.index_max;
   if ( iIndex < 0 )
      iIndex = 0;
   m_pRadio->SetTxPowerIndexOverride(iIndex);
   LOGI("%s TX power index set to %d", m_sName.c_str(), iIndex);
   return true;
}

bool RadioDevice::send(const uint8_t* pData, size_t uLength)
{
   if ( !m_pRadio )
      return false;
   bool bOk = false;
   try
   {
      bOk = m_pRadio->send_packet(pData, uLength);
   }
   catch ( const std::exception& e )
   {
      LOGW("%s: send_packet threw: %s", m_sName.c_str(), e.what());
   }
   if ( bOk )
      m_uTxPackets.fetch_add(1);
   else
      m_uTxErrors.fetch_add(1);
   return bOk;
}

void RadioDevice::addListener(RxListener* pListener)
{
   std::lock_guard<std::mutex> lock(m_ListenersMutex);
   m_Listeners.push_back(pListener);
}

void RadioDevice::removeListener(RxListener* pListener)
{
   std::lock_guard<std::mutex> lock(m_ListenersMutex);
   for( auto it = m_Listeners.begin(); it != m_Listeners.end(); ++it )
      if ( *it == pListener )
      {
         m_Listeners.erase(it);
         break;
      }
}

RadioDevice* radio_by_name(const char* szName)
{
   if ( NULL == szName )
      return nullptr;
   std::lock_guard<std::mutex> lock(g_RadiosMutex);
   for( auto& r : g_Radios )
      if ( r->name() == szName )
         return r.get();
   return nullptr;
}

RadioDevice* radio_by_index(int iIndex)
{
   std::lock_guard<std::mutex> lock(g_RadiosMutex);
   if ( iIndex < 0 || iIndex >= (int)g_Radios.size() )
      return nullptr;
   return g_Radios[iIndex].get();
}

}  // namespace ruby_android

using namespace ruby_android;

extern "C" {

void ruby_android_set_lock_dir(const char* szDir)
{
   std::lock_guard<std::mutex> lock(g_RadiosMutex);
   g_sLockDir = (NULL != szDir) ? szDir : "";
}

int ruby_android_radio_attach(int iUsbFd, uint16_t uVendorId, uint16_t uProductId, const char* szUsbPath)
{
   std::string sLockDir;
   int iIndex;
   {
      std::lock_guard<std::mutex> lock(g_RadiosMutex);
      sLockDir = g_sLockDir;
      iIndex = (int)g_Radios.size();
   }
   std::unique_ptr<RadioDevice> pRadio(new RadioDevice());
   std::string sName = std::string(RUBY_ANDROID_RADIO_IFNAME_PREFIX) + std::to_string(iIndex);
   LOGI("Attaching USB radio %04x:%04x (%s) as %s", uVendorId, uProductId, (NULL != szUsbPath) ? szUsbPath : "", sName.c_str());
   if ( !pRadio->open(iUsbFd, uVendorId, uProductId, sName, sLockDir) )
      return -1;
   std::lock_guard<std::mutex> lock(g_RadiosMutex);
   g_Radios.push_back(std::move(pRadio));
   return (int)g_Radios.size() - 1;
}

void ruby_android_radio_detach_all()
{
   std::vector<std::unique_ptr<RadioDevice>> radios;
   {
      std::lock_guard<std::mutex> lock(g_RadiosMutex);
      radios.swap(g_Radios);
   }
   radios.clear();  // closes each device outside the registry lock
}

int ruby_android_radio_count()
{
   std::lock_guard<std::mutex> lock(g_RadiosMutex);
   return (int)g_Radios.size();
}

int ruby_android_radio_get_status(int iIndex, ruby_android_radio_status_t* pStatus)
{
   RadioDevice* pRadio = radio_by_index(iIndex);
   if ( NULL == pRadio || NULL == pStatus )
      return 0;
   memset(pStatus, 0, sizeof(*pStatus));
   strncpy(pStatus->szName, pRadio->name().c_str(), sizeof(pStatus->szName)-1);
   strncpy(pStatus->szChip, pRadio->chipName().c_str(), sizeof(pStatus->szChip)-1);
   strncpy(pStatus->szMAC, pRadio->macAddress().c_str(), sizeof(pStatus->szMAC)-1);
   pStatus->uFrequencyMhz = pRadio->frequencyMhz();
   pStatus->uRxPackets = pRadio->rxPackets();
   pStatus->uTxPackets = pRadio->txPackets();
   pStatus->uTxErrors = pRadio->txErrors();
   pStatus->iLastRssiDbm = pRadio->lastRssiDbm();
   return 1;
}

int ruby_android_radio_enumerate(ruby_android_radio_desc_t* pOut, int iMaxCount)
{
   std::lock_guard<std::mutex> lock(g_RadiosMutex);
   int iCount = 0;
   for( auto& r : g_Radios )
   {
      if ( iCount >= iMaxCount )
         break;
      ruby_android_radio_desc_t& d = pOut[iCount++];
      memset(&d, 0, sizeof(d));
      strncpy(d.szName, r->name().c_str(), sizeof(d.szName)-1);
      strncpy(d.szDescription, r->chipName().c_str(), sizeof(d.szDescription)-1);
      strncpy(d.szMAC, r->macAddress().c_str(), sizeof(d.szMAC)-1);
      snprintf(d.szProductId, sizeof(d.szProductId), "%04x:%04x", r->vendorId(), r->productId());
      d.iChip = r->rubyChipType();
      switch ( d.iChip )
      {
         case RUBY_ANDROID_CHIP_RTL8812AU: strcpy(d.szDriver, "rtl88xxau"); break;
         case RUBY_ANDROID_CHIP_RTL8812EU: strcpy(d.szDriver, "rtl88x2eu"); break;
         case RUBY_ANDROID_CHIP_RTL8733BU: strcpy(d.szDriver, "rtl8733bu"); break;
         default: strcpy(d.szDriver, "devourer"); break;
      }
      d.iSupportsBand24 = 1;
      d.iSupportsBand58 = 1;
   }
   return iCount;
}

}  // extern "C"
