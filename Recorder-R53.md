# 录音豆 Recorder R5.3 GRID16 固件与首板核对

依据 Recorder.zip 内 Recorder/Recorder.kicad_sch、MicPanel.kicad_sch、Recorder.kicad_pcb 和下单 BOM。使用根目录的量产候选设计，子目录 0 的历史图不参与引脚分配。Keil、ESP-IDF 已编译，模拟测试通过。stm32-v0.5.1 已通过实板烧录和 eMMC 初始化，stm32-v0.5.2 尚待实板验证。

## 固件选择

1. 先烧 U1。用 DAP-Link 的 SWD 接 TP3、TP4、TP2，按需连接 TP5。板上 TP1 是 3V3_SYS，只给有电压检测输入的探针作 VTref。目标板自行供电，勿将调试器 3V3 输出并到已上电的系统。空白主控还无法拉高 PA1，首次烧录时需保持 SW1 按下以维持供电，运行新固件后再松开。用 Keil 打开 BeanU585/BeanU585.uvprojx，目标 STM32U585RITx，F7 编译、F8 下载，使用 SWD，禁用 SWO。本版生成的 BeanU585/Objects/BeanU585.hex 内含地址。
2. 确认 PC4 为高、C3 使能后再烧 U3。用 3.3 V 逻辑的 USB 转串口，TX 接 TP10、RX 接 TP11、GND 接 TP14，不接串口模块电源。TP9 拉低，TP8 短暂拉低再松开，进入下载模式后松开 TP9。GPIO8 保持板载上拉。烧完在 TP9 松开状态下复位 U3。TP12、TP13 是原生 USB D−、D+。
3. ESP32-C3FH4X 为 4 MB Flash，DIO、80 MHz。全新板可用 ESP-IDF 5.5.4 在 BeanC3 目录执行 idf.py -p COM7 flash，端口按实际替换。独立烧录工具应以本次 `BeanC3/build/flash_args` 为准。当前默认构建的镜像如下。

| 相对 BeanC3/build 的路径 | 起始地址 | 用途 |
|---|---|---|
| bootloader/bootloader.bin | 0x0 | 引导程序 |
| partition_table/partition-table.bin | 0x8000 | 分区表 |
| BeanC3.bin | 0x10000 | 仅应用程序 |

新板需要完整的三项。已使用相同引导程序和分区表时可单独更新应用。避免把旧版整包和本版单独应用混用。

本地更新基于 stm32-v0.5.2，只需更新 U1。检测到稳定外电时保留按键和 App 录音，停用声控，拔电后恢复。绿灯仅在确认充电时呼吸。U3 沿用 Bean-A4-0.5 的通信协议。U1 可独立监听和录音。C3 只有在首批电压合格、输入状态稳定时才会启用。如果 PC4 没有拉高，先通过 SWD 查看 `battery_mv`、`vdda_mv`、`bean_power`，排除采样和供电故障。甲方 App 的 UUID、连接鉴权及音频格式仍需实测确认。

## 引脚表

| 功能 | U1 STM32U585RIT6 | 连接与方向 |
|---|---|---|
| 按键、保持 | PA0、PA1 | SW1 经 Q1 低有效。复位入口将 PA1 拉高 |
| 工作、录音 | PA8、PA9 | D2 绿、D3 红，高电平点亮。开机后绿灯常亮，确认充电时每 2.56 秒呼吸一次，配对时优先显示验证码，正常手动关机前短闪两次。红灯录音时亮，暂停时灭 |
| 麦克风时钟 | PB3 AF3、PB2 | PB3 输出 ADF1_CCK0，PB2 保持高阻 |
| 麦克风数据 | PB4 AF3、PB1 | ADF1_SDI0 持续采集，监听和录音共用。PB1 保持高阻 |
| eMMC 数据 | PC8、PC9、PC10、PC11 | SDMMC1 D0～D3，AF12 |
| eMMC 控制 | PC12、PD2、PC6 | CLK、CMD 用 AF12，RSTn 开漏释放，外部 R7 上拉 |
| 片选、时钟 | PA4、PA5 | 接 U3 GPIO4、GPIO6 |
| MISO、MOSI | PA6、PA7 | 接 U3 GPIO5、GPIO7 |
| C3 使能、就绪 | PC4、PC5 | PC4 高使能，PC5 读取 U3 GPIO10 高有效握手 |
| 电池采样 | PC0、PC2 | ADC1_IN1；PC2 使能分压后等待 5 个采集帧再采样，之后关闭 |
| 外部供电、充电状态 | PC1、PB12、PB13 | VBUS_N 低有效，STAT1、STAT2 为原始逻辑电平 |
| SWD | PA13、PA14、NRST | TP3、TP4、TP5，TP2 地 |
| 预留 UART | PA2、PA3 | TP6、TP7，与 U3 不直连，固件未启用 |

J3 与麦克风小板 J4 按 1 至 4 同号连接，依次为 3V3、CLK、GND、DATA。MIC1 的 LR 已在小板接地。

## 运行和检查

- 上电后先松开 SW1。空闲短按开始手动录音，声控录音时短按在原文件上转为手动，手动录音中再短按保存并恢复声控。停录后等声音回到阈值或以下再上穿触发。A4 正在轮询时，按满 2 秒且小于 5 秒再松开，空闲时发出 30 握手，录音中则保存。长按至少 5 秒后松开请求关机，先完成文件保存，再释放 SPI、关闭 C3 并拉低 PA1。手动关机若保存失败，本次不切断保持。低电临界关机优先避免继续放电，保存失败也会尝试释放保持。关机时长是本版选择。插电后传完进入 Stop 2 和离仓唤醒不在本次引脚适配中。
- Keil Watch 查看 frames 每秒增加约 50，fault 为 0，level_db 随声音变化。对比录音开始、暂停、恢复和跨段时的 dropped_frames、queue_peak、pcm_clip_frames。只有一条 ADF 采样流，原 MDF 切换计数已移除。
- eMMC 初始化从 384 kHz 单线开始，读取 EXT_CSD 并切换四线 SDR 6.144 MHz。emmc_stage 为 6 表示扇区 0 读取成功，检查 emmc_sectors、emmc_cmd、emmc_response、emmc_flags。sd_mounted 为 1 才能录音。sd_error 为 13 表示未识别出文件系统，可使用已有 FAT32 或 exFAT。**固件不自动格式化**。仅全空新片可按 [首次初始化与故障恢复](BeanU585/README.md#首次初始化与故障恢复) 启动本地维护流程。录音目录 /BEAN，文件名保留 -tf- 以兼容现有 App。录音格式仍为 16 kHz 单声道 IMA ADPCM WAV。
- 手机查询时检查 spi_requests 递增、spi_errors 为 0。SPI1 主机、C3 SPI2 从机，模式 1，目标 4.608 MHz，主机检测到错误后降至 2.304 MHz，512 字节全双工。每次先读请求再送回带序号和 CRC32 的回复。C3 日志走 UART0，115200。若超时，C3 撤回 RDY 并尝试安全回收事务。先查状态，不自动重发。持续失败时检查 PC5、CS 和 spi_slow。
- `vdda_mv` 采用 STM32 出厂内部参考校准值，`battery_mv` 按板上 1∶1 分压换算。结合 `battery_adc_errors`、`vbus_present`、`charge_stat` 观察，按[电量与保护说明](BeanU585/README.md#电量供电与复位策略)完成实板校准及故障注入。临界低电时如仍有正常充电则等待恢复，其余情况在松键后释放保持。
- [首次配对](BeanC3/README.md#首次配对与低功耗)看 PA8 绿灯，短闪一至九次表示对应数字，长亮一次表示 0，按六组输入。PA9 仍表示录音。检查 C3 日志中的 Y2 选用情况，分别测安静监听、BLE 已连接、录音及入仓同步的电流。
- 关机后重启检查 `time_state`。0 为未校时，1 为从 eMMC 恢复的估计值，2 为本次启动已校时。U1 的 VBAT 与系统一起断电，Y2 位于 C3。重新连接手机后发送 `13` 校准实际日期。
- 声控阈值和人声确认窗口默认 75 dB、5 秒。用自有 AudioAPP 应用新值后断电重启，在手机重连前核对 `threshold_db` 和 `voice_window_seconds`。在设定窗口内未确认人声则删除本次临时文件，确认人声或手动接管则保留开头。只在允许录音的环境中进行实测。验收时对照录音时长、暂停与保存、按键关机、重新上电读取和手机文件下载，测试均需使用真实 PCB。

参考 [ST STM32U585 数据手册](https://www.st.com/resource/en/datasheet/stm32u585ri.pdf)、[ST MMC 驱动](https://github.com/STMicroelectronics/stm32u5xx-hal-driver/blob/main/Src/stm32u5xx_hal_mmc.c)、[Espressif 启动模式](https://docs.espressif.com/projects/esptool/en/latest/esp32c3/advanced-topics/boot-mode-selection.html)。
