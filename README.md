# Mosaico USB Translator

Standalone ESP32-S31 firmware with two simultaneous Agora V2V translation workers.
The PC mode translates Mac playback and returns mic-direction TTS to the
`mosaico-mic` USB endpoint. Travel mode translates both directions from the
onboard microphone, plays TTS on the Mosaico speaker, and shows both transcripts.

The v5 touchscreen starts at Home, then asks the user to choose a mode.
The selected direction controls the speaker worker; the mic worker always uses
the reverse direction. TTS uses `fm_02_` plus a MiniMax voice ID and a requested
speed of 1.3. The dropdown currently contains the existing default voice pending
the application's curated voice list.

## Fixed demo configuration

| Setting | Value |
| --- | --- |
| App ID | configured in `sdkconfig.local` |
| Source / target | Speaker direction selectable from 60 V2V language codes; mic direction is reversed |
| TTS | MiniMax voice ID prefixed with `fm_02_`, requested speed 1.3 |
| Device RTC identifiers | Speaker `12345`; mic `12346` |
| V2V Agent RTC UID | String UID `88888` |
| Channels | Unique `mosaico_..._speaker` and `mosaico_..._mic` for each Start |
| V2V RTC Token | omitted, certificate-disabled project |
| Media | duplex WHIP/WebRTC, Opus, 48 kHz mono; onboard mic uses ESP-SR software-reference AEC |
| USB | UAC2, 48 kHz / 16-bit stereo speaker output and mono microphone input |

No channel name or UID needs to be entered by the demonstrator.

## v5 touchscreen

```text
Home -> Choose mode -> PC setup     -> PC translation
                    -> Travel setup -> Travel translation

Any page -> Wi-Fi -> Password (secured networks only)
```

Home shows the date and time, battery level, Wi-Fi status and screen brightness.
The clock uses Beijing time (UTC+8) after network time synchronization; before
that it shows `--:--`. The battery card reads the board's BQ27220 gauge in a
background task. An absent or unreadable gauge shows `--%` instead of an
estimated charge. The reading uses the pinned board BSP's default battery profile.

Every page has Wi-Fi status at the upper left. Pages after Home have a Return
button at the upper right. Return moves back one level; Wi-Fi returns to the
page that opened it. Opening Wi-Fi while translating preserves the session;
changing networks can stop it through the existing connection-loss handling.
Returning from translation stops audio immediately, then allows setup changes
after session cleanup completes.

PC and Travel setup contain language and voice selection only. The separate
translation page shows two colored direction cards with subtitles and input
meters, plus volume and brightness controls. PC runs both directions together;
Travel retains tap-to-speak and tap-again-to-pause direction selection.
Brightness is shared between Home and translation, ranges from 10% to 100%,
and is applied when the slider is released. It starts at 80% after a reboot.
All pages use the same cream, mint and pink background with rounded cards.

## Build

Requirements: macOS, Python 3.10+, Git, CMake, Ninja, Xcode Command Line Tools,
and network access to GitHub and the ESP Component Registry.

```sh
python3 scripts/bootstrap.py --install-idf
cp sdkconfig.local.example sdkconfig.local
# Edit sdkconfig.local with your Agora App ID and REST customer credentials.
bash scripts/idf.sh --preview set-target esp32s31
bash scripts/idf.sh build
python3 scripts/test_host.py
python3 scripts/test_ui.py
```

The bootstrap pins ESP-IDF to Mosaico's documented commit and installs tools in
`.tools/`; it does not change another project's SDK. Dependency commits and the
single compatibility patch are listed in [THIRD_PARTY.md](THIRD_PARTY.md).
`dependencies.lock` records the resolved Registry components.

`sdkconfig.local` overrides application settings on subsequent invocations too.
Keep the App ID and Customer ID/Secret together in that file. Leave
`CONFIG_TRANSLATOR_APP_CERT` empty when App Certificate is disabled. This demo
does not yet generate the RTC Token required for a certificate-enabled project;
it rejects a nonempty Certificate before creating a V2V Agent.
Do not commit this file, generated `sdkconfig`, or build artifacts containing
credentials. The firmware still requires HTTP Basic credentials to call V2V
Join/Query/Leave. A certificate-disabled RTC project does not remove REST Basic
authentication. WHIP uses the reference demo's JWT mechanism, with App ID as the
signing value for a certificate-disabled project; this is separate from an RTC
Token.

Wi-Fi can be configured on the Mosaico touchscreen. The optional Wi-Fi SSID and
password in `sdkconfig.local` are used only when the device has no saved Wi-Fi
credentials. A successful touchscreen connection is saved in NVS and takes
priority on later boots. Building or flashing the application without erasing
NVS preserves that selection.

Build outputs are `build/mosaico_translator.bin`, its ELF/map, the bootloader and
partition table. This project intentionally provides no automatic flash command.

## Installation boundary

**This is a standalone ESP-IDF application with a standalone partition table.**
It has not been packaged into Mosaico's retained Vibe Mode/ESP-Iris application
contract. Do not apply this partition table over a factory/retained installation
without first selecting and validating a migration/install method for the actual
device. Build success does not establish that an existing Mosaico can safely be
updated with these images. No device is flashed by the build or bootstrap.

In normal operation the USB High-Speed OTG connector exposes a composite UAC2
audio device and CDC serial console. The application uses CDC for logs while
macOS uses the audio interfaces. This does not provide the ESP-Iris USB transport.
Select the appropriate installation and recovery procedure before hardware work.

## Runtime logs

The OTG connector enumerates as one USB device in download mode. After the
application starts, it re-enumerates as a composite audio and CDC device with a
different product ID (`0x4012`). Flash through the download-mode port first:

```sh
bash scripts/idf.sh -p /dev/cu.usbmodem1201 app-flash
ls /dev/cu.*
bash scripts/idf.sh -p /dev/cu.usbmodemNEW monitor --no-reset
```

Replace each example port with the name shown on your Mac. Use the newly
enumerated CDC port for `monitor`; the download-mode port disappears after the
application takes over USB. Press
**Ctrl+]** to exit; the application keeps running. Press **Ctrl+T**, then **L**
to toggle log saving. The firmware retains recent startup logs and sends them
when the CDC port is opened, so the monitor can be attached after boot.
Each CDC connection also prints a `USB_CONSOLE` banner with a boot ID, reset
reason, and uptime. A changed boot ID indicates a device restart; the same ID
with increasing uptime indicates a USB reconnection within the same boot.
The next `RESET_TRACE` line reports the raw hardware reset causes and the
previous boot's session/audio checkpoints. If the IDF panic handler was entered,
it also includes both cores' PC, RA, SP, cause and fault address, captured before
UART printing and replayed through CDC after reboot. This is a best-effort RTC
record; power loss or a reset that clears RTC memory can remove it. Panic text
itself still goes to UART0, since USB CDC requires a running scheduler.
See [the travel reboot investigation](docs/diagnostics/travel-reboot-20261029.md)
for the checkpoint/stage values and reproduction checks.

## Demonstration

1. Power on Mosaico to open Home. For PC mode, connect its **USB OTG** connector
   to the Mac using a data cable.
2. Tap **Wi-Fi** at the upper left, tap **Scan**, select a network, enter its
   password and tap **Connect**. Open networks connect without a password.
   The page reports connection or scan errors; tap a network again to retry.
   Saved credentials reconnect on subsequent boots. Tap **Return** to go Home.
3. Wait for **Wi-Fi on**. The Home clock updates after time synchronization.
   Tap **Let's translate** and choose **PC mode** or **Travel mode**.
4. In PC mode, select **Mosaico** as both the speaker output and microphone
   input in the Mac application. Audio MIDI Setup should report 48,000 Hz,
   stereo output and mono input, 16-bit.
5. Select source and target languages and a voice. Tap **Start PC translation**
   or **Start travel mode** to enter the translation page. A target without TTS
   support automatically uses subtitle-only mode.
6. PC translates Mac playback to the device speaker and the AEC-processed
   onboard microphone to the Mac microphone input. In Travel, tap a direction
   card to speak; tap it again to pause input, or tap the other card to switch.
   Subtitles and meters are displayed in the corresponding cards.
7. Adjust TTS speaker loudness and screen brightness on the translation page.
   In PC mode, host mute suppresses Mac translation input. Host UAC volume is
   separate from TTS volume; use 100% Mac volume for predictable input.
8. Tap **Pause** to stop and clean up the session, then **Resume** to start
   again, or tap **Return** to stop and go back to setup. New sessions use new
   channels with the same fixed UIDs; wait for cleanup before changing mode.

Translation requires Wi-Fi internet access. This version has no desktop
companion or audio gateway. With USB connected, system sounds routed to the
`mosaico` output become translation input; without USB, the onboard microphone
provides the input.

## Data and session flow

```text
Mac USB PCM or AEC-processed onboard microphone -> mono esp_capture source -> Opus
 -> Agora duplex WHIP -> RTC channel -> V2V Agent
 -> downlink Opus -> decoder -> gated renderer -> ES8311 speaker
Device HTTPS -> V2V Join / Query / Leave (Basic authentication)

```

The board opens one ES8311 duplex device at fixed 48 kHz/S16/mono. A dedicated
worker copies microphone DMA continuously, including while travel capture is
paused. Travel UI selection routes processed PCM to one translation direction;
it never closes/reopens the ADC or hands hardware ownership to an encoder.

Both travel TTS directions enter bounded queues and one task mixes them into the
DAC. Completed TX DMA PCM, including silence, is timestamped and matched to Mic
DMA on the same monotonic clock for software AEC. ESP-SR processes complete 16 kHz
frames and returns 48 kHz PCM without waiting for a reference FIFO. PC mode sends
the reverse translated TTS to USB microphone and only its other TTS to the DAC.
The reference uses the digital playback samples; analog/acoustic delay still
requires hardware validation. See the [travel audio repair and checks](docs/diagnostics/travel-audio-20261028/repair.md).

The input queue holds at most 100 ms. Overflow discards the oldest samples;
underflow inserts paced silence. This bounds local input delay; it cannot prevent
cloud-side translation or TTS backlog. A 100 ms initial downlink playout buffer
matches the reference demo. Measure end-to-end latency on hardware.

The session task owns cloud requests and WebRTC resources. Stop gates incoming
and outgoing audio before any network cleanup. WebRTC is closed before media
handles are freed. The pending Agent ID is committed to NVS and retried after
reboot/network recovery. New sessions do not start while known Agent cleanup is
pending. A response lost after cloud creation cannot always be reconciled; the
Agent's configured 300-second idle timeout is the fallback.

Connection loss stops the session. Reconnect and press Start for a fresh one;
the device does not silently start new billable Agents in a retry loop. A
disabled-by-default menuconfig option enables a single automatic startup.
Time synchronization is required before HTTPS/WHIP.

## Verification and remaining hardware checks

Verified on macOS; v5 UI rebuilt on 2026-10-29:

- The pinned ESP-IDF toolchain built and linked the ESP32-S31 application,
  bootloader and partition table successfully.
- The application image is about 3.34 MiB, fitting the 8 MiB application
  partition with 58% free.
- Host tests passed with AddressSanitizer and UndefinedBehaviorSanitizer;
  Python script compilation and shell syntax checks passed.
- The no-media WHIP signaling/authentication probe passed, as detailed below.
- The v5 UI host test passes using the actual LVGL renderer, including navigation,
  dropdown dismissal, session cleanup gating, PC/Travel controls, secure/open
  Wi-Fi, password clearing, brightness synchronization and volume forwarding.

The host test uses AddressSanitizer and UndefinedBehaviorSanitizer. It exercises
PCM queue wraparound/overflow against a reference model, V2V JSON fields and
token omission, malformed responses, fixed UID validation, and channel encoding.
It also runs the actual board audio workers with DMA/RTOS shims and an identity
DSP stub to check timestamp expiry, partial/missing reference, Mic routing,
direction changes, slot extraction, saturated mixing, write failure and cancel.
These shims do not measure ESP-SR acoustic echo cancellation quality.

`python3 scripts/test_ui.py` builds the UI harness with ASan/UBSan and renders
the pages to `build/ui-preview/`. Open `v5-overview.png` for all nine page
states, or the numbered PNGs for individual 480x480 views. This checks UI logic
and layout on the host; hardware services are mocked. It requires the managed
components installed by the firmware build. The additional LVGL page storage
is allocated in PSRAM to preserve internal DMA memory.

Hardware/service acceptance must still verify:

- UAC enumeration, stereo PCM delivery and unplug/sleep/replug on macOS.
- Mosaico board revision, PSRAM configuration, touch, and ES8311 playback.
- Touchscreen Wi-Fi scanning, keyboard entry, NVS persistence and reboot reconnect.
- Home battery readings/charging state, UTC+8 clock, brightness changes and
  Return navigation on the physical display while PC/Travel audio runs.
- WHIP ICE/media delivery and String UID `stringuid=12345` identity mapping into RTC/V2V.
- V2V listening to UID 12345 and publishing English TTS into the same channel.
- Voice entitlement and English synthesis using `male-qn-qingse`.
- Start/Stop, reboot cleanup, lost network and lost USB, and 30-minute latency drift.

Useful UART markers include `Mounted as Mosaico`, `New channel=`,
`/join HTTP 200`, `Duplex WebRTC connected`, and `/leave HTTP 200`.
If WebRTC connects but no TTS arrives, verify Agent state and channel/UID identity
before changing the local speaker path.

## Languages and subtitles

The V2V request selects DataStream and disables RTM. The source and target lists
contain 60 language codes; 35 have the provided TTS voice entitlement. For
targets without TTS support, the request sends `tts.enable=false` and the device
displays received Agent transcript text as subtitles. Some TTS-supported
languages still require a voice entitlement from the TTS Worker.

## Service probe evidence

The configured WHIP gateway requires `stringuid=12345`; an earlier probe with
`uid=12345` returned `400 invalid stringuid`. The V2V Join request now sets
`properties.enable_string_uid=true`, so its `remote_rtc_uids` and
`agent_rtc_uid` values use the same String UID mode.
