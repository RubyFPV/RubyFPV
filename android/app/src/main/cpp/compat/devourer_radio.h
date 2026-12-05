#pragma once

// Devourer-backed radios for the Android build. One RadioDevice per USB
// adapter the app was granted. Ruby reaches it through the pcap shim
// (pcap_devourer.cpp) for RX/TX and through emulated `iw` commands
// (compat_shell.cpp) for channel and TX power.

#include <stddef.h>
#include <stdint.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct libusb_context;
struct libusb_device_handle;
class IRadio;
namespace devourer { class UsbDeviceLock; }

namespace ruby_android {

// Receives every frame the adapter delivers. Called on the radio's RX thread;
// implementations must not block or call back into the radio.
class RxListener
{
   public:
      virtual ~RxListener() = default;
      virtual void onFrame(const uint8_t* pRadiotapFrame, size_t uLength) = 0;
};

class RadioDevice
{
   public:
      RadioDevice();
      ~RadioDevice();

      bool open(int iUsbFd, uint16_t uVid, uint16_t uPid, const std::string& sName, const std::string& sLockDir);
      void close();

      const std::string& name() const { return m_sName; }
      const std::string& chipName() const { return m_sChip; }
      const std::string& macAddress() const { return m_sMAC; }
      int rubyChipType() const { return m_iRubyChip; }
      uint16_t vendorId() const { return m_uVid; }
      uint16_t productId() const { return m_uPid; }
      uint32_t frequencyMhz() const { return m_uFrequencyMhz.load(); }

      bool setFrequency(uint32_t uFreqMhz, int iWidthMhz, int iSecondaryAbove);
      bool setTxPowerIndex(int iIndex);
      bool send(const uint8_t* pData, size_t uLength);

      void addListener(RxListener* pListener);
      void removeListener(RxListener* pListener);

      uint64_t rxPackets() const { return m_uRxPackets.load(); }
      uint64_t txPackets() const { return m_uTxPackets.load(); }
      uint64_t txErrors() const { return m_uTxErrors.load(); }
      int lastRssiDbm() const { return m_iLastRssiDbm.load(); }

   private:
      void rxLoop();
      size_t buildRadiotap(const void* pAttrib, uint8_t* pOut, bool* pbHasFcs);

      std::string m_sName;
      std::string m_sChip;
      std::string m_sMAC;
      int m_iRubyChip = 0;
      uint16_t m_uVid = 0;
      uint16_t m_uPid = 0;

      libusb_context* m_pContext = nullptr;
      libusb_device_handle* m_pHandle = nullptr;
      int m_iInterface = 0;
      std::shared_ptr<devourer::UsbDeviceLock> m_pLock;
      std::unique_ptr<IRadio> m_pRadio;
      std::thread m_RxThread;
      std::atomic<bool> m_bRxRunning{false};

      // Serializes control-plane calls (channel, TX power) with each other.
      // Never taken on the RX callback path (see IRadio::StartRxLoop docs).
      std::mutex m_ControlMutex;

      std::mutex m_ListenersMutex;
      std::vector<RxListener*> m_Listeners;

      std::atomic<uint32_t> m_uFrequencyMhz{0};
      std::atomic<uint64_t> m_uRxPackets{0};
      std::atomic<uint64_t> m_uTxPackets{0};
      std::atomic<uint64_t> m_uTxErrors{0};
      std::atomic<int> m_iLastRssiDbm{0};
};

// Registry of attached radios (index = order of attach).
RadioDevice* radio_by_name(const char* szName);
RadioDevice* radio_by_index(int iIndex);

// Realtek RX rate code -> (legacy rate in 500 kbps units) or HT/VHT MCS.
// Returns 1 for legacy (*pOut = rate * 2), 2 for MCS (*pOut = mcs index).
int decode_realtek_rate(uint16_t uRate, bool bAxCode, int* pOut);

// MHz -> Wi-Fi channel number (2.4 / 5 GHz); 0 if not a Wi-Fi channel.
int channel_from_frequency_mhz(uint32_t uFreqMhz);

}  // namespace ruby_android
