# 稀有度扫描（RarityScan）

扫描《蓝色星原：旅谣》整张地图上的野生奇波，显示稀有度，并提供逐个传送和捕捉操作。

## 安装

1. 解压本包
2. 把整个 `RarityScan` 文件夹放进工具箱的 `plugins` 目录：
   ```
   <蓝原工具箱>\Cabbird\plugins\RarityScan\
       plugin.dll
       manifest.json
       locales\zh-CN.json
       assets\map-data.json
   ```
3. 编辑 `<蓝原工具箱>\Cabbird\config\plugin-enablement.json`，在 `plugins` 里加一行：
   ```json
   "carolbicsi.rarity-scan": true
   ```
   注意末尾的逗号。
4. 启动游戏，在游戏里按 `Insert` 打开工具箱

工具箱会检测到插件包变化并**自动加载**，不需要重启游戏。

## 用法

**扫描**：进游戏 → 打开稀有度扫描 → 点「扫描」

**扫描快捷键**：点扫描按钮旁的按键按钮绑定快捷键，窗口关闭时也能扫描。`Backspace` 清除绑定，`Esc` 取消，默认不绑定。

**扫描全图**：自动传送到各个区域，等待加载并重扫；「只扫还没读到的组」用于补漏。扫完返回原位置。期间切换地图或角色会停止遍历。

**清空地图记录**：移除已有点位后重新扫描，适合游戏更新改变出生位置后使用。

**筛选**：
- 「奇波稀有度分类」——按普通 / 异色 / 闪光 / 闪光异色 / 星彩 / 闪光星彩筛选
- 「按奇波名字搜索」——输入名字的一部分，列出所有带这个名字的奇波。**支持拼音**：输入 xiao 或 xfd 都能找到「小浮蝶」，输入 xingcai 能找到「星彩加杜」。
  覆盖层里打不出中文时，用下面的**名字方格**：点一下名字就等于搜索它，再点一下取消。
- 「显示已结束的遭遇」默认关闭。服务器已结算的怪组、服务器明确不可见的成员与已确认捕捉成功的成员会被标记为已结束并隐藏。仅未加载或不在现场不代表已结束。
  现场有效实体显示为「现场发现」，服务器记录显示为「待现场确认」，恢复的历史点位需要重新扫描确认。
- 「只显示当前地图的奇波」——默认开启。游戏有三大地图（新芽山谷 / 弗利斯城邦 / 夏露露村），
  一次只加载一张，每张地图的坐标是分开的。

「优先未抓满」会把图鉴经验次数尚未达到上限的奇波排在前面；次数与上限来自当前客户端游戏表和捕捉记录。点击状态、来源、地图或进度列标题可筛选该列。

**传送**：表格里每行有一个「传送」按钮，把角色送到该奇波的世界坐标。
表格里的「地图」列写着这张图的名字（当前地图 / 新芽山谷 / 弗利斯城邦 / 夏露露村）。
**别的地图上的奇波传送按钮是灰的**——游戏一次只加载一张图，要去别的图得自己切过去再扫一次。

**捕捉**：当前地图的目标行提供「捕捉」按钮。先在插件顶部选择持有的捕捉卡。点击后，插件会在目标坐标 25 米范围内确认活体奇波的种类、稀有度、UUID 和距离，再使用所选卡片依次申请卡片、提交捕捉并确认结算。目标在申请卡后发生变化时会退还未使用的卡。协议编号从当前客户端的 `CSProtoIDType` 元数据按消息名读取，捕捉、结算和退款状态由 C++ 管理，日服不依赖中服固定编号。

## 说明

- 地图扫描读取服务器数据与配置表。捕捉只在用户点击目标行的「捕捉」按钮后进行
- 稀有度来自服务器下发的怪物组同步数据（`EnemyGroupSync.SpecialType`），
  枚举值与游戏内一致：0 普通 / 1 异色 / 2 闪光 / 3 闪光异色 / 4 星彩 / 5 闪光星彩
- 传送保存所选目标的世界、对象与成员身份。目标已加载时刷新实际坐标，未加载时使用出生点配置。地图资源中的敌人配置 ID 经当前客户端表转换为奇波 ID
- 随包 `assets/map-data.json` 提供各组成员的出生位置，稀有度与完成状态以当天服务器和现场数据为准
- 点位按地图、对象和服务器成员索引区分，旧版逐成员缓存会迁移；跨日保留坐标并重新确认稀有度与完成状态
- 日服成员创建数据通过完整类型名与字段元数据读取，不依赖固定字段偏移
- 累积结果保存在 `<蓝原工具箱>\Cabbird\state\plugins\carolbicsi.rarity-scan\rarity-scan-cache.json`，重启后仍在
- 扫描过程有异常保护：读游戏内存出错时只会停止扫描，不会影响游戏运行
- 切到别的地图后重新扫描，那张图的奇波也会加进同一个列表里（按地图分开标记）

## 许可

本插件使用 Cabbird 的 SDK 头文件（AGPL-3.0-only），因此以 **AGPL-3.0-only** 授权。
`plugin.cpp` 是完整源码，可通过仓库的 Windows CMake 预设构建。

Copyright (C) 2025 RarityScan contributors

This program is free software: you can redistribute it and/or modify it under
the terms of the GNU Affero General Public License as published by the Free
Software Foundation, either version 3 of the License, or (at your option) any
later version.

This program is distributed in the hope that it will be useful, but WITHOUT ANY
WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A
PARTICULAR PURPOSE. See the GNU Affero General Public License for more details.

You should have received a copy of the GNU Affero General Public License along
with this program. If not, see <https://www.gnu.org/licenses/>.
