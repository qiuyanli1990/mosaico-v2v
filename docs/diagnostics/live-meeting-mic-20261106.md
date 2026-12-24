# Live meeting USB mic buzz: deeper analysis after revision 0109

## Current conclusion

On 2026-11-06, following delivery of revision 0110 (`mic-direct-v8`), the user
confirmed that the reported microphone buzzing is resolved and requested a
local commit of this version. The confirmation does not isolate the relative
contribution of the supply and retry fixes; no test duration or synchronized
recordings accompanied it.

The original investigation localized the logged IN failures to the controller's
incomplete-isochronous-IN recovery and reproduced two independent continuity
failure mechanisms using production functions.

The user reports frequent buzzing at the remote meeting participant, only on
Mosaico's microphone direction, in both warm and cool conditions. A separate
local recording of Mosaico microphone input does not reproduce it. That local
recording has not been established to cover the same meeting, audio passage,
device load and USB stream lifecycle. It is relevant counterevidence, not proof
that either the USB path or the conferencing capture path is clean during the
affected passage. The user's priority is investigating USB IN.

The original analysis below describes revision 0109 and its host reproductions.
After the user authorized a repair, revision 0110 was implemented as described
in the next section. The agent built the firmware without flashing it; the
user subsequently reported a successful retest. See the
[earlier investigation](live-meeting-mic-20261105.md) for revisions 0106 through
0109 and their limits.

## Revision 0110 repair and retest

The new USB revision is `0x0110`, application version `v8`, profile
`mic-direct-v8`. It repairs the reproduced supply/retry mechanisms, and the
user confirms that the reported buzzing is resolved.

- Remove the priority-5 `usb_mic_task`. The USB IN completion ISR reads the
  application microphone ring directly and refills the actual TinyUSB FIFO to
  an even-byte-aligned half depth (538 of 1078 bytes). Holding the task mutex
  no longer prevents USB from consuming already buffered application PCM.
- Move the 9600-sample microphone ring to internal SRAM. Task writes first
  stage at most 256 samples from caller PCM into internal scratch with
  interrupts enabled, then copy under a dedicated short spinlock. The ISR
  reads only internal PCM/metadata and uses `xSemaphoreGiveFromISR` to wake
  blocked writers. Statistics copy to potentially external caller stacks
  after releasing the spinlock. The speaker's PSRAM ring retains its task mutex.
- Keep the 200 ms ring, 60 ms prefill, 60 ms short-tail release, 48 kHz mono
  S16 microphone format, route-generation cancellation and event-driven
  writer backpressure. A genuine application shortage supplies PCM silence.
- Build a checked overlay of the pinned DWC2 driver that applies the normal
  minimum-one-packet rule to incomplete-IN retries, including ZLP retries.
  Managed dependency sources remain untouched.
- Add `USB_MIC_IN`: `tx_pcm`, `tx_zlp`, `fail_pcm`, `fail_zlp`, `fail_unknown`,
  `fail_pcm_bytes`, `fifo_empty`, `fifo_short`, `feed_max_us`. Submission length
  is published before the controller call to handle synchronous completions.
  Failed submitted bytes do not establish exact host loss. FIFO events include
  startup; compare changes during steady audio. The ISR does not print logs.

Validation uses `python3 scripts/test_host.py` with ASan/UBSan. The combined
harness runs the production application ring/read path, generated UAC ISR,
prepared TinyUSB audio class, FIFO and tracing together:

| Condition | High Speed | Full Speed |
| --- | --- | --- |
| Task paused 0, 12, 25, 49 ms while its mutex is held, application PCM buffered | No post-startup ZLPs or sample gaps | No post-startup ZLPs or sample gaps |
| One deliberately failed 96-byte PCM payload | 48-sample gap; one PCM failure / 96 submitted bytes classified | Same |
| Genuine source starvation | Continuous PCM packets padded with silence | Covered by shared read-path tests |
| Mic close/reopen | Old FIFO PCM cleared; new sequence preserved | Shared class lifecycle |

Application tests also cover prefill, short tails, burst ordering, writer
backpressure and cancellation across stop/reconnect. Register tests extract
the patched DWC2 production functions: 0/4/94/96/98-byte retries all use at
least one packet. Scripted repeated incomplete events still exhaust the retry
budget; the patch does not promise to recover every missed host poll.

`bash scripts/idf.sh build` passes. The application binary is 3525168 bytes
(`0x35ca30`); the 8 MiB app partition has 58% free. The binary, ELF, linker map
and checksums are retained in `build/firmware-0110/`; the normal flashable
application remains `build/mosaico_translator.bin`.

```text
version=v8 rev=0110 profile=mic-direct-v8 elf=0ad77af5
ELF SHA256: 0ad77af592054681632bf1b637e4e376e84c337772bc2c672a51db2921bf5f6c
BIN SHA256: bd0d4cd4fc3eda0200ad4efeb5e13801f6d68ad6a4c1216b3c8e14646152dbb2
```

The final linker map places the ring at `0x2f024ce8` (19200 bytes), write
scratch at `0x2f024ae8` (512 bytes), and statistics snapshot at `0x2f024a80`
(104 bytes), all in `.dram0.bss`. The microphone lock and ring metadata are
also internal `.dram0.data`. These allocations use 19816 bytes of internal
SRAM; removing the mic task also removes its configured 4096-byte task stack.
The compile database contains exactly one copy of each prepared UAC, audio
class and DWC2 driver; no managed original of those files is compiled alongside
its overlay. The agent did not flash the board. Host models establish the
mechanism repairs; the successful listening outcome is reported by the user.

For future hardware regression checks, disconnect/reconnect USB after flashing and verify
`rev=0110 profile=mic-direct-v8` in the console banner. Run both translation
directions in the same meeting, retaining the remote audio and the diagnostic
counter deltas around any damaged phrase. If `fail_pcm` grows with no new FIFO
shortage, investigate the first DWC2 incomplete-IN event. If only application
starvation grows, inspect translated PCM production. If both stay clean,
compare a simultaneous local USB recording against the remote recording.

## Revision 0109 direction and boundaries

```text
Translated audio received/decoded on Mosaico
  -> media.c:gate_write, validated 48 kHz / S16 / 1 or 2 channels
  -> mono conversion
  -> application PCM ring: 9600 samples, 200 ms in PSRAM
  -> usb_mic_task (priority 5): pulls 960 bytes / 10 ms per callback
  -> one pending internal-RAM block
  -> TinyUSB software IN FIFO: 1078 bytes, about 11.23 ms
  -> linear packet buffer: normally 96 bytes / 1 ms
  -> DWC2 IN endpoint 0x82
  -> PC USB audio input -> conferencing capture/processing -> remote participant
```

The ES8311 DAC and analog speaker amplifier are outside this return path.
Speaker OUT receives host-driven packets and follows a different buffer and
device-playback path. Its good listening result does not establish continuity
of IN. Warm/cool reproduction lowers the priority of a temperature-dependent
explanation; no thermal or electrical measurements establish a hardware cause.

Format checks found no new fixed sample-rate, channel-count or bit-depth
mismatch in the inspected route. The actual DWC2 compilation was preprocessed
using its build command: device DMA and DMA cache maintenance are disabled;
slave/FIFO mode is enabled. DMA cache-coherence explanations do not match the
active controller mode. This does not rule out other memory or PCM corruption.

## Device evidence and its limits

Reading the existing Terminal monitor confirms:

```text
boot=15fe39b8 version=v8 rev=0109 profile=mic-paced-v7 elf=8fabe1f1
```

The [sanitized snapshot](live-meeting-mic-20261106-0109-counters.log) contains
USB/audio counters only, from this boot. Raw Terminal history stays outside
the repository. Monitor snapshots were read on 2026-11-06, Asia/Shanghai.
The following times are device uptime, not wall-clock incident timestamps.

| Uptime (ms) | Mic IN failures | Feedback IN failures | OUT failures | Render frames / mic PCM written |
| --- | --- | --- | --- | --- |
| 76234 (USB diagnostics at 76218) | 19 | 16 | 0 | 0 / 0 |
| 81239 (USB diagnostics at 81222) | 24 | 21 | 0 | 0 / 0 |
| 201338 (USB diagnostics at 201320) | 48 | 43 | 0 | 0 / 0 |
| 296418 (USB diagnostics at 296400) | 72 | 68 | 0 | 0 / 0 |

These errors occur in short USB stream open/close windows, without translated
PCM being rendered. By uptime 576678 ms the mic counts are still 72 failures,
72 zero-byte completions and zero submission failures; both streaming alternate
settings are closed. This establishes that IN error events do not require
active bidirectional translation or AEC. It does not establish steady-state
meeting failure, corrupted PCM, or an audible defect in these idle windows.

The retained 0109 boot has no rendered translation frames, so it does not
cover the reported noisy meeting passage. The earlier 0108 trace provides a
separate load example, not a paired 0109 regression measurement:

- Uptime 606849 to 611857 ms: mic failures increase 1087 to 1117, while the
  application queue endpoints are 9600 and 9120 samples. Ring drops remain zero.
- Starvations remain 9 and missing application samples remain 4320, while late
  callbacks rise 1371 to 1424. Maximum callback interval is 48724 us.
- At uptime 613329 ms, board audio reports active DSP work and zero DMA drops,
  capture gaps and capture-ring drops.

The five-second counters and cumulative maximum do not align a particular
48.724 ms interval, failed packet and audible buzz. They are investigation
leads, not a completed causal timeline.

## Reproduction 1: the large application ring does not guarantee USB supply

The prepared UAC consumer accepts an entire pending 960-byte block only when
that much space is available in the 1078-byte FIFO. It then notifies the task
to prepare another block. The application ring is read by that task, not by the
USB controller. If the task does not run, PCM still queued in the 200 ms ring
cannot replenish the small FIFO.

The producer can prepare ahead while the preceding block drains; its scheduling
budget is approximately one 10 ms block plus FIFO residue, not just the final
1 ms before a full-block refill. It is also not the 200 ms application capacity.
The producer's priority is 5, below the configured decoder/source priority 15,
encoder priority 10, and board Mic/AEC and DAC priorities 17/18. This is a
scheduling risk, not a measured CPU-saturation diagnosis.

The [combined reproduction](live-meeting-mic-20261106-repro/uac_tinyusb.py)
links the actual prepared TinyUSB audio driver, descriptors, FIFO and trace
functions with the extracted prepared UAC producer/consumer functions. Its
deterministic scheduler delays one producer wakeup; the input callback always
has sequential PCM available. Every USB completion in this experiment succeeds.
The 200 ms application ring and actual RTOS scheduling are not simulated.

After 200 ms warmup, a 1000 ms measured window gives:

| One delayed producer wakeup | Maximum input-callback interval | Consecutive zero-length IN packets | PCM sequence gaps |
| --- | --- | --- | --- |
| 0 ms | 10 ms | 0 | 0 |
| 5 ms | 15 ms | 0 | 0 |
| 10 ms | 20 ms | 0 | 0 |
| 12 ms | 22 ms | 2 | 0 |
| 25 ms | 35 ms | 15 | 0 |
| 49 ms | 59 ms | 39 | 0 |

The first empty packet appears 12 ms after the delayed notification in this
1 ms scheduler model. A zero-length packet provides no new audio sample to
the host. Even though all eventual PCM samples remain in order, the host must
handle an interruption in its real-time input. A recording/meeting driver's
concealment or resampling behavior is outside this model; it does not synthesize
or verify the reported buzzing waveform.

`USB_MIC starves` is incremented only when `provide_microphone()` actually reads
too little from the application ring. It cannot detect an interval in which
that callback did not execute at all. Thus `queued > 0`, `dropped=0` and unchanged
`starves` do not establish uninterrupted USB delivery.

Earlier driver tests intentionally allowed empty packets during a producer
pause, and checked ordering of samples that were eventually submitted. The
separate UAC tests used a fake FIFO. Those checks were useful but did not test
continuous wall-clock supply across the combined UAC/TinyUSB boundary.

## Reproduction 2: an ultimately failed PCM packet leaves a sample gap

The actual TinyUSB linear TX path removes samples from its FIFO at submission.
On a completion, `audiod_xfer_isr()` continues to the next packet regardless of
the result. The DWC2 incomplete-IN handler reports zero completed bytes when
it gives up. Once a PCM payload ultimately fails, the class has no retained
copy to restore to its source FIFO.

In the combined reproduction, one deliberately failed 96-byte PCM packet in an
otherwise timely stream produces a 48-sample gap between the host-delivered
sequences. No producer delay or FIFO-empty packet is required. This confirms
the consequence of a failed PCM payload; it does not establish that each logged
failure on hardware was such a payload. Continuing after an isochronous loss is
not, by itself, a new driver bug: stale audio cannot simply be retried indefinitely
after its presentation time. The first task is to identify why transfers fail.

## Reproduction 3: zero-length IN retry uses a zero packet count

For the active slave-mode driver, normal IN completion reports success. The
logged failed IN completions are emitted by `handle_incomplete_iso_in()` after
its retry budget is exhausted. This localizes the failure-reporting branch;
it does not identify why the controller first raised incomplete IN.

There is a concrete inconsistency in that recovery branch:

```c
/* Normal scheduling: a ZLP still occupies one transaction. */
num_packets = tu_div_ceil(total_bytes, xfer->max_size);
if (num_packets == 0) num_packets = 1;

/* Incomplete-IN retry: the same zero-byte transfer gets PKTCNT = 0. */
deptsiz.packet_count = tu_div_ceil(xfer->total_len, xfer->max_size);
```

The [register-programming reproduction](live-meeting-mic-20261106-repro/dwc2_retry.py)
extracts the actual scheduling and retry functions and uses the real register
bitfield types with fake registers. Under scripted matching incomplete-IN
events, a zero-byte transfer starts with `PKTCNT=1`, then all eight HS retry
programs use `PKTCNT=0`. The 96-byte control uses `PKTCNT=1` throughout. Nine
scripted incomplete events exhaust both cases' retry budgets by construction.

This proves the zero-packet retry programming inconsistency. It does not model
the controller's reaction to that register value, reproduce the first missed
host poll, or prove that this defect caused a specific hardware failure. It
also cannot explain feedback endpoint errors on its own: feedback carries a
nonzero four-byte payload at HS.

## Why the existing counters cannot choose between these mechanisms

- `zero` counts zero bytes reported at completion. An ultimately failed PCM
  transfer also reports zero, so `zero == err` is not proof of an empty FIFO.
- `IN_gap_over_2ms` counts time between completion events, including failures.
  Frequent failed completions can keep it at zero while useful audio is lost.
- `starves` observes only the application ring during an executed callback,
  not TinyUSB FIFO depletion or a missed producer deadline.
- `callback_max_us` is the interval between callback entries. It includes USB
  consumption pacing and task/lock delay; it is not a direct measurement of
  notification-to-task latency or CPU utilization.

## Original analysis recommendations

1. Add bounded internal-RAM diagnostics at the USB/UAC boundary: submitted ZLP
   versus nonzero PCM lengths; failed transfers split by their submitted length;
   FIFO low-water/empty events; pending-block availability; and producer
   notification-to-run/publish latency. Reset interval history on interface
   changes and distinguish startup/close windows from steady streaming. Keep
   logging out of the ISR. Submitted failure bytes are not proof of exact bytes
   lost at the host.
2. Fix zero-length retry packet count using the same minimum-one rule as normal
   scheduling, through a checked build overlay. Test zero/nonzero retry register
   programming and rearming before a hardware comparison. Do not treat that
   repair as a complete buzz fix without confirming the affected payload type.
3. Give the USB feeder a measured scheduling budget and enough internal ready
   PCM to meet it. Address priority/ownership/refill behavior if late production
   is confirmed. Preserve sample order and route-generation cancellation. Merely
   enlarging the upstream application ring does not address this boundary.
4. Capture the same noisy meeting passage at local Mosaico input and the remote
   participant concurrently, with the producer/IN diagnostics. If the local
   capture is clean in that same passage, investigate the application's capture
   conversion/processing rather than asserting USB corruption from an unrelated
   error window. If it is damaged too, compare pre-USB PCM and the IN timeline.

The most useful next observation is whether failures during noisy steady-state
meeting audio had nonzero PCM submitted, or whether the IN FIFO had already
emptied while application PCM was waiting. This separates controller transfer
recovery from feeder scheduling with one capture.

## Historical reproduction and validation

The saved reproductions use the revision 0109 prepared sources. With those
sources, configured dependencies and `sdkconfig` present, run from the repository root:

```sh
python3 docs/diagnostics/live-meeting-mic-20261106-repro/uac_tinyusb.py
python3 docs/diagnostics/live-meeting-mic-20261106-repro/dwc2_retry.py
```

Both compiled with ASan/UBSan and passed their mechanism assertions. Compilation
and generated sources stay in temporary directories that are removed on exit.
The [saved output](live-meeting-mic-20261106-repro/results.log) records the exact
results. The UAC reproduction requires the old feeder-task overlay and reports
that requirement when run against revision 0110. For current regression checks,
run `python3 scripts/test_host.py`. The historical DWC2 reproduction deliberately
reads the unpatched managed source, so it still demonstrates the old defect.
These are source-level reproductions with a deterministic scheduler,
mock controller or registers; they are not an ESP32 timing or acoustic test.

Investigation outcome: two continuity mechanisms and a retry programming
defect are reproduced. Revision 0110 repairs the supply and retry defects,
and the user confirms that the reported noise is resolved. The first cause
of the original DWC2 incomplete-IN events was not isolated.

The following metadata records the original analysis before the repair and
the user's successful retest:

```yaml
input_mode: direct
classification:
  category: audio_qoe
  subcategory: audio_stuttering
  stage: render
  request_type: diagnose
  intake_completeness: partial
  confidence: high
analysis_mode: case_analysis
case_analysis_type: single_case
primary_symptom: audio_stuttering
target_metric: null
scope_status: in_scope
route_status: matched
routing_reason: Frequent remote speech damage on the local USB mic return path.
recommended_skill: null
selected_skills: [esp32-webrtc-audio, audio-stuttering-troubleshoot]
conclusion_type: null
conclusion_strength: possible
next_skill: null
next_query: Split steady-state mic IN failures by submitted payload length and correlate FIFO-empty/producer-latency events.
unresolved_confounders:
  - No 0109 translated-audio trace aligned to the reported noisy passage.
  - First cause of DWC2 incomplete IN and actual payload type on failure.
  - Actual producer scheduling/lock latency during that passage.
  - Local recording is not established to be simultaneous with noisy meeting audio.
  - Device decode continuity and conferencing capture conversion/processing.
root_cause_ready: false
```
