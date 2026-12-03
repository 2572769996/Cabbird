# 稀有度扫描（RarityScan）

扫描《蓝色星原：旅谣》整张地图上的野生奇波，显示稀有度并提供逐个传送的入口。

## 安装

1. 解压本包
2. 把整个 `RarityScan` 文件夹放进工具箱的 `plugins` 目录：
   ```
   <蓝原工具箱>\Cabbird\plugins\RarityScan\
       plugin.dll
       manifest.json
       locales\zh-CN.json
   ```
3. 编辑 `<蓝原工具箱>\Cabbird\config\plugin-enablement.json`，在 `plugins` 里加一行：
   ```json
   "cabbird.rarity-scan": true
   ```
   注意末尾的逗号。
4. 启动游戏，在游戏里按 `Insert` 打开工具箱

工具箱会检测到插件包变化并**自动加载**，不需要重启游戏。

## 用法

**扫描**：进游戏 → 打开稀有度扫描 → 点「扫描」

**自动遍历全图**：点「自动遍历全图」，插件会自动把角色传送到地图上尚未覆盖的区域，
服务器把该区域的数据发下来后自动重扫。重复几次就会把整张图走完。
（过程中不要操作角色，会打断传送。）

**筛选**：
- 「奇波稀有度分类」——按普通 / 异色 / 闪光 / 闪光异色 / 星彩 / 闪光星彩筛选
- 「按奇波名字搜索」——输入名字的一部分，列出所有带这个名字的奇波。**支持拼音**：输入 xiao 或 xfd 都能找到「小浮蝶」，输入 xingcai 能找到「星彩加杜」。
  覆盖层里打不出中文时，用下面的**名字方格**：点一下名字就等于搜索它，再点一下取消。
- 「同时显示已抓走的奇波」——默认关闭。被捕获的**稀有**奇波会被标记为「已完成」并隐藏。
  普通奇波一律显示为「野生」：服务器的「已结算」是怪组的状态，不代表某只奇波被抓走。
- 「只显示当前地图的奇波」——默认开启。游戏有三大地图（新芽山谷 / 弗利斯城邦 / 夏露露村），
  一次只加载一张，每张地图的坐标是分开的。

**传送**：表格里每行有一个「传送」按钮，把角色送到该奇波的世界坐标。
表格里的「地图」列写着这张图的名字（当前地图 / 新芽山谷 / 弗利斯城邦 / 夏露露村）。
**别的地图上的奇波传送按钮是灰的**——游戏一次只加载一张图，要去别的图得自己切过去再扫一次。

## 说明

- 插件**只读取**服务器的地图数据与配置表，不采集、不捕获、不修改任何游戏状态
- 稀有度来自服务器下发的怪物组同步数据（`EnemyGroupSync.SpecialType`），
  枚举值与游戏内一致：0 普通 / 1 异色 / 2 闪光 / 3 闪光异色 / 4 星彩 / 5 闪光星彩
- 传送坐标优先取静态地图表里大地图图标所在的位置
- 累积结果保存在 `<蓝原工具箱>\Cabbird\state\plugins\cabbird.rarity-scan\rarity-scan-cache.json`，重启后仍在
- 扫描过程有异常保护：读游戏内存出错时只会停止扫描，不会影响游戏运行
- 切到别的地图后重新扫描，那张图的奇波也会加进同一个列表里（按地图分开标记）

## 许可

本插件使用 Cabbird 的 SDK 头文件（AGPL-3.0-only），因此以 **AGPL-3.0-only** 授权。
`source/plugin.cpp` 是完整源码。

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
