# DragSpeed 拖动变速（Adobe After Effects 插件）

版本 1.0.0　·　Windows 10 / 11　·　AE 2018 – 2026

在时间轴上拖动 Playhead 预览画面，松手后插件把你拖动的节奏写成变速关键帧：拖得快的地方快放，拖得慢的地方慢放，往回拖就倒放。慢放缺的帧用 AI 光流（RIFE）补出来，快放自动加动态模糊，不需要预合成。

![DragSpeed 原理：拖动 Playhead 的手速被写成变速关键帧](docs/images/hero.svg)

## 目录

- [功能一览](#功能一览)
- [运行环境](#运行环境)
- [安装](#安装)
- [快速上手](#快速上手)
- [使用详解](#使用详解)
  - [触发手势](#1-触发手势)
  - [拖动时的速度提示](#2-拖动时的速度提示)
  - [松手后写入了什么](#3-松手后写入了什么)
  - [修改、重拖与撤销](#4-修改重拖与撤销)
  - [效果控件「DragSpeed 拖动变速」](#5-效果控件dragspeed-拖动变速)
  - [补帧引擎怎么选](#6-补帧引擎怎么选)
- [设置](#设置)
- [卸载](#卸载)
- [常见问题](#常见问题)
- [开发](#开发)

---

## 功能一览

- **用手速做变速**：直接拖时间轴上的 Playhead，按真实手速录制（AE 渲染卡顿也不影响录制）。
- **只改一段**：只变速从按下（A）到松手（B）的这一段，前面的内容不动，后面的按原速接着播放。
- **自动清理手势**：中途停住的时间不会定格，手抖的细小来回会被过滤，防手抖平滑强度可调。
- **AI 补帧**：内置 RIFE v4.6（GPU）光流补帧；没有可用显卡时自动改用 CPU 的 DIS 光流。
- **快放动态模糊**：快放段落按快门时间混合多帧，强度可调。
- **不用预合成**：慢放变长时自动延长图层出点。
- **一步撤销**：每次拖动只占一步撤销（Ctrl+Z）。
- **多种补帧方式**：内置效果 / AE 原生时间重映射 + 像素运动 / 图层上已有的 Twixtor Pro、SpeedX。

## 运行环境

| 项目 | 要求 |
| --- | --- |
| 系统 | Windows 10 / 11（64 位） |
| After Effects | AE 2018（15.0）到 AE 2026，一个安装包适用于所有版本（主要在 AE 2026 上测试） |
| 显卡 | AI 补帧（RIFE）需要支持 Vulkan 的显卡，近几年的 NVIDIA / AMD 显卡基本都支持；没有时自动改用 CPU 光流，效果一样能用，只是慢很多 |
| 语言 | 中文 Windows 显示中文界面；系统编码无法显示中文时自动改用英文名称 |

> [!NOTE]
> 插件靠界面颜色识别 Playhead。旧版本 AE 的界面如果和新版不同，可能识别不到，见[常见问题](#常见问题)。

---

## 安装

### 第 1 步：关闭 After Effects

安装时插件文件会被 AE 占用。请先保存工程并关闭所有 AE 窗口；如果忘了关，安装程序会提示「After Effects 正在运行」，关掉后点「重试」即可。

### 第 2 步：运行安装程序

双击 `DragSpeed_Setup.exe`。

插件和安装程序没有数字签名，Windows 可能弹出「Windows 已保护你的电脑」，点 **更多信息 → 仍要运行**。

### 第 3 步：选择 AE 版本并安装

![安装程序界面](docs/images/installer.svg)

1. 列表里会自动列出这台电脑上装的所有 After Effects 版本。勾选要安装的版本，可以多选。状态为「已安装」的会覆盖更新。
2. 如果 AE 装在非默认位置、没有被列出来，点 **添加其他位置...**，选择该 AE 的 `Plug-ins` 文件夹（例如 `...\Adobe After Effects 2026\Support Files\Plug-ins`）。
3. 点 **安装**。目录需要管理员权限时会弹出授权请求，点「是」。
4. 「卸载所选」用于卸载，见[卸载](#卸载)。

插件会装到每个所选版本的 `Plug-ins\DragSpeed` 文件夹，里面有：

| 文件 | 作用 |
| --- | --- |
| `DragSpeed.aex` | 效果插件：补帧与动态模糊 |
| `DragSpeedHook.aex` | 拖动捕获、设置窗口、写入关键帧 |
| `DragSpeedModels\rife-v4.6\` | RIFE 补帧模型 |
| `Uninstall_DragSpeed.exe` | 卸载程序 |

### 第 4 步：重启 AE 并确认

重新打开 After Effects，能看到下面两处就说明装好了：

- 菜单 **动画 → 关键帧辅助** 最底部出现 **DragSpeed 拖动变速设置...**；
- 菜单 **效果 → DragSpeed** 下出现 **DragSpeed 拖动变速**。

---

## 快速上手

1. 把视频素材拖进合成，在时间轴里**选中这个图层**。
2. 把鼠标移到图层区里 Playhead 的蓝色竖线上，光标变成 `↔` 时**按住左键左右拖动**，像平时预览一样。想慢放的地方慢慢拖，想快放的地方快速拖。
3. **松开鼠标**。插件自动给图层加上「DragSpeed 拖动变速」效果并写好变速关键帧，按空格预览即可。

不满意就按 `Ctrl+Z` 撤销，重新拖一次。

---

## 使用详解

### 1. 触发手势

![两种触发手势](docs/images/gesture.svg)

有两种触发方式，在[设置](#设置)的「触发手势」里切换：

| 模式 | 怎么拖 | 不录制的操作 |
| --- | --- | --- |
| **直接拖动**（默认） | 鼠标移到**图层区**的 Playhead 竖线上，光标变成 `↔` 时按住左键拖动 | 拖动时间标尺上的**顶部滑块**仍是 AE 原生预览，不录制 |
| **Ctrl 模式** | 按住 `Ctrl`，拖动 Playhead 的竖线或顶部滑块 | 不按 `Ctrl` 时完全是 AE 原生行为 |

以下情况插件不会拦截，保持 AE 原生操作：

- 按住 `空格`（抓手工具）、`Shift`（吸附到关键帧）或 `Alt` 时；
- 拖动过程中按**右键**：取消这次录制，不写入任何东西。

> [!TIP]
> 拖动前先选中要变速的素材图层。插件只处理选中的图层。

### 2. 拖动时的速度提示

拖动时 AE 照常预览画面，光标旁边会出现一个小窗，实时显示当前速度：

![拖动时的速度提示](docs/images/hud.svg)

| 颜色 | 含义 |
| --- | --- |
| 蓝色 | 慢放（低于 0.93 倍），缺的帧会用光流补出 |
| 绿色 | 接近原速（0.93 – 1.07 倍） |
| 橙色 | 快放（高于 1.07 倍），快于约 1.35 倍的部分会加动态模糊 |

### 3. 松手后写入了什么

![只变速 A 到 B 这一段](docs/images/ab-segment.svg)

- 按下的位置是 **A**，松手的位置是 **B**。只有 A → B 这一段变速；A 之前的内容不动，B 之后的内容按原速接着播放。
- 慢放让这一段变长时，后面的内容整体后移，并**自动延长图层出点**，不需要预合成（可在设置里关闭）。
- 拖动中途**停住不动**的时间不计入变速，不会产生定格；慢慢拖不会被当成停顿。
- **手抖**造成的细小来回会被过滤；明显的往回拖才会变成**倒放**。
- 关键帧写在效果的「源素材帧」参数上，表示每个时间点显示素材的第几帧。

### 4. 修改、重拖与撤销

- **撤销**：每次拖动写入的所有改动是一步撤销，按 `Ctrl+Z` 即可回到拖动前。
- **局部重拖**：在已经变速过的图层上再拖一段，新的 A → B 会拼接进已有的变速曲线，其他部分保持不变。
- **手动微调**：展开图层的「效果 → DragSpeed 拖动变速 → 源素材帧」，可以像普通关键帧一样在图表编辑器里调整。
- **恢复原样**：关闭效果里的「启用拖动变速」，或者删除这个效果。

### 5. 效果控件「DragSpeed 拖动变速」

插件写入关键帧时会自动给图层加上这个效果（「AE 原生时间重映射」模式除外）。也可以从 **效果 → DragSpeed → DragSpeed 拖动变速** 手动添加。

![效果控件面板](docs/images/effect-controls.svg)

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| 启用拖动变速 | 开 | 关闭后图层原样播放 |
| 源素材帧 | -1 | 插件写入的变速曲线（每个时间点显示素材的第几帧）。-1 表示还没变速，原样播放 |
| 补帧引擎 | AI 光流 RIFE v4.6 (GPU) | 慢放时怎样生成中间帧，见下一节 |
| DIS 光流质量 | 均衡 (推荐) | 高 / 均衡 / 快速预览。只对 DIS 光流（以及 RIFE 不可用时的自动退回）有效 |
| 快放动态模糊 | 65% | 快于约 1.35 倍的段落按快门时间混合多帧；0% 关闭，最高 200% |

### 6. 补帧引擎怎么选

| 补帧引擎 | 速度 | 画质 | 适合 |
| --- | --- | --- | --- |
| **AI 光流 RIFE v4.6 (GPU)** | 快（需要 Vulkan 显卡） | 最好 | 默认，大多数情况 |
| 帧融合 (快速) | 很快 | 一般，有重影 | 快速预览 |
| 最近帧 (不补帧) | 最快 | 慢放会一卡一卡 | 想要定格感，或检查节奏 |
| DIS 光流 (CPU) | 慢 | 好 | 没有可用显卡时 |

RIFE 不可用时（没有 Vulkan 显卡、驱动异常，或设置里勾选了「不使用显卡补帧」），会自动改用 DIS 光流。

---

## 设置

打开菜单 **动画 → 关键帧辅助 → DragSpeed 拖动变速设置...**：

![设置菜单位置](docs/images/menu.svg)

![设置窗口](docs/images/settings.svg)

| # | 选项 | 默认 | 说明 |
| --- | --- | --- | --- |
| 1 | 启用拖动 Playhead 变速 | 开 | 总开关。关闭后拖动 Playhead 就是 AE 原生行为 |
| 2 | 触发手势 | 直接拖动竖线 | 直接左键拖动 Playhead 中部竖线 / 按住 Ctrl 拖动（竖线或顶部滑块） |
| 3 | 自动补帧内核 | 内置 AI 光流 | 见下表 |
| 4 | 慢放时自动延长图层出点 | 开 | 慢放变长时自动拉长图层，不用预合成 |
| 5 | 防手抖平滑强度 | 60 ms | 越大越顺滑，0 关闭，最大 300 |
| 6 | 不使用显卡补帧 | 关 | 显卡驱动异常时勾选，改用 CPU 光流；**重启 AE 生效** |

「自动补帧内核」的三个选项：

| 选项 | 做法 |
| --- | --- |
| 内置 AI 光流补帧 + 快放动态模糊（推荐） | 自动给图层加「DragSpeed 拖动变速」效果，关键帧写在它的「源素材帧」上 |
| AE 原生时间重映射 + 像素运动 | 写到图层的「时间重映射」上，用 AE 自带的像素运动补帧，不加效果 |
| 优先使用图层上的 Twixtor Pro / SpeedX | 图层上已经加了 Twixtor Pro、Twixtor 或 SpeedX 时，写到它的帧参数上；都没有时退回内置效果 |

点 **保存** 后写入 `%APPDATA%\DragSpeed\settings.ini`，下次启动 AE 自动沿用。所有 AE 版本共用这一份设置。点 **关于** 查看版本和作者。

---

## 卸载

任选一种方式（卸载前先关闭 AE）：

- **Windows 设置**：设置 → 应用 → 已安装的应用，找到「DragSpeed 拖动变速 (Adobe After Effects 20xx)」，每个 AE 版本单独一条。
- **卸载程序**：运行该版本插件目录里的 `Plug-ins\DragSpeed\Uninstall_DragSpeed.exe`。
- **安装程序**：再次运行 `DragSpeed_Setup.exe`，勾选版本后点「卸载所选」。

最后一份卸载完成时，会询问是否同时删除保存的设置。

---

## 常见问题

<details>
<summary><b>重启 AE 后菜单里找不到 DragSpeed</b></summary>

- 确认安装时勾选的是你正在用的 AE 版本（可以再运行一次安装程序查看「状态」列）。
- 用「添加其他位置...」时，选择的必须是 AE 的 `Plug-ins` 文件夹，上级目录里应该有 `AfterFX.exe`，否则安装程序会提醒。
- 安装时 AE 必须已关闭；装完要重启 AE。
</details>

<details>
<summary><b>拖动 Playhead 没有变速</b></summary>

- 先在时间轴里选中要变速的图层。
- 检查设置里「启用拖动 Playhead 变速」是否勾选、「触发手势」是哪一种：Ctrl 模式下要按住 `Ctrl` 才会录制。
- 直接拖动模式下，要拖**图层区**的竖线（光标变成 `↔`），拖顶部滑块是 AE 原生预览，不会录制。
- 按住 `空格` / `Shift` / `Alt` 时不会录制；拖动中按了右键会取消这次录制。
- 插件靠界面颜色识别 Playhead。如果用的是较旧的 AE 版本或改过界面颜色，可能识别不到，可以开启调试日志后反馈（见下文）。
</details>

<details>
<summary><b>慢放的画面渲染很慢</b></summary>

RIFE 需要支持 Vulkan 的显卡。没有可用显卡时会退回 CPU 的 DIS 光流，速度会慢很多。可以：

- 更新显卡驱动；
- 预览时把「补帧引擎」临时改成「帧融合 (快速)」，最终输出前再改回 RIFE；
- 用 DIS 光流时把「DIS 光流质量」改成「快速预览」。
</details>

<details>
<summary><b>补帧时 AE 卡死、闪退或画面异常</b></summary>

多半是显卡驱动问题。在设置里勾选「不使用显卡补帧」，重启 AE，插件会改用 CPU 光流。
</details>

<details>
<summary><b>安装时提示「After Effects 正在运行」</b></summary>

插件文件被 AE 占用。保存工程、关闭所有 AE 窗口后点「重试」。如果 AE 已关闭仍然提示，在任务管理器里确认 `AfterFX.exe` 已经退出。
</details>

<details>
<summary><b>Windows 提示「已保护你的电脑」</b></summary>

插件和安装程序没有数字签名。点「更多信息 → 仍要运行」即可。
</details>

<details>
<summary><b>界面显示的是英文</b></summary>

插件会按 AE 版本和系统编码选择字符串。系统编码无法表示中文时（非中文 Windows），参数名和菜单会改用英文，功能完全一样。
</details>

<details>
<summary><b>怎样反馈问题</b></summary>

在 PowerShell 里运行下面的命令打开调试日志，然后重启 AE、重现问题：

```powershell
New-Item -ItemType File -Force "$env:TEMP\DragSpeed_debug.flag"
```

日志写在 `%TEMP%\DragSpeed_fx.log`，每次拖动的原始和平滑后数据写在 `%TEMP%\DragSpeed_lastdrag_*.csv`，反馈时附上这些文件。用完后删除标记文件即可关闭日志：

```powershell
Remove-Item "$env:TEMP\DragSpeed_debug.flag"
```
</details>

---

## 开发

### 第三方依赖（不在仓库里，换电脑时先准备好）

全部放在 `third_party\` 下：

1. **After Effects SDK**：从 Adobe 开发者网站下载 After Effects SDK（Windows），解压后让 `third_party\AfterEffectsSDK\Examples\Headers` 等目录存在。Adobe 的许可不允许公开分发，所以不放进仓库。
2. **ncnn**（版本 `20261020`），静态编译到 `third_party\ncnn-install`：

   ```powershell
   git clone --recursive --branch 20261020 https://github.com/Tencent/ncnn.git third_party\ncnn
   ```

   ```powershell
   cmake -S third_party\ncnn -B third_party\ncnn\build-mingw -G "MinGW Makefiles" -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=x86_64-w64-mingw32-clang -DCMAKE_CXX_COMPILER=x86_64-w64-mingw32-clang++ -DNCNN_VULKAN=ON -DNCNN_SHARED_LIB=OFF -DNCNN_OPENMP=OFF -DNCNN_BUILD_TOOLS=OFF -DNCNN_BUILD_EXAMPLES=OFF -DNCNN_BUILD_TESTS=OFF -DNCNN_BUILD_BENCHMARK=OFF -DCMAKE_INSTALL_PREFIX=third_party\ncnn-install
   ```

   ```powershell
   cmake --build third_party\ncnn\build-mingw --target install -j
   ```

3. **rife-ncnn-vulkan**（提交 `a7532fc`，含 RIFE v4.6 模型），并打上本仓库的补丁（新版 ncnn 去掉了 `use_shader_pack8`）：

   ```powershell
   git clone https://github.com/nihui/rife-ncnn-vulkan.git third_party\rife-ncnn-vulkan
   ```

   ```powershell
   git -C third_party\rife-ncnn-vulkan checkout a7532fc3f9f8f008cd6eecd6f2ffe2a9698e0cf7
   ```

   ```powershell
   git -C third_party\rife-ncnn-vulkan apply ..\..\patches\rife-ncnn-vulkan-no-pack8.patch
   ```

### 构建

```powershell
powershell -ExecutionPolicy Bypass -File .\scripts\build.ps1
```

工具链：CMake + LLVM-MinGW（clang）。产物：

- `dist\DragSpeed\DragSpeed.aex`：效果插件（SmartFX，RIFE / DIS 补帧与动态模糊）
- `dist\DragSpeed\DragSpeedHook.aex`：AEGP（Playhead 拖动捕获、设置窗口、关键帧写入）
- `dist\DragSpeed\DragSpeedModels\rife-v4.6\`：RIFE 模型
- `dist\DragSpeed_Setup.exe`：安装程序（内含以上全部文件和卸载程序）

部署到本机 AE（需先关闭 AE）：

```powershell
.\dist\DragSpeed_Setup.exe /S
```

安装程序参数：`/S` 静默运行（返回码 0 表示成功），`/D=<目录>` 指定安装目录（可写多个；不写时安装到所有检测到的 AE 版本，或卸载所有已安装的位置），`/uninstall` 卸载。在 Git Bash 里运行时要加 `MSYS_NO_PATHCONV=1`，否则 `/S` 会被改写。

### 测试

- 离线单元测试（拖动 → 关键帧的计算）：
  `cmake --build build --target test_smooth test_curve`，然后运行 `build\tests\test_smooth.exe`、`build\tests\test_curve.exe`。
- 补帧质量 / 速度对比：`cmake --build build --target test_interp`，然后运行 `build\interp_test\test_interp.exe`。
- AE 内自动检查（会启动并正常退出 AE）：
  - `python scripts\run_ae_curve_test.py`：模拟两次拖动并检查写入的关键帧；
  - `python scripts\run_ae_dialog_probe.py <脚本.jsx> <完成标记文件> <等待秒数>`：运行任意检查脚本，例如 `ae_l10n_check.jsx`（中文名称）、`ae_verify.jsx`（渲染）、`ae_diag.jsx`（各补帧模式）。
- 手动测试：`test_ceshi_in_ae.bat` 打开 AE 并用 `Video\Ceshi.mp4` 建好测试合成。
- 调试日志：创建 `%TEMP%\DragSpeed_debug.flag` 后，日志写到 `%TEMP%\DragSpeed_fx.log`，每次拖动的原始和平滑后数据写到 `%TEMP%\DragSpeed_lastdrag_*.csv`。

### 代码结构

| 路径 | 内容 |
| --- | --- |
| `src/DragSpeedAEGP.cpp` | AEGP 入口、菜单、设置窗口与 `settings.ini` |
| `src/hook/TimelineHookWin32.*` | 鼠标钩子：识别 Playhead、注入原生拖动、录制、松手后提交 |
| `src/hook/RawMouseRecorder.*` | 独立线程的低级鼠标钩子，按真实手速记录（不受 AE 渲染卡顿影响） |
| `src/hook/OverlayHUD.*` | 拖动时的速度小窗 |
| `src/retimer/SpeedRampMath.*` | 防抖、去停顿、平滑，生成关键帧，并把 A→B 段拼接进已有曲线 |
| `src/retimer/LayerTimeManager.*` | 通过 AEGP 读取图层信息、写关键帧、延长出点 |
| `src/DragSpeedEffect.cpp` | 效果插件（参数、预渲染、渲染） |
| `src/interp/` | RIFE（ncnn + Vulkan）与 DIS 光流引擎 |
| `src/common/HostStrings.h` | 按 AE 版本选择中文字符串编码 |
| `src/installer/` | 安装 / 卸载程序 |
| `scripts/generate_pipl_rc.py` | 生成 PiPL 资源（名称、版本号读自 `src/common/DragSpeedShared.h`） |
| `docs/images/` | README 配图（SVG） |

### 中文字符串编码

不同版本的 AE 读取插件字符串的方式不同：

- 效果名称：所有版本都按系统编码读取，所以以 GBK 存在 PiPL 里。
- 参数名、菜单名：AE 2026 读 UTF-8；AE 2025 及更早按系统编码。

`HostStrings.h` 在运行时读取 AE 版本号来选择编码；系统编码无法表示中文时（非中文 Windows）改用英文名称。新增界面文字时请通过 `HostParamString` / `HostMenuString`。

### AE 版本兼容

插件只使用 AE 2018（15.0）起就有的 AEGP 接口版本（例如 KeyframeSuite4、LayerSuite8、CompSuite10），新版 AE 会继续支持这些旧版接口。更新的接口版本（KeyframeSuite5 需要 AE 22.5，LayerSuite9 需要 23.0，CompSuite11 需要 23.5）只多了插件用不到的函数，不要换用，否则旧版 AE 会取不到接口而失效。缺接口时日志里会记录 "Missing AE suite"。
