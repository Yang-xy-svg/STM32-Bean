# 录音豆 R5.3 · 绿灯常亮与声控设置保存版

本分支归档 STM32U585RIT6 主控源码，基于 [bean-v0.5.3 · 8555dfe](https://github.com/Yang-xy-svg/STM32-Bean/tree/8555dfe74da7511084276587318f87b02a61af04)，包含远处人声增强 V2。适用于板载 eMMC 的 R5.3 正式板。

- **指示灯**　正常运行时绿灯常亮，充电时呼吸，配对时优先显示验证码。录音时红灯亮，暂停或停止时灭。常亮会增加耗电。
- **掉电保存**　在 App 中应用分贝阈值和人声确认窗口后，主控交替写入两份带 CRC32 校验的配置，重启时加载最近一次有效设置。旧固件中未保存的自定义值需重新应用一次，首次默认 75 dB 和 5 秒。
- **录音**　保留 24 位输入精度进行抽取滤波，在编码前增加人声频段增强、动态增益和限幅。录音仍为 16 kHz 单声道 IMA ADPCM WAV。分贝和人声检测继续使用增强前的数据。

## 使用与验证

用 Keil 打开 [BeanU585 工程](BeanU585/BeanU585.uvprojx)，保留同级 Common 目录。使用 Arm Compiler 6.21 编译，按 [主控说明](BeanU585/README.md) 通过 DAP-Link 和 SWD 下载。无需格式化 eMMC。

沿用 [F7 版本 01](A4-INTEGRATION.md)，范围为 30～100 dB 和 1～30 秒。人声确认后停录计时仍为 5 秒。已使用 [配套 C3](https://github.com/Yang-xy-svg/Bean-ESP32-C3/tree/bean-v0.5.3) 和 [自有 AudioAPP](https://github.com/Yang-xy-svg/AudioAPP/tree/bean-v0.5.3) 的设备只需更新 STM32。旧 App 的重启提示可能仍显示恢复默认值，重连后可读回当前设置。

Keil 编译结果为 0 错误、0 警告，41 组主控电脑测试和双芯片协议测试通过。归档版本的实板灯效、功耗和断电保存仍待验证。

对应的 BeanU585.hex 的 SHA-256 为 `4D33DD9943F6AA644ADDE07AD66A678ACD8A73620CC4078328F0D65145CBDCA6`。

---

以下为历史版本说明。

## STM32 主控正式版 · stm32-v0.5.2

录音豆 R5.3 使用 STM32U585RIT6 和板载 eMMC。这一版减少了敲击声等短暂噪声产生的无效录音，也能在声控录音时切换到手动模式，保留已经录下的内容。

- **声控筛选**　超过默认 75 dB 就开始临时录音。前 5 秒内确认过人声，便保留从触发时开始的整段音频。没有确认人声则删除本次临时文件。手动录音不受此限制。
- **按键与指示灯**　声控录音时短按接管原文件，再按保存并恢复声控。绿灯开机亮一次、正常关机闪两次，红灯表示正在录音。
- **验证结果**　Keil 编译通过，0 错误、0 警告。电脑端通过了 34 组主控测试和双芯片协议回归测试。
- **已知限制**　音乐可能被误判为人声，短促或较轻的语音可能漏检。新版尚未烧录到正式板，录音回放、按键与灯光、手机联调仍需实测。

[主控源码与操作说明](BeanU585/README.md) · [本版快照](https://github.com/Yang-xy-svg/STM32-Bean/tree/stm32-v0.5.2/BeanU585) · [上一版实板记录](https://github.com/Yang-xy-svg/STM32-Bean/tree/stm32-v0.5.1/BeanU585)

从上一版升级只需通过 DAP-Link 的 SWD 更新 STM32。无需重烧 ESP32-C3、更新 App 或重新格式化已挂载的 eMMC。

当前工程在 [v0.5 正式版](https://github.com/Yang-xy-svg/STM32-Bean/tree/v0.5) 上适配甲方 Agntora Pro 1.0.15。**R5.3 主控为 stm32-v0.5.2，ESP32-C3 升至 Bean-A4-0.5.2**。见 [甲方 App 联调与验证范围](BeanC3/R53-0.5.2.md)。C3 更新尚未做手机与实板验收。

[r53-before-tests](https://github.com/Yang-xy-svg/STM32-Bean/tree/r53-before-tests) 保留了多轮测试前的原版代码，切勿将该版本与 v0.5 系列混用。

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
