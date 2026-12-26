# IIDX Random Practice

在 IIDX 副屏查看 [IIDX RANQ](https://iidx-ranq.pages.dev/) 推荐、输入板号，或复用上一局的 `RANDOM` / `R-RANDOM` 七键排列。板号在本地生效，FireNet 档案和成绩仍走游戏原有链路。

## 安装

支持 **Windows x64、Spice2x、IIDX 34 ZINRAI 010-1027（2026102700）与 010-1124（2026112400）**，兼容与 `IIDXRecordingEvents.dll`、`2dx-gsm.dll`、`spicefast.dll` 同时加载。插件会检查游戏版本和所需代码，版本或入口不匹配时跳过加载。

1. 从 [Releases](https://github.com/MatsumotoMorami/IIDXRandomPractice/releases) 下载 ZIP 并解压。
2. 将 `IIDXRandomPractice.dll` 和可选的 `IIDXRandomPractice.ini` 放进游戏目录的 `plugins`。
3. 在 Spice2x 原有的 `-k` 插件列表后追加 `plugins\IIDXRandomPractice.dll`。如果同时使用 `IIDXRecordingEvents.dll`，按原来的方式加载它即可。

**从旧版升级**时，退出游戏后只需替换 `plugins\IIDXRandomPractice.dll`。保留原来的 INI、`.last` 文件和启动参数。旧 INI 没有 `[Ranq]` 段时按默认值启用推荐。

## RANQ 推荐与排名

1. 在 `ALL MUSIC`、`INFINITAS` 或 Playlister 自定义歌单中选中 RANQ 已收录的 SP 谱面。副屏显示正规、镜像评级和 R-RANDOM、RANDOM 统计。点击右上角徽章可切换 1P / 2P 视角。
2. 副屏最多推荐 4 组板号，优先选取皿侧三键组合不同的排列。点一张卡片就能锁定板号。板子间差异很小时，面板会提示差异很小并省略推荐。
3. 锁板、手输满七位或进入单曲结算后，可查看板号在 5,040 种排列中的名次、上位百分比和评级。

从 v0.2.0 起，副屏只对实际歌曲读取谱面信息。光标经过文件夹标题或 `RANDOM` 随机选曲行时会清空上一曲推荐，避免把文件夹数据当成歌曲读取而闪退。

启用后，插件在后台向 IIDX RANQ 请求曲库索引和所选曲目的排行数据。已下载的索引和谱面存放在 `plugins\ranq_cache\`，离线时可继续使用已缓存的数据。若只需本地数字键盘和结算复用，将 `Enabled` 改为 `0`。转盘快速选曲时，`DebounceMs` 控制请求未缓存曲目前的等待时间，单位为毫秒。

```ini
[Ranq]
Enabled=1
DebounceMs=120
```

## 手输与复用

- **指定板号**：进入选曲，在副屏右下角依次点入七位数字，例如 `3517264`，再点「确认」。数字表示从左到右的原始键位，每个数字只能用一次。下一局符合条件的 `RANDOM` 或 `R-RANDOM` 会应用这组排列，转盘保留原位。
- **局内 Quick Retry 继承**：当本局使用了锁定的板号开局时，局内任意次 Quick Retry 都会继续继承该锁定板号，不会解锁重随；打完进入结算画面（或返回选曲）后单局锁定自动解除。若开局前未锁板，局内 Quick Retry 保持正常重新随机。
- **结算保存并复用（支持 RANDOM 与 R-RANDOM）**：一局 `RANDOM` 或 `R-RANDOM` 结束后，在单曲结算副屏点「保存同一板子，下局复用」。插件会保存实际七键排列并预约给下一局，可直接配合结算画面 Retry 或手动重选曲目复用同一板号。
- **跨重启使用**：保存的板号在插件同目录的 `IIDXRandomPractice.last`。可从副屏重新输入，也可在 INI 中设置 `Board=last`。直接设置七位 `Board` 时，会作为每局的默认排列。副屏确认的一次性排列优先。

数字键盘和保存按钮绘制到游戏副屏（兼容独立副屏窗口与 Spice2x 全屏 Overlay 副屏虚拟交换链），触控与鼠标坐标随副屏尺寸自动换算。目前只处理单侧启用 `RANDOM` 或 `R-RANDOM` 的排列。

## 构建

用 Windows x64 MinGW-w64 运行 `build.ps1`，产物在 `dist`。

项目原创部分的许可条款见 [LICENSE](LICENSE)。内置 [MinHook v1.3.4](https://github.com/TsudaKageyu/minhook/tree/c3fcafdc10146beb5919319d0683e44e3c30d537)，其许可证见 [LICENSE.txt](vendor/minhook/LICENSE.txt) 或发布包内的 `LICENSE-Minhook.txt`。

