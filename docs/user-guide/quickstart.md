# 快速上手

本页适用于 **CarolBicsi 维护的 Cabbird 日服分支**。先从[本仓库正式 Release](https://github.com/CarolBcsi/Cabbird/releases/latest)下载 `Cabbird-<版本>-runtime.zip`，完整解压后再运行。

## 1. 确认运行包完整

启动器 `CabbirdLauncher.exe` 应与 `Cabbird\` 目录放在一起，后者包含 Core、内建插件、兼容资料和资源。不要只复制 EXE，也不要直接在压缩包中启动。

从源码构建的用户运行 `build.cmd` 后，Visual Studio 2022 下的完整运行包位于 `.build\windows-vs2022\game-package\`。目录结构见[安装与部署](installation.md)。

## 2. 选择客户端和游戏目录

1. 打开 `CabbirdLauncher.exe`，按系统提示授予管理员权限
2. 在启动页选择 **CN / Global / Japan**；日服选 **Japan**
3. 选择游戏目录；日服目录应直接包含 `AzurPromiliaJP.exe`，国服或国际服应包含 `AzurPromilia.exe`
4. “直接启动游戏”默认开启；需要通过官方启动器更新或启动时，关闭此项，选择对应的官方启动器，日服为 `AZUPRO_JP_Gamelauncher.exe`

不同客户端的游戏目录分别保存。日服尚未安装完成时，先通过日服官方启动器下载游戏，再回到 Cabbird 刷新进程状态和游戏目录。

## 3. 启动并附加

确认游戏已退出后，点击 **启动并附加**。Cabbird 会启动游戏、等待新进程并加载 Core。

若关闭了“直接启动游戏”，Cabbird 会先打开官方启动器，需要再在官方启动器中启动游戏。进程状态会自动刷新，也可手动刷新。

## 4. 打开管理界面

每次启动后先阅读并确认使用须知。首次需要向下滚动阅读完正文，在底部完成确认后进入界面。

- **`Insert`**：打开或关闭主窗口
- **`Delete`**：隐藏或恢复全部 Cabbird 界面，插件继续运行，已启用的状态条继续显示

快捷键可在启动器设置中调整。

| 页面 | 用途 |
| --- | --- |
| **插件** | 浏览、启用、停用、重载和更新插件，管理第三方插件源 |
| **诊断** | 查看运行时状态、兼容资料、插件性能和日志 |
| **设置** | 调整界面、输入、语言、更新与开发者模式 |

## 5. 启用需要的插件

1. 打开 **插件 → 已安装**，选择需要的插件，例如 **状态条**
2. 点击 **启用**；部分插件还需要在自己的窗口中打开功能开关
3. 根据需要调整功能和快捷键，设置由宿主保存
4. 不再需要时，在插件管理器中停用；关闭插件窗口不会停止其功能

当前包包含 44 个内建插件，其中 IL2CPP 导出和 Lua 脚本控制台仅在 **设置 → 高级 → 开发者模式** 开启后显示。完整功能、原作者与使用方式见[内建插件](built-in-plugins.md)。

## 6. 更新与排错

普通更新从[本仓库正式 Release](https://github.com/CarolBcsi/Cabbird/releases/latest)获取运行包，保留已有配置后更新程序和资源。需要纯净测试时，将正式运行包解压到新的空目录。具体步骤见[安装与部署](installation.md#5-升级与卸载)。

界面未出现、插件显示不可用或功能失败时，先查看插件详情和 **诊断**，记录完整原因：

- `Cabbird\logs\cabbird-runtime.jsonl`：宿主与插件运行日志
- `Cabbird\cabbird-platform.log`：界面与渲染日志

向[本分支反馈](https://github.com/CarolBcsi/Cabbird/issues)时，提供版本、客户端、插件、操作步骤与完整报错，并移除个人路径、账号等敏感信息。其他问题见[故障排查](troubleshooting.md)。

开发者需要在独立窗口预览管理界面时，参照[构建与验证](../developer-guide/building.md)显式构建平台预览工具。
