// popen()/system() for Ruby on Android.
//
// The Linux build drives the hardware with shell commands. Here:
//   * `iw dev <radio> set freq|channel|txpower ...` and `iw dev [<radio> info]`
//     are executed against the devourer radios;
//   * `pidof`/`pgrep`/`ps`/`kill`/`killall`/`pkill` and direct `ruby_*`
//     launches act on the in-process component registry;
//   * Linux system administration (ip, iwconfig, modprobe, systemctl, reboot,
//     ...) that an Android app can neither do nor needs becomes a no-op;
//   * everything else (mkdir, cp, rm, mkfifo, cat, grep, ...) runs in
//     Android's /system/bin/sh, which provides those via toybox.
// When an emulated command starts a pipeline, its output is fed to the rest
// of the pipeline in the real shell, so `iw dev X info | grep addr` works.

#define RUBY_COMPAT_IMPL
#include "android_compat.h"
#include "devourer_radio.h"
#include "ruby_android_runtime.h"

#include <android/log.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#define LOG_TAG "RubyShell"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)

using ruby_android::RadioDevice;

namespace {

std::mutex g_EmulatedMutex;
std::map<FILE*, char*> g_EmulatedFiles;  // FILE -> buffer it reads from
std::atomic<int> g_iTempCounter{0};

const char* kComponentNames[] = {"ruby_central", "ruby_rt_station", "ruby_rx_telemetry", "ruby_tx_rc", "ruby_i2c",
                                 "ruby_controller", "ruby_alive", "ruby_logger", "ruby_start", "ruby_player_android", NULL};

const char* kNoOpCommands[] = {
   "ip", "iwconfig", "ifconfig", "modprobe", "rmmod", "insmod", "lsmod", "systemctl", "service",
   "raspi-config", "reboot", "shutdown", "poweroff", "halt", "mount", "umount", "udevadm",
   "nmcli", "wpa_supplicant", "wpa_cli", "hostapd", "dhclient", "dhcpcd", "iptables", "tc",
   "ethtool", "fbset", "tvservice", "vcgencmd", "gpio", "i2cdetect", "i2cset", "i2cget",
   "lsusb", "renice", "ionice", "chrt", "taskset", "cpufreq-set", "hdparm", "fsck", "resize2fs",
   "journalctl", "dmesg", "setfont", "chvt", "aplay", "amixer", "arecord", "modinfo", "rfkill",
   "iwlist", "airmon-ng", "sysctl", "ldconfig", "update-rc.d", "nohup", "uptime", NULL};

std::vector<std::string> tokenize(const std::string& s)
{
   std::vector<std::string> tokens;
   std::istringstream in(s);
   std::string t;
   while ( in >> t )
      tokens.push_back(t);
   return tokens;
}

std::string base_name(const std::string& s)
{
   size_t pos = s.rfind('/');
   return (pos == std::string::npos) ? s : s.substr(pos + 1);
}

bool is_one_of(const std::string& s, const char** list)
{
   for( int i=0; NULL != list[i]; i++ )
      if ( s == list[i] )
         return true;
   return false;
}

// Strips wrappers that only change scheduling/privileges.
void strip_prefixes(std::vector<std::string>& t)
{
   bool bChanged = true;
   while ( bChanged && !t.empty() )
   {
      bChanged = false;
      if ( t[0] == "sudo" || t[0] == "exec" )
      {
         t.erase(t.begin());
         bChanged = true;
      }
      else if ( t[0] == "nice" )
      {
         t.erase(t.begin());
         if ( !t.empty() && t[0] == "-n" && t.size() > 1 )
            t.erase(t.begin(), t.begin() + 2);
         else if ( !t.empty() && t[0].size() > 1 && t[0][0] == '-' )
            t.erase(t.begin());
         bChanged = true;
      }
      else if ( t[0] == "timeout" && t.size() > 1 )
      {
         t.erase(t.begin(), t.begin() + 2);
         bChanged = true;
      }
   }
}

// Removes shell redirections such as 2>/dev/null, 2>&1, > file, &
void strip_redirections(std::vector<std::string>& t)
{
   std::vector<std::string> out;
   for( size_t i=0; i<t.size(); i++ )
   {
      const std::string& s = t[i];
      if ( s == "&" )
         continue;
      if ( s == ">" || s == ">>" || s == "2>" || s == "1>" )
      {
         i++;
         continue;
      }
      if ( s.find('>') != std::string::npos )
         continue;
      out.push_back(s);
   }
   t.swap(out);
}

std::string emulate_iw(const std::vector<std::string>& t, bool* pbHandled)
{
   *pbHandled = true;
   // iw dev <if> set freq <MHz> [HT20|HT40+|HT40-|5MHz|10MHz|80MHz ...]
   // iw dev <if> set channel <ch> [...]
   // iw dev <if> set txpower fixed <value>
   // iw dev <if> info  |  iw dev
   if ( t.size() >= 2 && t[1] == "dev" )
   {
      if ( t.size() == 2 )
      {
         std::string out;
         for( int i=0; ; i++ )
         {
            RadioDevice* pRadio = ruby_android::radio_by_index(i);
            if ( NULL == pRadio )
               break;
            char szBuff[256];
            snprintf(szBuff, sizeof(szBuff), "phy#%d\n\tInterface %s\n\t\tifindex %d\n\t\twdev 0x%x\n\t\taddr %s\n\t\ttype monitor\n",
               i, pRadio->name().c_str(), 100+i, i+1, pRadio->macAddress().c_str());
            out += szBuff;
         }
         return out;
      }
      RadioDevice* pRadio = ruby_android::radio_by_name(t[2].c_str());
      if ( NULL == pRadio )
      {
         // Not one of ours (e.g. the phone's own wlan0): report nothing.
         return "";
      }
      if ( t.size() >= 4 && t[3] == "info" )
      {
         char szBuff[512];
         snprintf(szBuff, sizeof(szBuff), "Interface %s\n\tifindex %d\n\twdev 0x1\n\taddr %s\n\ttype monitor\n\twiphy 0\n\tchannel %d (%u MHz), width: 20 MHz\n",
            pRadio->name().c_str(), 100, pRadio->macAddress().c_str(),
            ruby_android::channel_from_frequency_mhz(pRadio->frequencyMhz()), pRadio->frequencyMhz());
         return szBuff;
      }
      if ( t.size() >= 6 && t[3] == "set" && (t[4] == "freq" || t[4] == "channel") )
      {
         uint32_t uFreq = (uint32_t)strtoul(t[5].c_str(), NULL, 10);
         if ( t[4] == "channel" )
            uFreq = (uFreq <= 14) ? ((uFreq == 14) ? 2484 : 2407 + 5*uFreq) : 5000 + 5*uFreq;
         int iWidth = 20;
         int iAbove = 1;
         if ( t.size() >= 7 )
         {
            const std::string& w = t[6];
            if ( w == "HT40+" ) { iWidth = 40; iAbove = 1; }
            else if ( w == "HT40-" ) { iWidth = 40; iAbove = 0; }
            else if ( w == "10MHz" ) iWidth = 10;
            else if ( w == "5MHz" ) iWidth = 5;
            else if ( w == "40MHz" ) iWidth = 40;
         }
         if ( !pRadio->setFrequency(uFreq, iWidth, iAbove) )
            return "command failed: Invalid argument (-22)\n";
         return "";
      }
      if ( t.size() >= 7 && t[3] == "set" && t[4] == "txpower" && t[5] == "fixed" )
      {
         // Ruby encodes the raw RTL power index as -100*index (8812AU driver
         // convention) or index*40 (8812EU/8733BU drivers).
         long lValue = strtol(t[6].c_str(), NULL, 10);
         int iIndex = (lValue < 0) ? (int)(-lValue / 100) : (int)(lValue / 40);
         pRadio->setTxPowerIndex(iIndex);
         return "";
      }
      // set type/monitor/bitrates/power_save...: devourer is always in monitor
      // mode and the rate is chosen per packet from the radiotap header.
      return "";
   }
   // iw list / phy / reg / ...: nothing to report.
   return "";
}

std::string component_ps_line(const char* szName)
{
   int iPid = ruby_android_component_is_running(szName);
   if ( iPid <= 0 )
      return "";
   char szBuff[128];
   snprintf(szBuff, sizeof(szBuff), "%5d ?        00:00:00 %s\n", iPid, szName);
   return szBuff;
}

std::string emulate_process_command(const std::vector<std::string>& t, bool* pbHandled)
{
   *pbHandled = false;
   const std::string cmd = base_name(t[0]);

   if ( cmd == "pidof" || cmd == "pgrep" )
   {
      *pbHandled = true;
      std::string out;
      for( size_t i=1; i<t.size(); i++ )
      {
         if ( t[i][0] == '-' )
            continue;
         int iPid = ruby_android_component_is_running(base_name(t[i]).c_str());
         if ( iPid > 0 )
            out += std::to_string(iPid) + "\n";
      }
      return out;
   }
   if ( cmd == "ps" )
   {
      *pbHandled = true;
      std::string out = "  PID TTY          TIME CMD\n";
      for( int i=0; NULL != kComponentNames[i]; i++ )
         out += component_ps_line(kComponentNames[i]);
      return out;
   }
   if ( cmd == "kill" )
   {
      *pbHandled = true;
      for( size_t i=1; i<t.size(); i++ )
      {
         if ( t[i][0] == '-' || t[i] == "-s" )
            continue;
         int iPid = atoi(t[i].c_str());
         const char* szName = ruby_android_component_name_for_pid(iPid);
         if ( NULL != szName )
            ruby_android_component_stop(szName, 1);  // asynchronous, like kill(2)
      }
      return "";
   }
   if ( cmd == "killall" || cmd == "pkill" )
   {
      *pbHandled = true;
      for( size_t i=1; i<t.size(); i++ )
      {
         if ( t[i][0] == '-' )
            continue;
         std::string name = base_name(t[i]);
         if ( is_one_of(name, kComponentNames) )
            ruby_android_component_stop(name.c_str(), 1);
      }
      return "";
   }
   if ( cmd.rfind("ruby_", 0) == 0 )
   {
      // Direct launch of a Ruby binary, e.g. "./ruby_rt_station -search 5745 &".
      *pbHandled = true;
      std::string params;
      for( size_t i=1; i<t.size(); i++ )
         params += (i > 1 ? " " : "") + t[i];
      ruby_android_component_start(cmd.c_str(), params.c_str(), 0, NULL, 0);
      return "";
   }
   return "";
}

// Returns true (and the output) if `szCommand` must not reach the real shell.
bool emulate(const char* szCommand, std::string& output, std::string& pipelineRest)
{
   output.clear();
   pipelineRest.clear();
   if ( NULL == szCommand )
      return true;

   std::string command(szCommand);
   std::string first = command;
   size_t uPipe = command.find('|');
   if ( uPipe != std::string::npos && (uPipe + 1 >= command.size() || command[uPipe+1] != '|') )
   {
      first = command.substr(0, uPipe);
      pipelineRest = command.substr(uPipe + 1);
   }
   // Command lists are left to the shell; Ruby uses them only for file work.
   if ( first.find("&&") != std::string::npos || first.find(';') != std::string::npos )
   {
      pipelineRest.clear();
      return false;
   }

   std::vector<std::string> t = tokenize(first);
   strip_prefixes(t);
   strip_redirections(t);
   if ( t.empty() )
   {
      pipelineRest.clear();
      return false;
   }

   const std::string cmd = base_name(t[0]);
   bool bHandled = false;
   if ( cmd == "iw" )
      output = emulate_iw(t, &bHandled);
   else if ( is_one_of(cmd, kNoOpCommands) || (cmd == "killall" && t.size() > 1 && !is_one_of(base_name(t.back()), kComponentNames)) )
      bHandled = true;
   else
      output = emulate_process_command(t, &bHandled);

   if ( !bHandled )
      pipelineRest.clear();
   return bHandled;
}

FILE* memory_file(const std::string& content)
{
   // fmemopen reads from a buffer we own until pclose; empty output reads as
   // /dev/null (fmemopen rejects a zero-sized buffer).
   if ( content.empty() )
   {
      FILE* f = fopen("/dev/null", "r");
      if ( NULL != f )
      {
         std::lock_guard<std::mutex> lock(g_EmulatedMutex);
         g_EmulatedFiles[f] = NULL;
      }
      return f;
   }
   char* pBuffer = (char*)malloc(content.size());
   if ( NULL == pBuffer )
      return NULL;
   memcpy(pBuffer, content.data(), content.size());
   FILE* f = fmemopen(pBuffer, content.size(), "r");
   if ( NULL == f )
   {
      free(pBuffer);
      return NULL;
   }
   std::lock_guard<std::mutex> lock(g_EmulatedMutex);
   g_EmulatedFiles[f] = pBuffer;
   return f;
}

FILE* run_pipeline_with_input(const std::string& input, const std::string& rest, const char* szMode)
{
   char szTemp[128];
   // Relative to the app files dir (the process working directory).
   snprintf(szTemp, sizeof(szTemp), "systmp/pipe_%d_%d.txt", getpid(), g_iTempCounter.fetch_add(1));
   FILE* f = fopen(szTemp, "w");
   if ( NULL == f )
      return memory_file(input);
   fwrite(input.data(), 1, input.size(), f);
   fclose(f);
   std::string cmd = std::string("cat ") + szTemp + " |" + rest + "; rm -f " + szTemp;
   return popen(cmd.c_str(), szMode);
}

}  // namespace

extern "C" {

FILE* ruby_compat_popen(const char* szCommand, const char* szMode)
{
   std::string output, rest;
   if ( !emulate(szCommand, output, rest) )
      return popen(szCommand, szMode);
   if ( !rest.empty() )
      return run_pipeline_with_input(output, rest, szMode);
   return memory_file(output);
}

int ruby_compat_pclose(FILE* pFile)
{
   {
      std::lock_guard<std::mutex> lock(g_EmulatedMutex);
      auto it = g_EmulatedFiles.find(pFile);
      if ( it != g_EmulatedFiles.end() )
      {
         char* pBuffer = it->second;
         g_EmulatedFiles.erase(it);
         fclose(pFile);
         free(pBuffer);
         return 0;
      }
   }
   return pclose(pFile);
}

int ruby_compat_system(const char* szCommand)
{
   if ( NULL == szCommand )
      return 1;  // a shell is available
   std::string output, rest;
   if ( !emulate(szCommand, output, rest) )
      return system(szCommand);
   if ( !rest.empty() )
   {
      FILE* f = run_pipeline_with_input(output, rest, "r");
      return (NULL != f) ? ruby_compat_pclose(f) : -1;
   }
   return 0;
}

}  // extern "C"
