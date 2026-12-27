# BeanU585 · Recorder R5.3

当前目标为 STM32U585RIT6，LQFP64。请先看 [引脚、烧录、首板验证](../Recorder-R53.md) 和 [A4 协议说明](../A4-INTEGRATION.md)。面包板版源代码备份位于 output/Bean-A4-before-R53-source.zip。工程依赖同级 Common，原 TF 模块和跨板串口驱动已由板载 eMMC 与 SPI1 替代。

- src/main.c、src/r53.h 负责启动保持、按键、LED、充电输入和电池采样。src/r53_mdf.h 使用 PB1/PB2 和 GPDMA1 通道 1 采集录音，ADF1 的监听通道始终保持工作。
- src/emmc.c 实现 SDMMC1 与 FatFs 磁盘接口。新器件需先准备 FAT32 或 exFAT。sd_mounted、sd_error 继续用于兼容调试。暂停时 recording 仍为 1，文件还开着。
- src/spi_link.c 使用 PA4 至 PA7 和 PC5 就绪线与 C3 交换数据。PA2、PA3 仅引出到测试点。
- 录音文件约 29 MB/小时。每约 4 秒更新一次临时文件头并同步，停止时改为 WAV。掉电可能留下 .tmp。原文件转换脚本在 output/Bean-WAV.cmd。

## 低功耗监听

- 时钟参数在 src/clock_plan.h。内部 HSI16 经 PLL1 得到约 147.456 MHz 的 VCO，分频得到约 36.864 MHz 的系统时钟和 24.576 MHz 的 ADF1 内核时钟。使用电压范围 3 和指令缓存，切换到 PLL 后关闭启动使用的 MSIS。Flash 预取保持关闭。
- 等待事件时将 AHB 及 APB 时钟降到约 9.216 MHz，执行 WFI，唤醒后恢复再处理中断。睡眠期间允许 Flash 掉电并关掉 SRAM2/3/4 的睡眠时钟。音频双缓冲、队列和 DMA 描述符均在 SRAM1。若更改链接布局，需复核 DMA 使用的存储区。
- 麦克风、ADF1 和 GPDMA 持续工作。当前使用 IM69D128S 正常模式，未启用硬件声音唤醒或 Stop 2。安静时只用一次遍历求去直流能量，靠近阈值和触发帧使用原算法复核。WebRTC 判为无语音时仍更新音频历史，跳过音高相关计算。
- 复测时断开调试器，保持原供电点和灯状态一致。对比安静监听、声控触发、APP 连接、录音和下载。调试时观察 frames 每秒约加 50、fault 为 0。稳压器和麦克风仍有耗电，实际降幅以板上测量为准。

时钟范围参照 [STM32U585 数据手册](https://www.st.com/resource/en/datasheet/stm32u585ri.pdf#page=226) 和 [ST 电压范围定义](https://github.com/STMicroelectronics/stm32u5xx-hal-driver/blob/main/Inc/stm32u5xx_hal_pwr_ex.h)，睡眠时的 Flash 配置参照 [ES0499](https://www.st.com/content/st_com/en/technical-documents/es0499-stm32u575xx-and-stm32u585xx-device-errata-stmicroelectronics_asset/chunk-001-topic-es-description.html)。

## Keil µVision 5

直接双击 BeanU585.uvprojx，保留同目录的 BeanU585.uvoptx。使用 Arm Compiler 6.21，Keil 器件名 STM32U585RITx 对应 RIT6。项目自带所需 CMSIS 5.9.0 核心头文件及设备头文件。向量表和复位入口在 src/main.c 中，不要再添加启动文件。

1. 按 F7 编译。Keil 将 HEX、AXF 放在 Objects 目录，将 map 文件放在 Listings 目录。声控阈值默认值在 src/recorder.c 的 threshold_db，手机设置仅在本次上电期间有效。
2. 第一次下载前接好 DAP-Link 与已供电的目标板。按 Alt+F7，进入 Debug，确认使用 CMSIS-DAP ARMv8-M Debugger。在 Settings 中确认选择自己的探针、SW 和可见的 SWD 设备。初次连接建议 1 MHz 或更低。
3. 在 Flash Download 中确认已选择 STM32U5xx_2M_0800.FLM（0x08000000，2 MB）。如果缺失，请用 Pack Installer 安装 Keil::STM32U5xx_DFP 3.2.0。工程按内部 Flash 启动、TZEN 关闭配置。
4. 确认允许覆盖目标程序后按 F8 下载。需要调试时按 Ctrl+F5 进入调试，再按 F5 运行。可在 Watch 窗口添加 frames、level_db、vad_raw、vad_result、status 和 fault。调试会话可能自动下载固件。

flash.ps1 与 Keil 共用 Objects/BeanU585.hex。烧录前确认上一次编译成功。

## 可选的 PowerShell 与 OpenOCD 操作
在工程目录打开 PowerShell。已有 Objects/BeanU585.hex 可直接用于烧录。烧录会覆盖目标 Flash 中对应区域的原程序，请先确认目标。

~~~powershell
.\flash.ps1 -CheckOnly
.\flash.ps1
~~~

第一行只检查 OpenOCD 脚本解析，不连接芯片。第二行烧录、读回校验、复位。脚本支持 -OpenOcd 参数指定 exe，要求带 interface/cmsis-dap.cfg 和 target/stm32u5x.cfg。若系统限制运行脚本，可在目录内直接使用以下命令（openocd 在 PATH 时）。

~~~powershell
openocd -f interface/cmsis-dap.cfg -c "transport select swd" -f target/stm32u5x.cfg -c "adapter speed 1000" -c "program Objects/BeanU585.hex verify reset exit"
~~~

重新编译用 .\build.ps1，可传入 -Keil 指向 ARMCLANG/bin 和 -Cmsis 指向 CMSIS/Core/Include。默认使用本机 Keil 6.21 和项目自带的 CMSIS。命令行编译的 AXF 和 map 保存在 build 目录中。
运行 .\test.ps1 可用 GCC 在 PC 测试。附加 -Pcm 指定带有语音和静音的 48 kHz 单声道有符号 16 位小端裸 PCM 可额外测试语音检测。

## 工作逻辑
上电丢弃约 120 ms 启动瞬态。ADF1 使用 Sinc5 抽取 16 倍，整形滤波再抽取 4 倍，高通截止约 30 Hz，输出 48 kHz 单声道 PCM。GPDMA1 通道 0 循环双缓冲，每 20 ms 处理一次。PA9 红灯由 recording 和 recording_paused 控制，灯灭时请结合 sd_error 判断保存是否成功。

- 自动录音跟随 status.active。检测开始时就把触发帧写入新文件，检测结束时写完最后一帧并保存。即使全程无人声，超阈值噪声仍会留下约 5 秒的 WAV。无需手机或 C3 在线。
- 手动开始的录音不受声音超时影响。自动录音时收到 REC_ON 会在同一文件上转为手动录音。按键、Watch 或 REC_OFF 停止后需等当前检测结束，下次重新触发才会自动录音。单次一小时上限和写卡错误处理适用于两种方式。

- 空闲时只判断声级。首次大于 75 dB 立即进入检测，触发帧也送入 VAD。
- 每次 VAD 返回 1 都重新开始无语音计时。连续 250 帧无语音停止 VAD。第 250 帧若有人声则继续检测。
- 另一计时器只看声级。连续 251 帧低于 75 dB（5.02 秒）停止 VAD，即使期间一直有人声。恰好 75 dB 不触发且打断低声级计时。
- 无语音超时时若仍高于 75 dB，等待回落到 75 dB 或以下再重新上穿。这样持续的高噪声不会反复触发检测。
- VAD 使用 Mode 2，语音增益为 4 倍。vad_raw 表示 WebRTC 的原始结果。vad_result 是额外检查音高变化后的结果，只有它为 1 才重置无人声计时。确认需要至少 160 ms，最近 320 ms 中至少 6 帧有清晰周期，至少 3 次音高周期相对变化在 1.2% 到 14% 之间。稳定乐音更难触发，但颤音、复杂音乐和播放的人声仍可能被误判，短促或音调稳定的语音可能漏检。计时以算法返回值为准。空闲时仍采集音频，等待下一帧期间采用低功耗睡眠。

## 调试与校准
Keil 调试使用 Objects/BeanU585.axf，命令行调试使用 build/bean.axf。观察 frames 每秒约增加 50，fault 正常为 0。1 表示分配失败，积压由 dropped_frames 记录，3 表示 ADF1 数据或整形滤波器溢出，4 表示 DMA 事件顺序异常，5 表示启动时未检测到 ADF 内部采样时钟，其他值见 src/main.c。长时间断点会干扰 DMA，调试后应复位。level_db 是 20 ms 去直流 RMS 按典型灵敏度换算的未加权声压级估算，非 dBA。vad_result 为 -1（未运行或错误）、0（无语音）或 1（有语音）。status 包含计时器和活动状态。

IM69D128S 的标称灵敏度为 -37 dBFS（94 dB SPL）。按 Sinc5、SCALE=1 和整形滤波器的标称增益，normalize_adf_frame 将样本乘以 101/16，沿用原检测和录音的 -26 dBFS 参考。adf_saturations 记录启动完成后观察到的 ADF 饱和事件，pcm_clip_frames 记录补偿后发生削顶的帧数。两者在正常讲话时应保持为零。

使用稳定 1 kHz 参考声源，同位置比对参考声级和 level_db，把差值加到 src/detector.h 的 CAL_OFFSET_DB 后重新编译并烧录。例：参考 65 dB，当前 62 dB，原偏移 0 则改为 3.0f。麦克风灵敏度公差、外壳和背景噪声会影响读数。不要用带自动增益的录音判断绝对声级。

## 来源
- [ST 数据手册](https://www.st.com/resource/en/datasheet/stm32u585ri.pdf)
- [Infineon IM69D128S](https://www.infineon.com/assets/row/public/documents/30/49/infineon-im69d128s-datasheet-en.pdf) 和 [ST MDF/ADF 驱动](https://github.com/STMicroelectronics/stm32u5xx-hal-driver/blob/main/Src/stm32u5xx_hal_mdf.c)
- [ST CMSIS Device U5](https://github.com/STMicroelectronics/cmsis-device-u5)，见 vendor/LICENSE-ST.md
- [libfvad](https://github.com/dpirch/libfvad)，见 vendor/libfvad/LICENSE、PATENTS 和 AUTHORS。对 src/vad/vad_core.c 的 48 kHz 循环做了局部修正，每次读取下一个 10 ms 子帧。

- [ARM CMSIS 5.9.0](https://github.com/ARM-software/CMSIS_5/tree/5.9.0)，所需核心头文件和许可位于 vendor/CMSIS。

