# RouteCapture

完整移植自 [LA-Sakuya/Cabbird](https://github.com/LA-Sakuya/Cabbird/commit/5b90939a978b4a2413ee30f29d06a072fdb7e6b5) 的 `AzurPlugins`，作者 Azur，许可 AGPL-3.0-only，参见仓库根目录 LICENSE。

保留作者四种遍历模式、捕捉和杀戮双名单、路线规划、手动点位、轮次等待、星结卡设置、诊断和历史记录。`capture.cpp` 来自作者共享 Capture 实现，`plugin.cpp` 选择 RouteCapture 分支；`common/` 为其托管调用、贴地传送和点位目录实现。

## 原生化

路线扫描、捕捉、杀戮、挖矿、放生和制卡全部以 C++ 执行，通过 `cabbird.unity.il2cpp` 与 `xlua_values.hpp` 读取游戏数据，不再依赖 Lua 状态机或外部命令。

- `native_route.hpp`：路线、扫描、捕捉、杀戮与单次捕捉上限。
- `native_mining.hpp`：等待刷新时的挖矿。
- `native_upkeep.hpp`：放生与制卡。规则与原 Lua 状态机逐条一致：
  - 只处理本次开始运行后新进仓库的奇波；
  - 已锁定、游戏标记不能放生、闪光/异色/星彩、稀有种（`petrare >= 8`）、已绑角色、在岗（家园/牧场/展示台/坐骑轮盘）、已喂果子、任一资质达到 S 及以上的奇波一律保留；
  - 资质还没读到的先等，最多等 30 秒；
  - 一组最多 10 只、同时只有一个请求在路上，服务器返回 10557 时把每组数量减半并让这批重试；
  - 制卡走 `L_ProductManager` / `L_ProductStore` 的快速生产，配方未解锁或材料不足时跳过并说明原因。
- `reward_mute.hpp`：放生请求在路上和回包后 2 秒内拦掉 `WorldAdapter.showRewards`，避免奖励窗口弹出。
- `toast_filter.hpp`：捕捉期间静音游戏飘字。

「仅预览」打开后只判断并报告，不向游戏发送任何请求。

`assets/lua/` 保留原作者的 Lua 源码作为参考实现和移植依据，`assets/data/kibo_points.tsv` 与 `assets/cards/*.png` 是发布输入，CMake 自动嵌入相同内容并打包。根目录 `build.cmd` 一次构建全部插件，不需要额外仓库或游戏 dump。表含作者提供的 2142 个点位、171 个物种，保留原始日服名称和进化线推导数据。

移植中补齐日服空名称的敌人表回退、未知图鉴筛选与 0 次捕捉确认、特殊个体补投和只记录语义，修正点位过滤和分帧扫描等待；图鉴读取遵守同一可调扫描预算，预检不把未加载的空实体列表判成已知空站。旧传送锁失效后取消传送，注册表星结卡缓存改在 Worker 刷新，配置由宿主保存。

开发工具：`tools/check_lua.py` 使用从游戏目录复制出的 xLua 检查参考 Lua 语法；`tools/locale_keys.py` 检查本地化键；`tools/gen_kibo_points.py` 保留作者的原始 `AzurPromiliaData/apc` 生成入口，普通构建不执行生成器。
