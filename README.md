# IIDX Random Practice

在 IIDX 副屏输入和复用普通 RANDOM 的七键排列。板号由插件在本地处理，使用 FireNet 时仍走游戏现有的档案和成绩链路。

## 安装

支持 **Windows x64、Spice2x、IIDX 34 ZINRAI 010-1027（2026102700）与 010-1124（2026112400）**。插件会检查游戏版本和所需代码，版本或入口不匹配时跳过加载。

1. 从 [Releases](https://github.com/MatsumotoMorami/IIDXRandomPractice/releases) 下载 ZIP 并解压。
2. 将 `IIDXRandomPractice.dll` 和可选的 `IIDXRandomPractice.ini` 放进游戏目录的 `plugins`。
3. 在 Spice2x 原有的 `-k` 插件列表后追加 `plugins\IIDXRandomPractice.dll`。如果同时使用 `IIDXRecordingEvents.dll`，按原来的方式加载它即可。

## 使用

- **指定板号**：进入选曲，在副屏右下角依次点入七位数字，例如 `3517264`，再点「确认」。数字表示从左到右的原始键位，每个数字只能用一次。下一局符合条件的普通 RANDOM 会使用这组排列一次，转盘保留原位。
- **保存并复用**：一局普通 RANDOM 结束后，在单曲结算的副屏点「保存同一板子，下局复用」。插件保存实际排列，并将它预约给下一局。想刷同一首时，手动重选原曲。
- **跨重启使用**：保存的板号在插件同目录的 `IIDXRandomPractice.last`。可从副屏重新输入，也可在 INI 中设置 `Board=last`。直接设置七位 `Board` 时，会作为每局的默认排列。副屏确认的一次性排列优先。

数字键盘和保存按钮绘制到游戏副屏的 Direct3D 9 交换链，支持独占全屏和窗口模式。触控与鼠标通过副屏游戏窗口处理，坐标随副屏尺寸换算。游戏原有的票券菜单和一键重开原曲尚未接入。目前只处理一侧启用普通 RANDOM 的排列。

## 构建

用 Windows x64 MinGW-w64 运行 `build.ps1`，产物在 `dist`。

内置 [MinHook v1.3.4](https://github.com/TsudaKageyu/minhook/tree/c3fcafdc10146beb5919319d0683e44e3c30d537)，许可证见 [LICENSE.txt](vendor/minhook/LICENSE.txt)。

v0.1.1 的全屏显示和实体触控由用户验证，发布前已完成 Windows x64 编译。

