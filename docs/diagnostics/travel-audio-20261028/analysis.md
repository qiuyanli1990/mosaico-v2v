# Travel mode 音频链路分析（2026-10-28）

> 本文保留修复前的代码与 dump 调查结论，行号对应当时版本。
> 当前实现及验证结果见 [repair.md](repair.md)。`reproduce_aec.py` 已更新为修复后的帧处理回归；原文中的旧 FIFO 复现结果属于修复前记录。

当前证据最支持“播放音频回灌叠加 AEC 参考时序错误，并伴有按方向主动补静音”，不能把所有现象归结为 Mic 全程没有采到数据。已确认的缺陷在板端音频组织与处理层；究竟有多少用户语音在 ADC 之前丢失、在 AEC 中被破坏，仍缺同次测试的原始 ADC PCM。

本报告分析的是工作区当前代码，以及自动在 Downloads 找到的当天三份云端 dump。最新任务的时间、方向与用户描述相符，但尚未由用户确认就是所述测试。没有改动或烧录固件。离线复现使用真实 `main/aec_processor.c`，只替换 DSP 和系统接口；它验证队列行为，不衡量 ESP-SR 算法的消回声效果。

## 1. 样本与 dump 方向

| 北京时间 / 任务 | 通道 | 实际观测 |
|---|---|---|
| 18:35:02～18:35:52 / `A44CM62LD99FM72LN45EM94DC56FY57C` | `mosaico_c7875c82e69efb91c07a397b465bb639_en-cn`，订阅设备 UID 12346 | 上行 44.33 秒，包含数字识别，后续反复出现英文句子 |
| 18:06:44～18:07:37 / `A44CD54MK49CR33LH62CD34FA67TR44V` | `mosaico_12193dabbcc73f632b7004ca48ac7bb0_speaker`，UID 12345 | 上行 47.54 秒，先中文，后反复识别自己的英文翻译 |
| 18:06:46～18:07:38 / `A44CA39FE88RH47AF27RK84NJ56NA26C` | 同一 base 的 `_mic`，UID 12346 | 上行 46.47 秒与 Soniox 输入均为逐采样全零，无 ASR 结果 |

这些 dump 来自 **云端 agent 的 RTC SDK**，文件名中的发送和播放都以云端为视角：

| 文件 | 含义 | 能证明什么 |
|---|---|---|
| `audio_dump_pre_send_proc_0.wav` | 云端发送给板端的 TTS，48 kHz / S16 / mono | 不是板端 Mic 发送前 dump |
| `audio_dump_playback_before_mixed_...wav` | 云端接收并解码的板端上行，48 kHz / S16 / mono | 板端最终发送到云端的声音；已通过板端 AEC、Opus 和传输 |
| `soniox_asr_in.pcm` | 送入云端 ASR 的 PCM；本次按 16 kHz / S16LE / mono 分析 | 不是板端 ADC 原始音频 |

云端 `agoraapi.log` 明确记录 UID 12346 的远端音频解码；`agorasdk.log` 记录对应 `playback_before_mixed` 文件创建；TTS 记录了 16 kHz PCM 注入云端发送器。这些事实支持上述方向映射。所有 WAV 的格式与长度从文件头读取。

## 2. 真实数据中的证据

### 最新 en-cn 会话

`ten.err` 的最终 ASR 事件如下，时间为 ASR 音频相对时间；不能直接与 TTS WAV 的 0 秒对齐：

| 输入相对时间 | ASR 内容 | 日志行 |
|---|---|---|
| 0.42～1.68 秒 | `450789.` | 1635 |
| 3.18～4.32 秒 | `I am ready to assist you.` | 2494 |
| 6.48～7.56 秒 | `Are you prepared?` | 3341 |
| 7.62～8.52 秒 | `We need your help.` | 4170 |
| 9.30 秒以后 | 后两句持续交替，各有 13 次最终识别 | 见 evidence.json |

因此，“数字完全没有进入发送链路”不符合这份会话的云端观测。但只有云端输入，尚不能证明开头数字的物理来源，或证明之后用户持续数数仍被正常采集。不能用一次识别到数字来宣布 Mic 正常。

该会话配置为英译中，云端产生的是中文 TTS。最早的英文整句不能仅凭文本归因于这一路自己的中文 TTS；可能涉及另一方向的英文 TTS、环境播放或其他输入。缺同 base 的 cn-en dump，无法闭合双方向证据链。

上行前 5 秒 RMS 约 1059，30～35 秒约 5783，增大约 14.7 dB；15 秒后出现接近满量程的采样。说明输入能量明显增大，但这是处理后的上行，不能据此直接推断 ADC 增益或硬件饱和。

### 18:06 的反馈链

该 `_speaker` 会话的事件顺序非常明确：

1. 用户输入被识别为“两位同学吗”。
2. 云端在 10:06:51.163 UTC 下发 `Are you two classmates?` 给 TTS。
3. 10:06:51.593 UTC 开始获得 TTS PCM。
4. 随后的上行 ASR 在 6.36～7.20 秒识别到 `Are you two classmates?`，之后反复识别并再次合成同一句。

这支持“播放 → 上行 → ASR → 再播放”的反馈。中文识别配置在这次实际运行中仍输出了英文，因此只设置源语言并不能防止翻译器识别自己的 TTS。

对 WAV 做 10 ms RMS、`log1p` 包络后搜索偏移：

| 会话 | TTS WAV 分段 | 最佳上行文件偏移 | 包络相关系数 |
|---|---|---|---|
| 18:06 | 0～12 秒 | +6.05 秒 | 0.745 |
| 18:06 | 12～25 秒 | +6.06 秒 | 0.778 |
| 18:35 | 0～12 秒 | +4.15 秒 | 0.342 |
| 18:35 | 12～25 秒 | +4.17 秒 | 0.540 |

两个文件起点不同。18:06 上行 dump 创建于 10:06:45.914 UTC，首个 TTS PCM 为 10:06:51.593 UTC，起点差约 5.679 秒；6.05～6.06 秒偏移对应约 **0.37～0.38 秒**的额外返回延迟。18:35 对应起点差约 3.749 秒，早期最佳匹配对应约 **0.40～0.42 秒**。这是粗估，包含云端发送缓冲、网络、板端播放/采集和再次传输。

这是回灌的支持证据，不能区分空气声回声、codec 内部回送或其他串路。原始波形相关性低，没有观察到可据以认定“整段 PCM 原样 memcpy 重放”的证据。后段存在周期歧义，最佳偏移会跳到相邻重复句，不能把前段的偏移推广到全程。

18:06 另一方向的全零是独立现象。当前代码在方向未选中时会主动补零，这与其相容，但该旧会话没有匹配的板端 turn 日志/固件校验，不能认定全零一定由此产生，也不能据此认定 ES8311 坏了。

## 3. 当前板端真实链路

```mermaid
flowchart LR
    Mic[板载模拟 Mic] --> ADC[ES8311 ADC]
    ADC --> RX[I2S RX 左槽 / 48k mono S16]
    RX --> Raw[esp_codec_dev_read 原始 PCM]
    Raw --> Down[每 3 点抽取 1 点 / 16k]
    Down --> AEC[ESP-SR AEC / 每块 512 点]
    AEC --> Up[每点重复 3 次 / 48k]
    Up --> Select[选中的翻译方向]
    Select --> Opus[Opus / WebRTC 上行]
    TTS[两路云端 TTS] --> Dec[两路 Opus 解码器]
    Dec --> Ref[共用软件参考缓冲及 FIFO]
    Ref --> AEC
    Dec --> DAC[共用 ES8311 播放句柄]
    DAC --> Speaker[扬声器]
    Speaker -. 声学回声 .-> Mic
```

`usb_capture.c:263–271` 先读 ADC，再把 **同一个 frame->data 覆盖成 AEC 输出**。目前没有保存原始 Mic 的独立 dump。因此现有云端音频只能检查最终上行，不能判断原始 Mic 是否已经含用户数数声。

当前 travel 分支不调用 `usb_audio_read()`；它通过互斥锁让选中的一个 worker 读取 Mic。没有发现该分支直接把 USB 播放 PCM 或 TTS PCM 指针赋给上行 frame。`MEDIA_SOURCE_USB_SPEAKER` 在 travel 模式只是沿用的逻辑方向名字，不等于此时实际读了 USB。

## 4. 代码已确认的问题

### P0：AEC 参考没有保持播放时间轴

位置：`main/aec_processor.c:53–70, 144–155`；`main/media.c:153–175`。

- `reference` FIFO 只在有解码播放帧时追加数据，没有按物理播放时钟填补静音间隔。
- `reference_ready` 只看 FIFO 样本数，即使参考早已过期，只要够 512 点就使用；`last_reference_us` 只在“不够一块”时影响等待。
- 暂停 Mic 后，下行仍可向参考 FIFO 写入。队列容量 16000 点，即 16 kHz 下的 1 秒；队列满会丢旧点，但没有校正到采集时钟。
- 软件参考在调用实际播放器 **之前** 入队，既没有 DAC/DMA 延迟，也没有成功写入确认。

离线用真实封装复现：先放入一块参考，时钟推进 5 秒，再放入新的 Mic；`aec_process()` 仍收到 5 秒前的参考。

影响：AEC 会用错误时间的播放内容消除当前 Mic，导致回声残留、近端语音受损风险。把 AEC 模式调得更激进不能修复错误的时序。

### P0：参考短缺会把非零 Mic 隐藏为“成功的静音帧”

位置：`main/aec_processor.c:53–59, 159–180`；运行日志确认 AEC chunk=512（16 kHz 下 32 ms）。

参考最近到过但不足 512 点时，`process_locked()` 可以不消费已积累的 Mic。调用者却立即按所需长度读取输出；输出不足便补零，返回值仍等于请求长度。

离线复现：10 ms reference + 两次 20 ms 非零 Mic，已有 40 ms Mic 缓存；第二次读取返回 960 点，全部为零。参考超过 50 ms 后，积压 Mic 才继续处理。该行为制造延迟和缺口；它不意味着同一次测试每一帧都如此，也不等于证明算法删除了全部用户语音。

### P0：两路播放器共用硬件与参考，缺少统一所有者

位置：`main/media.c:48–49, 153–175, 325–328`；`third_party/esp-webrtc-solution/components/av_render/render_impl/i2s_render.c:71–88, 179–185`。

- travel 两个 player 分别分配 I2S renderer，却都拿同一个 `speaker`。
- 两个 render task 都可能改写全局 `aec_reference_mono`，没有互斥。AEC 自己的锁是在复制参考时才获得，不能保护调用前共享数组已被另一线程改写。
- 参考入队顺序与实际 I2S 写顺序没有原子性；即使 I2S 驱动串行化写调用，也不保证参考顺序一致。
- 两个 renderer 都独立 open/close 同一 codec handle。`esp_codec_dev_open()` 对已打开句柄直接成功返回；任一 renderer close 会关闭共享句柄，没有按 player 计数。

这些是确定的并发/生命周期缺陷；是否在这段测试里两路同时播放，需要两方向 dump 和板端日志确认。

### P1：方向控制、采样节拍和观测指标会误导诊断

位置：`main/usb_capture.c:189–201, 215–237, 247–253, 270–283, 290`。

- 没有选方向时，Mic 不读，并可被关闭；未选中的 worker 输出静音。只看“WebRTC 连接成功/仍发包”无法证明正在采集。
- 未选中分支除了外层帧节拍，还等待最多 20 ms。若请求是 20 ms 一帧且无通知，约 40 ms 才产生 20 ms 静音，PTS 仍只按样本递增。`gmf_audio_src.c:121` 还会用自己的帧计数重写 PTS，修改这里的 `frame->pts` 也不能单独解决。
- 选中分支每帧把 `next_frame_us` 重置为当前时间，再等完整帧时长；处理耗时会额外降低读取速率。实际影响取决于 AEC 耗时与 DMA 队列，需要采集耗时/溢出计数验证，不能简单断言速度恒为一半。
- 电平表测的是 AEC 后 PCM；另一个未选中的 worker 还会不断把共享 `portable_level` 清零。因此电平表不能证明原始 Mic 输入是否正常。
- USB bytes 和 TTS frames 不提供 raw Mic/AEC 输出能量、参考欠载、补零、RX DMA 溢出或有效发送采样率。

### P1：reset、重采样和播放错误的处理不完整

- `aec_processor_reset()` 只清软件环形队列，不重置/重建自适应 DSP 状态。实测 stub 计数仍是 create=1、destroy=0。切方向/关闭后重新打开的恢复效果需验证。
- 48→16 kHz 用直接抽取，无抗混叠滤波；16→48 kHz 用重复样本。会降低音频质量，但不能单独解释整段声音变成别的句子。
- `i2s_render_write()` 的非 sonic 分支重新声明局部 `ret`，最终返回的外层 `ret` 始终为成功。实际 `esp_codec_dev_write()` 失败时，上层仍可能记录成功播放和错误的参考。

## 5. 暂无证据支持的结论

- **不能认定选了 DAC reference 槽。** BSP 明确 `.no_dac_ref=true`，驱动对应 ES8311 寄存器 0x44=0x08；mono 会选择左槽 0。没有运行时寄存器读回和左右槽原始 dump，不能保证硬件实际状态，但也没有根据直接改成右槽。
- **不能认定 AEC 的 Mic/Ref 参数写反。** 当前调用顺序与本地 `esp_aec.h` 契约一致，Mic、Ref、Out 是三个独立数组。
- **不能认定网络或 ASR 是主因。** 云端确实得到持续上行并输出大量识别；反馈顺序与 TTS 包络相关性把调查重点放在播放/回采/AEC。仍不能从这些数据排除云端处理对部分语音的影响。
- **不能认定全零就是硬件没采到。** 方向选择和 AEC 封装本身都能生成全零。

## 6. 修复与验证顺序

1. **先建立采集证据。** 同一次实验同时保存 raw Mic（AEC 前）、实际 DAC PCM、AEC 输入的 Ref、AEC 输出、Opus 前 PCM，并记录单调时钟、样本序号、方向、补零原因和有效采样计数。至少先用前/后两份 Mic dump 确定用户语音消失的边界。
2. **收敛硬件所有者。** 一个持续采集任务负责 ES8311 RX；UI 控制向哪路发送。两路 TTS 通过一个播放器/混音器进入 DAC，统一控制 codec open/close、顺序、格式和参考。
3. **重做参考时间轴。** 以实际播放样本序号/时间戳对齐参考；包含静音，丢弃过期参考，处理 DMA 和设备延迟。用受控缓冲吸收 32 ms AEC 块与传输帧大小差，单独统计有效样本与补零，避免把补零伪装成有效 AEC 输出。
4. **验证声学回声与近端保真。** 扬声器静音时数数，先确认 raw 和 AEC 后都可辨；再仅播放 TTS，检查回声衰减；最后边播放边说话，确认用户语音不丢。分别测两个方向，切换后检查旧队列是否串入。
5. **按产品交互选择临时止回灌措施。** 若 travel 的目标是轮流说话，可在本地实际 TTS 播放及回声尾部暂停对云端送有效 Mic；应继续排空 ADC 防止旧音频堆积。它会牺牲播放时插话能力，不能作为完整 AEC 修复。若要支持插话，必须完成参考对齐和双讲验证。

验收看可听见的数字是否同时存在于 raw Mic、AEC 后、云端上行，以及仅播放 TTS 时是否继续产生新的 ASR/TTS 轮次。网络连接、字幕变化或 TTS frame 计数均不能替代这些检查。

## 7. 可重复检查

```sh
python3 docs/diagnostics/travel-audio-20261028/reproduce_aec.py

python3 docs/diagnostics/travel-audio-20261028/analyze_dumps.py \
  /Users/qiuyanli/Downloads/A44CM62LD99FM72LN45EM94DC56FY57C \
  /Users/qiuyanli/Downloads/A44CD54MK49CR33LH62CD34FA67TR44V \
  /Users/qiuyanli/Downloads/A44CA39FE88RH47AF27RK84NJ56NA26C \
  --output docs/diagnostics/travel-audio-20261028/evidence.json
```

AEC 复现以 `-Wall -Wextra -Werror`、AddressSanitizer 和 UndefinedBehaviorSanitizer 编译运行通过。音频统计脚本只导出白名单字段、转写和文件 SHA-256；完整 task/log 中的凭据不复制到报告。`evidence.json` 包含全部最终 ASR、TTS 文本请求、逐 5 秒统计和包络相关性结果。

仍缺：最新同 base 的 cn-en dump、匹配 18:35 测试的板端串口/turn 日志及固件版本、ADC 原始 PCM 和实际 DAC 播放 PCM。现有其他串口日志只能用于确认实现/格式示例，不能冒充这次测试的运行证据。
