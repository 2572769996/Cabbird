# 星结卡自动制作

由 Kibo PR20 移植的图像识别制作工具。Cabbird 运行包附带 `Cabbird/tools/automation/CabbirdAutomation.exe`，使用集成菜单时不需要安装 Python。

## 在 RouteCapture 中使用

在捕捉页开启自动制作并设置星结卡数量阈值，命令框留空即可使用随包程序。每轮结束且卡片数量低于阈值时，打开制作界面，选择精美的星结卡、MAX，点击开始生产四次后退出。

程序按游戏进程 PID 选择窗口，支持日文窗口标题。运行时保持游戏可见且位于前台；失去焦点会停止输入。关闭捕捉或按 End 会取消外部任务及其子进程。

自定义命令可包含 {result}（结果文件路径）。示例：

    "Cabbird/tools/automation/CabbirdAutomation.exe" --task craft --once --pid 1234 --result result.txt

## 从源码运行

在仓库根目录安装 tools/automation_requirements.txt 中的依赖，然后执行：

    py -3 tools/craft_bot/craft_bot.py --probe --pid 1234
    py -3 tools/craft_bot/craft_bot.py --once --pid 1234 --result result.txt

--probe 只截图和识别，不点击；--debug 保存步骤截图。未传 --pid 时按 AzurPromilia 标题查找窗口。

## 模板与日服适配

templates 包含卡片、石头材料、MAX、开始生产和关闭图标。精美和奇特的卡片图标相同，通过右侧石头材料区分。开始生产按钮支持模板及形状识别。

画面归一到 1920×1080，建议 16:9 和默认 UI 缩放。日服实际模板匹配效果仍需在游戏内确认；游戏和工具需要相同权限等级。
