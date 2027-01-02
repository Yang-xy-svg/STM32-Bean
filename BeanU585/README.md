# BeanU585 · Recorder R5.3

当前目标为 STM32U585RIT6，LQFP64。请先看 [引脚、烧录、首板验证](../Recorder-R53.md) 和 [A4 协议说明](../A4-INTEGRATION.md)。当前代码在主控正式版 stm32-v0.5.2 上增加了充电呼吸灯和外电声控限制，依赖同级 Common。存储使用板载 eMMC，与 C3 通过 SPI1 通信。

- src/main.c、src/r53.h 负责启动保持、按键、LED、充电输入和电池采样。src/r53_mdf.h 将 PB1/PB2 留在模拟高阻态。监听和录音都从 ADF1 的同一个 DMA 队列取样，MDF1 和 GPDMA1 通道 1 保持关闭。
- src/emmc.c 实现 SDMMC1 与 FatFs 磁盘接口。支持已有 FAT32 或 exFAT，全空新器件可按下文执行一次本地初始化。sd_mounted、sd_error 继续用于兼容调试。暂停时 recording 仍为 1，文件还开着。
- src/spi_link.c 使用 PA4 至 PA7 和 PC5 就绪线与 C3 交换数据。PA2、PA3 仅引出到测试点。
- 录音文件约 29 MB/小时。手动或已确认的录音通常每 128 个完整 IMA 块更新一次文件头并同步，约 4.04 秒。有采样时，暂停将不足 505 点的尾块复制并补齐写入，`fact` 只计真实采样，文件同步成功后才确认暂停。编码器保留现场，续录覆盖临时尾块，直接从暂停状态保存则复用已同步内容。正常保存完成后，才把 .tmp 改名为 .wav。
- [power.c](src/power.c) 负责外电去抖、电压策略、充电状态估计和看门狗复位计数。SPI 只服务于音频队列空闲的间隙。跨芯片协议与未实现项见 [A4 说明](../A4-INTEGRATION.md)。

## R5.3 远处人声增强试用版 V2（本地更新）

[decimate.h](src/decimate.h) 在录音抽取滤波时保留归一化后的 24 位输入，使用 64 位累加，在增强后才量化到 16 位送入 IMA 编码器。这样可以减少微弱声音在放大前的舍入损失。

[dialogue.h](src/dialogue.h) 只处理即将写入的 16 kHz 音频。每 20 ms 取 320 点，先用 210 Hz 高通削弱低频轰声，再在 2.2 kHz 附近提升约 8 dB。V2 提高回放电平，按帧均方根和峰值调整增益，轻声多放大，强声少放大，突发声用软限幅保护。安静时逐渐回落，未使用硬静音。新录音重置滤波器和增益，转手动、暂停续录及整点分段延续处理状态。声控、按键和 App 启动的录音共用此处理。

原始 48 kHz 分贝和人声检测路径不变。声控默认 75 dB，轻声未触发录音时不会补录。WAV 仍为 16 kHz 单声道 IMA ADPCM。增强后的回放音量不能用于测量现场分贝。算法按声音强弱调整，不能分离两人同时说话的声音，也可能放大底噪、摩擦声和混响。

回放先调低手机音量。上板验收建议用手动录音，保持佩戴位置不变，两人轮流以正常音量说话，并留出几秒安静段。核对轻声是否更容易听懂、近声是否失真、停顿时底噪是否明显起伏。用 Keil 检查 dropped_frames 是否增长，另测录音电流。已通过电脑回归测试，尚待实板验证。

## 接入外电时的录音和指示灯（本地更新）

- PC1 检测到外电持续约 100 ms 后（`bean_power.docked == 1`），继续采集音频和更新分贝值，停用声控和人声检测（`status.active == 0`，`vad_result == -1`）。充满后只要仍有外电，就保持该状态。拔电稳定约 100 ms 后恢复声控。若拔电时声音一直高于阈值，需要先回落到阈值或以下，再次超过阈值才会自动开录。
- 确认接入外电时，已确认人声的声控录音停止并保存，仍在等待人声的临时片段提前丢弃。如果正在短按接管，先等待按键消抖。已接管的录音、手动录音及 App 录音不因插拔外电中断，仍可通过按键或 App 开录，原有供电保护继续生效。
- 充电时手动或 App 录音可同时看到绿灯呼吸和红灯常亮。暂停时红灯也会熄灭，断电前请先停止并保存录音。

STM32 运行时，充电状态经过去抖确认（`bean_power.charge == 1`）后，D2 绿灯用 [PA8 AF1 / TIM1_CH1](https://www.st.com/resource/en/datasheet/stm32u585ri.pdf#page=136) 输出 PWM。每 20 ms 调一次亮度，渐亮、渐暗各约 1.28 秒。仅接入外电而未充电时不呼吸。拔电、充电结束或充电故障时关闭呼吸和 TIM1 时钟。主控断电时无法驱动绿灯。

正常运行时 D2 绿灯常亮，包括监听、录音和暂停。确认充电后改为呼吸，充电结束或拔电后恢复常亮。蓝牙配对时优先显示验证码，配对结束后恢复当前供电状态对应的灯效。D3 红灯只指示实际录音。Keil Watch 中 `power_led_enabled` 默认是 1，测电流时可改为 0 暂时关闭常亮指示，充电呼吸和配对提示仍有效。

## 已发布的 stm32-v0.5.2（不含以上本地更新）

Keil 编译通过，电脑端 34 组主控测试通过。新版尚未烧录到正式板。上一版的烧录与 eMMC 初始化结果单独列在下方。

stm32-v0.5.2 发布包中 Keil HEX 的 SHA-256 为 `F1FF0B39C7838FA41B9571FB883B7ED3CC470CEAB03975FE3A79BB04504C12DE`。

## 声控录音的人声检测窗口

在自有 AudioAPP 首页的“声控录音”中调节，点击“应用到录音豆”。分贝阈值可选 30～100 dB，人声检测窗口可选 1～30 秒。两项都以整数为单位。录音或暂停时只读。收到成功确认后，蓝牙断开、关机再开或断电重启都会保留设置。需要配套 C3 的 [F7 指令](../A4-INTEGRATION.md)。已能调节两项参数的 C3 和 App 无需更新。旧固件未保存的设置无法迁移，升级后请重新应用一次。

主控交替写入板载 eMMC 的 `/BEAN/VAD0.BIN` 和 `/BEAN/VAD1.BIN`，每份 16 字节，含版本、序号、阈值、窗口和 CRC32。保存时先同步未提交记录，再写入最终校验值并关闭文件，成功后才更新内存并应答。重复应用同值不写盘。若未挂载、供电不允许写入或保存失败，设备不会确认修改。挂载时读取最新有效记录，一份损坏时使用另一份，两份都无效或不存在时使用 75 dB 和 5 秒。无需格式化，格式化会清除设置和录音。

1. 持续检查声级，每 20 ms 一帧。电池供电时首次超过当前阈值启动 VAD，并把触发帧写入 eMMC 的临时文件。红灯亮，文件尚未出现在录音列表中。
2. 窗口内有任意一帧 `vad_result == 1` 就保留开头，继续录音。最后一帧也计入，默认共 250 帧。若一直未确认人声，则在窗口结束时关闭并删除本次临时文件，红灯熄灭，不发布 WAV 或保存事件。Keil Watch 的 `voice_discarded` 每次成功丢弃加一，重启归零。
3. 确认后，连续 5 秒未确认人声或连续低于阈值超过 5 秒，任一条件满足即保存整段。结尾的安静时间保留。超时后若还在阈值以上，要先回落到阈值或以下再上穿。连续一小时分段不重新判断开头。
4. 仅筛选自动录音。手动开录、按键接管、App 接管或明确保存按原控制执行。若首次短按跨过窗口截止时间，等按键消抖完成再决定，短按有效就保留原文件转手动。

声控临时文件使用 `BVA1` 标记。在等待确认期间延后第一次周期同步，超过该同步点后收到确认或接管即补做同步。断电可能丢失还未同步的音频。重挂时，只有本机命名、无同名 WAV、长度符合整块布局且完整匹配待确认头的临时文件才按未确认片段清理。

## 当前按键与指示灯更新

以下改动基于 stm32-v0.5.1，仅需更新 STM32。已通过 Keil 编译和电脑端模拟测试，尚未烧录到正式板。已初始化的 eMMC 无需重新建卷。

- 开机后 D2 绿灯常亮，充电时呼吸。开机键先松开，之后才响应录音按键。蓝牙配对码优先显示。
- 空闲短按 SW1 开始手动录音。声控录音中短按一次，红灯保持亮，沿用原 WAV 文件转为手动录音。此后静音不会自动停止。短按需稳定按下至少 60 ms 且不足 2 秒，松开后确认。
- 手动录音时短按停止保存，红灯熄灭，恢复声控。若停录时仍高于阈值，等待回落至阈值或以下，下次超过阈值再启动。默认阈值 75 dB。
- 正常关机时按住至少 5 秒再松开。保存成功后红灯熄灭，绿灯短闪两次后断开电源保持。保存失败时保留供电。低电或故障保护关机跳过闪灯。
- A4 的 2 至不足 5 秒长按及可选粘贴手势保持原约定。

## 上一版实板记录 · stm32-v0.5.1

适用于录音豆 R5.3，使用 STM32U585RIT6 和板载 eMMC。仅用电池时，电压高于 3.7 V 即可通过 SWD 手动发起首次初始化。固件会先检查全盘，确认空白才创建 FAT32。

- **实板已验证**　Keil 编译无错误、无警告，DAP-Link 烧录和校验通过。音频采样约 50 帧/秒，eMMC 的 7,659,520 个扇区检查完成，FAT32 挂载成功。
- **已知问题**　调试时出现过 SWD 断连、写入中断和复位，原因尚未确认。重新固定夹具并降至 200 kHz 后烧录成功。首次全盘检查约需 41 分钟，期间需保持供电。
- **待验证**　正式板录音文件的保存与回放、ESP32-C3 与手机 App 的连接和文件传输。

电脑端 30 组测试通过。实板建卷完成时读取到 `storage_result=2`、`sd_mounted=1`、`sd_error=0`。已挂载的设备无需再次初始化。

实测 HEX 的 SHA-256 为 `ED96BE0E7B9904378704F16B1A2825BD46CCD7CC8B3551D444A0A5E219FFD25E`。

## 首次初始化与故障恢复

**正常上电不会格式化 eMMC。** 若该器件可能有数据，先做只读备份并排查硬件。`sd_error=13` 仅说明 FatFs 没有识别出文件系统，不能单独证明新盘空白。手机命令无法触发建卷。

1. 只对已确认全新的 eMMC 使用维护入口。确认 `emmc_stage=6`、`emmc_sectors` 符合料号、`sd_mounted=0`、`sd_error=13`。停止录音，确认无低电锁定、采样或充电故障。仅用电池时，`bean_power.external` 和 `bean_power.docked` 均为 0，且 `bean_power.latest_mv` 必须高于 3700 mV。接入外电时两者均为 1，沿用高于 3550 mV 的门槛。全程保持所选供电方式，建议使用电量充足的电池。
2. 通过本地 SWD 在 Watch 将 `storage_request` 一次写成 `0x4245414E`。主循环在空闲时逐扇区检查完整用户区。`storage_sector / storage_sectors` 是进度，两个量只读观察。全盘必须统一为 00 或统一为 FF。全盘扫描会耗时，具体以实板为准。
3. 扫描时可把 `storage_request` 清零取消。末扇区读完后再次核对维护请求、供电条件和 PC1 实时电平，外电模式还检查 PB12。扫描期间检测到供电来源改变、采样无效、低电、读失败、发现其他字节或已挂载都会拒绝建卷。通过后直接进入 FatFs 建卷，期间必须保持供电。4 GB 目标采用单卷、两份 FAT、32 KiB 簇。
4. `storage_result` 为 1 表示扫描，2 表示成功挂载，3 为取消或条件不满足，4 为非空，5 为磁盘或重挂错误，6 为建卷失败。最终确认 `sd_mounted=1`。中途掉电后若留下非空残卷，保留现场检查，固件不会强制重建。

运行时，临时介质错误先等约 2 秒再重挂，重试间隔按 4、8、16 秒递增，最高约 32 秒。计时以 DMA 生产帧数为准。新录音失败时不会覆盖旧文件，也不会假装录音仍在继续。恢复后需用户重新开录或出现新一轮声控触发。写满时仍允许列目录、读取和删除已保存的录音。

挂载时只处理 `0:/BEAN/` 下与本机命名一致的可写 .tmp 文件。检查 RIFF 头、编码参数、长度及首尾完整块的索引和保留字。裁去不足一个块的尾部，修正长度与有效采样数，再同步改名。损坏、无完整块、目标已存在时保留原件。中间块未做逐块校验，文件系统损坏、未同步数据和 eMMC 内部缓存无法靠这一流程恢复。`storage_recovered` 为本次启动累计恢复数，`storage_skipped` 为最近一次扫描跳过的候选数，`storage_last_error` 保留最近的存储错误。

## 电量、供电与复位策略

- 复位时先拉高 PA1。时钟稳定后先开 PC2，约 100 ms 内读取 6 次 PC1、PB12、PB13。PC1 连续 5 个 20 ms 观察点确认外电变化，仅能识别外电。首次电压有效、最新读数高于 3400 mV 且输入稳定无故障才尝试挂载，避免在未知供电下建目录或修复文件。启动 C3 还需要满足传输条件。
- PC0 约每秒测一次。ADC1 分别读取内部参考与 1∶1 分压，切换通道后丢弃首值，对后续 7 次去掉最大、最小再取均值。按 [ST 出厂 VREFINT 校准值](https://github.com/STMicroelectronics/stm32u5xx-hal-driver/blob/main/Inc/stm32u5xx_ll_adc.h#L2588) 换算参考电压。`vdda_mv`、`battery_mv` 为本次结果，`bean_power.mv` 是平滑值，百分比仍为粗估。首板在多个电压点与万用表比对，复查 3400、3550、4150 mV 附近。若有系统偏差，可按两点拟合调整 `R53_BAT_GAIN_PPM` 和 `R53_BAT_OFFSET_MV`。目前增益 1000000、偏移 0，未做实板标定。
- 最新电压 ≤3550 mV 即暂停取块和启动无线，连续 3 次 ≤3550 mV 锁定低电。最新值 ≤3400 mV 或单次采样无效立即拒绝新录音、续录、删除和挂载。若连续 3 次均为欠压或采样无效，或充电故障持续约 100 ms，则关闭 C3 并尝试一次收尾，暂停的录音同样处理。欠压和无效交替也计数。ADC 故障需连续 3 次有效且高于 3400 mV 才解除，低电和临界状态需连续 3 次 ≥3650 mV 解除。外电不绕过电池检查。低电临界时只有检测到充电才等待恢复。单纯 ADC 失效且外电稳定无故障时保留 SWD 和重新测量，否则按键松开后释放 PA1。
- PB12、PB13 对应 STAT1、STAT2。按 [TI BQ25185 表 6-2](https://www.ti.com/lit/ds/symlink/bq25185.pdf#page=19)，STAT1 高且 STAT2 低稳定约 0.5 秒后报告充电。STAT1 低表明故障。双高可对应终止、休眠或禁充，A4 的 `01` 此时返回充电状态 00。只有先持续充电约 5 秒，再稳定双高，且原始与平滑值连续 15 次 ≥4150 mV 时，JSON 的 `full_hint` 才为 1。它仅是推测。实际充电终止由充电芯片控制，保护和温度策略须在首板复核。
- IWDG 标称约 16 秒。主循环消费音频帧后才喂狗，等待外设或重复中断不能单独续期。`u585.sct` 从 SRAM1 末端预留 64 字节 UNINIT 区。`previous_fault`、`watchdog_boots` 和 `bean_health.reset_flags` 可用于判断复位原因。连续约 30 秒稳定工作后清零保留计数。连续 3 次看门狗复位后停止启动存储与无线，尝试释放保持，避免反复启动。掉电、欠压复位或 SRAM 未保留会使历史失效。

## 低功耗监听

- 时钟参数在 src/clock_plan.h。内部 HSI16 经 PLL1 得到约 147.456 MHz 的 VCO，分频得到约 36.864 MHz 的系统时钟和 24.576 MHz 的 ADF1 内核时钟。使用电压范围 3 和指令缓存，切换到 PLL 后关闭启动使用的 MSIS。Flash 预取保持关闭。
- 等待事件时将 AHB 及 APB 时钟降到约 9.216 MHz，执行 WFI，唤醒后恢复再处理中断。睡眠期间允许 Flash 掉电并关掉 SRAM2/3/4 的睡眠时钟。音频双缓冲、队列和 DMA 描述符均在 SRAM1。若更改链接布局，需复核 DMA 使用的存储区。
- 麦克风、ADF1 和 GPDMA 持续工作。当前使用 IM69D128S 正常模式，未启用硬件声音唤醒或 Stop 2。安静时只用一次遍历求去直流能量，靠近阈值和触发帧使用原算法复核。WebRTC 判为无语音时仍更新音频历史，跳过音高相关计算。
- 复测时断开调试器，保持原供电点和灯状态一致。对比安静监听、声控触发、APP 连接、录音和下载。调试时观察 frames 每秒约加 50、fault 为 0。稳压器和麦克风仍有耗电，实际降幅以板上测量为准。

时钟范围参照 [STM32U585 数据手册](https://www.st.com/resource/en/datasheet/stm32u585ri.pdf#page=226) 和 [ST 电压范围定义](https://github.com/STMicroelectronics/stm32u5xx-hal-driver/blob/main/Inc/stm32u5xx_hal_pwr_ex.h)，睡眠时的 Flash 配置参照 [ES0499](https://www.st.com/content/st_com/en/technical-documents/es0499-stm32u575xx-and-stm32u585xx-device-errata-stmicroelectronics_asset/chunk-001-topic-es-description.html)。

## Keil µVision 5

直接双击 BeanU585.uvprojx，保留同目录的 BeanU585.uvoptx。使用 Arm Compiler 6.21，Keil 器件名 STM32U585RITx 对应 RIT6。项目自带所需 CMSIS 5.9.0 核心头文件及设备头文件。向量表和复位入口在 src/main.c 中，不要再添加启动文件。

1. 按 F7 编译。Keil 将 HEX、AXF 放在 Objects 目录，将 map 文件放在 Listings 目录。未保存设置时使用 src/recorder.c 的 DEFAULT_DB、DEFAULT_WINDOW。开机后在 Watch 查看 threshold_db 和 voice_window_seconds。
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
上电后丢弃约 120 ms 麦克风启动瞬态。ADF1 经 Sinc5 16 倍抽取、整形滤波 4 倍抽取和约 30 Hz 高通后输出 48 kHz 单声道 PCM。GPDMA1 通道 0 循环双缓冲，每 20 ms 处理一次。PA9 红灯表示正在录音，灯灭时结合 sd_error 判断保存是否成功。

- VAD 保留 48 kHz 输入。录音经 [103 抽头 FIR](src/decimate.h) 后三倍抽取，每帧 320 点。量化系数的 0～6.5 kHz 通带波动小于 0.06 dB，8～24 kHz 阻带衰减超过 60 dB，群延迟约 1.06 ms。跨帧、暂停续录和整点分段保持历史，新录音重置。首板核对 `dropped_frames`、`queue_peak` 和 `pcm_clip_frames`，实测滤波计算时间及录音电流。

- 仅在未接外电时，自动录音由 status.active 的上升沿触发。声控片段经开头的人声筛选后才保留，丢弃不会清除历史录音。无需手机或 C3 在线。
- 手动开始的录音不受声音超时影响。自动录音时收到 REC_ON 会在同一文件上转为手动录音。按键或 Watch 的 record_toggle 停录会清除旧检测窗口。App 的 REC_OFF 保留原行为，等当前检测结束后再响应下一次触发。两种方式都按有效采样分段。满 57,600,000 点后，在下一帧开始前保存旧文件并开新文件，暂停不计时。若分段保存或下一段建档失败，停止本次录音并保留错误。

- 空闲时只判断声级。未接外电时首次大于当前阈值立即进入检测，触发帧也送入 VAD。
- 人声首次确认前按设置的窗口计时，每秒 50 帧。确认后每次 VAD 返回 1 都重新开始无语音计时。连续 250 帧无语音停止 VAD。
- 另一计时器只看声级。人声已确认后，连续 251 帧低于当前阈值（5.02 秒）停止 VAD。恰好等于阈值不触发且打断低声级计时。
- 无语音超时时若仍高于阈值，等待回落到阈值或以下再重新上穿。这样持续的高噪声不会反复触发检测。
- VAD 使用 Mode 2，语音增益为 4 倍。vad_raw 表示 WebRTC 的原始结果。vad_result 是额外检查音高变化后的结果，只有它为 1 才重置无人声计时。确认需要至少 160 ms，最近 320 ms 中至少 6 帧有清晰周期，至少 3 次音高周期相对变化在 1.2% 到 14% 之间。稳定乐音更难触发，但颤音、复杂音乐和播放的人声仍可能被误判，短促或音调稳定的语音可能漏检。计时以算法返回值为准。空闲时仍采集音频，等待下一帧期间采用低功耗睡眠。

## 调试与校准
Keil 调试使用 Objects/BeanU585.axf，命令行调试使用 build/bean.axf。观察 frames 每秒约增加 50，fault 正常为 0。1 表示分配失败，积压由 dropped_frames 记录，3 表示 ADF1 数据或整形滤波器溢出，4 表示 DMA 事件顺序异常，5 表示启动时未检测到 ADF 内部采样时钟，6 表示连续看门狗复位达到上限，其他值见 src/main.c。长时间断点会干扰 DMA，调试后应复位。level_db 是 20 ms 去直流 RMS 按典型灵敏度换算的未加权声压级估算，非 dBA。vad_result 为 -1（未运行或错误）、0（无语音）或 1（有语音）。status 包含计时器和活动状态。

IM69D128S 的标称灵敏度为 -37 dBFS（94 dB SPL）。按 Sinc5、SCALE=1 和整形滤波器的标称增益，normalize_adf_frame 将样本乘以 101/16，沿用原检测和录音的 -26 dBFS 参考。adf_saturations 记录启动完成后观察到的 ADF 饱和事件，pcm_clip_frames 记录补偿后发生削顶的帧数。两者在正常讲话时应保持为零。

使用稳定 1 kHz 参考声源，同位置比对参考声级和 level_db，把差值加到 src/detector.h 的 CAL_OFFSET_DB 后重新编译并烧录。例：参考 65 dB，当前 62 dB，原偏移 0 则改为 3.0f。麦克风灵敏度公差、外壳和背景噪声会影响读数。不要用带自动增益的录音判断绝对声级。

## 来源
- [ST 数据手册](https://www.st.com/resource/en/datasheet/stm32u585ri.pdf)
- [Infineon IM69D128S](https://www.infineon.com/assets/row/public/documents/30/49/infineon-im69d128s-datasheet-en.pdf) 和 [ST MDF/ADF 驱动](https://github.com/STMicroelectronics/stm32u5xx-hal-driver/blob/main/Src/stm32u5xx_hal_mdf.c)
- [ST CMSIS Device U5](https://github.com/STMicroelectronics/cmsis-device-u5)，见 vendor/LICENSE-ST.md
- [libfvad](https://github.com/dpirch/libfvad)，见 vendor/libfvad/LICENSE、PATENTS 和 AUTHORS。对 src/vad/vad_core.c 的 48 kHz 循环做了局部修正，每次读取下一个 10 ms 子帧。

- [ARM CMSIS 5.9.0](https://github.com/ARM-software/CMSIS_5/tree/5.9.0)，所需核心头文件和许可位于 vendor/CMSIS。

