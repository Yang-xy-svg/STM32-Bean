# 录音豆 Recorder R5.3 GRID16 固件与首板核对

依据 Recorder.zip 内 Recorder/Recorder.kicad_sch、MicPanel.kicad_sch、Recorder.kicad_pcb 和下单 BOM。使用根目录的量产候选设计，子目录 0 的历史图不参与引脚分配。Keil、ESP-IDF 已编译，模拟测试通过。首板尚未烧录或测量。

## 固件选择

1. 先烧 U1。用 DAP-Link 的 SWD 接 TP3、TP4、TP2，按需连接 TP5。板上 TP1 是 3V3_SYS，只给有电压检测输入的探针作 VTref。目标板自行供电，勿将调试器 3V3 输出并到已上电的系统。空白主控还无法拉高 PA1，首次烧录时需保持 SW1 按下以维持供电，运行新固件后再松开。用 Keil 打开 BeanU585/BeanU585.uvprojx，目标 STM32U585RITx，F7 编译、F8 下载，使用 SWD，禁用 SWO。下载文件 BeanU585-R53.hex 内含地址。
2. 确认 PC4 为高、C3 使能后再烧 U3。用 3.3 V 逻辑的 USB 转串口，TX 接 TP10、RX 接 TP11、GND 接 TP14，不接串口模块电源。TP9 拉低，TP8 短暂拉低再松开，进入下载模式后松开 TP9。GPIO8 保持板载上拉。烧完在 TP9 松开状态下复位 U3。TP12、TP13 是原生 USB D−、D+。
3. ESP32-C3FH4X 为 4 MB Flash，DIO、80 MHz。全新板可用 ESP-IDF 5.5.4 在 BeanC3 目录执行 idf.py -p COM7 flash，端口按实际替换。独立烧录工具请选择以下 **一种** 镜像。

| C3 镜像 | 起始地址 | 适用条件 |
|---|---|---|
| BeanC3-R53-full.bin | 0x0 | 新板，含 bootloader、分区表及应用。覆盖范围内的 NVS 和蓝牙绑定也会清除 |
| BeanC3-R53-app.bin | 0x10000 | 已烧同版分区表的板，仅更新应用，保留配对信息 |

原面包板固件与本版跨芯片通道不同，不要混烧。甲方 App 所用的 UUID、连接鉴权及音频格式仍需实测确认。单独运行 U1 可监听和录音，不要求 C3 先上线。

## 引脚表

| 功能 | U1 STM32U585RIT6 | 连接与方向 |
|---|---|---|
| 按键、保持 | PA0、PA1 | SW1 经 Q1 低有效。复位入口将 PA1 拉高 |
| 工作、录音 | PA8、PA9 | D2 绿、D3 红，高电平点亮。绿灯默认关闭，红灯录音时亮，暂停时灭 |
| 麦克风时钟 | PB3 AF3 → PB2 AF6 | ADF1_CCK0 负责输出，MDF1_CKI0 只作输入 |
| 麦克风数据 | PB4 AF3、PB1 AF6 | ADF1_SDI0 持续监听，MDF1_SDI0 录音时启用，启动过渡或采集异常时使用 ADF 数据 |
| eMMC 数据 | PC8、PC9、PC10、PC11 | SDMMC1 D0～D3，AF12 |
| eMMC 控制 | PC12、PD2、PC6 | CLK、CMD 用 AF12，RSTn 开漏释放，外部 R7 上拉 |
| 片选、时钟 | PA4、PA5 | 接 U3 GPIO4、GPIO6 |
| MISO、MOSI | PA6、PA7 | 接 U3 GPIO5、GPIO7 |
| C3 使能、就绪 | PC4、PC5 | PC4 高使能，PC5 读取 U3 GPIO10 高有效握手 |
| 电池采样 | PC0、PC2 | ADC1_IN1；PC2 使能分压后等待至少 40 ms 再采样，之后关闭 |
| 外部供电、充电状态 | PC1、PB12、PB13 | VBUS_N 低有效，STAT1、STAT2 为原始逻辑电平 |
| SWD | PA13、PA14、NRST | TP3、TP4、TP5，TP2 地 |
| 预留 UART | PA2、PA3 | TP6、TP7，与 U3 不直连，固件未启用 |

J3 与麦克风小板 J4 按 1 至 4 同号连接，依次为 3V3、CLK、GND、DATA。MIC1 的 LR 已在小板接地。

## 运行和检查

- 上电后先松开 SW1。短按松开切换手动录音。A4 正在轮询时，按满 2 秒且小于 5 秒再松开，空闲时发出 30 握手，录音中则保存。长按至少 5 秒后松开请求关机，先完成文件保存，再释放 SPI、关闭 C3 并拉低 PA1。保存失败时本次不切断保持。关机时长是本版选择。插电后传完进入 Stop 2 和离仓唤醒不在本次引脚适配中。
- Keil Watch 先看 frames 每秒增加约 50，fault 为 0，level_db 随声音变化。录音中看 mdf_frames、mdf_fallbacks、mdf_fault、dropped_frames。若前者不增长，核查 PB1/PB2 和 PB3 时钟。检查切换时音频的连续性。
- eMMC 初始化从 384 kHz 单线开始，读取 EXT_CSD 并切换四线 SDR 6.144 MHz。emmc_stage 为 6 表示扇区 0 读取成功，检查 emmc_sectors、emmc_cmd、emmc_response、emmc_flags。sd_mounted 为 1 才能录音。sd_error 为 13 表示未识别出文件系统，需要先准备 FAT32 或 exFAT。**固件不自动格式化**，eMMC 原始数据和分区需先备份。录音目录 /BEAN，文件名保留 -tf- 以兼容现有 App。录音格式仍为 16 kHz 单声道 IMA ADPCM WAV。
- 手机查询时检查 spi_requests 递增、spi_errors 为 0。SPI1 主机、C3 SPI2 从机，模式 1，2.304 MHz，512 字节全双工。每次先读请求再送回带序号和 CRC32 的回复。C3 日志走 UART0，115200。若等待请求超时，固件撤回 RDY 以避免旧命令被意外执行，排查 PC5 后复位两端。
- battery_mv 按 VDDA 3300 mV 和 1:1 分压估算，未校准。battery_adc_errors、vbus_present、charge_stat 可用于核对采样和充电输入。未推算电量百分比，未改硬件充电保护。power_led_enabled 设 1 可开启绿灯，led_enabled 设 0 可临时关闭红灯。
- 默认声控阈值 75 dB。只在允许录音的环境中进行实测。验收时对照录音时长、暂停与保存、按键关机、重新上电读取和手机文件下载，测试均需使用真实 PCB。

参考 [ST STM32U585 数据手册](https://www.st.com/resource/en/datasheet/stm32u585ri.pdf)、[ST MMC 驱动](https://github.com/STMicroelectronics/stm32u5xx-hal-driver/blob/main/Src/stm32u5xx_hal_mmc.c)、[Espressif 启动模式](https://docs.espressif.com/projects/esptool/en/latest/esp32c3/advanced-topics/boot-mode-selection.html)。
