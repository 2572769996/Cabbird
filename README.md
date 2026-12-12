<div align="center">

<img src="./logo.png" alt="Cabbird" width="192" height="192" />

# Cabbird 菜鸡 · CarolBicsi 日服维护版

**《蓝色星原：旅谣》原生 C++ 插件平台 · 上游同步 · 日服适配 · 功能集成与优化**

[![Release](https://img.shields.io/github/v/release/CarolBcsi/Cabbird)](https://github.com/CarolBcsi/Cabbird/releases/latest)
[![Windows build](https://github.com/CarolBcsi/Cabbird/actions/workflows/windows.yml/badge.svg?branch=main)](https://github.com/CarolBcsi/Cabbird/actions/workflows/windows.yml)
![Platform](https://img.shields.io/badge/platform-Windows%20x64-0078D6)
![C++20](https://img.shields.io/badge/C%2B%2B-20-00599C)
[![License](https://img.shields.io/badge/license-AGPL--3.0--only-blue)](LICENSE)

[下载正式版](https://github.com/CarolBcsi/Cabbird/releases/latest) ·
[内建插件](docs/user-guide/built-in-plugins.md) ·
[安装与配置](docs/user-guide/installation.md) ·
[问题反馈](https://github.com/CarolBcsi/Cabbird/issues) ·
[上游项目](https://github.com/CabbirdAP/Cabbird)

</div>

本仓库由 **CarolBicsi（GitHub：[@CarolBcsi](https://github.com/CarolBcsi)）** 维护，基于 [CabbirdAP/Cabbird](https://github.com/CabbirdAP/Cabbird)，以日服使用为重点，整合上游更新、PR 和本地扩展，继续处理客户端适配、功能逻辑与性能问题。

当前维护集中在 Cabbird，运行时使用本项目的启动器、Core 与原生插件，不需要同时启动 Kibo。上游框架、插件作者及其他贡献者的署名予以保留；本分支的修改与日服维护记录在 Git 历史和相应插件中。

## 下载与更新

普通使用请选择 **[本仓库最新正式 Release](https://github.com/CarolBcsi/Cabbird/releases/latest)** 中的运行包：

| 附件 | 用途 |
| --- | --- |
| `Cabbird-<版本>-runtime.zip` | 启动器、Core、内建插件及所需资源，普通用户下载这一份即可 |
| `Cabbird-<版本>-sdk.zip` | 编写独立插件所需的公开 SDK |
| `Cabbird-<版本>-tools.zip` | 命令行诊断、插件校验与打包工具 |

完整解压运行包，再运行 `CabbirdLauncher.exe`。EXE 和旁边的 `Cabbird\` 目录需要放在一起。

启动器的版本检查和下载入口跟踪 **CarolBcsi/Cabbird** 的 Release。界面中标为“上游”的项目与社区链接仍指向原项目。Actions 中普通分支或手动测试构建提供测试产物，**`v*` 版本标签构建成功后才会自动发布正式 Release**。

更新常用安装时，退出游戏和启动器，使用新版程序及资源更新原目录，并保留 `CabbirdLauncher.json`、`Cabbird\cabbird.ini`、`Cabbird\cabbird-imgui.ini`、`Cabbird\config\`、`Cabbird\state\` 及自定义插件源。需要纯净测试时，将正式运行包解压到一个新的空目录，不混入旧设置或额外插件。

## 本分支的维护内容

- **上游功能与本地扩展整合**：以对应功能的上游实现为基础，同步仓库、PR 与后续修订，同时保留互补的本地功能
- **日服适配**：保留 CN / Global / Japan 客户端入口，重点维护日服的启动识别、Profile、运行时方法绑定与游戏数据
- **独立伤害控制**：分别设置自己与两名联机队友的伤害倍率，支持零伤害；怪物伤害也可调整，并分别选择对自己和队友是否生效
- **副本领奖**：设置优先领取倍率，依据本次副本允许的倍率和可用体力选择可领取档位，体力扣除交由游戏原生领奖流程处理
- **Buff 管理**：按名称、目标类别查找原生 Buff，查看效果与数值、收藏常用项，并在切换角色后继续应用已选设置
- **扫描与捕捉**：保留普通／稀有筛选、路线任务及特殊奇波强制刷新；扫描按帧分摊工作，减少集中扫描造成的停顿
- **家园与探索**：整合家园排班、放生保护、自动生产和购买，以及分类标记、收集巡回与多类别目标指引
- **使用与性能优化**：持久化用户设置，保留插件热重载，减少无操作时的输入轮询、隐藏界面开销和重复扫描

上述能力按插件启用，游戏更新后的兼容情况可在插件详情和诊断页查看。涂山小玉和米砂的专属造型使用 Lazarites 的[特殊宿舍服装](plugins/SpecialDormOutfit/README.md)，日服实机效果待验证。普通宿舍外穿仍可能出现衣物僵硬、穿模和脚部变形，同一角色只启用一种外观替换。

## 内建插件

当前源码构建包含 **50 个内建插件**，其中 **48 个面向普通使用，2 个仅在开发者模式下显示**。历史 Release 的数量以实际压缩包为准。插件默认停用，在 **插件 → 已安装** 中按需启用；部分插件窗口内另有功能开关。

| 分类 | 插件 |
| --- | --- |
| 捕捉与巡回 | 路线捕捉、抓工作奇波、首领巡回、稀有度扫描、特殊奇波标记 |
| 探索与收集 | 探索工具、地图标记、收集物、自动解谜、自动拾取 |
| 家园管理 | 奇波家园、家园奇波排班、家园自动化、自动购买 |
| 战斗与 Buff | 战斗工具、倍攻、Buff 管理、无敌模式、必定暴击、技能无冷却、保留一滴血 |
| 移动与传送 | 玩家传送、实体传送、移动速度、自由飞行、全局速度 |
| 角色与外观 | 外观工具、宿舍外观外穿、特殊宿舍服装、试用奇波、角色模型放大、自定义 UID |
| 镜头与姿态 | 相机工具、第一人称视角、更好的动作、反虚化 |
| 显示与性能 | 实体透视、野生奇波属性、探索雷达、状态条、帧率解锁、性能调整、后台静音 |
| 世界与剧情 | 世界工具、剧情工具 |
| 开发者工具 | IL2CPP 导出、Lua 脚本控制台 |

插件 ID、具体功能及原作者见 **[内建插件文档](docs/user-guide/built-in-plugins.md)**，包内的 `manifest.json` 是各插件版本与署名的依据。普通功能由原生 C++ 插件实现；开发者模式中的 Lua 控制台是上游保留的诊断工具。

### 第三方插件

在 **插件 → 第三方插件** 中管理插件源，在 **可用** 中安装，在 **更新** 中升级，再通过 **已安装** 启用或停用。源地址保存在 `Cabbird\plugin-repositories.json`，升级时保留已有配置。

运行包已包含上述内建插件，无需另行下载。第三方插件会在游戏进程中运行，请核对来源与作者。目录格式和配置方法见[配置参考](docs/user-guide/configuration.md#4-plugin-repositoriesjson)。

## 开始使用

1. 完整解压 `runtime.zip`，运行 `CabbirdLauncher.exe`，按系统提示授予管理员权限
2. 在启动页选择客户端；日服选择 **Japan**，游戏目录应包含 `AzurPromiliaJP.exe`
3. 默认直接启动游戏；需要先通过日服官方启动器更新时，关闭“直接启动游戏”，选择 `AZUPRO_JP_Gamelauncher.exe`
4. 确认游戏已退出，点击 **启动并附加**；经官方启动器启动时，再在官方启动器中进入游戏
5. 进入游戏后阅读并确认使用须知，按默认快捷键 **`Insert`** 打开管理界面，在 **插件 → 已安装** 中启用需要的插件

**`Delete`** 隐藏或恢复界面，不会停用插件。快捷键可在启动器设置中调整。完整步骤见[快速上手](docs/user-guide/quickstart.md)。

## 从源码构建

需要 Windows x64、Visual Studio 2022 C++ 工具链、Windows SDK 和 CMake 3.22+。首次配置会下载构建依赖。

```powershell
git clone https://github.com/CarolBcsi/Cabbird.git
cd Cabbird
.\build.cmd
```

Visual Studio 2022 下的运行包位于 `.build\windows-vs2022\game-package\`，启动器为其中的 `CabbirdLauncher.exe`。内建插件由同一次构建生成并安装，不需要逐个手动编译。

也可显式使用仓库标准预设：

```powershell
cmake --preset windows-vs2022
cmake --build --preset windows-relwithdebinfo
cmake --install .build/windows-vs2022 --config RelWithDebInfo --prefix .build/windows-vs2022/game-package --component GameRuntime
```

本地常用包直接从本地构建安装，保留已有配置；正式发布包由 GitHub Actions 从版本标签编译、打包并发布。构建选项、SDK 和工具包暂存方法见[构建与验证](docs/developer-guide/building.md)。

## 文档与反馈

| 入口 | 内容 |
| --- | --- |
| [用户文档](docs/user-guide/README.md) | 安装、配置、插件使用与故障排查 |
| [开发者文档](docs/developer-guide/README.md) | 构建、架构、插件开发与贡献流程 |
| [API 参考](docs/api-reference/README.md) | 纯 C ABI v1、宿主服务与插件合同 |
| [本分支 Issues](https://github.com/CarolBcsi/Cabbird/issues) | 反馈本分支的功能、兼容性与使用问题 |

反馈时请注明 **Cabbird 版本、客户端、插件名称、具体操作和完整报错**。宿主与插件日志位于 `Cabbird\logs\cabbird-runtime.jsonl`，界面与渲染日志位于 `Cabbird\cabbird-platform.log`；分享前移除个人路径、账号及其他敏感信息。

## 作者、来源与许可

- **本分支维护与日服适配**：CarolBicsi（[@CarolBcsi](https://github.com/CarolBcsi)）
- **上游框架与社区**：[CabbirdAP/Cabbird](https://github.com/CabbirdAP/Cabbird) · [上游 Discord](https://discord.gg/tfeh8QQ9Vy)
- **插件与功能贡献**：各插件保留原作者；本分支修改的插件在原署名后注明 CarolBicsi，详细来源见[插件作者与移植记录](docs/user-guide/built-in-plugins.md#作者与移植来源)和 Git 提交历史
- **第三方组件**：Dear ImGui、MinHook、nlohmann/json、JSON schema validator、miniz、Noto Sans CJK，许可与声明见 [`NOTICE`](NOTICE) 和 `third_party/licenses/`

本项目以 [GNU Affero General Public License v3.0（AGPL-3.0-only）](LICENSE) 分发，与游戏官方无隶属关系。使用时请遵守适用法律和游戏用户协议。
