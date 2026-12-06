# RouteCapture

完整移植自 [LA-Sakuya/Cabbird](https://github.com/LA-Sakuya/Cabbird/commit/5b90939a978b4a2413ee30f29d06a072fdb7e6b5) 的 `AzurPlugins`，作者 Azur，版本 0.3.11，许可 AGPL-3.0-only，参见仓库根目录 LICENSE。

保留作者四种遍历模式、捕捉和杀戮双名单、路线规划、手动点位、轮次等待、星结卡设置、诊断和历史记录。`capture.cpp` 来自作者共享 Capture 实现，`plugin.cpp` 选择 RouteCapture 分支；`common/` 为其托管调用、Lua、贴地传送和点位目录实现。

0.3.11 同步物种 ID 与跨语言名单匹配、完整分帧路线扫描、可调扫描预算与间隔、落地等待、1–64 段攻击、运行时隐藏伤害数字并在停止后恢复、实体缓存和性能日志。重新规划路线时立即替换旧轮次，全图杀怪记录已处理目标并复查存活状态。

`assets/lua/` 和 `assets/data/kibo_points.tsv` 是发布输入，CMake 自动嵌入相同内容并打包。根目录 `build.cmd` 一次构建全部插件，不需要额外仓库或游戏 dump。表含作者提供的 2142 个点位、171 个物种，保留原始日服名称和进化线推导数据。

移植中补齐日服空名称的敌人表回退、未知图鉴筛选与 0 次捕捉确认、特殊个体补投和只记录语义，修正点位过滤和分帧扫描等待；图鉴读取遵守同一可调扫描预算，预检不把未加载的空实体列表判成已知空站。旧传送锁失效后取消传送，注册表星结卡缓存改在 Worker 刷新，配置由宿主保存。

开发工具：`tools/check_lua.py` 使用从游戏目录复制出的 xLua 检查语法；`tools/locale_keys.py` 检查本地化键；`tools/gen_kibo_points.py` 保留作者的原始 `AzurPromiliaData/apc` 生成入口，普通构建不执行生成器。作者的跨插件 locale 同步脚本只服务原仓库的 Farm/Capture 多变体布局，此处使用单一 `locales/`，由标准打包助手同步。
