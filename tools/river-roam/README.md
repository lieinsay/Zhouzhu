# 6068 河谷实机漫游

进入 `build/river-roam-20261125`，双击 `6068-开局暴雨.cmd`。试玩使用《舟渚》的剧情场景、角色、地面碰撞和天气。默认在原出生点面朝西方，开局是源天气第 85 天早上 7:30。

| 操作 | 效果 |
|---|---|
| WASD、鼠标 | 步行、转动视角 |
| F3 | 切换飞行。空格上升、Ctrl 或 C 下降，Shift 加速 |
| M | 打开岛群地图 |
| Alt+1 / Alt+2 / Alt+3 | 在当前地点切换开局暴雨、平水、枯水，载入后恢复位置和朝向 |

平水取首年流量居中的第 152 天正午，枯水取最枯连续 30 天的中点，即第 371 天正午。每次漫游的世界钟停在相应实测时刻，角色与碰撞照常运行。出生岛的床面和水位使用 456,922 个源三角形，岛群地图与三档远景高程也按源数据更新。一个缺少相邻陆地三角形的岸缘像元取同次生成的百米源高程。周边岛屿沿用各自的河网。植被、聚落和资源点沿用剧情包，独立试玩使用自己的存档目录。

## 重新准备

本机需有 11 月 24 日实测保留的大型岩土网格、天气、三个水情快照，以及按 Rider 配置编好的当前游戏扩展。在生成器目录运行以下命令。导出会核对归档散列，并把整岛裁切后的水面体积与源库存比对。

```powershell
& "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe" -X utf8 ../../tools/river-roam/prepare.py
```

试验范围和源数据说明见[整岛汇流和原出生谷实测](../../docs/REGIONAL-RIVER-VALLEYS-20261124.md)。

实机核对覆盖三种水情各 18 处源地面与水深、上游与下游三处地块碰撞、角色步行和约 240 米的连续飞行。切换前后保留同一剧情场景及角色位置。[开局实景](../../docs/water-evidence/20261125-regional-roam/opening-game.png) · [平水实景](../../docs/water-evidence/20261125-regional-roam/normal-game.png) · [枯水实景](../../docs/water-evidence/20261125-regional-roam/dry-game.png) · [实机回读及来源散列](../../docs/water-evidence/20261125-regional-roam/game-readback.json)
