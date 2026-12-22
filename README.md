# Mosaico USB Translator

Standalone ESP32-S31 firmware with three Agora V2V translation modes.

Current release: **v8** (2026-11-05). The firmware metadata and touchscreen both
identify this version as `v8`. This release includes the full official MiniMax
voice catalog, corrected voice-to-language mappings, English voice labels and
expanded dropdown capacity, and separate Live meeting settings for both directions.
See [TTS voices and language limits](docs/tts-voices.md).

| Mode | Use | V2V rooms |
| --- | --- | --- |
| Media mode | Translate media playback from a USB-connected computer or phone, including browser videos and short clips | 1 |
| Live meeting mode | A USB audio peripheral for two-way translation in a computer's live audio meeting | 2 |
| Travel mode | Tap either language card to speak through the onboard microphone and hear the translation | 2, retaining the existing turn-selection flow |

The v8 touchscreen starts at Home, then asks the user to choose a mode.
Live meeting translates the meeting into the user's language and translates
the user's speech back to the meeting. Media starts only the USB playback
translation worker; it never opens the reverse microphone Agent or WebRTC
connection. Travel keeps its existing audio routing and no longer displays
subtitles. TTS uses `fm_02_` plus a MiniMax voice ID, without a cloud speed
override. The target-language dropdown offers all 312 MiniMax system voices
for the 23 language groups supported by the existing V2V language list. The full
catalog also retains all 6 Cantonese voices for future V2V support. Voice IDs and
language groups follow MiniMax's official catalog; UI voice names use English
labels for every language. See
[TTS voices and language limits](docs/tts-voices.md) for the list and sources.

## Fixed demo configuration

| Setting | Value |
| --- | --- |
| App ID | configured in `sdkconfig.local` |
| Source / target | Selectable from 60 V2V language codes; reverse direction is used only in Live meeting and Travel |
| TTS | MiniMax voice ID prefixed with `fm_02_`; no cloud speed override; device playback up to 1.5x with unchanged pitch |
| Device RTC identifiers | USB playback `12345`; reverse microphone `12346` (unused in Media) |
| V2V Agent RTC UID | String UID `88888` |
| Channels | Unique per Start; one in Media, two in Live meeting/Travel |
| V2V RTC Token | omitted, certificate-disabled project |
| Media | duplex WHIP/WebRTC, Opus, 48 kHz mono; onboard mic uses ESP-SR software-reference AEC |
| USB | UAC2, 48 kHz / 16-bit stereo output and mono input, both named `mosaico` |

No channel name or UID needs to be entered by the demonstrator.

## v8 touchscreen

```text
Home -> Choose mode -> Media setup        -> One-way media translation
                    -> Media to you setup -> You to media setup -> Live meeting
                    -> Travel setup       -> Tap-to-speak translation

Any page -> Wi-Fi -> Password (secured networks only)
```

Home shows the date and time, battery level, Wi-Fi status and screen brightness.
The main action is a green circle at center-left, with a smaller yellow battery
circle to its right and a brightness bar along the bottom. Wi-Fi status and
settings are accessed from the upper-left button.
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

Each mode's setup contains language and voice selection only. Live meeting
has two steps: **Media to you** configures the USB playback channel's source
language, target language and output voice; **You to media** independently
configures the microphone channel's source, target and output voice. The first
step's **Next** button opens the second step without starting either Agent.
**Start live meeting** on the second step starts both Agents with their respective
settings. The microphone step initially defaults to the opposite language pair;
subsequent visits and Return preserve its selections. The translation cards show
each channel's actual language pair and **Media to you** / **You to media**,
with fixed **Computer speaker: Choose mosaico**
and **Computer mic: Choose mosaico** instructions. Media asks for the media language
and translation language; its translation page has one wide direction card with
the instruction **Plug Mosaico into your Computer and select mosaico as the speaker,
or connect it to your phone.** These instructions remain visible during translation.
Travel shows two language cards with input meters and no subtitle text or
subtitle placeholder. It retains tap-to-speak and tap-again-to-pause selection.
All three translation pages provide volume and brightness controls.
Translation cards use full English language names in every mode. Live meeting
and Travel stack the source and target names with a downward arrow; Media uses
one horizontal direction. Font sizes adapt to the available space, including
long names such as Filipino (Tagalog), without shortening the names.
Brightness is shared between Home and translation, ranges from 10% to 100%,
and is applied when the slider is released. It starts at 80% after a reboot.
All pages use the same cream, mint and pink background with rounded cards.

USB product, audio control/streaming interfaces, terminals and feature units all
use the name `mosaico`. The device revision is `0x0110`; disconnect and reconnect
after flashing so the host reads the updated descriptors. Actual name presentation
depends on the host's USB audio driver and cached device metadata.

The Apple-host compatibility configuration separates the two audio directions:

| Endpoint | High Speed (480 Mb/s) | Full Speed (12 Mb/s) |
| --- | --- | --- |
| Speaker OUT, host to Mosaico | 125 us (`bInterval=1`), max 28 bytes | 1 ms (`bInterval=1`), max 196 bytes |
| Microphone IN, Mosaico to host | 1 ms (`bInterval=4`), max 98 bytes | 1 ms (`bInterval=1`), max 98 bytes |
| Explicit feedback IN | 1 ms (`bInterval=4`), 4-byte 16.16, fixed `0x00060000` at 48 kHz | 1 ms (`bInterval=1`), 3-byte 10.14 on macOS, FIFO feedback |

The microphone is mono, so its maximum packet is 98 bytes; the speaker is stereo
with explicit FL/FR channel positions. Both audio streaming interfaces are counted
in the TinyUSB configuration. The UAC component's millisecond-sized software
buffers are retained; they must not shrink with the HS speaker's wire packet.
`CONFIG_UAC_SPK_INTERVAL_MS=10` controls component buffering, not USB `bInterval`.
Descriptor and feedback tests cover these settings. The user confirmed that
revision `0x0105`, with its 1 ms HS feedback cadence, fixes the reported Media
failure on the affected M1 Mac running macOS 26.7.1. See the
[investigation and validation record](docs/diagnostics/media-usb-mac-20261103.md).

The pinned TinyUSB audio driver is compiled through a checked build-directory
overlay. Feedback starts after its rate and FS/HS format are initialized; opening
the separate microphone interface does not restart speaker feedback. Empty OUT
packets skip the FIFO write but still rearm reception, so a host's zero-length
isochronous packet cannot leave the speaker endpoint without a pending receive.
Managed source files remain untouched. The microphone repair introduced in
revision `0x0106` (`mic-paced-v4`)
uses a checked UAC overlay to refill the USB microphone only after the previous
PCM block is consumed. The application waits for ring space, buffers 60 ms before
starting or recovering playback, and releases short tails after 60 ms without
new PCM. Short TinyUSB IN reads transmit only the bytes actually read.
Revision `0x0107` (`mic-paced-v5`) moves application PCM locking to a task mutex
so PSRAM copies no longer mask USB interrupts. UAC state and its ISR-facing
buffers are allocated explicitly in internal SRAM. `USB_MIC_PCM` adds render
PTS/replay hints and producer/IN completion timing counters; these diagnose
continuity without filtering audio. Revision `0x0108` (`mic-paced-v6`) also moves
the USB console's PSRAM log cache to a task mutex: log writes and CDC draining
leave interrupts enabled, including when no terminal is connected.
Revision `0x0109` (`mic-paced-v7`) replaces the microphone writer's one-tick
full-ring polling with a semaphore signaled by PCM consumption or route reset.
Non-overlapping PCM ring reads/writes use at most two contiguous copies;
in-place calls preserve their original sample-by-sample behavior. The 200 ms
microphone ring, 60 ms prefill/tail wait, and audio formats are unchanged.
The user reports initial improvement with `0x0108`, followed by intermittent
buzz recurring while both translation directions work. The user reports that
buzz persists with `0x0109` at the remote meeting participant, while a separate
local mic recording sounds clean. See the
[diagnostic and retest record](docs/diagnostics/live-meeting-mic-20261105.md).
The [deeper USB IN analysis](docs/diagnostics/live-meeting-mic-20261106.md)
reproduces feeder starvation and a DWC2 zero-length retry inconsistency; exact
attribution of the noisy meeting passage to either mechanism was not isolated.
Revision `0x0110` (`mic-direct-v8`) removes the microphone feeder task. The USB
IN completion ISR refills the TinyUSB FIFO directly from the 200 ms application
ring, now in internal SRAM. Task-side writes stage PSRAM PCM with interrupts
enabled, then use bounded internal-RAM copies under a dedicated spinlock.
Statistics snapshots also leave interrupts enabled when copying to caller
stacks. Speaker PSRAM access retains its task mutex. The 60 ms prefill/tail wait
and audio formats are unchanged. A checked DWC2 overlay makes zero-length IN
retries program at least one packet, matching normal submission. Combined
application/UAC/TinyUSB host tests verify continuous USB supply with PCM buffered
while tasks pause for 12, 25 or 49 ms. On 2026-11-06, the user confirmed that
revision `0x0110` resolves the reported microphone buzzing in their retest.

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
The banner also includes the application version, ELF hash prefix, USB
revision and `profile=mic-direct-v8` so a test log identifies its firmware.
`USB_DIAG` records print every five seconds, including before translation starts.
They show speaker/microphone alternate settings, raw OUT completions/bytes,
zero-length packets, transfer/rearm failures, feedback value/length and delivery
to the application. `nonzero` counts nonzero mono samples before mute/forwarding;
it is cumulative, so compare successive records. `USB_MIC` covers microphone
PCM depth, starvation and USB IN transfers. `USB_MIC_PCM` reports recent-frame
identity matches (`repeat_hint`), PTS equality/regression, microphone read gaps
over 15 ms and IN completion gaps over 2 ms. The maxima and counters accumulate
since boot; compare changes around a damaged phrase. Silence does not count as
a replay hint, and decoder PTS reuse means a hint alone is not proof of replay.
`USB_MIC` adds microphone ring depth, written/dropped samples, producer waits,
starvation counts, and IN bytes/empty packets/transfer errors. `starves` includes
the end of an utterance; its growth alone does not prove an audible gap.
From revision `0x0109`, `waits` counts full-ring wait attempts rather than
one-tick polling iterations, so its rate is not directly comparable to older
firmware. A stale or spurious signal can cause another wait attempt.
From revision `0x0110`, microphone reads run in the USB ISR, so callback timing
is no longer a feeder-task scheduling measurement. `USB_MIC_IN` splits submitted
PCM and zero-length packets (`tx_pcm`, `tx_zlp`) and failed completions by the
submitted payload (`fail_pcm`, `fail_zlp`, `fail_unknown`). `fail_pcm_bytes`
counts submitted bytes of failed PCM packets, not confirmed host loss.
`fifo_empty`/`fifo_short` count packet-selection events with no/insufficient FIFO
data, including stream startup. `feed_max_us` measures the maximum direct-refill
duration. Compare counter changes during steady meeting audio; all accumulate
since boot and ISR code does not print logs.
The next `RESET_TRACE` line reports the raw hardware reset causes and the
previous boot's session/audio checkpoints. If the IDF panic handler was entered,
it also includes both cores' PC, RA, SP, cause and fault address, captured before
UART printing and replayed through CDC after reboot. This is a best-effort RTC
record; power loss or a reset that clears RTC memory can remove it. Panic text
itself still goes to UART0, since USB CDC requires a running scheduler.
See [the travel reboot investigation](docs/diagnostics/travel-reboot-20261029.md)
for the checkpoint/stage values and reproduction checks.

## Demonstration

1. Power on Mosaico to open Home. For Live meeting or Media, connect its
   **USB OTG** connector to a computer or phone using a data cable.
2. Tap **Wi-Fi** at the upper left, tap **Scan**, select a network, enter its
   password and tap **Connect**. Open networks connect without a password.
   The page reports connection or scan errors; tap a network again to retry.
   Saved credentials reconnect on subsequent boots. Tap **Return** to go Home.
3. Wait for **Wi-Fi on**. The Home clock updates after time synchronization.
   Tap **Let's translate** and choose a mode.
4. For Live meeting, select **Mosaico** as the meeting application's audio
   device for both incoming and outgoing speech. For Media, route the computer's
   or phone's playback to **Mosaico**, then play a video or short clip.
   On macOS, Audio MIDI Setup should report 48,000 Hz, stereo output and mono
   input, 16-bit.
5. For Live meeting, configure **Media to you**, tap **Next: You to media**, then
   configure the microphone direction and tap **Start live meeting**. For Travel
   or Media, select the two languages and a voice, then tap **Start travel mode**
   or **Start media translation**.
6. Live meeting translates the meeting to you and your voice back to the
   meeting simultaneously. Media translates only the incoming media audio and
   plays the result on Mosaico. In Travel, tap a direction card to speak; tap
   it again to pause input, or tap the other card to switch. Travel uses audio
   and meters without showing transcripts.
7. Adjust translation volume and screen brightness on the translation page.
   In Live meeting and Media, host mute suppresses the USB translation input.
   Host UAC volume is separate from TTS volume; use 100% host volume for
   predictable input.
8. Tap **Pause** to stop and clean up the session, then **Resume** to start
   again, or tap **Return** to stop and go back to setup. New sessions use new
   channels with the same fixed UIDs; wait for cleanup before changing mode.

Translation requires Wi-Fi internet access. This version has no desktop
companion or audio gateway. With USB connected, system sounds routed to the
`Mosaico` output become translation input in Live meeting and Media. Travel
uses the onboard microphone and does not require a USB audio host.

## Data and session flow

```text
USB host PCM or AEC-processed onboard microphone -> mono esp_capture source -> Opus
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
frames and returns 48 kHz PCM without waiting for a reference FIFO. Live meeting sends
the reverse translated TTS to USB microphone and only its other TTS to the DAC.
Media opens only the USB-input translation worker and keeps reverse USB
microphone forwarding disabled. The continuous hardware Mic/AEC worker remains
running independently of whether a mode sends its samples.
In Media, Live meeting, and Travel, every TTS-enabled Agent requests faster RTC
delivery at 2x for up to 10 seconds of audio per turn, using 20 ms frames and
omitting trailing mute packets. The device retains compressed Opus in a 768 KiB
decoder queue per direction to absorb faster delivery. The device uses
WHIP/WebRTC for reception. See the [server settings](https://confluence.agoralab.co/pages/viewpage.action?pageId=1882556301).
Each downlink uses original PCM at 1.0x until the speaker or USB microphone queue
contains at least 100 ms of audio. Sonic then accelerates playback to 1.5x with
pitch 1.0, returning to 1.0x at 50 ms of queued audio. This hysteresis reserves
audio for DSP lookahead and jitter instead of draining a paced stream at 1.5x
and periodically inserting silence. Output remains 48 kHz/S16/mono. The cloud
request omits `tts.speed`. After 250 ms without PCM, a background task releases
any Sonic tail with silence and resets the processor; unprocessed PCM needs no
tail padding. Stop or route changes discard retained audio. `MEDIA` logs report
rate, rate changes, queue depth, PCM sample totals and missing DAC samples padded
with silence (including ordinary gaps between utterances). The DAC task only
updates counters; logging runs outside its playback loop.
Media pauses locally in the USB unmount/suspend callback and clears queued playback
while keeping the session alive. USB reconnect flushes decoder/render queues and
resumes automatically if that session remains active. A user pause or ended
session still requires Resume.
The reference uses the digital playback samples; analog/acoustic delay still
requires hardware validation. See the [travel audio repair and checks](docs/diagnostics/travel-audio-20261028/repair.md).

### Live meeting cloud 3A build

The cloud 3A build uses RTSA on the Live meeting onboard microphone direction.
The board aligns microphone PCM with completed speaker DMA, then sends 20 ms
frames of 16 kHz signed PCM with Mic on the left and Ref on the right. The Agent
runs AEC, ANS and AGC. RTSA decodes the G.722 reply and sends it through the shared
TTS playback stage to the host over USB. The other meeting direction uses WHIP.

Extract the [ESP32-S31 RISC-V RTSA v1.10.1 package](https://download.agora.io/rtsasdk/release/Agora-RTSALite-SRmRcAcAjCEm-riscv32-rtos-elf-16-esp32s31-v1.10.1-20261030_172053-JOB-WEB-522.tgz)
under `.tools/rtsa-s31` and pass the path to the ESP-IDF AOSL component:

```sh
bash scripts/idf.sh -D MOSAICO_MEETING_CLOUD_3A=ON -D MOSAICO_AOSL_DIR=/path/to/components/aosl build
```

The standard build selects local AEC when `MOSAICO_MEETING_CLOUD_3A=OFF`. Cloud
3A requires the V2V service to accept the documented ConvoAI parameters for the
project. Confirm the USB reply and the server's left/right PCM before evaluating
AEC, ANS and AGC. [Cloud 3A guide](https://doc-internal.shengwang.cn/doc-new/convoai/doc/convoai/restful/best-practice/cloud-3a)

The input queue holds at most 100 ms. Overflow discards the oldest samples;
underflow inserts paced silence. This bounds local input delay; it cannot prevent
cloud-side translation or TTS backlog. A 100 ms initial downlink playout buffer
matches the reference demo. Measure end-to-end latency on hardware.

The session task owns cloud requests and WebRTC resources. Stop gates incoming
and outgoing audio before any network cleanup. WebRTC is closed before media
handles are freed. The pending Agent ID is committed to NVS and retried after
reboot/network recovery. New sessions do not start while known Agent cleanup is
pending. Media checks, queries and monitors only its one active worker, while
cleanup still checks all persisted Agent IDs, including both directions left
by an earlier Live meeting/Travel session. A response lost after cloud creation cannot always be reconciled; the
Agent's configured 300-second idle timeout is the fallback.

Connection loss stops the session. Reconnect and press Start for a fresh one;
the device does not silently start new billable Agents in a retry loop. A
disabled-by-default menuconfig option enables a single automatic startup.
Time synchronization is required before HTTPS/WHIP.

## Verification and remaining hardware checks

Verified on macOS; v6 rebuilt on 2026-10-29:

- The pinned ESP-IDF toolchain built and linked the ESP32-S31 application,
  bootloader and partition table successfully.
- The application image is about 3.34 MiB, fitting the 8 MiB application
  partition with 58% free.
- Host tests passed with AddressSanitizer and UndefinedBehaviorSanitizer;
  Python script compilation and shell syntax checks passed.
- The no-media WHIP signaling/authentication probe passed, as detailed below.
- The v6 UI host test passes using the actual LVGL renderer, including three-mode navigation,
  dropdown dismissal, session cleanup gating, Live meeting/Travel/Media controls, secure/open
  Wi-Fi, password clearing, brightness synchronization and volume forwarding.

The host test uses AddressSanitizer and UndefinedBehaviorSanitizer. It exercises
PCM queue wraparound/overflow against a reference model at multiple capacities,
in-place copy compatibility, V2V JSON fields and
token omission, malformed responses, fixed UID validation, and channel encoding.
It also runs the actual board audio workers with DMA/RTOS shims and an identity
DSP stub to check timestamp expiry, partial/missing reference, Mic routing,
direction changes, slot extraction, saturated mixing, write failure and cancel.
These shims do not measure ESP-SR acoustic echo cancellation quality.
The actual session loop is also exercised with network/RTC/NVS shims. Tests
check single-room Media creation, readiness without a reverse connection,
disabled reverse uplink, per-worker queries, two-way Live meeting/Travel,
mode switching, startup cancellation, partial failures, persisted cleanup,
network loss and repeated query failures.
Voice tests cover target-language catalogs, selected voices in both translation
directions, exactly one provider prefix and unsupported targets without a voice
ID. USB descriptor tests call the actual callbacks at both speeds, checking all
speaker/mic names while comparing the audio and CDC topology with the original.
The real TinyUSB audio driver is also exercised with a simulated USB controller:
first feedback at both speeds, repeated stream open/close, independent microphone
switching, zero-length OUT rearming and transfer-error diagnostics. Microphone
tests additionally check HS/FS PCM sample order through FIFO wrap and starvation,
short IN reads, consumption-triggered burst backpressure, stale/spurious signals,
short tails and waiting-writer cancellation on stop, disconnect, suspend, clear
and mic close/reopen. The combined application/UAC/TinyUSB tests verify HS/FS
continuity with buffered PCM during task pauses, silence padding on source
starvation and classification of failed PCM payloads. DWC2 register tests cover
zero-length and nonzero IN retries. Task-lock tests cover diagnostics before
USB initialization and USB ISR consumption while the task mutex is held;
diagnostic tests cover replay hints, PTS rollover, callback delays, IN gaps and
interface changes without dropping or suppressing speech. Log-cache tests use
the production cache functions to check wrap, overflow and concurrent writers
while ensuring that cache access never masks interrupts.

`python3 scripts/test_ui.py` builds the UI harness with ASan/UBSan and renders
the pages to `build/ui-preview-v8/`. Open `v8-overview.png` for all rendered page
states, including long-language-name layouts, or the numbered PNGs for individual 480x480 views. This checks UI logic
and layout on the host; hardware services are mocked. It requires the managed
components installed by the firmware build. The additional LVGL page storage
is allocated in PSRAM to preserve internal DMA memory; v6 adds a third 64 KiB
pool for the extra mode page and menu/list headroom.

For revision `0x0105` (`profile=hs-feedback-1ms-v3`), the user confirmed on
2026-11-03 that the reported Media failure on M1/macOS 26.7.1 is fixed.
Host regression tests and the ESP32-S31 firmware build also passed.

Further hardware/service acceptance and USB regression checks:

- UAC enumeration, stereo PCM delivery and unplug/sleep/replug on macOS.
- On an affected Mac, verify `UsbLinkSpeed=480000000` and device revision `0x0110`,
  then play continuous speech for at least 30 seconds. `USB input bytes` should
  increase by about 1,920,000 per 10 seconds and encoder source 0 should consume
  about 480,000 PCM samples per 10 seconds. These are cumulative counters; compare
  successive records. Check host mute/routing if bytes advance but PCM does not.
- Record `USB_DIAG` while continuous speech plays. Over a five-second window,
  raw OUT and APP byte deltas should each approach 960,000. At HS feedback must
  show `value=00060000 len=4` with advancing successful feedback completions
  (`packets - err`); packet counts alone include failed transfers. If OUT bytes
  advance but APP bytes stop, investigate the UAC worker; if both stop, inspect
  alternate settings, zero packets, feedback progress and submit failures.
- Mosaico board revision, PSRAM configuration, touch, and ES8311 playback.
- Touchscreen Wi-Fi scanning, keyboard entry, NVS persistence and reboot reconnect.
- Home battery readings/charging state, UTC+8 clock, brightness changes and
  Return navigation on the physical display while any mode's audio runs.
- Media creates exactly one Agent and one WebRTC connection for computer/phone
  playback; the connected host receives no reverse translated audio.
- Live meeting translates both meeting directions; Travel retains turn selection
  and does not show transcript text.
- WHIP ICE/media delivery and String UID `stringuid=12345` identity mapping into RTC/V2V.
- V2V listening to UID 12345 and publishing English TTS into the same channel.
- Voice entitlement and English synthesis using `male-qn-qingse`.
- Start/Stop, reboot cleanup, lost network and lost USB, and 30-minute latency drift.

Useful UART markers include `Mounted as mosaico`, `New channel=`,
`/join HTTP 200`, `Duplex WebRTC connected`, and `/leave HTTP 200`.
If WebRTC connects but no TTS arrives, verify Agent state and channel/UID identity
before changing the local speaker path.

## Languages and subtitles

The V2V request selects DataStream and disables RTM. The source and target lists
contain 60 language codes; 23 have matching voices in the official catalog. For
targets without TTS support, the request sends `tts.enable=false`. The UI shows
fixed connection instructions in Live meeting and Media, and no subtitles in any
mode. Spoken translations require TTS support. Voice
availability still depends on the configured TTS Worker. Voice IDs receive
exactly one `fm_02_` prefix. Live meeting uses each step's selected voice for its
own target language. Travel uses the selected voice for the forward direction and
a default voice matching the reverse direction's target language.

Singapore has matching English and Mandarin voices. Indonesian, Vietnamese
and Thai have native voice choices. Malay and 11 other languages without a
published voice group no longer use English voices as a substitute; their spoken
output is disabled until a supported mapping is established.
Filipino has no spoken output on the current speech-02 path because
MiniMax excludes it from that model series; returned text is not shown in the UI.
Burmese is absent from the published
MiniMax TTS list and the current V2V language list. See
[the catalog and compatibility notes](docs/tts-voices.md) before expanding either
language's spoken support.

## Service probe evidence

The configured WHIP gateway requires `stringuid=12345`; an earlier probe with
`uid=12345` returned `400 invalid stringuid`. The V2V Join request now sets
`properties.enable_string_uid=true`, so its `remote_rtc_uids` and
`agent_rtc_uid` values use the same String UID mode.
