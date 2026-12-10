# StatusOrb

A round "now playing" puck for the office. A **Waveshare ESP32-S3-Touch-AMOLED-1.32** (466×466 round AMOLED)
shows what Spotify is playing on your Android phone. The two talk over Bluetooth Low Energy.

```
┌──────────── Android phone ────────────┐          BLE          ┌──── ESP32-S3 AMOLED ────┐
│ Spotify app ◄─ App Remote SDK ─► StatusOrb bridge  ◄──────────► StatusOrb firmware      │
│              (auth via installed app)  │  JSON + JPEG cover     │ LVGL 9 + NimBLE         │
└────────────────────────────────────────┘                       └─────────────────────────┘
```

What the display does. It has six faces; **swipe up / down** cycles through them (wrapping): colour → clock → pomodoro → music → vertical bars → radial spectrum. The current face survives reboots. The Android app and browser show the current face in the circle; use the arrows to change it (requires updated firmware). Tap the circle to change the border colour.

- **Startup:** displays StatusOrb with a soft red-to-green-to-white glow, fading out over a five-second startup. Its optional name and firmware version stay readable. Hold the screen for three seconds during startup to clear Bluetooth pairings.
- **Colour:** the whole screen in red or green. **Long hold** toggles pulse / static.
- **Music (Spotify):**
  - The album cover is the background, darkened toward the bottom so the text stays readable.
  - Song title, artist and album sit below the centre; long texts scroll.
  - A progress bar shows elapsed time on the left and remaining time on the right.
  - **Swipe left / right** skips to the next / previous track.
  - **Tap** plays or pauses after the double-tap window.
  - **Long hold** (~0.7 s, finger still) plays or pauses.
  - **Idle:** when nothing has played for 10 s (paused, or no track at all), the music info is replaced by the full-screen colour. It returns as soon as playback starts; swiping back to Music also shows it for another 10 s.
- **Pomodoro:** a big mm:ss countdown with a progress arc and focus/break phases.
  - **Swipe left** starts, resumes or restarts it; **long hold** pauses it.
  - The duration (1–180 min, default 25) is set from the app or the browser. Starting it from the app or browser switches to this screen.
  - When time is up, the coin jumps to this screen and shows "Time's up".
- **Clock:** time and date, set by the phone or browser on connect (the coin has no RTC battery).
- **Audio visualizers:** the built-in microphone reacts to nearby sound, including room noise and speech.
  - **Vertical bars:** five white sound-reactive bars on black.
  - **Radial spectrum:** 48 reactive bars on black.
  - Both omit title/artist text and retain Music's skip/play/pause gestures.
    They remain visible when Spotify is paused; the original Music face retains its ten-second idle behaviour.
  - Like the existing faces, these are shown while a client is connected. The microphone opens only while a
    visualizer is visible, and closes when switching away, disconnecting, or showing pairing/device info.
    No audio samples are saved or transmitted. There is no live microphone label; initialization/read
    failures still show **Microphone unavailable** and are logged; switch away and back to retry.
  - Local analysis uses 16 kHz mono input, a 512-sample Hann-windowed FFT, 24 frequency bands, a noise gate
    and smoothed levels. Bars and radial are scheduled every 40 ms (25 fps target).
    Radial redraws only its animated region.
    Actual frame rates depend on rendering load and are not yet measured.
    The vertical-bars face retains the `orbit` protocol identifier for compatibility.
- **Double tap** (any screen) toggles red ↔ green. The colour shows as the 15px outer ring, or fills the screen on the colour screen and when the music screen is idle.
- **Pulse / static** (set in the app or browser) applies to both colours:
  - The ring pulses its opacity.
  - The full-screen colour pulses through the panel's own brightness, so nothing is redrawn and there's no tearing.
- **Flip** (set in the app or browser) rotates the UI 180°, for moving the coin from the desk to hanging on a monitor.
  - The default orientation is `LV_DISPLAY_ROTATION_180`.
  - Touch is polled every 15 ms, because the BSP's interrupt mode drops short taps.
  - Every touch logs a `ui: touch (x,y)->(x,y) held N ms` line in `idf.py monitor`.
- Colour, pulse, flip, screen, pomodoro duration, name and Bluetooth bonds are stored in NVS.
- Two clients (the phone and a browser) can be connected at the same time.

## Repository layout

| Path | Contents |
|---|---|
| `firmware/` | ESP-IDF 5.4 project: LVGL 9.2, NimBLE, Waveshare BSP, `esp_jpeg` |
| `firmware/main/protocol.h` | **The BLE protocol contract** (UUIDs, messages, flow control) |
| `android/` | Kotlin Android app: Spotify App Remote 0.8.0 + auth 2.1.0, BLE bridge foreground service |
| `web/` | Self-contained browser page (Web Bluetooth, Spotify Web API, Microsoft 365 free/busy) + `serve.ps1` |
| `tools/idf-env.ps1` | Loads the ESP-IDF environment in PowerShell |
| `tools/make_fonts.ps1` | Regenerates the Montserrat LVGL fonts (Latin-1 + Latin Extended-A) |

Why not MicroPython? Full-screen 466×466 JPEG covers, a smooth pulsing ring and
reliable BLE transfers of about 60 KB need native LVGL, a DMA-driven QSPI display and NimBLE, so the firmware uses ESP-IDF.

## Firmware

### Build and flash

Requirements: ESP-IDF **v5.4**. Its components (LVGL, the BSP and esp_jpeg) are fetched automatically by the component manager.

```powershell
. .\tools\idf-env.ps1          # or: your own ESP-IDF 5.4 export script
cd firmware
idf.py build
cd ..
python tools\firmware_release.py bundle --key "$env:USERPROFILE\.statusorb-signing\firmware.pem" --output firmware\build\release
.\tools\flash-signed.ps1 -Port COM5 -Bundle firmware\build\release
```

**Do not run `idf.py flash` or flash `firmware\build\statusorb.bin`: it is unsigned.**
The first USB installation must use the signed release bundle, including the new partition table.
The release command requires the original private release-signing key, stored outside the repository.
The flash helper resets only OTA boot-selection metadata and preserves NVS (bonds/settings); do not
erase the whole device. It is an initial-install/recovery tool, not the normal update path.

For detailed key creation, Android APK signing, release publishing, and USB flashing instructions,
see [Signing and flashing on Windows](#signing-and-flashing-on-windows).

`tools\idf-env.ps1` points at this machine's IDF install (`IDF_TOOLS_PATH=D:\NowPlaying\ESP`). Adjust it if
your setup differs. If you change `sdkconfig.defaults`, delete `firmware\sdkconfig` before rebuilding.

### Structure

| File | Role |
|---|---|
| `main.c` | NVS settings, display start, app task. Parses CTRL JSON (cJSON), sets the clock, routes events per client. |
| `ble.c` | NimBLE peripheral for up to 2 clients: GATT service, cover reassembly with acks, advertising, MTU events |
| `ui.c` | LVGL screens (colour, music, pomodoro, clock), colour ring/pulse, flip, gesture detection, pomodoro timer |
| `cover.c` | JPEG → RGB565 decode into PSRAM, centring, readability gradient |
| `audio.c`, `audio_analysis.c` | Visible-face-only microphone capture and local FFT/smoothed frequency bands |
| `visualizer.c`, `screens.c` | Two reactive faces and shared face identifiers |
| `fonts/` | Montserrat Bold 30 / SemiBold 22 / Medium 18, plus SemiBold 100 clock digits; 4bpp (SIL OFL, see `OFL-Montserrat.txt`) |

## Android app

### 1. Register the app with Spotify

1. Open the [Spotify Developer Dashboard](https://developer.spotify.com/dashboard) and **Create app**.
   - Redirect URI: `statusorb://callback`
   - APIs used: tick **Android**
2. In the app settings, add the Android package:
   - Package name: `com.statusorb.app`
   - SHA1 fingerprint of your signing key. For debug builds, either command works:

     ```powershell
     cd android; .\gradlew.bat signingReport
     # or
     keytool -list -v -keystore $env:USERPROFILE\.android\debug.keystore -alias androiddebugkey -storepass android -keypass android
     ```
3. While the app is in *Development mode*, add every Spotify account that will use it under **User Management**.
   Skip/previous control needs Spotify Premium.

### 2. Configure and build

Put the client ID in `android/local.properties`. This file is not committed, and Android Studio creates it with `sdk.dir`:

```properties
spotify.clientId=your_client_id_here
# optional, defaults shown; must match the dashboard redirect URI
spotify.redirectScheme=statusorb
spotify.redirectHost=callback
```

Build with JDK 17+ (Android Studio's bundled JBR, or any Temurin/OpenJDK):

```powershell
cd android
.\gradlew.bat assembleDebug           # app\build\outputs\apk\debug\app-debug.apk
.\gradlew.bat installDebug            # with a phone connected over adb
```

The Spotify App Remote SDK is not on Maven. Its `.aar` lives in `android/app/libs/` and comes from the
[spotify/android-sdk releases](https://github.com/spotify/android-sdk/releases).

For Microsoft calendar access, in the configured Entra app registration add `msauth.com.statusorb.app://auth`
as a **Mobile and desktop applications** custom redirect URI (keep the web SPA redirect too). The app uses
MSAL with a system browser, the `common` tenant, and delegated `User.Read` and `Calendars.Read` permissions;
see the browser setup below for the account types and permissions. This is a public client and uses no client secret.

### 3. Use

1. The staged guide opens Android Bluetooth settings. Pair your orb there using the six-digit
   code shown on its display, then return to StatusOrb. If multiple orbs are paired, select one;
   the selected orb is remembered for reconnection.
2. Sign in to Microsoft 365 with a personal, work or school account and grant calendar access.
3. Optionally install and log in to the Spotify app, then tap **Connect Spotify**. This uses the *Spotify installed on the device* flow:
   the Spotify app shows the consent screen for the `app-remote-control` scope, and no browser is involved.
4. Choose whether to enable Pomodoro, then finish the guide. Completion is remembered; the guide
   disappears and can be re-run through the settings cog in the top-right corner.
5. The foreground bridge service starts automatically when the app opens, once required Bluetooth
   permissions are granted. It can continue in the foreground while the app is in the background,
   subject to Android's service and notification settings, and:
   - connects to Spotify through App Remote and follows the player state;
   - scans for the StatusOrb service UUID, connects, and reconnects automatically;
   - sends the track metadata and position, plus the cover. The cover is centre-cropped to 466×466 and sent as a baseline JPEG of about 40–70 KB.
   - executes `next` / `prev` commands coming from swipes on the display.
6. In Settings, enable **Calendar controls colour**.
   While the bridge is running it refreshes the default calendar every minute: busy and out-of-office events
   are red, other events are green. A manual colour change on the phone or orb overrides automatic control
   until the next availability change; **Resume auto** clears it. Use Settings to sign out to stop
   calendar syncing. If the browser and Android automatic modes both run, they can
   both send colour changes to the orb.

The main screen shows the cover and track above a round button that mirrors and switches the display
colour, static/pulse and rotation controls side by side, and the enabled Pomodoro timer. The dot beside the
StatusOrb heading is green when the orb is connected and red otherwise; its accessible label also
reports the connection state. Settings contains the orb name, Bluetooth settings shortcut,
paired Bluetooth devices with individual removal, **Forget other paired devices**, bridge connection, Microsoft sign-in/out,
Spotify connect/disconnect and Pomodoro enable switch,
with app and connected firmware versions at the bottom. Disconnecting Spotify stops this app's
App Remote connection, not playback or the Spotify account itself.

The paired-device list requires updated firmware and includes saved devices that are not currently
connected. Each other device has an **×** button to forget it; this phone cannot forget itself. Android sends
its Bluetooth name (or model name); the web client identifies itself as Browser. Labels are saved
on the orb so they remain available after disconnection and reboot. Older unlabelled bonds use a
device ID suffix. Labels are supplied by clients and are not verified identities.
**Forget other paired devices** keeps the
phone issuing the request paired, and disconnects and removes every other saved bond. Confirm the
action in the app, then forget the orb in those devices' Bluetooth settings before pairing again.
If another device is currently pairing, wait until it finishes and try again. All bonded clients
have the same protocol permissions, so any authenticated client can send the forget request;
the browser page does not expose a button for it.

**Show booking on busy screen** is available in the Android Microsoft calendar settings and the
web calendar card, and defaults to off. When enabled, the red full-screen colour shows the current
busy/out-of-office booking title near the top (scrolling if it does not fit), with time remaining
until its end below in `hh:mm:ss`. If bookings overlap, the active busy booking ending soonest
is shown. Free and future bookings are not shown. This does not switch away from music, clock or
Pomodoro; it also works when idle music has fallen back to the red colour screen.

The preference is remembered per app/browser, independently of automatic calendar colour control.
Booking titles become visible to people nearby. Titles are not saved on the orb; details disappear
when disabled, signed out, calendar data becomes unavailable, the sender disconnects, the booking
ends, or after 90 seconds without a refresh. Connected clients refresh them every 30 seconds.
If two enabled clients send details, the latest sender controls the displayed booking.
Browser booking selection, refresh/clear behavior and UTF-8 message sizing can be tested with
`node --test web\booking.test.cjs` from the repository root.

Browser face selection, capability gating, device confirmation, errors and disconnects are covered by
`node --test web\bluetooth.test.cjs`. Host audio/face tests can be built with a native C compiler:
`cl /nologo /I firmware\main firmware\tests\audio_analysis_test.c firmware\main\audio_analysis.c firmware\main\screens.c /Fe:audio_analysis_test.exe`
(run from a Visual Studio developer shell), then run `.\audio_analysis_test.exe`.

Pomodoro runs four focus blocks, with a short break after each of the first three and one long
break after the fourth. Defaults are 25 / 5 / 15 minutes. Tap the duration buttons in the app to
configure each (1–180 minutes); these durations are saved on the orb. Phases advance automatically
through one cycle; after the long break the next cycle waits for Start or a left swipe on the orb.
Reset returns to focus block 1. Editing durations does not alter a
running or paused countdown. The browser's duration control edits the current phase.
While a phase is running, its colour temporarily overrides the screen and ring: red for focus,
green for breaks. Pausing, resetting, disabling the timer or completing the cycle restores the
normal colour; colour changes made during a phase are retained for then. The app and browser
continue to show the normal colour setting. A booking is only shown when the displayed colour is red.
The countdown updates locally. Disabling Pomodoro persists on the orb, hides the app controls,
skips the orb screen and pauses a running timer. Re-enabling permits resuming it. The browser also
disables timer controls when the orb reports this setting. The bridge synchronizes the orb clock
on connection and every 30 minutes.

At startup, STATUSORB glows red, transitions through green to white, then fades out during the
last second of a five-second startup. The glow mask is rendered and blurred once, not per frame.
The optional custom name stays stationary (displayed in uppercase without changing its
stored/discovery spelling).
“Hold to reset device” appears above the firmware version at the bottom of the startup screen;
holding for three seconds during startup clears pairings, not the name or other settings. Holding
the screen keeps the title visible while the reset is in progress.

After startup, hold a still finger within the top 25 pixels for three seconds to show firmware
version and the currently connected devices under “CONNECTED DEVICES” in the same font as the clock
date. It is also available while waiting for a connection. When both a saved-bond slot and a
connection slot are free, tap **Pair new device** to display a code, then connect from the new
device. The unused code expires after two minutes; tap its screen to cancel before pairing starts.
Otherwise tap the info screen to close it or wait 15 seconds; pairing prompts take priority. The
timer continues in the background. Pairing initiated by a device without using this button still works.
After startup, when no authenticated Bluetooth clients are connected, the same five-second
STATUSORB glow loops in the middle of the screen instead of the normal pages. It stops when
a client connects and resumes when the last client disconnects, preserving the selected screen
and timer state. The Bluetooth pairing code takes priority over the waiting animation.

| File | Role |
|---|---|
| `MainActivity.kt` | Authorization, permissions, status screen |
| `BridgeService.kt` | Foreground service: Spotify ↔ display relay, resend on reconnect |
| `SpotifyController.kt` | App Remote connection (auto-retry), player state, cover loading, next/prev |
| `CalendarController.kt` | Microsoft sign-in, calendar refresh and automatic colour/override state |
| `BleLink.kt` | GATT client: scan/connect loop, serialized GATT operations, windowed cover upload |
| `Protocol.kt` / `CoverEncoder.kt` | Message building (kept under 512 bytes), JPEG encoding |

## BLE protocol

Service `4f430001-8d3e-4b6e-9c51-6f6666696365`. The device advertises the UUID, and its name
`StatusOrb` or `StatusOrb - <name>` is in the scan response.

| Characteristic | UUID | Properties | Content |
|---|---|---|---|
| CTRL | `4f430002-…` | write | UTF-8 JSON from a client, ≤ 512 bytes |
| IMAGE | `4f430003-…` | write without response | raw JPEG bytes of the announced cover |
| EVENT | `4f430004-…` | notify, read | UTF-8 JSON from display |

Up to two clients can be connected. GATT commands, images and notifications require an encrypted,
authenticated Bluetooth bond. Up to four devices can be newly bonded. Existing bonds from older
firmware are preserved even if there are more than four; new pairings are refused until fewer than
four remain. Use the Android app to forget other pairings, or clear all pairings on the orb, before
adding another. `firmware/main/protocol.h` is the full reference.

The orb requests authenticated encryption as soon as a client connects, restoring an existing bond
or starting code-based pairing. It does not wait for a protected characteristic read: some Bluetooth
stacks wait for encryption before finishing service discovery, which otherwise leaves both sides
waiting until the orb's authentication timeout disconnects them.
Authentication has a 45-second deadline so the Bluetooth stack's own pairing timeout can report
failures before the application disconnects. If a previously bonded device requests fresh pairing,
the orb normally retains the old bond and logs the conflict. To recover a stale bond, tap **Pair new
device** on the orb before connecting. During that pairing window, an authenticated bonding request
can replace the conflicting bond for its Bluetooth identity; the displayed code is still required.
The old bond is removed even if the new pairing subsequently fails. Bluetooth identities can be
spoofed, so open this window only when you are ready to pair. Other device bonds are not removed.

Display startup uses preallocated, internal DMA-capable 20-row draw/rotation buffers. The BSP's
default PSRAM-backed buffers require a large temporary DMA allocation on each SPI flush; allocation
failure can otherwise leave LVGL stuck waiting for a completion callback and starve Bluetooth.

The optional name may be empty or contain supported Latin characters (ASCII or Latin-1/Extended-A)
up to **17 UTF-8 bytes**, not characters. The byte limit lets the full Bluetooth name fit in a scan
response. It is stored on the orb and survives normal firmware updates, as do the bonds; a full
flash erase will remove them.

To clear **all** trusted devices without erasing the name or other settings, hold the display for
three seconds during startup until it reports “Pairing cleared”. Forget the old StatusOrb pairing in
each phone/computer's Bluetooth settings before pairing again. Bluetooth bonds are managed by the
operating system, not by an individual browser; a different browser on the same bonded computer can
also request access, subject to that browser's own device permission. Clearing browser permission
alone does not remove a Bluetooth bond. Physical access to the displayed pairing code permits adding
a device. Web Bluetooth and operating-system pairing support vary; if the browser cannot show the
pairing prompt, try pairing through the operating system first.

On Windows, if StatusOrb is listed but pairing fails without showing a code, turn Windows Bluetooth
off for ten seconds, then on again (this temporarily disconnects other Bluetooth devices).
Pair StatusOrb in Windows Settings using the six-digit code displayed on the orb, then return to
Edge or Chrome and connect from the web page; reload the page if it is stuck reconnecting.
Once paired, the web page uses the Windows bond and does not need the code again.
If Windows returns a disconnected GATT server during service discovery, the page reconnects once
before resuming its normal backoff. The log identifies the failed connection stage and gives pairing
guidance; this error alone does not distinguish an OS/bond problem from a peripheral disconnect.
Opening the device picker pauses automatic reconnection until selection or cancellation.

Older firmware remains unsecured until updated. Before distributing an updated client, flash the new
firmware and verify pairing on the target phone/browser.

Client → display:

```json
{"type":"sync"}
{"type":"track","title":"…","artist":"…","album":"…","duration":215000,"position":1200,"playing":true}
{"type":"state","position":64000,"playing":false}
{"type":"image","id":7,"size":58213}
{"type":"clear"}
{"type":"border","color":"green"}
{"type":"settings","pulse":true,"flip":false}
{"type":"name","name":"Desk"}
{"type":"time","epoch":1733300000,"offset":60}
{"type":"pomo","cmd":"start","minutes":25}
```

How the display handles these:

- `pomo` commands are `set`, `start`, `pause` and `reset`.
- Each `border`, `settings` and `pomo` command is confirmed with the matching event, sent to all clients.
- The client that last sent `track`/`state` is the *music source* and receives the `cmd` events. `clear` from another client is ignored while a music source is connected.

Display → client:

```json
{"type":"hello","fw":"1.1.4","name":"Desk","border":"red","pulse":true,"flip":false,"screen":"music","mtu":517}
{"type":"name","ok":true}
{"type":"pomo","state":"running","duration":1500,"remaining":1234}
{"type":"cmd","cmd":"next"}
{"type":"border","color":"green","source":"device"}
{"type":"settings","pulse":true,"flip":false}
{"type":"screen","screen":"pomo"}
{"type":"mtu","mtu":517}
{"type":"ack","id":7,"received":16384}
{"type":"image","id":7,"ok":true}
```

Notes on the events:

- A border `source` of `device` means a double tap on the coin; `remote` means a client sent the `border` command.
- `pomo` events are only sent when the state changes; clients count down locally.

How a cover is transferred:

1. The phone requests MTU 517 and announces the image on CTRL.
2. It streams the image on IMAGE in MTU−3 chunks.
3. The display acks every 4096 bytes and at the end. The phone never has more than 16384 unacknowledged bytes in flight.
4. Covers must be baseline JPEGs of at most 466×466 pixels and 256 KB. Smaller images are centred.
5. Announcing a new image cancels any transfer still in progress.

## Signed Android-to-orb firmware updates

Version **1.1.7** is the signed OTA foundation; Android is also **1.1.7** (`versionCode` 10107).
Existing devices need the one-time USB installation above. An orb already running 1.1.7 will not
reinstall 1.1.7 over OTA; subsequent releases use higher versions, for example 1.1.8.
No browser updater, Wi-Fi provisioning, hardware Secure Boot, or irreversible eFuse changes are used.

In Android **Settings → Orb firmware**, check the public stable
[`StatusOrb-mini` release](https://github.com/neesel/StatusOrb/releases/tag/StatusOrb-mini)
and explicitly confirm installation. The app also checks once when an OTA-capable orb first reports
its capabilities during a bridge-service session. Checks do not install anything automatically.
Android and firmware versions must match for an offered installation; otherwise install the matching
Android app first. Existing version mismatches are displayed in Settings without disabling legacy
controls. APK installation itself is not automated.

### Trust and recovery

- The APK pins the public key in `android/app/src/main/res/raw/firmware_release_public.der`.
  It verifies the signature over the exact manifest bytes before using its hardware/version/hash
  fields, then verifies the complete firmware download against the signed SHA-256 hash and size,
  ESP32-S3 image header, and embedded project/version.
- The GitHub release tag must be `StatusOrb-mini`; the verified manifest supplies the firmware version.
  Draft/prerelease releases are not accepted. HTTPS downloads are limited to GitHub and its asset hosts, with bounded sizes.
  The app remembers the highest verified release to detect a stale release listing.
- The orb independently uses ESP-IDF RSA-3072/PSS signed-update verification. It trusts the signing
  key of its initially USB-installed, signed application, not a key supplied by the phone. A modified
  APK or replaced GitHub asset cannot install an unsigned or differently signed image.
- Transfers use an authenticated bonded BLE connection, a dedicated OTA characteristic, exact byte
  offsets and per-frame acknowledgements. One connection owns the transfer. Flash writes run off the
  Bluetooth host task, into the inactive 3 MiB slot. Covers and normal Android writes pause during OTA.
  Disconnect, offset/size errors or a 30-second inactivity timeout discard the in-progress update.
  Failed downloads/transfers must be restarted; there is no cross-connection resume.
- The orb verifies the completed image and its project identity, and rejects same/older or malformed
  firmware versions before changing the boot partition. This is a software downgrade policy, not
  eFuse anti-rollback. Keep versions strictly increasing and do not republish a version with new bytes.
- Bootloader rollback is enabled. After an update, successful display/app startup and BLE advertising
  confirm the new image. A failed, unconfirmed boot rolls back on the next reset; a permanently hung
  application still requires watchdog/reset recovery. Android reports success only after reconnecting
  and receiving the expected firmware version. Keep power connected and the phone nearby.

Signed OTA without hardware Secure Boot does **not** prevent physical reflashing, flash modification,
or compromise of running firmware from bypassing the software verifier. HTTPS and BLE pairing are
transport protections, not substitutes for signatures. A valid signature means release approval,
not that the firmware is bug-free.

### Signing and flashing on Windows

These instructions use PowerShell and start in the repository root (`D:\Code\skenmini` in the
example). Commands that set environment variables apply only to the current PowerShell window.
Requirements are ESP-IDF 5.4, JDK 17 or newer, and, for Android releases, the Android SDK build-tools.
The example `tools\idf-env.ps1` contains machine-specific IDF paths; adjust them on another computer.

**Two different keys are involved:**

| Key | Purpose | Where it belongs |
|---|---|---|
| Firmware RSA-3072 private key | Signs the orb image and release manifest | Outside the repository; this setup generated `%USERPROFILE%\.statusorb-signing\firmware.pem` |
| Android app-signing key | Signs the APK so Android can verify its publisher and updates | A separate password-protected keystore outside the repository |

The firmware public key in `android/app/src/main/res/raw/firmware_release_public.der` is safe to
include in the app. **Never commit or publish either private key, the Android keystore passwords, or
an unencrypted backup.** Keep separate protected offline backups; losing the firmware key prevents
normal OTA updates to existing orbs. Losing the Android signing key prevents signing compatible
updates to a directly distributed APK. The firmware PEM generated by the helper is **not encrypted**:
protect its directory and backups accordingly.

#### 1. Firmware key: use the existing key or create a new trust domain

For this project, **reuse the existing firmware key** at the location above; do not generate a
replacement for a normal release. Check only whether the key and pinned public key exist:

```powershell
Set-Location D:\Code\skenmini
Test-Path -LiteralPath "$env:USERPROFILE\.statusorb-signing\firmware.pem"
Test-Path -LiteralPath ".\android\app\src\main\res\raw\firmware_release_public.der"
```

Both should report `True`. Do not print the private key. The bundle command below verifies that it
matches the Android public key. If the private key is missing, restore the original from a protected
backup; do not create a replacement and expect existing devices to accept it over OTA.

To establish a **new, separate trust domain** instead:

1. Use a separate working copy for the new domain. The key generator refuses to overwrite an existing
   private key **or** the existing public anchor. In that separate copy only, deliberately remove
   its copied `android\app\src\main\res\raw\firmware_release_public.der` before generating a new one.
   Do not remove the original project's trust anchor.
2. Create a new, empty private directory outside the repository and restrict its Windows ACL before
   generating the key. For example, choose a directory name that does not already exist:

   ```powershell
   Set-Location D:\Code\your-separate-copy
   . .\tools\idf-env.ps1
   $privateDir = Join-Path $env:USERPROFILE ".statusorb-new-domain"
   New-Item -ItemType Directory -Path $privateDir
   $identity = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
   icacls $privateDir /inheritance:r /grant:r "${identity}:(OI)(CI)F"
   if ($LASTEXITCODE -ne 0) { throw "Could not restrict the private directory; stop." }
   python .\tools\firmware_release.py keygen --key "$privateDir\firmware.pem"
   ```

3. This creates the unencrypted private PEM outside the repository and a new public DER anchor in
   the **separate copy**. Preserve both. Build an APK using that new public anchor, and install a
   firmware image signed by the new key over USB to establish the orb's initial trust.

Changing the key is not a routine OTA rotation: existing orbs trust the old key and existing APKs
pin its public key. A new domain requires a matching APK and USB reprovisioning of each orb.

#### 2. Build and sign firmware

1. Choose a version. The first signed firmware and matching Android app are **1.1.7**. For a later
   release, edit `firmware/version.txt` and `versionName` in `android/app/build.gradle.kts` to
   the same numeric `major.minor.patch` (for example `1.1.8`) and increase Android `versionCode`.
   The orb only accepts a newer firmware version over OTA. Do not republish a version with different
   bytes, and never replace an existing trusted release key.
2. In a fresh PowerShell window, activate IDF, build and sign using the existing firmware key:

   ```powershell
   Set-Location D:\Code\skenmini
   . .\tools\idf-env.ps1
   Set-Location .\firmware
   idf.py build
   if ($LASTEXITCODE -ne 0) { throw "Firmware build failed" }
   Set-Location ..
   python .\tools\firmware_release.py bundle `
       --key "$env:USERPROFILE\.statusorb-signing\firmware.pem" `
       --output .\firmware\build\release
   if ($LASTEXITCODE -ne 0) { throw "Firmware signing failed" }
   python .\tools\firmware_release.py verify --bundle .\firmware\build\release
   if ($LASTEXITCODE -ne 0) { throw "Signed bundle verification failed" }
   ```

   The build produces an **unsigned** `firmware\build\statusorb.bin`. The bundle command signs that
   image using ESP-IDF RSA-PSS/SHA-256, signs the manifest using RSA/SHA-256 (PKCS#1 v1.5), and checks
   the key, version and build configuration. The verification command checks the signatures, image,
   and that the bundled bootloader and partition table match the current local build.
3. For version 1.1.7, `firmware\build\release` contains:

   - `statusorb-1.1.7.bin`: **signed** firmware used for both OTA and the first USB installation.
   - `firmware.json` and `firmware.sig`: signed release metadata for the app.
   - `bootloader.bin` and `partition-table.bin`: initial USB installation/recovery only, not OTA.

   Keep the private key elsewhere. Never use `idf.py flash` with this build: it would select the
   unsigned image, which cannot establish the signed-OTA trust chain.

#### 3. Build a signed debug APK in Android Studio

The debug APK is **automatically signed** with Android Studio's debug key. You do not need to
generate a key, run the signed-release wizard, or use the firmware signing PEM. This APK is for
development and testing, not production distribution.

1. In Android Studio, choose **File → Open** and select the **repository root**
   (`D:\Code\skenmini`), which contains `settings.gradle.kts` and `gradlew.bat`. Do not open only
   the `android` subfolder. Trust the project if prompted, allow Gradle sync to finish, and install
   any requested Android SDK components. Use JDK 17 or newer for Gradle.
2. Ensure `android/local.properties` contains the Spotify client ID as described in
   [Configure and build](#2-configure-and-build). The SDK location must also be configured in
   Android Studio. Check `versionName` in `android/app/build.gradle.kts`: for the first signed OTA
   firmware it is `1.1.7`, matching the orb firmware.
3. Open **View → Tool Windows → Build Variants** and select **debug** for the `app` module.
4. Choose **Build → Generate Bundle(s) / APK(s) → Generate APK(s)**. Some Android Studio versions
   label this **Build → Build Bundle(s) / APK(s) → Build APK(s)**. Wait for the build to succeed,
   then use the notification's link to locate the APK. The normal output is
   `android\app\build\outputs\apk\debug\app-debug.apk`.
5. To install on a phone, transfer and open that APK, allowing installation from the chosen source
   if Android prompts you. Alternatively, connect the phone with USB debugging enabled and use
   Android Studio's **Run** button for direct installation. The Run-generated APK may be marked
   `testOnly`; use the APK generated in step 4 when installing without `adb`.
6. In the app, connect the orb and check **Settings** for the app and firmware versions. The debug
   APK contains the same pinned firmware public key and can check signed releases and perform OTA;
   the Android debug signing key is separate from the firmware-signing key.

Android Studio normally creates and stores its debug keystore at
`%USERPROFILE%\.android\debug.keystore`. Debug keys can differ between computers; Android requires
the same APK signing certificate for an in-place update. If installation reports a signature
conflict, back up anything needed and uninstall the existing app first; uninstalling removes its
local data. Register the debug certificate's SHA-1 fingerprint in Spotify as described in
[Register the app with Spotify](#1-register-the-app-with-spotify). Use the release instructions below
when a consistently signed production APK is needed.

#### 3a. Generate an Android release signing key and sign an APK

An Android APK needs its **own** signing key; the firmware PEM cannot be used as an Android keystore.
The project currently has no release signing configuration in Gradle, so `assembleRelease` produces
an unsigned APK. The following signs it locally without putting passwords into source files or shell
commands. If you already distribute this app, use its existing app-signing keystore and alias instead
of generating a new one.

1. Set your JDK and Android SDK paths. This example uses the JDK and build-tools installed on the
   original Windows machine; change them to your installed paths. Android Studio's SDK Manager shows
   the SDK location and installed build-tools version.

   ```powershell
   Set-Location D:\Code\skenmini
   $env:JAVA_HOME = "$env:USERPROFILE\.jdks\jdk-21.0.13.1+2"
   $buildTools = "$env:LOCALAPPDATA\Android\Sdk\build-tools\36.0.0"
   Test-Path "$env:JAVA_HOME\bin\keytool.exe"
   Test-Path "$buildTools\zipalign.exe"
   Test-Path "$buildTools\apksigner.bat"
   ```

   All three paths must exist. `android/local.properties` must also contain the appropriate SDK and
   Spotify configuration described in [Configure and build](#2-configure-and-build).
2. **Only for a new Android signing identity**, create a separate private directory and keystore.
   Choose strong passwords when prompted and record them in a secure password manager. The directory
   must be new and outside the repository:

   ```powershell
   $androidKeyDir = Join-Path $env:USERPROFILE ".statusorb-android-signing"
   New-Item -ItemType Directory -Path $androidKeyDir
   $identity = [System.Security.Principal.WindowsIdentity]::GetCurrent().Name
   icacls $androidKeyDir /inheritance:r /grant:r "${identity}:(OI)(CI)F"
   if ($LASTEXITCODE -ne 0) { throw "Could not restrict the private directory; stop." }
   & "$env:JAVA_HOME\bin\keytool.exe" -genkeypair -v `
       -keystore "$androidKeyDir\statusorb-release.jks" `
       -alias statusorb -keyalg RSA -keysize 3072 -validity 10000
   if ($LASTEXITCODE -ne 0) { throw "Android keystore creation failed" }
   ```

   `keytool` prompts for the keystore password and certificate details. Keep a protected backup of
   the keystore **and** passwords. An existing keystore may use a different path and alias; substitute
   those in all commands below. Never share the keystore or private key.
3. Build the unsigned release APK, align it, then sign and verify it. `apksigner` prompts for
   passwords; do not paste them into the command line:

   ```powershell
   .\gradlew.bat :app:assembleRelease
   if ($LASTEXITCODE -ne 0) { throw "Android release build failed" }
   $apkDir = ".\android\app\build\outputs\apk\release"
   & "$buildTools\zipalign.exe" -f -P 16 -v 4 `
       "$apkDir\app-release-unsigned.apk" "$apkDir\app-release-aligned.apk"
   if ($LASTEXITCODE -ne 0) { throw "APK alignment failed" }
   & "$buildTools\apksigner.bat" sign `
       --ks "$androidKeyDir\statusorb-release.jks" --ks-key-alias statusorb `
       --out "$apkDir\app-release-signed.apk" "$apkDir\app-release-aligned.apk"
   if ($LASTEXITCODE -ne 0) { throw "APK signing failed" }
   & "$buildTools\apksigner.bat" verify --verbose --print-certs "$apkDir\app-release-signed.apk"
   if ($LASTEXITCODE -ne 0) { throw "APK verification failed" }
   ```

   Distribute `app-release-signed.apk`, not the unsigned or merely aligned APK. Do not modify the
   APK after signing. For development, `.\gradlew.bat :app:assembleDebug` instead creates an
   automatically debug-signed APK; it is not signed with your release key.
4. Android requires the same package and signing certificate for an in-place update. A release APK
   signed with a new key normally cannot update the existing debug APK: back up anything needed and
   uninstall the old app before installing it; uninstalling removes the app's local data. If using
   Google Play App Signing, follow Play's upload/app-signing key workflow instead of assuming this
   locally signed APK has the Play-distributed certificate.
5. Spotify needs the **release certificate's** SHA-1 fingerprint registered for
   `com.statusorb.app`, separately from the debug fingerprint. Show the certificate fingerprint,
   not the private key, with:

   ```powershell
   & "$env:JAVA_HOME\bin\keytool.exe" -list -v `
       -keystore "$androidKeyDir\statusorb-release.jks" -alias statusorb
   ```

   Enter the keystore password when prompted and register the displayed SHA-1 in the Spotify
   Developer Dashboard. If Microsoft sign-in or a broker requires a certificate-specific redirect,
   configure it for the actual signing certificate as required by the Entra/MSAL setup.

#### 4. Flash the orb once over USB

**Hardware OTA, rollback, and the USB migration have not yet been verified on the orb.** First test
on a device you can physically recover. Keep power connected. The helper is intended to preserve NVS
(settings and bonds), but verify that on hardware; do not use full-chip erase.

1. Connect the orb using a USB data cable. Identify its actual COM port in Windows Device Manager
   under **Ports (COM & LPT)**. Close serial monitors or other programs using that port.
2. In the **same IDF-activated PowerShell window**, from the repository root, run the signed flash
   helper, replacing `COM5` with the orb's port:

   ```powershell
   Set-Location D:\Code\skenmini
   . .\tools\idf-env.ps1
   .\tools\flash-signed.ps1 -Port COM5 -Bundle .\firmware\build\release
   ```

   It verifies the bundle before changing the device, resets the OTA boot-selection metadata, and
   writes the bootloader, partition table, and **signed** application. It does not erase NVS. A power
   interruption during this one-time partition/bootloader migration can require USB recovery. If
   flashing fails, resolve the port/cable problem and repeat the signed flash; do not use `idf.py flash`.
3. Reboot if needed. Confirm the orb displays version `1.1.7`, reconnect the phone, and check the app
   Settings version display, Bluetooth bonds, and settings. This verifies initial installation, not
   the end-to-end OTA path.

#### 5. Publish and install later OTA releases

1. Build, sign and verify a higher-version firmware bundle and the **matching-version** Android app.
2. Publish or update the **stable** `StatusOrb-mini` tagged release in `neesel/StatusOrb`.
   Attach exactly the matching `statusorb-1.1.8.bin`, `firmware.json`, and `firmware.sig` for version
   1.1.8, for example. Replace the old manifest and signature when publishing a newer version and
   remove obsolete firmware assets; the manifest's signed version is authoritative.
   Do not upload the firmware private key; bootloader and partition files are not OTA assets.
3. Install the matching Android app, connect the orb, then use **Settings → Orb firmware → Check
   for firmware updates → Install signed firmware**. Confirm and keep the orb powered and the phone
   nearby until it reconnects and reports the new version. Version 1.1.7 cannot OTA-install itself;
   the first actual OTA test needs a later signed version.
4. Before broader distribution, test interruption, power loss, wrong-key/unsigned/tampered image
   rejection, successful boot and reconnect, rollback, and retained bonds/settings on real hardware.

The app only checks releases; it does not publish them or update itself. GitHub availability, API
rate limits, or release removal can prevent checks/downloads, but cannot create a valid release
signature. No GitHub token is embedded in the app. Use a protected release-signing machine/step;
the existing Pages workflow does not sign or publish firmware.

## Notes

- The firmware version is set in `firmware/version.txt`. Update it manually for each release; the same version is embedded in the firmware image and sent to clients.
- Swipe and tap thresholds are at the top of `firmware/main/ui.c`. Border colours and pulse speed are there too.
- The Spotify auth library is pinned to 2.1.0, the version shipped with App Remote 0.8.0. Newer auth releases
  (3.x–5.x) change the manifest requirements; see the android-auth changelog before upgrading.

## Browser page

The self-contained browser page connects to StatusOrb over Web Bluetooth and bridges Spotify playback, controls, covers, Pomodoro and display settings. It can also use Microsoft 365 calendar availability to control the ring. Use Chrome or Edge on a secure origin; OAuth redirects do not work from `file://`.

Use the settings cog at the top of the page to connect the orb and access the setup guide, Spotify and Microsoft 365 sign-in, calendar settings, other settings and log. The miniplayer controls Spotify playback (Premium required). Sign-in grants OAuth permissions; the page does not check the account subscription, and successful sign-in does not guarantee playback control. Spotify enforces playback eligibility when commands are sent, and the page shows the API's error rather than assuming every rejection means Premium is missing. With cycle-capable firmware, the Pomodoro card configures focus, short-break and long-break durations on the orb; older firmware retains the single-duration control.

If Spotify rejects a playback command, the miniplayer shows Spotify's error when available. A 403 can have causes other than the listener's subscription; an insufficient-scope error can be resolved by signing out and reconnecting Spotify to grant playback-control access.

1. Open **https://neesel.github.io/StatusOrb/**, or run `.\web\serve.ps1` locally and open **http://127.0.0.1:8000/index.html**. The server uses Python, or `npx` if Python is unavailable. The page uses built-in Spotify and Entra client IDs and the `common` Entra tenant; changing them requires editing the page.
2. In the configured Spotify app's developer dashboard, register the exact page URL as a redirect URI. Spotify requires the numeric loopback address, not `localhost`, for local HTTP redirects. Spotify playback controls require Premium.
3. Configure the Entra app registration to support **Accounts in any organizational directory and personal Microsoft accounts**. Under **Authentication**, add a **Single-page application** platform with the exact page URL as its redirect URI. Add Microsoft Graph delegated permissions **User.Read**, **Calendars.Read**, and **offline_access**. `Calendars.Read` permits reading full calendar event details; it is requested because personal accounts have reported 403 errors with the less-privileged `Calendars.ReadBasic`. After upgrading from `Calendars.ReadBasic`, sign out and sign in again to consent to the new permission. The page reads your own calendar with `calendarView`, which works for both account types: events shown as Busy or Out of office make the orb red, while free, tentative, working-elsewhere and cancelled events leave it green. A browser page cannot read the Outlook desktop client directly.

Calendar auto mode sets **busy = red** and **everything else = green**. A manual colour selection on the page or a double tap on the coin overrides auto mode until the next busy/not-busy change; **Resume auto** clears it sooner. The override survives page reloads. The phone and browser can both connect to the coin at the same time; the last client to send playback state receives its music commands.

Web Bluetooth cannot request an MTU. The orb attempts an exchange when a client subscribes at the
default MTU and reports the result to the page. If the negotiated MTU is still too small for the
required JSON messages, a different Bluetooth stack may be needed. An older orb that cannot report
the MTU is shown as unknown rather than assumed to have negotiated 23. Spotify and Microsoft tokens
are stored in the browser's local storage on this origin.

The Android app ID is now `com.statusorb.app` and its default Spotify callback is `statusorb://callback`.
Update the Android package and callback in your Spotify app registration, and any `spotify.redirectScheme`
override in your local properties. Android treats this package as a new app, so it does not inherit the old app's settings.
