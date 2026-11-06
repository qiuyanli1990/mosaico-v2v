# Live meeting USB microphone discontinuities

## Assessment

The leading investigation target is the local translated-audio render and USB
microphone bridge. Source inspection and host reproductions establish defects
that can discard PCM or transmit stale samples. Their occurrence during the
reported meeting has not yet been established by a device trace or recording.

The user confirms that the cloud-generated audio file is clean and that the
meeting application works normally when Mosaico is bypassed. This deprioritizes
the synthesis source and the application's ordinary microphone path. A cloud
file does not establish continuity of WebRTC reception or decoded PCM on the
device.

Scope: Live meeting, You to media return audio, current v8 workspace sources.
The initial analysis lacked a running firmware hash. A later serial capture
identifies the first repair candidate; see the residual-repetition follow-up.
The earlier Speaker OUT incident in `media-usb-mac-20261103.md` is a different
direction and is not runtime evidence for this report.

## Actual path and units

```text
Cloud translated audio
  -> device WebRTC receive / Opus decode / audio render
  -> media.c:gate_write
  -> usb_audio.c:usb_audio_write_microphone
  -> application microphone PCM ring
  -> usb_audio.c:provide_microphone
  -> UAC microphone task / one pending buffer
  -> TinyUSB IN FIFO / endpoint 0x82
  -> computer microphone input
  -> meeting application / remote participant
```

This return path bypasses the ES8311 DAC. Physical microphone capture and AEC
are upstream of translation generation.

| Boundary | Configuration |
| --- | --- |
| Render to microphone ring | 48000 Hz, mono, signed 16-bit PCM |
| Application ring | 9600 samples, 200 ms |
| Mic render startup threshold | 1920 bytes, 20 ms |
| UAC producer period | 10 ms, 480 samples, 960 bytes |
| USB IN service interval | 1 ms at both HS and FS |
| Nominal IN payload | 48 samples, 96 bytes |
| Maximum IN payload | 49 samples, 98 bytes |
| TinyUSB IN FIFO | 1078 bytes, about 11.23 ms at nominal rate |

Ten-millisecond production into a one-millisecond endpoint is valid when
buffering and consumption are coordinated. The periods alone are not a defect.

## Findings

### Application ring drops old PCM and masks underflow

`main/media.c:107` passes translated PCM to
`main/usb_audio.c:175`. The USB writer returns immediately and does not wait for
space. `main/pcm_ring.c:9` discards the oldest samples when full. A burst larger
than the available portion of the 200 ms ring therefore cuts existing audio.
In contrast, `main/board_audio.c:381` waits for playback-ring space.

`main/usb_audio.c:99` reads the microphone ring without a prefill or rebuffer
state. Missing samples are immediately replaced with zero, while `bytes_read`
always reports the full requested length. This maintains the USB stream but can
insert gaps inside speech when PCM delivery is late. Silence between utterances
is expected; no counters currently distinguish that from mid-utterance starvation.

The upstream AV renderer writes frames directly to the sink
(`third_party/esp-webrtc-solution/components/av_render/src/av_render.c:597`).
Its startup threshold is not a real-time output clock or backpressure mechanism.
The USB sink therefore needs its own coordination with actual consumption.

### UAC producer can overwrite an unconsumed block

`managed_components/espressif__usb_device_uac/usb_device_uac.c:464` periodically
pulls another 10 ms from the application, swaps buffers, and unconditionally
replaces `mic_data_size`. There is only one pending block. The task does not
wait for the USB consumer to acknowledge that block.

The consumer at line 416 waits until the IN FIFO can hold a complete 960-byte
block. Meanwhile, `vTaskDelayUntil` can run consecutive producer iterations
when a task wakes late. A pending block can then be replaced before the next
USB consumption opportunity. Critical sections protect pointer swaps; this
finding concerns pending-block overwrite, not an ordinary pointer data race.

A host harness compiled the task and consumer functions extracted directly from
the current component. It substituted a deterministic scheduler and USB sink:

- Control: four tagged blocks produced and delivered as `1,2,3,4`.
- Stress: USB consumed block 1 normally, then the producer woke at 25 ms instead
  of its scheduled 10 ms. Catch-up iterations produced blocks 2 and 3 before
  another consumer opportunity. Delivered blocks were `1,3,4`.
- The skipped block contained 10 ms of PCM. This reproduces the loss mechanism
  under simulated scheduling; it does not measure actual firmware wakeup delay.

### TinyUSB short read can transmit a stale trailing sample

`managed_components/espressif__tinyusb/src/class/audio/audio_device.c:1789`
may choose a nominal 96-byte packet while the FIFO contains only 94 bytes if
packet-size correction is in its blackout period. The linear TX path at line
581 ignores the actual return length of `tu_fifo_read_n` and submits the chosen
96 bytes. Two bytes can therefore retain an earlier packet's sample.

A host harness compiled the actual prepared TinyUSB driver, production
descriptors, and actual FIFO implementation with ASan and UBSan. It exercised
the IN completion handler, captured endpoint 0x82 payloads at submission, and
verified this sequence:

1. Configure 48 kHz and open the microphone interface.
2. Exercise a 94-byte correction and then a complete 96-byte packet.
3. Queue 94 bytes of new PCM while the correction blackout remains active.
4. Observe a 96-byte submission: the first 94 bytes match the new PCM, and the
   final sample is 1047 from the preceding packet.

```text
REPRODUCED real TinyUSB mic: FIFO held 94 bytes, submitted 96 bytes;
tail sample=1047 retained from previous packet
```

One sample is about 20.8 microseconds. This is a confirmed sample-integrity bug,
but it does not by itself explain an entire repeated syllable. No evidence yet
establishes where the reported syllable repetition first appears.

### Existing diagnostics do not cover microphone continuity

`main/usb_uac_trace.c:33` counts Speaker OUT (0x01) and feedback (0x81), but not
microphone IN (0x82). `main/usb_audio.c:209` logs those same directions.
`mic_alt=1` only establishes that the host selected the streaming interface.

The application exposes `mic_dropped_samples`, but the current periodic logs do
not print it. There are no mic-ring starvation counters, pending-block overwrite
counters, IN byte/error counters, or producer wakeup-lateness counters. Zero
application-ring drops would not rule out any of the latter failure modes.

The existing USB host tests cover interface lifecycle, feedback, and Speaker OUT
rearming. They do not check continuous microphone PCM delivery.

## Differentiating verification

Record the computer's Mosaico microphone input directly as a PCM WAV outside
the meeting application's audio processing. At the same time, capture or trace
the PCM immediately before the application's microphone ring. Preserve the
same utterance and an identifiable audio marker across both boundaries.

| Observation | Localization |
| --- | --- |
| Device PCM already has gaps/repetition | Inspect WebRTC receive, decode, and render before USB |
| Device PCM is continuous; local USB recording is damaged | Inspect application ring, UAC bridge, TinyUSB IN, and host capture |
| Local USB recording is continuous; remote audio is damaged | Continue after host capture, including device-specific application processing and meeting transmission |

For the USB case, correlate speech-active windows with ring min/max depth,
overflows, missing samples, UAC pending overwrites, maximum task lateness, and
IN bytes/zero-length packets/completion errors/submission failures. Nominal
continuous 48 kHz mono S16 input is 96000 bytes per second; small asynchronous
clock corrections are expected. Average byte rate alone cannot prove continuity.

## Repair order

1. Preserve PCM order and add backpressure to the USB microphone render sink,
   following the existing bounded speaker writer's cancellation/disable rules.
2. Coordinate the UAC producer with actual buffer consumption. Preserve an
   unconsumed block rather than replacing it during timer catch-up.
3. Make TinyUSB TX use the actual FIFO read length and complete sample frames;
   handle empty or short reads explicitly. Use the project's source-overlay
   mechanism rather than editing managed dependencies in place.
4. Add speech-aware prefill/rebuffer behavior and microphone continuity counters.
   Tune latency from measured jitter; enlarging buffers alone does not fix loss.
5. Validate with known PCM sequence delivery under delayed scheduling, a local
   USB recording, and the same meeting scenario with both directions active.

The initial analysis did not modify firmware or the running device. Both
reproduction harnesses ran in automatically removed temporary directories with
ASan and UBSan. The subsequent authorized repair is recorded next.

## Repair candidate: v8, USB revision 0x0106

The `mic-paced-v4` candidate implements these changes:

- The application microphone writer waits for space instead of overwriting PCM.
  A route generation cancels a waiting writer on mic close/reopen, disable,
  buffer reset, or USB disconnect. Inactive host microphone input accepts no PCM.
- Playback initially accumulates 2880 samples (60 ms) and returns to this
  prefill state after starvation. A short final segment is released once no new
  PCM has arrived for 60 ms, so a segment below the threshold cannot remain stuck.
- A checked UAC source overlay makes the producer wait for the IN consumer's
  acknowledgement. Pending data survives delayed consumption and partial writes.
  Interface generations discard a callback completed across close/reopen.
- The checked TinyUSB overlay submits the actual IN FIFO read length, preventing
  the stale trailing sample in the reproduced short-read case.
- `USB_MIC` logs add queued/written/dropped PCM, writer waits, starvation and
  missing samples, plus endpoint 0x82 packets, bytes, empty packets and errors.
  Starvation includes utterance endings and is not a direct audible-gap metric.

Speaker topology, endpoint service intervals, feedback behavior, and the
application release version remain as before. Managed dependency files remain
untouched; both component overlays are generated in the build directory.

Validation completed with ASan and UBSan:

- Actual TinyUSB IN driver: two seconds of numbered PCM per speed (HS and FS),
  FIFO wrap, a 25 ms producer pause, and short reads preserve sample order.
- Actual application callbacks: a 220 ms burst traverses the 200 ms ring with
  backpressure and no sample loss; prefill, recovery, short tails and cancellation
  on stop/disconnect/close-reopen pass. Suspend/resume restores an open mic
  without reopening a closed one. Speaker input still downmixes correctly.
- Prepared UAC task/consumer: 1001 tagged blocks survive delayed consumption,
  spurious wakeups and partial writes; old-generation PCM is discarded.
- Existing core, audio-worker, session, descriptor and crash-trace tests pass.
- ESP32-S31 firmware build succeeds. The candidate has not been flashed or
  assessed for audible quality on a meeting endpoint.

Retest procedure:

1. Flash `build/mosaico_translator.bin`, then disconnect and reconnect USB.
   Confirm application `v8`, USB revision `0x0106` and `profile=mic-paced-v4` in
   the startup banner.
2. Start Live meeting with both directions active. Test continuous speech,
   short phrases, pauses, mic close/reopen, and stop/start. Listen specifically
   for gaps, repeated syllables and clipped phrase endings.
3. Save `USB_MIC` logs across a damaged phrase if it persists. With host mic
   input active, IN bytes should advance near 96000 per second even during silence.
   Ring drops, transfer errors and submission failures should stay unchanged.
4. If needed, compare raw local USB input with the remote recording and cloud
   file using the differentiating verification described earlier.

## Residual-repetition follow-up: v8, USB revision 0x0107

The user reports that `0x0106` improves continuity but still repeats words or
phrases, such as a trailing "every day" after a completed sentence. The user
explicitly confirms that the corresponding cloud audio does not contain these
repetitions. The decoded PCM reaching the device's renderer is still unrecorded.

A read-only serial capture from `/dev/cu.usbmodem123456781` identifies the
running device as `v8`, revision `0106`, profile `mic-paced-v4`, ELF prefix
`2c8ce1b6`. The capture includes retained historical console records, so these
windows cannot yet be aligned to the exact audible repeated phrase.

| Device uptime (ms) | Ring drops | IN errors | IN empty packets | IN byte delta |
| --- | --- | --- | --- | --- |
| 721954 | 0 | 1586 | 1668 | 480572 |
| 726956 | 0 | 1618 | 1702 | 476926 |
| 731961 | 0 | 1685 | 1776 | 472996 |
| 736959 | 0 | 1718 | 1811 | 476828 |

IN errors increase by 67 during one approximately five-second active window,
while application-ring drops remain zero. After the translation session stops,
errors stop increasing and the IN byte delta returns to about 480490 per five
seconds. These are USB delivery failures, but do not establish that the exact
reported word repetition originated at USB. `BUF_MNGR` messages also appear;
their meaning has not been verified against the precompiled peer library.
WebRTC receive-frame counters in this component are eight-bit and wrap at 256;
a lower logged receive count than render count is not evidence of duplication.

Two implementation details can delay the USB interrupt/producer path:

- Application ring copies access PSRAM while holding an interrupt-disabled
  spinlock. All callers of this ring/state lock are tasks.
- UAC allocates a structure containing both microphone buffers and metadata with
  ordinary `calloc`. At over 4 KiB, it can prefer PSRAM under the configured
  256-byte internal-allocation threshold. The USB ISR accesses this allocation.

The `0x0107` (`mic-paced-v5`) candidate replaces application PCM/state locking
with a statically allocated FreeRTOS task mutex with priority inheritance. Its
first-use initialization supports console/UI calls before `usb_audio_init()`;
only initialization retains a short interrupt-disabled section. Ring copies
and waits execute with interrupts enabled. The checked UAC overlay allocates
its private state and ISR-facing buffers using
`MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT`. An internal-allocation failure uses the
component's existing error path instead of silently falling back to PSRAM.

New `USB_MIC_PCM` diagnostics distinguish boundaries without modifying speech:

- `frames`, `pts_same`, `pts_back`: render input count, repeated PTS and PTS
  regressions, accounting for 32-bit rollover.
- `repeat_hint`: a non-silent frame matches PTS, byte length and a 32-bit PCM
  hash among the last 64 render frames. Decoder PTS reuse and hash collisions
  mean this is a hint, not proof. No frame is dropped using this diagnostic.
- `callback_late`, `callback_max_us`: active application mic callback intervals
  exceeding 15 ms and the maximum interval, respectively.
- `IN_gap_over_2ms`, `IN_gap_max_us`: USB IN completion intervals exceeding 2 ms
  and the maximum interval. ISR hooks use lock-free internal counters and never
  take the task mutex or log. Interface changes reset interval history.

These counters and maxima accumulate since boot; compare deltas across the
affected utterance. A PTS/replay hint points to a renderer input worth capturing;
an increasing IN error/gap count with clean renderer PCM points further down
the USB path. Neither alone establishes audible repetition's root cause.

Retest `0x0107` with both Live meeting directions active, the previously affected
sentences, short phrases, pauses and mic close/reopen. Preserve `USB_MIC` and
`USB_MIC_PCM` records before and after any repeated word, and note its time.
Use a raw local USB recording if repetitions persist. Application version stays
`v8`; startup must show `rev=0107 profile=mic-paced-v5` after flashing and USB
reconnection. This candidate has not been flashed by this investigation.

Validation for `0x0107`:

- `python3 scripts/test_host.py` passes with ASan/UBSan, including existing PCM,
  UAC and speaker/feedback regressions. Added checks cover early lock creation,
  interrupt-enabled ring operations, unlocked backpressure waits, trace-history
  expiry, legitimate repeated PCM at new timestamps, silence, timestamp rollover,
  producer delays, IN completion gaps and interface interval-history reset.
- `bash scripts/idf.sh build` succeeds for ESP32-S31, application `v8`.
  `build/mosaico_translator.bin` is 3524048 bytes; ELF SHA256 prefix is
  `2460c64e4663`. The generated UAC source compiles with the internal-SRAM
  allocation in place. Host tests do not measure hardware interrupt latency or
  prove that audible word repetitions are resolved.
- `git diff --check` passes.

## Intermittent buzz during speech: v8, USB revision 0x0108

The user additionally reports sudden intermittent buzzing while someone is
speaking on the Live meeting microphone direction, from Mosaico to the PC.
This is a distinct observation from the earlier repeated phrases. The user
clarifies that it occurs independently of the spoken content, and reports
another reproduction during this investigation. Initially the development host
enumerated no Mosaico device. The device subsequently became available with an
existing Terminal monitor, which was read without opening a second serial
reader. The available `Downloads/screenlog.0` remains the older revision `0104`
Speaker OUT incident and is not evidence for this symptom.

The monitor snapshot taken at 2026-11-05 18:32:46 Asia/Shanghai contains multiple
historical boots. The latest boot is `02068d3a`, application `v8`, revision
`0107`, profile `mic-paced-v5`, ELF prefix `2460c64e`. Only that boot's counters
are retained in [the sanitized snapshot](live-meeting-mic-20261105-buzz-counters.log).

| Uptime window (ms) | Mic queue at endpoints (samples) | IN errors | Empty completions | Starvations |
| --- | --- | --- | --- | --- |
| 181433 to 186441 | 9600 to 9600 | 58 to 72 (+14) | 61 to 75 (+14) | 6 to 6 |
| 241487 to 246496 | 7680 to 8640 | 72 to 74 (+2) | 75 to 77 (+2) | 12 to 12 |
| 266516 to 271517 | 9120 to 9600 | 74 to 85 (+11) | 77 to 88 (+11) | 13 to 13 |
| 281533 to 286542 | 8160 to 6720 | 85 to 87 (+2) | 88 to 90 (+2) | 13 to 13 |

Mic-ring drops and submission failures remain zero in these windows. Render
`pts_same`, `pts_back` and `repeat_hint` also remain zero. The application had
PCM queued at each endpoint snapshot, and its starvation counters did not
increase across the listed error windows. This establishes USB IN delivery
failures without an accompanying application-ring starvation in those windows.
The user's report is not timestamped to a particular failed packet, and no
affected PCM recording is available; upstream defects are not excluded.

`IN_gap_over_2ms=0` does not contradict these failures: the hook counts failed
completions as well as successful ones, so regularly spaced completions do not
establish that PCM reached the host. By uptime 296553 ms, errors remain 87 and
starvations 13. Translation stops at approximately 297112 ms, followed by
`forward=0`; this stop is not evidence of a spontaneous audio failure.

Source inspection finds another interrupt-latency risk left after revision
`0107`: `usb_console.c` writes and drains a 16 KiB PSRAM log history under
`portENTER_CRITICAL`. Each log-hook write copies up to 511 bytes, and each CDC
drain copies up to 512 bytes with interrupts disabled. The writer continues
when no terminal is connected. A second core contending for the same spinlock
also waits with interrupts disabled. These operations can delay USB service;
their actual duration and alignment to an audible defect have not been measured.

Revision `0108`, profile `mic-paced-v6`, replaces that spinlock with a static
FreeRTOS mutex with priority inheritance. The mutex is initialized before the
log hook is installed or the drain task starts. Both cache readers and writers
run in task context; log formatting and USB CDC writes remain outside the
mutex. Cache capacity, overflow policy, audio samples and endpoint timing are
unchanged by this follow-up. The image also contains the earlier workspace
repairs; this follow-up has not independently validated them on hardware.

Validation and remaining checks:

- Host regression tests exercise the actual cache functions, including wrap,
  overflow, oversized input and two concurrent writers. They require cache
  operations to leave interrupts enabled and preserve complete log writes.
- `python3 scripts/test_host.py` passes with ASan/UBSan, including existing
  microphone sample-order, lifecycle, backpressure and speaker regressions.
  `bash scripts/idf.sh build` succeeds for ESP32-S31. The firmware image is
  3524224 bytes and ELF SHA256 prefix is `afeeaf8346e2`.
  Host scheduling and mocked USB completions cannot establish actual interrupt
  latency or audible improvement.
- After flashing and USB reconnection, confirm `version=v8 rev=0108
  profile=mic-paced-v6` in the console banner. Reproduce continuous speech and
  repeated short phrases with both Live meeting directions active.
- Keep `USB_MIC` and `USB_MIC_PCM` records before and after the buzzing, noting
  its time. Compare deltas for `err`, `zero`, `submit_fail`, `starves`,
  `callback_late` and `IN_gap_over_2ms`. Starvation at a normal utterance ending
  and a short startup transient are not independently evidence of damaged speech.
- Record the local Mosaico USB microphone as mono S16 PCM at 48 kHz before the
  meeting application's audio processing. Compare the affected passage with
  device render PCM or the corresponding cloud audio to locate where the buzz
  first appears. A clean cloud file alone does not verify device decode output.

This removes a confirmed interrupt-masking code path. The image was initially
prepared without flashing; the user subsequently loaded it for the retest below.
Attribution of the reported buzzing to that specific code path remains pending.

## Revision 0x0108 live retest: USB IN failures persist

The user enabled the runtime monitor and continued testing. The observed banner
confirms boot `f9b91e76`, application `v8`, revision `0108`, profile
`mic-paced-v6`, ELF prefix `afeeaf83`. This establishes that the log-cache mutex
candidate is running. This investigation reads the existing monitor without
opening another serial reader or restarting the device.

The [revision 0108 counter snapshot](live-meeting-mic-20261105-0108-counters.log)
contains these windows from the same boot:

| Mic uptime window (ms) | Mic IN errors | Feedback IN errors in corresponding window | Mic queue (samples) | Starvations | Late mic callbacks |
| --- | --- | --- | --- | --- | --- |
| 51270 to 56271 | 33 to 40 (+7) | 16 to 16 | 9600 to 9600 | 2 to 2 | 64 to 83 |
| 136352 to 141361 | 61 to 62 (+1) | 32 to 33 (+1) | 9600 to 9600 | 3 to 3 | 90 to 90 |
| 141361 to 146371 | 62 to 73 (+11) | 33 to 44 (+11) | 9600 to 9600 | 3 to 3 | 90 to 90 |
| 211438 to 216439 | 76 to 86 (+10) | 44 to 54 (+10) | 9600 to 9120 | 5 to 6 | 97 to 98 |

The microphone error count is 87 at uptime 236450 ms. USB OUT errors, microphone
ring drops, IN submission failures and render PTS/replay-hint counters remain
zero. `IN_gap_over_2ms` remains zero, with a maximum completion interval of
1473 us. These completion intervals include failures and do not establish
successful delivery.

Revision `0108` has not eliminated the USB IN transfer failures. The +11 window
affects both mic IN and feedback IN with no new application starvation or late
mic callback, so the next investigation target is their shared controller IN
handling, including FIFO service, scheduling and incomplete-transfer recovery.
This does not establish which controller mechanism causes the failures. The
current counters also cannot distinguish a failed PCM payload from a failed
zero-length packet: `zero` counts completion byte length, and failed completions
can report zero regardless of the submitted length. Do not equate every error
with one millisecond of lost speech.

The user initially reports substantially improved sound, no buzzing, and two or
three brief discontinuities. Buzzing later recurs, with a suspected association
with simultaneous translation in both directions. These observations establish
neither complete resolution nor a specific noise-to-packet alignment. The
revision `0108` binary, ELF and map are preserved under `build/firmware-0108/`
for comparison; the preserved ELF SHA256 prefix is `afeeaf8346e2`.

## Performance candidate: v8, USB revision 0x0109

The user authorized two performance optimizations while preserving buffer
capacity, prefill timing and audio format. The existing `0108` monitor provides
a baseline under simultaneous translation load. Both WebRTC directions report
received audio near uptime 608742 ms, and the board reports active DSP work.
The sanitized `0108` snapshot includes these counters:

| Counter | Uptime 606849 ms | Uptime 611857 ms | Change |
| --- | --- | --- | --- |
| Mic queue (samples) | 9600 | 9120 | Endpoint snapshots only |
| Mic IN errors | 1087 | 1117 | +30 |
| Empty mic completions | 1110 | 1140 | +30 |
| Writer polling attempts | 422016 | 425343 | +3327, about 664 per second |
| Starvations / missing samples | 9 / 4320 | 9 / 4320 | Unchanged |
| Late mic callbacks | 1371 | 1424 | +53 |

The maximum mic callback interval is 48724 us, compared with the nominal
10 ms production period. At uptime 613329 ms, `BOARD_AUDIO` reports
`dsp_frames=4552`, `dsp_max_us=7910`, and zero `dma_drops`, `mic_gaps` and
`input_dropped`. Application ring drops and IN submission failures also remain
zero in the baseline window. This supports investigating scheduling pressure;
it does not establish CPU saturation, AEC as the cause, or exact alignment of
an audible buzz with a failed USB packet. As above, failed zero-length transfers
cannot yet be distinguished from failed PCM payloads.

Revision `0109`, profile `mic-paced-v7`, implements:

- A statically allocated binary semaphore replaces the microphone writer's
  one-tick polling when the ring is full. The consumer signals after reading
  PCM; route reset signals after advancing the generation. A writer clears old
  signals while holding the ring mutex, releases the mutex before waiting,
  and rechecks space, route state and generation after waking. This serves the
  existing single USB mic render producer.
- Stop, buffer clear, USB disconnect, suspend and mic close/reopen wake a waiting
  writer, which cancels old-generation PCM. A stale or spurious signal causes
  a state recheck rather than an overwrite.
- Non-overlapping PCM ring reads/writes use at most two contiguous `memcpy`
  spans instead of per-sample modulo operations. Oversized writes avoid copying
  samples that would immediately be discarded. Overflow/drop counts, logical
  head position and sample order remain equivalent to the original algorithm.
  Existing in-place callers retain the original per-sample overlap semantics.

The application mic ring remains 9600 samples (200 ms), prefill 2880 samples
(60 ms), and short-tail wait 60 ms. Audio remains 48 kHz mono signed 16-bit PCM.
USB endpoint timing, UAC pending-buffer sizes and the application version `v8`
are unchanged. `USB_MIC waits` now counts full-ring wait attempts instead of
one-tick polling iterations; compare its meaning as well as its rate across
firmware revisions.

Validation completed:

- `python3 scripts/test_host.py` passes with ASan/UBSan. PCM tests compare
  60000 operations with a reference model across capacities 1, 7 and 256, and
  check overlapping read/write compatibility. The actual application callback
  harness preserves a 220 ms burst through the 200 ms ring with exactly two
  consumption wakeups for the extra 960 samples. It covers stale/spurious
  signals and waiting-writer cancellation on stop, disconnect, suspend, clear
  and close/reopen. Waiting while holding a mutex/critical section and using
  writer delay polling fail the harness. Existing prefill/tail, speaker, UAC,
  TinyUSB, session, log-cache and crash-trace tests also pass.
- `bash scripts/idf.sh build` succeeds for ESP32-S31. The image
  `build/mosaico_translator.bin` is 3524576 bytes (`0x35c7e0`), and the ELF
  SHA256 prefix is `8fabe1f16d5e`.
- A host microbenchmark compiled the original `HEAD` ring and final candidate
  separately with `cc -std=c11 -O2`, using a 9600-sample ring and 100000
  write/read pairs per block size. Checksums match for every size:

| Samples per write/read pair | Original time (ms) | Candidate time (ms) | Original / candidate |
| --- | --- | --- | --- |
| 240 | 35.16 | 3.18 | 11.1x |
| 480 | 65.61 | 4.29 | 15.3x |
| 1536 | 199.68 | 10.74 | 18.6x |

This benchmark measures host ring-copy overhead only; it is not an ESP32 CPU
measurement or an end-to-end performance claim. The candidate has been built
but has not been flashed by this investigation, and its audible effect remains
unverified.

After flashing and reconnecting USB, confirm `version=v8 rev=0109
profile=mic-paced-v7 elf=8fabe1f1` in the startup banner. Compare the same speech
first with one direction active and then with both directions producing audio,
keeping the monitor and host setup consistent. Capture `USB_MIC`,
`USB_MIC_PCM`, `USB_DIAG` and `BOARD_AUDIO` deltas around a discontinuity or buzz,
especially `err`, `starves`, `callback_late` and callback maximum interval. Also
exercise stop/start and mic close/reopen while audio is flowing. A local raw
USB mic recording aligned with pre-USB PCM remains necessary if the buzz
persists; host tests and reduced polling alone do not establish its root cause.

## Revision 0109 user retest: buzzing persists

On 2026-11-06 the user reports that buzzing persists in warm and cool conditions,
only in the mic direction at the remote meeting participant. A separate local
Mosaico mic recording does not reproduce it; whether that recording overlaps
the same noisy meeting passage is not established. The existing monitor confirms
revision `0109`, profile `mic-paced-v7`, ELF prefix `8fabe1f1`, but its retained
boot has no translated PCM rendered and does not capture that incident.

The [deeper investigation](live-meeting-mic-20261106.md) reproduces USB FIFO
depletion with continuously available input, sample gaps after a failed PCM
packet, and a zero-packet-count inconsistency in DWC2 zero-length IN retries.
These are mechanism findings, not a confirmed cause of the user's buzzing.
It also identifies the gaps in the earlier sample-order tests and the existing
runtime counters. The two `0109` performance optimizations have not resolved
the reported symptom.

## Investigation handoff

Terminal label: evidence insufficient to locate the reported incident to one
specific stage. Code defects are reproduced; incident attribution is pending.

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
routing_reason: Reported intermittent speech damage through the USB mic return path.
recommended_skill: null
selected_skills: [audio-stuttering-troubleshoot, esp32-webrtc-audio]
conclusion_type: null
conclusion_strength: possible
next_skill: null
next_query: Compare simultaneous pre-USB device PCM with a local raw USB mic recording.
unresolved_confounders:
  - Actual device WebRTC receive and decode continuity.
  - Actual task lateness and buffer occupancy during damaged speech.
  - Host capture behavior and exact alignment between logs and repeated phrases.
root_cause_ready: false
```
