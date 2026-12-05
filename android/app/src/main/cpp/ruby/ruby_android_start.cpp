/*
 * ruby_android_start: the Android counterpart of ruby_start for a controller.
 *
 * On a Pi/Radxa controller ruby_start loads the wifi drivers, enumerates the
 * radios, does first boot setup, creates the IPC channels and starts
 * ruby_controller, which in turn starts ruby_central. On Android there are no
 * drivers to load (devourer drives the USB radios from userspace) and nothing
 * to configure in the OS, so this keeps only the steps the other components
 * rely on. The app runs it once per session, before starting ruby_central.
 *
 * Runs as a Ruby component (thread) of the app; built with
 * -Dmain=ruby_component_main.
 */

#include "base/base.h"
#include "base/config.h"
#include "base/models.h"
#include "base/hardware.h"
#include "base/hardware_radio.h"
#include "base/hardware_radio_txpower.h"
#include "base/hardware_procs.h"
#include "base/ctrl_settings.h"
#include "base/ctrl_interfaces.h"
#include "base/ctrl_preferences.h"
#include "base/ruby_ipc.h"
#include "radio/radioflags.h"

#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void _write_system_type_controller()
{
   char szFile[MAX_FILE_PATH_SIZE];
   strcpy(szFile, FOLDER_CONFIG);
   strcat(szFile, FILE_CONFIG_SYSTEM_TYPE);
   FILE* fd = fopen(szFile, "w");
   if ( NULL == fd )
   {
      log_softerror_and_alarm("Failed to write system type file %s", szFile);
      return;
   }
   // Controller (not a vehicle), no known board.
   fprintf(fd, "%d %u\n", 0, (u32)BOARD_TYPE_NONE);
   fclose(fd);
}

static void _create_default_controller_model()
{
   static Model s_Model;
   log_line("Creating a default (controller side) model.");
   s_Model.resetToDefaults(true);
   s_Model.resetRadioLinksParams();

   s_Model.radioInterfacesParams.interfaces_count = 1;
   s_Model.radioInterfacesParams.interface_radiotype_and_driver[0] = 0xFF0000;
   s_Model.radioInterfacesParams.interface_supported_bands[0] = RADIO_HW_SUPPORTED_BAND_24;
   strcpy(s_Model.radioInterfacesParams.interface_szMAC[0], "YYYYYY");
   strcpy(s_Model.radioInterfacesParams.interface_szPort[0], "Y");
   s_Model.radioInterfacesParams.interface_current_frequency_khz[0] = DEFAULT_FREQUENCY;
   s_Model.radioInterfacesParams.interface_capabilities_flags[0] = RADIO_HW_CAPABILITY_FLAG_CAN_RX | RADIO_HW_CAPABILITY_FLAG_CAN_TX;
   s_Model.radioInterfacesParams.interface_capabilities_flags[0] |= RADIO_HW_CAPABILITY_FLAG_CAN_USE_FOR_VIDEO | RADIO_HW_CAPABILITY_FLAG_CAN_USE_FOR_DATA;

   s_Model.radioLinksParams.link_radio_flags_tx[0] = DEFAULT_RADIO_FRAMES_FLAGS;
   s_Model.radioLinksParams.link_radio_flags_rx[0] = DEFAULT_RADIO_FRAMES_FLAGS;
   s_Model.radioLinksParams.downlink_datarate_video_bps[0] = DEFAULT_RADIO_DATARATE_VIDEO;
   s_Model.radioLinksParams.downlink_datarate_data_bps[0] = DEFAULT_RADIO_DATARATE_DATA;
   s_Model.radioLinksParams.uplink_datarate_video_bps[0] = DEFAULT_RADIO_DATARATE_VIDEO;
   s_Model.radioLinksParams.uplink_datarate_data_bps[0] = DEFAULT_RADIO_DATARATE_DATA;

   s_Model.populateRadioInterfacesInfoFromHardware();
   s_Model.b_mustSyncFromVehicle = true;
   s_Model.is_spectator = false;

   char szFile[MAX_FILE_PATH_SIZE];
   strcpy(szFile, FOLDER_CONFIG);
   strcat(szFile, FILE_CONFIG_CURRENT_VEHICLE_MODEL);
   s_Model.saveToFile(szFile, false);
}

int main(int argc, char* argv[])
{
   if ( (argc > 1) && (0 == strcmp(argv[argc-1], "-ver")) )
   {
      printf("%d.%d (b-%d)", SYSTEM_SW_VERSION_MAJOR, SYSTEM_SW_VERSION_MINOR, SYSTEM_SW_BUILD_NUMBER);
      return 0;
   }

   log_init("RubyStart");
   log_arguments(argc, argv);
   log_line("Ruby Android controller start...");

   char szFile[MAX_FILE_PATH_SIZE];
   bool bFirstBoot = false;
   strcpy(szFile, FOLDER_CONFIG);
   strcat(szFile, FILE_CONFIG_SYSTEM_TYPE);
   if ( access(szFile, R_OK) == -1 )
      bFirstBoot = true;
   _write_system_type_controller();

   // Radios: always a fresh enumeration of what devourer drives right now.
   hardware_radio_remove_stored_config();
   hardware_reset_radio_enumerated_flag();
   hardware_enumerate_radio_interfaces();
   log_line("Found %d radio interfaces (%d supported).", hardware_get_radio_interfaces_count(), hardware_get_supported_radio_interfaces_count());

   if ( ! load_Preferences() )
      save_Preferences();
   if ( ! load_ControllerSettings() )
      save_ControllerSettings();
   if ( ! load_ControllerInterfacesSettings() )
      save_ControllerInterfacesSettings();

   strcpy(szFile, FOLDER_CONFIG);
   strcat(szFile, FILE_CONFIG_CURRENT_VEHICLE_MODEL);
   if ( access(szFile, R_OK) == -1 )
      _create_default_controller_model();

   // Same rule as ruby_start: with a single card (or all disabled), the first
   // card must be enabled for video and data.
   bool bAllDisabled = true;
   for( int i=0; i<hardware_get_radio_interfaces_count(); i++ )
   {
      radio_hw_info_t* pNIC = hardware_get_radio_info(i);
      u32 uFlags = controllerGetCardFlags(pNIC->szMAC);
      if ( ! (uFlags & RADIO_HW_CAPABILITY_FLAG_DISABLED) )
         bAllDisabled = false;
   }
   if ( (bAllDisabled || (hardware_get_radio_interfaces_count() < 2)) && (hardware_get_radio_interfaces_count() > 0) )
   {
      log_line("Single radio card or all disabled. Enable the first card for video and data.");
      radio_hw_info_t* pNIC = hardware_get_radio_info(0);
      u32 uFlags = controllerGetCardFlags(pNIC->szMAC);
      uFlags &= ~(RADIO_HW_CAPABILITY_FLAG_DISABLED);
      uFlags |= RADIO_HW_CAPABILITY_FLAG_CAN_USE_FOR_VIDEO;
      uFlags |= RADIO_HW_CAPABILITY_FLAG_CAN_USE_FOR_DATA;
      controllerSetCardFlags(pNIC->szMAC, uFlags);
      save_ControllerInterfacesSettings();
      load_ControllerInterfacesSettings();
   }

   if ( bFirstBoot )
   {
      // Low default TX power until the user picks one.
      for( int i=0; i<hardware_get_radio_interfaces_count(); i++ )
      {
         radio_hw_info_t* pNIC = hardware_get_radio_info(i);
         if ( hardware_radio_driver_is_rtl8812au_card(pNIC->iRadioDriver) )
            hardware_radio_set_txpower_raw_rtl8812au(i, 10);
         if ( hardware_radio_driver_is_rtl8812eu_card(pNIC->iRadioDriver) )
            hardware_radio_set_txpower_raw_rtl8812eu(i, 10);
      }
   }

   strcpy(szFile, FOLDER_CONFIG);
   strcat(szFile, FILE_CONFIG_CURRENT_VERSION);
   FILE* fd = fopen(szFile, "w");
   if ( NULL != fd )
   {
      fprintf(fd, "%u\n", (((u32)SYSTEM_SW_VERSION_MAJOR)<<8) | (u32)SYSTEM_SW_VERSION_MINOR | (((u32)SYSTEM_SW_BUILD_NUMBER)<<16));
      fclose(fd);
   }

   ruby_init_ipc_channels();
   hardware_save_radio_info();

   log_line("Ruby Android controller start completed.");
   return 0;
}
