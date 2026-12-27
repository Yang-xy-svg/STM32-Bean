# STM32-Bean · 录音豆 R5.3

当前正式版为 **Bean-A4-0.5**，对应 Git 标签 [v0.5](https://github.com/Yang-xy-svg/STM32-Bean/tree/v0.5)。[r53-before-tests](https://github.com/Yang-xy-svg/STM32-Bean/tree/r53-before-tests) 保留了本轮测试前的原版代码。两版的 STM32 和 ESP32-C3 固件请分别配套使用。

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
