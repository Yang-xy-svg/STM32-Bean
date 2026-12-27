# BeanC3 · Recorder R5.3

手机 ⇄ BLE ⇄ ESP32-C3FH4X ⇄ SPI ⇄ STM32U585RIT6 ⇄ IM69D128S、eMMC

[引脚表与首板烧录](../Recorder-R53.md) · [A4 V1.5 联调说明](../A4-INTEGRATION.md)

- 本版使用 4 MB Flash。首次烧录用 firmware/BeanC3-R53-full.bin，地址 0x0。单应用更新用 firmware/BeanC3-R53-app.bin，地址 0x10000。目录中旧版低功耗及原版镜像只适用于旧硬件。
- U3 为 SPI2 从机。GPIO4、5、6、7 依次为 CSn、MISO、SCK、MOSI。GPIO10 在 DMA 就绪后拉高，传输结束拉低。GPIO20、21 用于 UART0 烧录和日志。
- 默认 A4 蓝牙版，WiFi 关闭。旧 AudioAPP 的文本命令和 FFF5 文件访问保留。下载过程中 C3 保持唤醒，SPI 空闲时解除电源管理锁。实板的省电效果需重测。
- 录音核心位于 [BeanU585](../BeanU585/README.md)。使用 USB 转串口时只接信号和共地，勿并联供电。

## 构建和验证

在 BeanC3 打开 ESP-IDF 5.5.4 PowerShell。目标芯片在 CMakeLists.txt 中指定。下例中的 COM7 要替换为 C3 的实际串口。烧录会覆盖对应分区。

~~~powershell
idf.py build
idf.py -p COM7 flash monitor
~~~

本机若用普通 PowerShell，先执行下行以加载已安装的 ESP-IDF 环境。

~~~powershell
. C:\Espressif\tools\Microsoft.v5.5.4.PowerShell_profile.ps1
~~~

以下命令在 BeanC3 根目录执行。C3 的固件构建只需要 BeanC3 与 Common。跨芯片测试还会从 BeanU585/src 编译录音模块。

~~~powershell
.\tests\run.ps1
.\tests\run.ps1 -App
~~~

普通测试依赖 GCC。加 -App 时还使用 JDK 22、本机 Gradle 缓存中的 Kotlin 标准库和 AudioAPP 已构建的 debug 类。测试将模拟音频送入录音模块，让 APP 的 BleFileProtocol 生成请求并校验回应，覆盖序号回绕、部分块续传、WAV 长度和样本内容。该测试没有经过实体蓝牙和串口。

## 通信接口

广播名称后四位取自蓝牙 MAC，服务为 FFF0，特征访问要求加密及配对认证。APP 请求 MTU 517。通知空间不足时不发送截断 JSON，手机可使用长读。断开后清除本连接的文件回应并重新广播。

| 特征 | 操作 | 格式 |
|---|---|---|
| FFF1 | 读、通知 | 状态 JSON，订阅后空闲时约每 1.5 秒更新，录音中约每 500 ms 更新，命令成功后提前更新 |
| FFF2 | 读 | 未启用 Wi-Fi，返回空地址 |
| FFF3 | 有响应写 | REC_ON、REC_OFF、VAD_DB:75、TIME:1800000000 等 ASCII 命令，无换行 |
| FFF4 | 写 | 兼容十位 Unix 秒数字符串，APP 实际用 FFF3 |
| FFF5 | 先写后读 | AudioAPP 的按文件名协议，支持列表、按偏移读取及 CRC32 |

芯片间采用自定义二进制帧，整数均为小端。格式为 B5 62、操作码 1 字节、序号 1 字节、载荷长度 2 字节、载荷、CRC32 4 字节。CRC32 使用与 Java CRC32 相同的算法，覆盖操作码至载荷末尾。回复操作码置位 0x80，原样返回序号。C3 每次只发一个请求，每个 512 字节传输等待最多约 400 ms，不自动重发控制命令。收到超时应先查看最新状态，主控可能已执行命令。

| 操作码 | 请求 | 回复 |
|---|---|---|
| 1 | 空 | FFF1 的 UTF-8 JSON |
| 2 | ASCII 命令 | 单字节，0 成功，1 拒绝 |
| 3 | FFF5 请求，最多 87 字节 | FFF5 回应，最多 495 字节 |
| 4 | A4 内部控制、状态及按键轮询 | 状态及响应载荷 |

FFF5 请求载荷依次为操作 1 字节（1 枚举、2 读块）、手机序号 2 字节、偏移 4 字节和 ASCII 文件名。枚举时文件名为上一项，首次为空。成功回复含状态 1 字节、手机序号 2 字节、偏移 4 字节、文件总长度 4 字节、数据 CRC32 4 字节及最多 480 字节数据。状态 0 成功，1 列表结束。错误仅含状态和序号，2 表示录音忙，5 表示文件或偏移无效。
