# BatteryBar · Windows 外设电量条

在主屏幕任务栏右侧查看蓝牙耳机、无线鼠标和键盘的电量。透明背景，单文件运行。暖橙表示低电量，薄荷绿和闪电表示充电，虚线和小钟表示历史读数。悬停在一个设备上可查看全名、读数来源和状态；右键可刷新、隐藏无读数的设备或退出。

## 运行与构建

从 [最新发行版](https://github.com/Spride521/BatteryBar/releases/latest) 下载并运行 `BatteryBar.exe`。程序自行扫描当前电脑上的外设。设备绑定、设置与最近读数保存在当前 Windows 用户账户中。

从源码构建需要 Windows x64、MinGW-w64 的 `g++` 和 `windres`。在本目录打开 PowerShell：

```powershell
.\build.ps1
.\BatteryBar.exe
```

已在 Windows 10 22H2 x64、WinLibs GCC 16.2 UCRT 下构建并运行。传统水平任务栏会为电量条留出空间；其他布局可能显示在任务栏边缘。替换运行中的版本前，请先从托盘退出。

## 已知设备与读取方式

| 设备或接口 | 连接方式 | 状态 |
| --- | --- | --- |
| 迈从 A7 V3 Pro，`3837:1018` | 2.4G | 实机已读到电量 |
| ATK Z87，`373B:1012` | 2.4G | 实机已读到电量，休眠时可显示历史值 |
| 漫步者 HECATE G2 无线版 | 经典蓝牙 | 实机已从 Windows 免提服务读到电量 |
| G2 接收器，`35BB:A209` | 2.4G | 可识别。实时电量查询待适配 |
| 迈从 `3837:1014/1016/102C/102D` | 2.4G | 已接入同族查询，待逐型号实测 |
| 其他提供标准电量的外设 | HID、蓝牙 | 支持 Windows 电量属性、标准 HID 电量字段和 BLE Battery Service；兼容性依设备而异，BLE 路径待实机验证 |

G2 如需在切回 2.4G 后查看历史值，先插入接收器，再通过蓝牙连接同一副 G2，右键勾选「G2 切回接收器时保留蓝牙读数」。小钟代表上次蓝牙读数，超过 24 小时显示横线。

## 增加设备支持

有设备的用户可以在 Issues 中选择「申请设备适配」。有开发环境的贡献者可以运行仓库里的 HID 检查工具，把接收器的接口摘要一并提交。工具只输出 VID/PID、集合、报告方向、长度和 ID。[从零适配一款 2.4G 外设](docs/适配新的2.4G设备.md)

## 源码与协议参考

`BatteryBar.cpp` 负责任务栏、设置和历史读数；`readings.hpp` 负责设备枚举、蓝牙和 HID 查询。迈从的不同代际、ATK 键盘和 Windows 蓝牙分别使用对应的协议。相关资料见 [迈从协议记录](https://github.com/HifumiDaisuki01/MchoseBatteryTray)、[新款迈从鼠标协议](https://github.com/ferloom/Wireless-Device-Battery-Monitor/blob/01cc08f688ba1d47e506390b40caae3fba3f3d45/src/drivers/mchose_modern.rs)、[ATK 键盘查询](https://github.com/yixing233/logi-tray)、[BatteryDock](https://github.com/703488625/battery-dock) 和 [Windows 蓝牙 API](https://learn.microsoft.com/windows/win32/api/bluetoothleapis/)。

界面设计参考「透镜」的克制用光与「点阵」的状态用色。见 [一次曝光 · 开源设计系统](https://github.com/ruiqichenbiec/design-systems)。

## 许可证

本仓库采用 [MIT 许可证](LICENSE)。
