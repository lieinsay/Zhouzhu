# 6068 地图河道接合核对

网页版岛群调试台漏掉了支流汇入干流的连接边。缺口首次出现在 `/api/island/data` 组装显示折线时。州渚三维场景读取的源河网仍保有该接合，M 地图则用地表栅格着色。

## 复现样本

- seed `42`，节点 `6068`，年份 `0`，第 `85` 日（暖季 4 月 2 日，大雨 `63.2 mm`）。游戏测点取当天 `07:30`。原生格距 `100 m`，支流 `2` 末点 `(行 714, 列 412)` 接干流 `0` 的第 `153` 个点 `(行 713, 列 412)`，下标从零开始。[测点原值](../extern/skyisle-gen/out/mellos-refactor/map-witness.json)
- 网页打开 `/island.html?run=seed42&node=6068&year=0&day=85&fly=714,412,8`。底图选「地形（晕渲 + 高程）」，开启「河 / 溪涧 / 湖」「河道矢量」和「季相与水情」，沿用默认示意线宽。`8 px/格` 相当于 `12.5 m/px`。截图取自本机操作台，视口 `1440 × 1000`。[网页截图](../extern/skyisle-gen/out/mellos-refactor/map-web-day85.png)

## 同一测点的来源与显示

| 环节 | 核对结果 |
| --- | --- |
| 源产物 | `rivers.json` 的 `segments[2]` 记 `down=0`、`join=153`，两个原始格心相距 `100 m`。`terrain.npz` 在这两格的岛号均为 `0`，河级分别为 `1` 和 `2`，地表类别均为 `7`，溪涧标志均为 `0`。网页版 `/api/island/raster` 在同两格返回相同值，抽稀倍数为 `1`。 [源产物](../extern/skyisle-gen/out/mellos-refactor/after-native/seed42/islands/6068) |
| 生成器本地预览 | `preview_main.png` 的绘制入口使用旧中心线清单，其中第 `82` 条线含这条连接边。该 PNG 展示固定河槽，沿每条线分别平滑。网页预览文件接口返回同一张 PNG。 [本地预览](../extern/skyisle-gen/out/mellos-refactor/after-native/seed42/islands/6068/preview_main.png) · [本地绘制](../extern/skyisle-gen/skyisle_gen/island/output.py#L325) |
| 网页转换与绘制 | `/api/island/data` 取出 `segments` 后，只用每段自己的 `pts` 组装 `lines`。支流的显示折线止于 `(714.5, 412.5)`，干流的汇合格心 `(713.5, 412.5)` 仍在另一条线里。以实际 HTTP 响应执行页面绘制，支流末点距干流最近笔画边缘 `11.44 px`。只在诊断内存中补入原有接点后，页面将两条线接到同一点，距离为 `0 px`。 [接口转换](../extern/skyisle-gen/skyisle_gen/web/server.py#L274) · [绘制测量](../extern/skyisle-gen/out/mellos-refactor/map-strokes.json) |
| 州渚导出、投影和三维河网 | `rivers.tsv` v2 保留 `2 → 0/153`，两格中心为游戏坐标 `(4950, -15850)` 和 `(4950, -15950)`，另存接合段弯点。`WorldRivers` 将干流接点追加到支流。无头运行正式剧情场景，在 `8 px/格` 下地图投影两点相差 `8 px`，往返误差 `0 m`。当天在接合弯点 `(4948.72, -15898.12)` 读得源河网水面宽约 `9.92 m`，流域径流指数 `8.365`。 [游戏接合](../src/world_river.cpp#L240) · [无头日志](../extern/skyisle-gen/out/mellos-refactor/map-game-host.log) |
| 州渚 M 地图的水色 | `WorldMap` 的底图由 `build_map_image` 生成。这两格已正确定址，仍按类别 `7` 的地表着色。底图用溪涧标志叠水色，亚格常年河的源中心线由三维河网使用。此处的 M 地图底色和网页矢量缺口分别来自两条绘制路径。 [地图底图](../src/world_map.cpp#L78) · [栅格着色](../src/map_image.cpp#L17) |

## 改前对照

生成器基线 `1a3cda0` 与 `b6ef043` 的此节点 `rivers.json`、`terrain.npz`、逐日天气和本地预览均逐字节一致。用锁定源码的接口处理器读取基线产物，返回的 `2480` 条折线与改后 HTTP 响应一致。因此该断接在重构前就可复现。原生导出的河网也逐字节一致。[改前产物](../extern/skyisle-gen/out/mellos-refactor/before/seed42/islands/6068) · [改后产物](../extern/skyisle-gen/out/mellos-refactor/after-native/seed42/islands/6068)

网页河道两项现有脚本和游戏无头测点通过。游戏 `source_rivers`、`world_rivers` 合跑前后均为 73 项、2 项失败，失败均来自 `world_rivers` 的年降水与河口位置旧期望。游戏核对覆盖读包、投影和水面查询，窗口像素对照仍待另验。[改前游戏检查](../extern/skyisle-gen/out/mellos-refactor/map-game-core-before.log) · [改后游戏检查](../extern/skyisle-gen/out/mellos-refactor/map-game-core-tests.log)

## 网页修复复验

生成器 `cb3dc74` 在组装折线时按 `down` 和 `join` 追加源接点。旧版中心线仍可读取，只有一个原生格的支流也能按源接点画出。重放上述第 85 日样本时，支流末点距干流笔画从 `11.44 px` 降到 `0 px`。同一次 HTTP 检查读回的源栅格测点、逐日天气和本地预览均与原样本一致。[修复后截图](../extern/skyisle-gen/out/mellos-followup/map-web-day85.png) · [绘制测量](../extern/skyisle-gen/out/mellos-followup/map-strokes.json)
