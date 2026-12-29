# STM32-Bean · 录音豆 R5.3

## STM32 主控正式版 · stm32-v0.5.1

适用于录音豆 R5.3，使用 STM32U585RIT6 和板载 eMMC。仅用电池时，电压高于 3.7 V 即可通过 SWD 手动发起首次初始化。固件会先检查全盘，确认空白才创建 FAT32。

- **实板已验证**　Keil 编译无错误、无警告，DAP-Link 烧录和校验通过。音频采样约 50 帧/秒，eMMC 的 7,659,520 个扇区检查完成，FAT32 挂载成功。
- **已知问题**　调试时出现过 SWD 断连、写入中断和复位，原因尚未确认。重新固定夹具并降至 200 kHz 后烧录成功。首次全盘检查约需 41 分钟，期间需保持供电。
- **待验证**　正式板录音文件的保存与回放、ESP32-C3 与手机 App 的连接和文件传输。

[主控源码与操作说明](BeanU585/README.md) · [主控正式版快照](https://github.com/Yang-xy-svg/STM32-Bean/tree/stm32-v0.5.1/BeanU585)

本次只更新 STM32 主控，ESP32-C3 与共享协议沿用 [v0.5](https://github.com/Yang-xy-svg/STM32-Bean/tree/v0.5)。[测试前版本](https://github.com/Yang-xy-svg/STM32-Bean/tree/r53-before-tests) 仍可查阅。

| 目录 | 用途 |
|---|---|
| [BeanU585](BeanU585/README.md) | STM32U585RIT6 主控，PDM 采集、人声检测、录音、电源管理与 eMMC |
| [BeanC3](BeanC3/README.md) | ESP32-C3FH4X 无线通信，BLE、SPI、Wi-Fi 同步 |
| [Common](Common) | 芯片间通信协议和 WAV 格式 |
| [BeanC3/android](BeanC3/android) | Android 接收与同步模块，供 App 工程集成 |

首次使用请先阅读[引脚、烧录和首板检查](Recorder-R53.md)与[A4 协议及联调说明](A4-INTEGRATION.md)。

- STM32 使用 Keil 打开 [BeanU585.uvprojx](BeanU585/BeanU585.uvprojx)，也可在 PowerShell 运行 `./BeanU585/build.ps1`。
- ESP32-C3 使用 ESP-IDF 5.5.4，在 `BeanC3` 目录执行 `idf.py build`。新板烧录文件及地址见生成的 `build/flash_args`。
- 电脑端运行 `./BeanU585/test.ps1` 和 `./BeanC3/tests/run.ps1 -Sync`。可选参数 `-App` 依赖同级目录中原有的 AudioAPP 工程及其编译产物。

本仓库保留源码、第三方依赖及许可、构建配置、测试和说明。编译缓存、设备固件二进制文件、测试音频及客户原始表格不随源码提交。
