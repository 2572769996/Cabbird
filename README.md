<div align="center">

<img src="./logo.png" alt="Cabbird" width="256" height="256" />

# Cabbird 菜鸡

**《蓝色星原：旅谣》插件平台与辅助工具 · 日服适配与双加载维护版**

由 [2572769996](https://github.com/2572769996) 维护，基于 [CabbirdAP/Cabbird](https://github.com/CabbirdAP/Cabbird) 持续合并功能、插件与日服适配

<p align="center">
  <a href="docs/user-guide/README.md">用户文档</a> ·
  <a href="docs/developer-guide/README.md">开发者文档</a> ·
  <a href="docs/api-reference/README.md">API 参考</a> ·
  <a href="docs/user-guide/quickstart.md">快速上手</a> ·
  <a href="https://github.com/2572769996/Cabbird/releases">下载运行包</a> ·
  <a href="https://github.com/2572769996/Kibo">配套 Kibo</a>
</p>

<p align="center">
  <a href="https://github.com/2572769996/Cabbird/releases"><img src="https://img.shields.io/github/v/release/2572769996/Cabbird" alt="Cabbird Release" /></a>
  <img src="https://img.shields.io/badge/platform-Windows%20x64-0078D6?logo=windows" alt="Platform" />
  <img src="https://img.shields.io/badge/C%2B%2B-20-00599C?logo=cplusplus" alt="C++20" />
  <img src="https://img.shields.io/badge/plugin%20ABI-v1-success" alt="Plugin ABI v1" />
  <img src="https://img.shields.io/badge/Unity-2022.3%20IL2CPP-000000?logo=unity" alt="Unity 2022.3 IL2CPP" />
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-AGPL--3.0--only-blue" alt="License" /></a>
</p>

</div>

---

## 🔗 本仓库与配套项目

这是由 **2572769996 独立维护的 Cabbird 分支**，主要围绕日服客户端、上游合并、插件完整移植、双加载兼容与性能优化进行维护。上游项目与插件作者的贡献在文末保留鸣谢。

本账号同时维护两套可独立使用、也可配合加载的辅助：

| 项目 | 定位 | 主要用途 |
| --- | --- | --- |
| **本仓库 Cabbird** | 插件平台与辅助工具 | 管理内建与第三方插件，提供插件 SDK、运行时服务和诊断工具 |
| **[Kibo 奇波](https://github.com/2572769996/Kibo)** | 一体化游戏内辅助 | 在统一菜单中使用战斗、移动、探索、外观、剧情和家园工具，并通过启动器同时加载 Cabbird |

本分支包含日服启动入口及宿主、插件兼容资料，也保留现有的国服、国际服资料。具体功能仍受游戏版本、场景与 Profile 校验结果影响；源码适配与构建通过不代表所有插件均已完成日服实机验证。

### 本分支集成

- **TrialKibo / 试用奇波**：本地试用奇波、属性与因子设置、皮肤、预设、编队与骑乘。
- **MapMarkers / 地图标记**：探索点、奇波蛋和每日宝箱分类筛选，传送与逐个交互，进入地图后刷新宝箱队列并核对开启结果。
- **RarityScan / 稀有度扫描**：全地图扫描、分组巡回、捕捉进度及去重，保留精确匹配目标与日服协议捕捉适配。
- **HomeInventory / 奇波家园**：背包、种子、家园与奇波资料导出，以及按规则筛选、确认放生；已整合 KiboRelease 的分批放生与部分成功结果。
- **双加载维护**：与 Kibo 配套使用，保留各自菜单、设置和功能开关。

以上插件源码已纳入本仓库并进入统一构建流程，克隆仓库后运行 `build.cmd` 即可一并编译，无需另行克隆插件仓库。首次配置仍需下载构建依赖。

## ⚠️ 免责声明

> [!NOTE]
> Cabbird 是**面向研究、诊断与插件开发**的工具，并非游戏官方支持的产品，使用风险自负，并遵守所在地区的法律法规与游戏的用户协议。
>
> 日志、崩溃转储、Profile 数据与诊断包**可能包含敏感信息**，分享前请审查并脱敏。

## 🧾 开源许可

本项目以 [**GNU Affero General Public License v3.0（AGPL-3.0-only）**](LICENSE) 分发，第三方组件及其各自的许可证见 [`NOTICE`](NOTICE) 与 `third_party/licenses/`。

## ✨ 功能介绍

- 🚀 **启动与附加**：启动器通过官方启动器启动游戏后自动附加，进程状态自动刷新。
- 🪟 **游戏内管理界面**：按 `Insert` 管理插件、诊断与设置，按 `Delete` 隐藏或恢复界面，已启用的状态条持续显示；支持中英文、配色与自定义背景，默认使用 Paper。
- 🔌 **实用内建插件**：坐标、实体透视、传送、移动速度、帧率与全局速度调整、剧情工具、自由飞行、姿态编辑与相机工具等功能按需启用，设置自动保存。
- 🌐 **第三方插件管理**：添加可信插件源，在游戏内浏览、安装和更新插件，支持停用与热重载。
- 🧩 **开放插件框架**：提供面向 Unity / IL2CPP 的纯 C ABI v1 SDK，插件无需依赖宿主源码，并可使用网页 API 与 WebSocket 服务。
- 🔍 **诊断与开发工具**：查看模块、内存与插件性能，使用 `cabbird-cli` 进行命令行诊断，使用 `cabbird-plugin` 校验和打包插件。

### 🔌 内建插件

内建插件默认关闭，在 **插件 > 已安装** 中按需启用。主要插件如下，详细说明见[内建插件](docs/user-guide/built-in-plugins.md)。

| 插件 | 作用 |
| --- | --- |
| Buff 管理 | 按名称和目标类型选择人物原生 Buff，查看效果、数值公式、作用对象与剩余时间，支持收藏、切人保留和单独停用 |
| **玩家坐标** | 显示当前受控玩家的世界坐标 |
| **状态条** | 显示帧率、1% Low、时间与 CPU/GPU/内存指标，支持六个屏幕位置与独立显示开关 |
| **实体透视** | 绘制实体方框与名称，支持分类和距离筛选 |
| **玩家传送** | 将当前受控玩家传送到指定坐标 |
| **实体传送** | 将选中的实体移到玩家身边或指定坐标 |
| **自定义 UID** | 自定义客户端界面上显示的 UID |
| **试用奇波** | 本地生成试用奇波，选择属性、因子、皮肤与预设，支持编队及骑乘 |
| **奇波家园** | 导出背包、种子、家园建筑与完整奇波资料，按规则筛选、分批放生并核对结果 |
| **稀有度扫描** | 扫描全地图野生奇波及稀有度，支持筛选、分组巡回、传送与符合条件目标的捕捉 |
| **SS_路线捕捉** | 附近、全图、补充图鉴与记录点四种模式，按族、进化线、系别规划路线，同时配置捕捉和杀戮名单 |
| **特殊奇波标记** | 扫描特殊奇波并显示原生引导图标，支持距离、时长和快捷键设置 |
| **倍攻** | 分别选择自己与两名联机队友的伤害倍攻 |
| **移动速度** | 调整角色与坐骑的移动速度 |
| **全局速度** | 缩放全局时间速度 |
| **帧率解锁** | 解锁帧率上限并关闭垂直同步 |
| **剧情工具** | 剧情跳过、自动播放与播放速度调整 |
| **自由飞行** | 按镜头方向移动，自由升降与悬停 |
| **无敌模式** | 通过管理页开关应用游戏原生无敌效果，无独立窗口 |
| **后台静音** | 游戏窗口不在前台时静音游戏音频，回到前台或停用插件时自动恢复 |
| **角色模型放大** | 放大或缩小当前受控角色的模型，支持滑块、精确输入与小键盘步进，可让相机随模型后退以保持屏幕大小 |
| **SS_自动石磨** | 把作物加工成面粉、薯泥、酱等，可按手动目标或黑白名单排队并自动领取产物 |
| **SS_自动捕捉** | 附近、指定全图、补充图鉴三种模式，捕捉名单和杀戮名单可同时指定，不含路线规划 |
| **必定暴击** | 调整受控玩家伤害的暴击随机值 |
| **无技能冷却** | 清除角色、奇波协同、坐骑技能与冲刺的冷却并恢复次数 |
| **反虚化** | 镜头贴近或掠过角色时保持模型可见，不再淡出 |
| **收集物** | 扫描当前大地图目标，逐个传送并执行原生收集交互 |
| **地图标记** | 按分类、地图与完成状态筛选探索点、奇波蛋和每日宝箱，支持传送、逐个交互与开启结果确认，停用时清理游戏 Lua 状态 |
| **自动解谜** | 调用原生方法处理解谜触发器、火坛、转盘、兜底、推箱子与拼图，可开启附近修理确认 |
| **自动拾取** | 按距离与 Action 分类筛选附近目标，执行原生交互 |
| **更好的动作** | 可视化 3D 骨骼姿态编辑，支持骨骼拖拽、双骨 IK、对称镜像、环绕相机与姿态导入导出 |
| **相机工具** | 调整额外视距与 FOV、自由相机及场景跟随加载，开发者模式下支持传送到相机位置 |
| **IL2CPP 导出** | 导出类型、方法与元数据，仅在开发者模式下显示 |

### 🌐 第三方插件

按 `Insert` 打开 **插件**：

| 页面 | 用来做什么 |
| --- | --- |
| **可用** | 浏览并安装插件 |
| **更新** | 查看和安装插件的新版本 |
| **已安装** | 启用、停用、重载或卸载插件 |
| **第三方插件** | 添加、停用或移除插件源 |

第三方插件默认关闭，运行包不预置插件源。在 **插件 > 第三方插件** 中启用并添加可信的 HTTPS 插件源，配置保存在 `Cabbird\plugin-repositories.json`。详见[配置参考](docs/user-guide/configuration.md#4-plugin-repositoriesjson)。

> [!WARNING]
> 第三方插件是运行在游戏进程中的原生 DLL。插件列表和插件包目前没有发布者签名；包结构与兼容性校验不能证明插件本身安全。只安装你信任的来源和作者提供的插件。

## 🚀 快速上手

> [!NOTE]
> 从[本仓库 Releases](https://github.com/2572769996/Cabbird/releases) 下载 `Cabbird-<版本>-runtime.zip` 完整运行包。完整解压后运行 `CabbirdLauncher.exe`；启动器需要管理员权限。不要只取出单个 EXE，也不要在压缩包里运行。

1. 打开启动器的 **启动** 页，选择对应客户端（日服选择日服），确认 **启动器目录** 指向对应官方启动器所在目录（日服为 `AZUPRO_JP_Gamelauncher.exe`，其他客户端为 `launcher.exe`），**游戏目录** 直接包含所选客户端的游戏 EXE（日服为 `AzurPromiliaJP.exe`）。路径不对时用右侧按钮重新选择。
2. 确认游戏已退出，点 **启动并附加**。启动器会启动所选客户端的官方启动器，等待新游戏进程并加载 Core，进程状态自动刷新。
3. 正常进入游戏，按 `Insert` 打开管理界面。
4. 在 **插件 > 已安装** 中选中并启用插件；第三方插件从 **可用** 安装，再回到 **已安装** 启用。
5. 按 `Delete` 可隐藏 Cabbird 窗口与普通叠加层，再按一次恢复，插件功能继续运行，已启用的状态条持续显示。

安装布局与更新步骤见[安装与部署](docs/user-guide/installation.md)。

### 同时使用 Cabbird 与 Kibo

1. 完整解压本账号维护的 [Kibo 运行包](https://github.com/2572769996/Kibo/releases)与 [Cabbird 运行包](https://github.com/2572769996/Cabbird/releases)。
2. 确认游戏已退出，打开 **Kibo 启动器**，在 **启动** 页勾选 **同时加载 Cabbird**，选择含 `CabbirdLauncher.exe` 与 `Cabbird/` 子目录的 Cabbird 运行包根目录，然后点击 **启动并双注入**。
3. 通过官方启动器进入游戏，无需再用 Cabbird 启动器重复附加。Kibo 默认菜单键为 `PageUp`，Cabbird 为 `Insert`，已保存的自定义键优先；若按键冲突，在各自启动器 **设置 → 启动设置** 中分开绑定。
4. 两边的功能开关和配置独立。飞行、移速、全局速度、帧率和自动交互等重叠功能优先只启用一边，避免重复修改相同游戏状态；Cabbird 的 `Delete` 仅控制自身界面。

### 从源码构建

```powershell
.\build.cmd
```

需要 Windows x64、Visual Studio 2022 C++ 工具链和 CMake 3.22+。`build.cmd` 使用 `windows-vs2022` 与 `windows-relwithdebinfo` 预设，产出运行包 `.build\windows-vs2022\game-package\`；`build.cmd package` 另外暂存 Tools 和 SDK，`build.cmd fixtures` 显式构建平台预览。详见[从源码构建](docs/developer-guide/building.md)。

### 自动构建与发布

[本仓库 GitHub Actions](https://github.com/2572769996/Cabbird/actions) 编译并上传运行包；推送 `vX.Y.Z` 格式的版本标签后，发布到[本仓库 Releases](https://github.com/2572769996/Cabbird/releases)。使用者下载 `runtime.zip` 完整运行包，SDK、命令行工具和调试符号按需下载。仅修改 Markdown 文档时跳过构建。

## 📚 文档

| 文档集 | 面向 | 内容 |
| --- | --- | --- |
| [📘 用户文档](docs/user-guide/README.md) | 使用者 | 安装、内建与第三方插件、配置和故障排查 |
| [🛠️ 开发者文档](docs/developer-guide/README.md) | 插件作者与框架贡献者 | 从源码构建、插件开发、架构和贡献流程 |
| [📑 API 参考](docs/api-reference/README.md) | 插件作者 | 纯 C ABI v1：生命周期、服务表、Manifest 与 capability |

项目级参考：[架构概览](docs/developer-guide/architecture.md)与 [`AGENTS.md`](AGENTS.md)。

## ❓ 常见问题

> [!TIP]
> 更多问题见[故障排查与 FAQ](docs/user-guide/troubleshooting.md)。

- **按 `Insert` 没反应？** 在启动器 **设置 > 启动设置** 修改主窗口快捷键；若用 `Delete` 隐藏过全部界面，再按一次恢复。
- **找不到 IL2CPP 导出？** 在游戏内 **设置 > 高级** 开启开发者模式。
- **“可用”里没有插件？** 到 **插件 > 第三方插件** 启用并添加可信插件源，再刷新目录。
- **插件加载失败？** 确认插件目录包含 `manifest.json` 和 `plugin.dll`；游戏更新后，依赖的 Profile 或服务可能需要重新适配，可在 **诊断** 中查看原因。
- **日志在哪？** 运行包的 `Cabbird\logs\cabbird-runtime.jsonl` 记录宿主与插件日志，`Cabbird\cabbird-platform.log` 记录界面与渲染问题。

## 💻 开发指南

- [从源码构建](docs/developer-guide/building.md) — 环境、构建预设、产物与发布打包
- [架构概览](docs/developer-guide/architecture.md) — 模块边界、线程域与生命周期
- [插件开发](docs/developer-guide/plugin-development.md) — SDK、Manifest、配置持久化与热重载
- [贡献指南](docs/developer-guide/contributing.md) — 工作流、ABI 约定与验证要求

仓库 [`examples/`](examples/README.md) 提供四个独立 SDK 示例：C 界面插件、Tick 计数、配置持久化和 Unity 实体检查。插件还可使用[本机网页 API](docs/api-reference/web.md)与 [WebSocket](docs/api-reference/websocket.md)连接外部界面。

## ❤️ 鸣谢

感谢 [CabbirdAP/Cabbird](https://github.com/CabbirdAP/Cabbird) 开发团队提供上游平台与 SDK，以及 [TrialKibo](https://github.com/2572769996/TrialKibo)、MapMarkers、RarityScan、HomeInventory / KiboRelease 等插件的原作者与贡献者。移植来源和许可说明随相应源码保留。

运行时或分发包使用以下开源组件，许可证全文见 [`NOTICE`](NOTICE) 与 `third_party/licenses/`：

- [Dear ImGui](https://github.com/ocornut/imgui) — 内嵌图形界面
- [MinHook](https://github.com/TsudaKageyu/minhook)（含 Hacker Disassembler Engine 32/64）— 函数 hook 与指令长度解码
- [nlohmann/json](https://github.com/nlohmann/json) 与 [JSON schema validator](https://github.com/pboettch/json-schema-validator) — JSON 解析与 Profile / Manifest Schema 校验
- [Noto Sans CJK](https://github.com/notofonts/noto-cjk) — 中英文 UI 字体
- [miniz](https://github.com/richgel999/miniz) — 插件包 ZIP 解析
