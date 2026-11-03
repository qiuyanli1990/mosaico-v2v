# Media input stalls on some Macs

## Resolution and hardware validation

On 2026-11-03 the user confirmed that the current firmware fixes the reported
Media failure on the affected M1 Mac running macOS 26.7.1 and approved a local
commit. The validated firmware is revision `0105`, profile
`hs-feedback-1ms-v3`, ELF prefix `0fe2a4f3`.

The final change sets HS feedback IN to a 1 ms polling interval
(`bInterval=4`), independently of HS Speaker OUT, which remains at 125 us with
a 28-byte maximum packet. Feedback remains four-byte 16.16 with value
`0x00060000`. This revision also includes the earlier descriptor, feedback
startup and empty-OUT rearming repairs described below.

Validation consists of the user's hardware result, passing ASan/UBSan host
regressions (`python3 scripts/test_host.py`) and a successful ESP32-S31 firmware
build (`bash scripts/idf.sh build`). No post-fix raw log or test duration was
provided with the confirmation, so the pre-fix counters below remain failure
evidence rather than post-fix measurements.

## Failed revision 0104 retest: M1 / macOS 26.7.1

The replacement `/Users/qiuyanli/Downloads/screenlog.0` identifies boot
`a0471d80`, revision `0104`, profile `feedback-start-v2`, ELF prefix `3c76319a`.
The user reproduced the problem on an M1 Mac both directly over USB-C and
through a dock. The local development Mac runs macOS 15.6; it is not the
affected test host.

| Uptime (ms) | OUT bytes | APP bytes | Feedback completions | Feedback failures | Successful feedback |
| --- | --- | --- | --- | --- | --- |
| 336663 | 237336 | 237240 | 299931 | 298810 | 1121 |
| 341670 | 249624 | 249432 | 305253 | 304132 | 1121 |
| 346678 | 249624 | 249432 | 325285 | 324164 | 1121 |
| 456824 | 249624 | 249432 | 765859 | 764738 | 1121 |

At 341670 ms the host has reopened both streams (`alt=1/1`). OUT receives
exactly 512 additional 24-byte packets (12288 bytes, 64 ms of 48 kHz stereo
PCM), then stops. During the next 5008 ms all 20032 feedback completions fail;
the successful-feedback count remains 1121 through the end of the log.
`FB packets` counts both success and failure, not delivered feedback packets.
`submit_fail=0` means software submissions are accepted, not that the host
receives the transfers. `zero=0` and OUT `err=0` throughout this observation
do not support the earlier zero-length-OUT failure path as this test's trigger.

The second Media session reaches WHIP HTTP 201, DTLS success and
`WEBRTC: speaker channel connected` at 407486 ms. It is unmuted and forwarding,
but USB APP bytes never advance; at 417491 ms the encoder reports
`PCM samples=0 silence=480000`. The immediate failure is loss of USB host PCM
with persistent feedback transfer errors. Cloud connectivity is working, but
this does not independently establish cloud translation behavior with real PCM.

The historical iPhone repair screenshot describes HS Speaker OUT
`bInterval=1`, maximum packet 28 bytes, fixed four-byte feedback `0x00060000`,
FL/FR positions and two streaming interfaces. Those settings are already in
revision 0104. Its mono microphone uses 98 bytes here because this application's
microphone is mono. Reapplying the screenshot's OUT settings would not change
the failed firmware.

### Final repair: separate feedback cadence

Revision `0105`, profile `hs-feedback-1ms-v3`, changes only the HS feedback
endpoint's interval from 1 (125 us) to 4 (1 ms), plus firmware identifiers.
Speaker OUT remains 28 bytes / 125 us; feedback remains four bytes with value
`0x00060000` (samples per microframe, independent of feedback polling period).
FS behavior is unchanged. This matches the upstream TinyUSB speaker-feedback
reference:
https://github.com/hathach/tinyusb/blob/master/examples/device/uac2_speaker_fb/src/usb_descriptors.h

The pinned DWC2 driver uses the endpoint interval to initialize `iso_retry`.
The new descriptor increases the retry budget from one to eight. The user
subsequently confirmed the repair on the affected host. The pre-fix log alone
does not distinguish host polling from device FIFO service latency as the
initial trigger, and the result does not establish a macOS-wide regression.

Host descriptor and real audio-class-driver tests pass, including both speeds,
other-speed descriptors, first feedback, stream reopen and zero-length OUT.
These tests simulate the controller and do not validate DWC2 registers, host
polling or on-wire delivery; hardware validation is recorded separately above.
For future regressions, use the steps below. Successful feedback
(`packets - err`) must advance along with OUT and APP bytes during continuous
playback.

## Earlier failed test evidence (previous screenlog.0)

The supplied `screenlog.0` contains boot `aa3ecc9a` and two Media sessions.
Both reach `/join HTTP 200`, WHIP HTTP 201, successful DTLS and
`WEBRTC: speaker channel connected`.

| Uptime (ms) | Observation |
| --- | --- |
| 366427 | USB application input bytes = 1432776, queued = 0 |
| 376431 | Encoder source 0: PCM samples = 0, silence = 480000 |
| 379849 | USB application input bytes still 1432776 |
| 412391 | Second session: USB application input bytes still 1432776 |
| 422324 | Encoder source 0: PCM samples = 0, silence = 480000 |
| 425893 | USB application input bytes still 1432776 |

The application receives no new USB PCM during these observations. The packets
sent by WebRTC can therefore contain the capture source's underflow silence.
The earlier accumulated bytes show some prior application delivery, but the log
does not establish when the host played audio. It also lacks raw endpoint
statistics and a firmware identifier. It cannot by itself prove a USB endpoint
stall, confirm continuous host playback, or establish which firmware ran.

## Reproduced driver defects

1. In the pinned TinyUSB linear OUT path, `tu_fifo_write_n(..., 0)` returns zero.
   The surrounding `TU_VERIFY` then returns before rearming OUT reception. A
   single zero-length completion can leave no pending receive until the host
   reopens the streaming interface. Skip the FIFO write for empty packets and
   always reach the normal rearm operation.
2. `audiod_set_interface` previously submitted the first feedback packet before
   invoking the application's feedback-parameter callback and configuring FS
   format conversion. Move submission after this initialization. The first HS
   packet is now `00 00 06 00`; the first macOS FS packet is `00 00 0c`.
   Initialize/submit only when opening the speaker interface, so opening the
   independent microphone does not resubmit feedback on an active endpoint.

`scripts/prepare_tinyusb_audio.py` makes an exact-checked build-directory overlay.
Managed dependency files remain unchanged. `main/CMakeLists.txt` selects this
source instead of the original driver.

Host regression tests exercise the actual prepared driver with production
descriptors and a simulated USB controller. They pass with both fixes. Removing
only the empty-packet guard fails the receive-rearm assertion; restoring only
the old feedback order fails the first-packet-value assertion. These establish
code defects; testing on the affected Mac must establish their connection to
the reported incident.

## Retest

1. Flash `build/mosaico_translator.bin` through the board's download-mode port.
   Disconnect and reconnect to force enumeration. USB revision is `0x0105`
   (`bcdDevice=261` in decimal).
2. Open the runtime CDC port. The `USB_CONSOLE` banner must contain `rev=0105`,
   `profile=hs-feedback-1ms-v3` and the ELF hash prefix matching the built image.
   macOS's bundled screen supports `screen -L -S mosaico PORT 115200`; it does
   not support `-Logfile`. The log is `screenlog.0` in the launch directory.
3. Select mosaico as the Mac's playback output, start Media, and keep speech or
   music playing for at least 30 seconds after WebRTC connects. A short system
   alert is not sufficient to establish sustained delivery.
4. Compare successive `USB_DIAG` records. They print every five seconds even
   before Media starts. At 48 kHz / stereo / 16 bit, OUT and APP byte deltas
   should each approach 960000 per five seconds. Encoder source 0 should consume
   about 480000 ring samples per ten seconds; that counter alone does not prove
   nonzero audio. Check the cumulative `nonzero` delta as well.

| Diagnostic | Interpretation |
| --- | --- |
| `alt=0/...` | The host has not selected the active speaker streaming interface |
| OUT advances, APP stops | Inspect the UAC buffering/worker boundary |
| OUT and APP advance, nonzero stops | Host sends silent PCM, or stereo mixing cancels it |
| APP advances, ring PCM stops | Inspect mute, forwarding and capture selection |
| OUT stops, FB continues, submit failures stay zero | Inspect host routing/playback and the controller receive path |
| OUT/FB `err` or `submit_fail` advances | A controller completion or transfer submission failed |
| HS FB `value=00060000 len=4`, `packets - err` advances | The controller reports successful nominal HS feedback transfers |

Raw counters are cumulative 32-bit values with unsigned deltas; application byte
and nonzero-sample counters are 64-bit. Snapshots are approximate because USB
continues while the logging task reads them. Interrupt hooks use lock-free
counters and do no logging or allocation.
