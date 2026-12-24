# Travel tile LCD allocation failure and watchdog reset, 2026-10-29

## Established evidence

- The supplied log reports `USB_CONSOLE ... reset=WDT(7)` after USB disconnects.
  This is a device reboot. Returning to the Wi-Fi UI is a consequence of booting.
  `main_task: Returned from app_main()` is normal FreeRTOS application startup.
- The reset happens after the first peer starts and near the second agent Join.
  The first peer has not logged CONNECTED. Its capture encoder is not yet started.
- Before that point, Mic/AEC advance at approximately 48,000 samples/second,
  with zero `dma_drops` and `mic_gaps`. This does not establish scheduler/ISR
  safety once both HTTPS handshakes and peer tasks are running.
- Local reproduction log `build/log/idf_py_stdout_output_17252` reaches peer
  startup at 81886 ms, SDP logging at 81907 ms, then AEC recreation at 82264 ms.
  AEC recreation outside boot means capture discontinuity or ring overrun.
- `AV_RENDER: Set audio threshold 8192` is logged with ESP_LOGE by the dependency
  even though the function returns success. It is not an allocation/crash report.
- `raw_peak=32768` indicates clipping; it does not identify the watchdog cause.

## Follow-up: cn-en tap to speak LCD failure

The later supplied log establishes a separate, concrete failure:

- At 171976 ms the speaker peer starts its WHIP POST, reporting 56155 bytes of
  free internal RAM and a largest block of 31744 bytes.
- At 172032 ms LCD color transfers start failing with `ESP_ERR_NO_MEM`, repeating
  approximately every 100 ms. WHIP still returns HTTP 201 at 178423 ms and ICE /
  DTLS continue. This excerpt shows a live system with failed display updates;
  it does not show another reboot or establish the earlier watchdog's cause.
- Audio reports 102 DMA drops, 5 Mic gaps, 4 AEC resets and a worst DSP wall time
  of 158717 us. A DSP frame covers 32 ms; the shared 32-event RX/TX queue covers
  approximately 80 ms. The log proves missed capture time under load, but does
  not separate DSP execution time from preemption by other tasks.

### Allocation path

The pinned BSP's `onboard/display.c` explicitly disables `psram_dma_direct`.
The CO5300 QSPI configuration queues ten transfers, each approximately 8 KiB
(the configured eight LCD lines are rounded to the SPI descriptor limit).
LVGL supplies PSRAM color buffers. In `panel_io_spi_tx_color()` they lack
`SPI_TRANS_DMA_USE_PSRAM`, so `spicommon_dma_setup_priv_buffer()` allocates a
private copy with `MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL`. Queued copies remain
allocated until the transaction result is collected. Ten copies can consume
roughly 75-80 KiB, exceeding the reported free internal heap even before TLS
allocations. Available total PSRAM does not satisfy that internal-memory request.

The application now wraps `esp_lcd_new_panel_io_spi` for the BSP's SPI2 QSPI
display only, enables PSRAM DMA and reduces its transaction queue to two. This
S31 build has `CONFIG_SOC_PSRAM_DMA_CAPABLE=y`. IDF performs the necessary cache
sync; if a PSRAM address/length needs alignment, it allocates the temporary copy
in DMA-capable PSRAM. The fix lives in tracked `main/display_transport.c` because
the pinned BSP has no public configuration for this flag and its checkout is an
ignored dependency. An explicit linker undefined symbol retains the wrapper
object from the main archive. The linked BSP call is verified by disassembly.

### Audio scheduling correction

The peer task priority is reduced from 18 to 12, below Mic/AEC (17) and DAC (18).
It previously could preempt capture during HTTPS setup and long SDP logging.
When there is no completed DAC playback or its 250 ms echo tail, the old code
still ran AEC and then overwrote its result with raw Mic. Those frames now pass
Mic through directly. Capture gaps mark a pending reset, and stale DSP history
is rebuilt once playback resumes; idle frames do not repeatedly recreate AEC.
Playback and its echo tail still use the completed-TX reference and AEC.

`dsp_frames` and `bypass_frames` expose actual successful DSP and passthrough
frames. The legacy `AEC` field still counts all output samples, including bypass.
Equal `raw_peak` and `clean_peak` without DAC playback is expected and does not
establish that the ADC is sampling the wrong source.

The HTTP 200 Agent leave response followed by cleanup retries is separate. Its
response body is absent from the supplied evidence; the existing strict response
validation is unchanged in this fix.

## Why the USB monitor has no panic

The application forwards ordinary esp_log output into a TinyUSB CDC ring. IDF's
panic handler prints directly through low-level UART output, bypassing that
vprintf hook. The USB logging and TinyUSB tasks cannot run while cores are
stalled in panic. Therefore missing panic output on CDC is expected.

On this pinned ESP32-S31 IDF, generic ESP_RST_WDT (value 7) includes raw CPU/RTC/
super-watchdog resets. It does not identify task-WDT versus interrupt-WDT.
An exception followed by failure of the panic handler can also reach the RTC
watchdog fallback. Raw causes and a retained panic frame are needed to tell.

| Raw reset value | Hardware cause |
| --- | --- |
| 7 | HP system watchdog 0 (task WDT) |
| 8 | HP system watchdog 1 (interrupt WDT) |
| 9, 13, 16 | LP/RTC watchdog, different reset scopes |
| 11 | HP core watchdog |
| 18 | Super watchdog |

The numeric `7` in the old `reset=WDT(7)` banner is an ESP-IDF enum, not raw 7.

## Changes and their limits

1. The I2S DMA callback used a 496-byte automatic PCM record. Disassembly of the
   tested ELF shows its callback stack frame was 544 bytes, against a configured
   total ISR stack of 1536 bytes. RX and TX now each own internal-RAM scratch,
   copied into the queue before reuse. The rebuilt callback frame is 48 bytes.
   This removes a concrete stack-pressure source; no captured stack overflow yet
   proves it was the reset trigger.
2. Capture discontinuities now mark a pending AEC reset. Multiple gaps before a
   complete frame coalesce into one rebuild. Allocation failures retry after
   one second while preserving Mic passthrough. Previously every discontinuity
   immediately destroyed/recreated the DSP while DMA continued filling the queue.
   Logs now expose reset count, worst DSP/reset time and task stack high water.
3. A 144-byte RTC no-init record saves numeric stages and panic registers. The
   linker wraps `esp_panic_handler` to save frames before UART output, then calls
   the original handler. The wrapper is in IRAM, has no additional stack frame,
   and makes no libc, heap, logging or RTOS calls. First-panic data wins over
   a subsequent exception in the panic handler.
4. CDC replays this record separately from the ordinary log ring on connection.
   WHIP POST also logs internal free/largest block and peer task stack high water.
   No watchdog timeout, audio format, partition layout or credentials changed.

The exact watchdog trigger remains unconfirmed until a hardware run with this
image captures the new trace or demonstrates that the failure has disappeared.
Do not describe the callback stack pressure or AEC rebuild as a proven root cause.

## Read RESET_TRACE

`raw=a/b` gives the two CPUs' raw reset causes. `boot` identifies the prior boot;
`image` is the little-endian first word of its ELF SHA256. A checkpoint uses
`s<slot>=<stage>/<detail>@<uptime>ms`. Slots have independent task writers.

| Slot | Writer |
| --- | --- |
| 0 | app_main boot |
| 1 | session task |
| 2 | speaker peer's WHIP offer |
| 3 | mic peer's WHIP offer |
| 4 | board Mic/AEC worker |

| Stage | Meaning | Detail |
| --- | --- | --- |
| 1 | boot entered | 0 |
| 2 | startup or WebRTC start returned | degraded flag for slot 0; source for slot 1 |
| 3 | V2V Join entered | source 0=speaker, 1=mic |
| 4 | NVS agent journal write entered | source |
| 5 | WebRTC start entered | source |
| 6 | WHIP HTTP offer entered | 0 |
| 7 | WHIP HTTP offer returned | HTTP status on success; esp_err_t on error |
| 8 | AEC reset entered | capture gap count |
| 9 | AEC frame processing entered | reset attempt count |
| 10 | AEC frame processing returned | duration in microseconds |

`panic=1` means interrupt WDT, `2` task WDT, `3` abort, `4` other processor fault
(0 is debug). Each `cN` record contains PC, RA, SP, machine cause and fault value.
`panic=not-recorded` means the wrapper did not commit a panic frame; it does not
prove that no exception happened. `previous=none` means no valid retained boot
record survived. Torn checkpoints are rejected by their commit check.

## Validation

Completed locally:

- `python3 scripts/test_host.py`: ASan/UBSan core, actual audio worker/shim and
  retained trace tests. Covers coalesced gaps, allocation retry/passthrough,
  DSP idle/resume with echo tails, first-panic preservation, invalid checkpoints,
  bounded replay and stale records.
- `bash scripts/idf.sh build`: successful ESP32-S31 compile/link, binary size
  0x31fc50, including the follow-up display/audio fixes. Link map confirms RTC
  record placement and IRAM panic wrapper. Disassembly confirms `bsp_display_new`
  calls the display wrapper, which sets the PSRAM DMA flag and queue depth two
  before calling the original IDF constructor.
- Disassembly confirms callback frame reduction 544 -> 48 bytes and scalar-only
  panic recording before the original handler. These are not hardware stress tests.

Hardware acceptance still required:

1. Flash the application image, attach the newly enumerated CDC port with
   `monitor --no-reset`, wait for Wi-Fi, select travel mode and a language tile.
2. Keep translation running beyond both joins/WHIP offers and switch turns.
   Confirm `DISPLAY_IO: CO5300: PSRAM DMA enabled, queue=2` appears at startup,
   LCD allocation errors stop, boot ID stays unchanged and ADC samples continue
   advancing. During idle/no playback, `bypass_frames` should advance without
   new DSP frames or repeated resets; during TTS/echo tail, `dsp_frames` should
   advance. Check DMA drops/Mic gaps do not keep increasing across joins/turns.
   If DSP wall time still exceeds the 32 ms frame budget during steady playback,
   further profiling is needed. These local checks do not measure that budget.
3. If it resets, leave power connected and save `USB_CONSOLE` plus `RESET_TRACE`
   after reconnect, along with the final `WHIP POST begin`/`BOARD_AUDIO` lines.
   Power cycling can erase the retained evidence.
4. Decode PC/RA with riscv32-esp-elf-addr2line using the ELF of the crashed image.
   Preserve the matching ELF before rebuilding if another revision is tested.

No device flash or monitor takeover was performed in this investigation; the
current runtime serial port was already open in the user's monitor process.
