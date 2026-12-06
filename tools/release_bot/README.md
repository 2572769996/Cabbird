# 奇波自动放生

由 Kibo PR20 移植的图像识别放生工具。Cabbird 运行包附带 `Cabbird/tools/automation/CabbirdAutomation.exe`，使用集成菜单时不需要安装 Python。

## 在 RouteCapture 中使用

在捕捉页开启自动放生，设置仓库数量阈值及放生资质，命令框留空即可使用随包程序。默认只选择 t1、t2；t1 至 t5 对应从低到高五档资质。请先核对筛选设置。

程序按游戏进程 PID 选择窗口，支持日文窗口标题。运行时保持游戏可见且位于前台；失去焦点会停止输入。关闭捕捉或按 End 会取消外部任务及其子进程。

自定义命令可包含 {result}（结果文件路径）和 {talents}（逗号分隔的资质）。示例：

    "Cabbird/tools/automation/CabbirdAutomation.exe" --task release --once --pid 1234 --result result.txt --talents t1,t2

## 从源码运行

在仓库根目录安装 tools/automation_requirements.txt 中的依赖，然后执行：

    py -3 tools/release_bot/release_bot.py --probe --pid 1234
    py -3 tools/release_bot/release_bot.py --once --pid 1234 --result result.txt --talents t1,t2

--probe 只截图和识别，不点击。--debug 保存步骤截图。未传 --pid 时按 AzurPromilia 标题查找窗口。

独立监听日志仍可使用 --auto-log <kibo.log>；--catch-toggle-key f8 可在独立自动模式开始、结束时切换捕捉热键。RouteCapture 集成调用无需日志监听或该热键参数。

## 模板与流程

打开奇波小屋后，进入放生和快速选择，重置筛选、选择所有小屋及资质，确认筛选后确认放生并退出。必须识别到筛选及最终确认按钮才会继续，失败返回 fail；RouteCapture 对运行失败暂停一分钟再重试。

templates 中包含放生、快速选择、重置、所有小屋、五档资质和确认图标。画面归一到 1920×1080，建议 16:9 和默认 UI 缩放。图标识别已按日服窗口定位适配，日服实际模板匹配效果仍需在游戏内确认。游戏和工具需要相同权限等级。
