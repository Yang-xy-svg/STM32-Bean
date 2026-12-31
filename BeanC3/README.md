# BeanC3 · Recorder R5.3

手机 ⇄ BLE ⇄ ESP32-C3FH4X ⇄ SPI ⇄ STM32U585RIT6 ⇄ IM69D128S、eMMC

[引脚表与首板烧录](../Recorder-R53.md) · [A4 V1.5 联调说明](../A4-INTEGRATION.md)

- 目标为 4 MB Flash。Bean-A4-0.5.3 默认构建生成 `build/BeanC3.bin`，仅含应用。新板所需的 bootloader、分区表和应用地址以本次 `build/flash_args` 为准。旧发布包不含本次改动。
- 配合新版 BeanU585 和自有 AudioAPP 支持 [F7 声控设置](../A4-INTEGRATION.md)。原 0.5.2 固件不支持该扩展。
- [0.5.2 烧录与甲方 App 联调](R53-0.5.2.md) 默认仅提供 NUS 业务通道。配对保护版在 build，免配对测试版在 build-ble-test。甲方接口由 BeanC3 处理，R5.3 主控继续使用 v0.5。
- U3 为 SPI2 从机。GPIO4、5、6、7 依次为 CSn、MISO、SCK、MOSI。GPIO10 在 DMA 就绪后拉高，传输结束拉低。GPIO20、21 用于 UART0 烧录和日志。
- 配对保护版编入 Wi-Fi 支持，开机不开热点。授权后通过 E0 发起一次本地同步，详见 [协议及复测](../A4-INTEGRATION.md) 和 [Android 模块](android/BeanWifiSync.java)。需兼容旧 AudioAPP 时另开 BEAN_LEGACY_FFF0。A4 使用 [共享 WAV 格式定义](../Common/bean_wav.h) 检查本机文件的头和传输范围内的 IMA 块索引、保留字。损坏的块头会中止传输，不能据此判断所有音频字节都正确。下载过程中 C3 保持唤醒，SPI 空闲时解除电源管理锁。实板的省电效果需重测。
- 录音核心位于 [BeanU585](../BeanU585/README.md)。使用 USB 转串口时只接信号和共地，勿并联供电。

## 构建和验证

在 BeanC3 打开 ESP-IDF 5.5.4 PowerShell。目标芯片在 CMakeLists.txt 中指定。下例中的 COM7 要替换为 C3 的实际串口。烧录会覆盖对应分区。

~~~powershell
idf.py build
idf.py -p COM7 flash monitor
~~~

普通 PowerShell 可使用安装时生成的环境脚本。先确认 IDF_PATH 指向含 tools/idf.py 的实际目录，本机验证路径为 C:\esp\v5.5.4\esp-idf。

~~~powershell
. C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1
# 若环境脚本生成的 idf.py 函数重复拼接了版本目录，显式指定正确路径
$env:IDF_PATH = 'C:\esp\v5.5.4\esp-idf'
& 'C:\Espressif\tools\python\v5.5.4\venv\Scripts\python.exe' "$env:IDF_PATH\tools\idf.py" build
~~~

以下命令在 BeanC3 根目录执行。C3 的固件构建只需要 BeanC3 与 Common。跨芯片测试还会从 BeanU585/src 编译录音模块。

~~~powershell
.\tests\run.ps1
.\tests\run.ps1 -App
~~~

普通测试依赖 GCC，在内存盘上验证文件操作，并模拟 IDF 对队列、CS、超时和 DMA 的处理。加 -App 时还使用 JDK 22、本机 Gradle 缓存中的 Kotlin 标准库和 AudioAPP 已构建的 debug 类。测试将模拟音频送入录音模块，让 APP 的 BleFileProtocol 生成请求并校验回应，覆盖序号回绕、部分块续传、WAV 长度和样本内容。该测试没有经过实体蓝牙和串口。

## 首次配对与低功耗

1. U1 使用 v0.5，U3 使用 0.5.2。配对保护版首次 BLE 配对看 D2 绿灯，保留认证、加密与绑定。绿灯先灭约 0.5 秒，然后顺序显示六组数字。每组短闪次数表示 1～9，长亮约 0.7 秒表示 0。组间停约 0.64 秒，六位后再多停约 1.6 秒。前导零也要输入。
2. 一轮后在剩余时间内重复，最长约 28 秒。配对完成、断开或超时会清除显示，SPI 失败则中止该次配对。验证码不再输出到串口。绿灯被占用时 PA9 红灯仍表示录音状态。
3. ESP-IDF 5.5.4 用 Y2 32.768 kHz 驱动 RTC 慢时钟与 BLE 休眠时钟。首板观察 `Y2 32768 Hz selected` 日志。若出现 `Y2 unavailable`，检查起振与焊接。外晶振失效时保留 BLE 主晶振回退，待机电流可能升高。参见 [ESP-IDF 时钟配置](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32c3/api-reference/kconfig-reference.html)。
4. 原型机将 Wi-Fi 发射功率上限设为 14 dBm，启动时按 [ESP-IDF 的 0.25 dBm 单位](https://docs.espressif.com/projects/esp-idf/en/v5.5.4/esp32c3/api-reference/network/esp_wifi.html)写入 56。仍需实测峰值、壳内距离和传输重试率。仓端 300 mA 保护门槛未变。FFF1 长读的 `wifi_state` 由 C3 实际热点启动、停止结果生成。空闲热点在供电不允许传输时也会关闭。

## 通信接口

默认名称后四位取自出厂蓝牙地址，F6 改名后优先使用 NVS 名称。实际广播使用各配置独立的静态随机地址。甲方客户端先订阅 6E400003 再写 6E400002。配对保护版要求认证和加密。免配对版允许附近连接者读写录音，仅供联调。

下表仅适用于打开 BEAN_LEGACY_FFF0 的配对保护版。原 App 请求 MTU 517，通知空间不足时可长读 JSON。

| 特征 | 操作 | 格式 |
|---|---|---|
| FFF1 | 读、通知 | 状态 JSON，订阅后空闲时约每 1.5 秒更新，录音中约每 500 ms 更新，命令成功后提前更新 |
| FFF2 | 读 | 兼容旧接口，仍返回空地址。E0 热点参数经认证的 FFF1 下发 |
| FFF3 | 有响应写、无响应写 | 传统模式支持 REC_ON、REC_OFF、VAD_DB:75、TIME:1800000000 等 ASCII 命令，A4 模式见联调说明 |
| FFF4 | 写 | 兼容十位 Unix 秒数字符串，APP 实际用 FFF3 |
| FFF5 | 先写后读 | AudioAPP 的按文件名协议，支持列表、按偏移读取及 CRC32 |

先订阅 FFF1 再发送有效的 A4 请求，本连接的通知将切换到二进制。A4 模式下停止旧客户端控制和 FFF5 写入。活动时约 250 ms 轮询一次，空闲 6 秒后约 700 ms 轮询一次。传输期间按 1 ms 目标间隔调度，受 BLE 队列及手机连接参数限制。

主机 SPI1 采用模式 1，正常目标 4.608 MHz，检测到主机链路错误后本次启动降至 2.304 MHz。超时后先撤销 RDY、等待迟到的完成事件，确认 CS 已释放才允许重置队列。如果 CS 持续低，保留 DMA 描述符和唤醒锁，后续请求先尝试回收。该恢复路径使用 ESP-IDF 5.5.4 的私有 `spi_slave_queue_reset`，升级 SDK 需复核驱动语义。

芯片间采用自定义二进制帧，整数均为小端。格式为 B5 62、操作码 1 字节、序号 1 字节、载荷长度 2 字节、载荷、CRC32 4 字节。CRC32 使用与 Java CRC32 相同的算法，覆盖操作码至载荷末尾。回复操作码置位 0x80，原样返回序号。C3 每次只发一个请求，每个 512 字节传输等待最多约 400 ms，不自动重发控制命令。收到超时应先查看最新状态，主控可能已执行命令。

| 操作码 | 请求 | 回复 |
|---|---|---|
| 1 | 空 | FFF1 的 UTF-8 JSON |
| 2 | ASCII 命令 | 单字节，0 成功，1 拒绝 |
| 3 | FFF5 请求，最多 87 字节 | FFF5 回应，最多 495 字节 |
| 4 | A4 内部控制、状态及按键轮询 | 状态及响应载荷 |
| 5 | 私有配对显示，4 字节小端随机数或空载荷清除 | 单字节，0 成功，1 拒绝。无对应公开 GATT 写命令 |

FFF5 请求载荷依次为操作 1 字节（1 枚举、2 读块）、手机序号 2 字节、偏移 4 字节和 ASCII 文件名。枚举时文件名为上一项，首次为空。成功回复含状态 1 字节、手机序号 2 字节、偏移 4 字节、文件总长度 4 字节、数据 CRC32 4 字节及最多 480 字节数据。状态 0 成功，1 列表结束。错误仅含状态和序号，2 表示录音忙，5 表示文件、存储、偏移或测量条件不满足，6 表示低电限制。
