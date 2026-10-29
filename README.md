# Mosaico USB Translator

Standalone ESP32-S31 firmware with two simultaneous Agora V2V translation workers.
The PC mode translates Mac playback and returns mic-direction TTS to the
`mosaico-mic` USB endpoint. Travel mode translates both directions from the
onboard microphone, plays TTS on the Mosaico speaker, and shows both transcripts.

The touchscreen flow starts with Wi-Fi setup, then asks the user to choose a mode.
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

1. Connect Mosaico's **USB OTG** connector to the Mac using a data cable.
   Starting translation creates two unique channels: `<base>_speaker` for Mac
   speaker audio and `<base>_mic` for the onboard microphone. The microphone
   channel applies AEC and sends translated TTS to the computer's `Mosaico`
   microphone input; the speaker channel plays translated TTS on Mosaico.
2. On first boot without Wi-Fi credentials, the Wi-Fi setup page opens. Tap
   **Scan networks**, select a network, enter its password on the touchscreen
   keyboard, and tap **Connect**. Open networks connect without a password.
   The page reports connection or scan errors; tap a network again to retry.
   Later, tap **Wi-Fi** on the translation screen to switch networks.
3. Wait for `Wi-Fi ON` and `API SET` on the device. `USB ON` is only needed for
   Mac audio input.
4. If using the Mac, choose **mosaico** as the output device in macOS Sound
   settings.
   Audio MIDI Setup should report 48,000 Hz, stereo, 16-bit.
5. Select source and target languages, then press **Start translation**. For a
   target language without a TTS voice, the device automatically uses subtitle-only mode.
6. The input meter should move; only returned English speech is played locally.
7. Set TTS speaker loudness with the device's slider. Host mute suppresses the
   translation input. Host UAC volume is recorded separately from TTS volume;
   use 100% Mac volume for a predictable demo input.
8. Press **Stop translation** to gate audio immediately and clean up the Agent.
   The next Start creates a different channel using the same fixed UIDs.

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

Verified on macOS; touchscreen Wi-Fi changes rebuilt on 2026-10-26:

- The pinned ESP-IDF toolchain built and linked the ESP32-S31 application,
  bootloader and partition table successfully.
- The application image is `0x33b900` bytes (about 3.23 MiB), fitting the 8 MiB
  application partition with 60% free.
- Host tests passed with AddressSanitizer and UndefinedBehaviorSanitizer;
  Python script compilation and shell syntax checks passed.
- The no-media WHIP signaling/authentication probe passed, as detailed below.

The host test uses AddressSanitizer and UndefinedBehaviorSanitizer. It exercises
PCM queue wraparound/overflow against a reference model, V2V JSON fields and
token omission, malformed responses, fixed UID validation, and channel encoding.
It also runs the actual board audio workers with DMA/RTOS shims and an identity
DSP stub to check timestamp expiry, partial/missing reference, Mic routing,
direction changes, slot extraction, saturated mixing, write failure and cancel.
These shims do not measure ESP-SR acoustic echo cancellation quality.

Hardware/service acceptance must still verify:

- UAC enumeration, stereo PCM delivery and unplug/sleep/replug on macOS.
- Mosaico board revision, PSRAM configuration, touch, and ES8311 playback.
- Touchscreen Wi-Fi scanning, keyboard entry, NVS persistence and reboot reconnect.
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
