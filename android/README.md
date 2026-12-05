# RubyFPV for Android

This folder builds RubyFPV as an Android app (APK). The phone or tablet acts as
the **Ruby controller / ground station**. It drives a USB Wi-Fi adapter
(RTL8812AU and the other Realtek chips devourer supports) through the
[devourer](https://github.com/OpenIPC/devourer) userspace driver over libusb.
No root and no kernel driver are needed.

The vehicle side is unchanged: it still runs the normal RubyFPV image on a
Pi/Radxa/OpenIPC board.

## Building

Requirements: Android SDK (platform 35), NDK 28.0.13004108, CMake 3.31.0
(from the SDK manager) and JDK 17 or newer.

```sh
git submodule update --init --recursive    # devourer + libusb (pinned at v1.0.29)
cd android
echo "sdk.dir=/path/to/android-sdk" > local.properties   # or set ANDROID_HOME
./gradlew :app:assembleDebug               # app/build/outputs/apk/debug/app-debug.apk
./gradlew :app:assembleRelease             # debug-signed; add your own signing config to distribute
```

Only `arm64-v8a` is built.

If you change the top-level `Makefile` source lists, regenerate
`app/src/main/cpp/cmake/ruby_sources.cmake` with `python3 tools/gen_sources.py`.

## Using it

1. Plug the adapter in through a USB-OTG adapter or hub. High-power cards such
   as the RTL8812AU often need a powered hub.
2. Android offers to open RubyFPV for the adapter. Accept, then allow USB access.
3. The app starts a foreground service. It brings the adapter up, runs the
   Ruby station components, and shows the video with Ruby's normal OSD and
   menus on top.
4. Controls:
   - On-screen buttons: MENU, ▲, ▼, BACK, QA1–QA3. Tap the picture to show or hide them.
   - Keyboard: Enter/Space, Esc/Backspace, arrow keys, 1/2/3.
   - Gamepad: A = menu, B = back, D-pad = up/down, X/Y/L1 = QA1–QA3.
   - Volume up/down = plus/minus.
5. Pair with a vehicle the usual way from Ruby's menus. STOP ends the service.

## How it works

On a Pi controller, every Ruby component is its own Linux process. They talk
over POSIX shared memory, named semaphores, SysV message queues, FIFOs and
shell commands. An app has none of that, so this port:

- **Builds every component as a shared library**: `libruby_central.so`,
  `libruby_rt_station.so`, `libruby_rx_telemetry.so`, `libruby_tx_rc.so`,
  plus two Android replacements, `libruby_android_start.so` (first-boot and
  hardware setup) and `libruby_player_android.so` (MediaCodec video player).
  - Each library's `main()` is renamed and run as a thread.
  - Each library is `dlopen`ed `RTLD_LOCAL` with `-Bsymbolic`, so it keeps a
    private copy of Ruby's globals, exactly like a separate process.
- **Emulates the missing OS services** in `librubycompat.so`
  (`app/src/main/cpp/compat`), via macros in `compat/android_compat.h`:
  - `shm_open` → memfd.
  - `sem_open` → in-process registry.
  - SysV message queues → in-process queues.
  - `popen`/`system` → a dispatcher:
    - `iw dev … set freq/txpower` goes to the devourer radio;
    - `pidof`/`kill` go to the component registry;
    - Linux admin commands become no-ops;
    - the rest runs in `/system/bin/sh`.
  - Also: `signal`, `exit` and `pthread_create`, handled per component.
- **Replaces libpcap with a devourer-backed shim** (`compat/pcap`).
  - It synthesises radiotap headers from devourer's RX descriptors.
  - It injects radiotap frames.
  - It evaluates Ruby's `ether[o:l]==v` BPF filters in software.
  - It exposes an eventfd, so Ruby's `select()` loops work unchanged.
  - Ruby's radio code therefore runs without modification: on Android it
    always uses the pcap TX path.
- **Display and input**:
  - Ruby's raw renderer (fbgraphics) draws into a translucent `SurfaceView`
    (`ruby/fbg_android.c`).
  - Video is decoded by `AMediaCodec` straight into a second `SurfaceView`
    underneath.
  - Buttons and keys are fed into Ruby's keyboard event queue.
- **Small `#if defined(HW_PLATFORM_ANDROID)` changes** in `code/`:
  - paths (everything is under the app's `files/ruby/`);
  - radio enumeration from devourer;
  - video forced to the shared-memory output;
  - no `fork`/`exec`.

Java side (`app/src/main/java/com/rubyfpv/android`):
- `MainActivity`: surfaces, controls, USB permission flow.
- `RubyService`: foreground service that owns the USB connections and the
  native runtime.
- `UsbRadios`: decides which USB devices may be Wi-Fi adapters.

## Limitations

- **Not tested on real hardware yet.** It builds and lints cleanly; the radio,
  video and UI paths still need on-device validation with an adapter and a vehicle.
- **Controller only.** The vehicle-side components are not built for Android.
- **Not supported:**
  - Pi/Radxa-specific features: GPIO buttons, I2C/OLED, HDMI display modes,
    the Pi camera, ruby_logger (logs go to logcat, tag `Ruby`).
  - USB tethering and other "external interface" features.
  - Controller software updates from the vehicle, and system reboots
    (they become no-ops).
- **Ruby's 720p UI.** The OSD is rendered at 720 lines and scaled to the screen.
- **No USB reset.** The adapter is not reset on open, so a card left in a bad
  state by a previous session may need to be unplugged and plugged back in.
- **Device safety check.** USB devices are only claimed if they expose a
  vendor-specific interface with one bulk-IN and two or more bulk-OUT endpoints
  (the Wi-Fi layout). This keeps the app away from USB ethernet adapters and
  card readers from the same vendors.

## Licensing

RubyFPV's license (`LICENSE`, `licenses/`) adds conditions beyond the usual
BSD-style terms. For example, it says "Military use is not permitted". devourer is
GPL-2.0, and so is any binary that links it. GPL-2.0 does not allow extra
use restrictions, so the two licenses are likely incompatible for distributing
a combined APK. Get legal advice before you publish
builds. The submodules keep each project's code and license separate in the
source tree.
