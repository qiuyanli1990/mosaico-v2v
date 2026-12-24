# Travel mode 音频修复（2026-10-28）

已替换板端采集、播放及 AEC 参考组织方式，并生成新固件。ESP32-S31 编译与主机回归通过；本轮没有烧录或采集新的板上音频，因此尚未确认实际声学回声衰减及播放时插话效果。

## 修复的确定问题

修复前 `aec_processor.c` 在参考不足但“最近收到过参考”时停止消费 Mic，而读取端把缺少的输出补零并当作成功。参考 FIFO 还会把数秒前的播放继续用于新 Mic。两路播放器各自打开、写入和关闭同一 speaker，存在共享参考缓冲区竞争；UI 选方向会切换 Mic 读取者，暂停时关闭 Mic。原报告中的离线复现与代码分析支持这些结论，不能据此确定用户每个数字消失的声学边界。

## 当前数据链路

```mermaid
flowchart LR
  ADC[ES8311 ADC] --> RX[持续 RX DMA / 单一音频 worker]
  RX --> Raw[原始 Mic + 采样时间]
  Raw --> AEC[完整 Mic/Ref 帧 / ESP-SR AEC]
  AEC --> Route[UI 选择发送方向]
  Route --> CN[翻译会话 0]
  Route --> EN[翻译会话 1]
  CN --> T0[TTS 0 PCM 队列]
  EN --> T1[TTS 1 PCM 队列]
  T0 --> Mix[单一 DAC 任务 / 饱和混音]
  T1 --> Mix
  Mix --> TX[TX DMA]
  TX --> DAC[ES8311 DAC / 扬声器]
  TX --> Ref[已发送 DMA PCM / 带静音的时间轴]
  Ref --> AEC
```

- `main/board_audio.c` 一次创建 I2S 全双工和 ES8311 `BOTH` 句柄，固定 48 kHz、16 bit、mono 左槽。使用 BSP 中的引脚、电源、模拟 Mic、30 dB 输入增益和 PA 配置，不再创建两套 ADC/DAC 句柄。新代码不改动第三方依赖。
- RX 回调复制刚完成的 DMA，持续排空有效采样。两路 encoder 只读取各自的软件队列；没有选中时发送按节拍的静音，仍持续采集并运行 AEC。电平来自 AEC 前 Mic，不会被另一方向 worker 清零。
- UI 切换清空发送队列，并记录切换采样时刻。跨越该时刻的处理帧只发送切换之后的部分；正在等待的旧读取通过 generation 检查失效。不会因为切换重置硬件或把前一方向的缓存带入新方向。
- 只有一个任务调用 `esp_codec_dev_write()`；两路 TTS 先混音并饱和限幅。每路播放器使用自己的转换缓冲区，不再共享 scratch。PC 模式的反向 TTS 保持送 USB 麦克风。
- 参考来自 TX 完成回调，在驱动自动清零之前复制，包含真实静音。`pcm_timeline.c` 按单调采样 tick 查找对应参考，超出范围补零；旧内容不会因为下一次采集才被 FIFO 消费。写 DAC 失败不生成伪参考。
- Mic 和 Ref 以 DMA 完成时的单调时钟为初始锚点，之后按采样数推进；中断延迟过大时重建锚点。参考额外等待 10 ms，以覆盖 TX/RX 回调次序差。这里是软件时间估计，仍有 ISR 延迟和模拟链路误差；`CONFIG_TRANSLATOR_AEC_REF_DELAY_MS` 默认 0，仅在同次 Mic/Ref 测量后校准。
- ESP-SR 一次处理完整 chunk（当前 512 点 @16 kHz，即 1536 点 @48 kHz），不再让 20 ms 传输帧提前读取不完整 AEC 输出。没有播放且回声尾部结束后直接保留完整带宽的 raw Mic。采集断点会重建实际 DSP 状态；正常切方向保留持续的 AEC 状态。

## 已完成验证

```sh
bash scripts/idf.sh build
python3 scripts/test_host.py
python3 docs/diagnostics/travel-audio-20261028/reproduce_aec.py
git diff --check
```

均通过。主机 C 回归使用 `-Wall -Wextra -Werror`、AddressSanitizer 和 UndefinedBehaviorSanitizer，运行真实 `board_audio.c` 工作循环，仅替换 DMA/RTOS/codec 与 DSP 接口，覆盖：

1. 单 slot / 双 slot DMA 只取左槽，格式异常计入丢块。
2. 非零 Mic 在无参考、仅有 10 ms 参考时继续产生非零输出，无“等参考而隐藏 Mic”的全零帧。
3. 5 秒前的参考在当前 Mic 时间范围内不可见；时间轴回绕和过期不会读到旧采样。
4. 切方向清队列、一次读取中途切走再切回时取消该次读取、切换边界保留新方向首段语音。
5. PC 的反向 Mic 采集独立于本地 speaker 开关。
6. 两路 TTS 限幅混音、DAC 写失败不会凭空生成参考、关闭播放可以取消等待满队列的写入。
7. DSP reset 确实 destroy/create；AEC 不接受不完整帧并伪造成功。

测试中的 DSP 是 identity stub，因此这些结果验证组织、时序与路由，不代表 ESP-SR 在真实双讲环境中的表现。

固件：`build/mosaico_translator.bin`。

## 板上复测与日志

`BOARD_AUDIO` 每 10 秒记录 `Mic`、`AEC` 和 `routed=0/1` 累计采样数、`raw_peak`、`clean_peak`、`route`、`ref_missing`、`dma_drops`、`mic_gaps`、`input_dropped`。`USB_CAPTURE` 同时记录每个 encoder 实际读取的 PCM 点数和补静音点数；未选中的一路补静音是预期行为。

1. 扬声器音量置 0，选择一个方向连续数数 10 秒，再测试另一个方向。`Mic/AEC` 应以约 48000 点/秒增长；只有选中方向的有效 encoder PCM 增长；raw/clean 电平和云端上行中均应有数字。判断 raw 声音内容仍需要同次原始 ADC PCM，电平不能替代听辨。
2. 仅播放翻译、用户保持安静，检查翻译播完后是否继续出现由自己 TTS 引起的 ASR/TTS 轮次；不能只看 WebRTC/TTS 计数。
3. 播放时数数，听云端上行是否保留数字；这是 AEC 双讲效果验收，主机测试不能替代。
4. 停止发送数秒再开始、快速切换两个方向，检查是否出现旧音频和错误方向。暂停期间 `Mic/AEC` 仍应增长，`routed` 停止。
5. 回到 PC 模式，检查 USB speaker 输入、板载 Mic 反向翻译和 USB microphone 输出，确认两路输出目的地正确。

若 `Mic` 不增长，优先检查 DMA/codec；若 raw 有电平而 clean 持续为零，检查 AEC 的 Mic/Ref 与 DSP；若 clean 正常但 encoder PCM 不增长，检查方向和读取队列；若两者正常而云端没数字，再继续定位编码/传输。持续增长的丢块/缺参考应先排除任务调度与缓冲问题，再调整 AEC 参数。
