# 6068 河谷实机漫游

双击启动文件即可从原出生点进入《舟渚》自由漫游。开局面朝西方，源天气为第 85 天早上 7:30 的大雨。三个入口分别载入各自实测的水量。[6068 开局暴雨](../../build/river-roam-6068-lake-shores/6068-开局暴雨.cmd) · [平水](../../build/river-roam-6068-lake-shores/6068-平水.cmd) · [枯水](../../build/river-roam-6068-lake-shores/6068-枯水.cmd)

| 操作 | 效果 |
|---|---|
| WASD、鼠标 | 步行、转动视角 |
| F3 | 切换飞行。空格上升、Ctrl 或 C 下降，Shift 加速 |
| M | 打开岛群地图 |
| Alt+1 / Alt+2 / Alt+3 | 在当前地点切换开局暴雨、平水、枯水，载入后恢复位置和朝向 |
| F6 | 打开时间与天气面板。数字键选天气，0 恢复自动，方向键拨时间，P 暂停或继续。F4 切换快进。 |

手动拨钟和调天气时，河湖继续展示所选时刻的水量。看暴雨中的地形时，可以按 F6、1 调晴，再按 F6 收起面板。按 Alt+1 即可回到原时刻的雨和水位。

脚下有水、且源断面能确定流向时，水深后会显示流速（米/秒）。试玩用各边的过水面积和实际流量还原流速，水纹按这个方向移动。开局钟点停住时仍能看见水流。波纹的幅度受水深约束，薄水上以透出的土石和湿面反光为主。

带有岩土记录的试玩按地貌生成的露岩和沉积物份额给地面上色。涨水时能透过浅水看到原先脚下的地面。水下深浅按光程连续过渡。地形碰撞仍取源高程。

平水取首年流量居中的第 152 天正午，枯水取最枯连续 30 天的中点，即第 371 天正午。每次漫游的世界钟停在相应实测时刻，角色与碰撞照常运行。出生岛的床面和水位使用 456,922 个源三角形，岛群地图与三档远景高程也按源数据更新。一个缺少相邻陆地三角形的岸缘像元取同次生成的百米源高程。周边岛屿沿用各自的河网。植被、聚落和资源点沿用剧情包，独立试玩使用自己的存档目录。

## 当前湖岸与出生谷

坡面薄水的闪片、岸边方块和湖中石脊的梳齿已在四个报告机位复核。原尖顶的岩层用两份独立初态校正，再重算地形。当前开局该点在水下约 5.75 米，邻近仍有露岩。用更细的网格独立重算，岩顶同高，周围的沉积物与水面可使它暂时露出。[四个原机位对照](../../docs/water-evidence/20261126-world-shores/four-sites.jpg) · [岩层修正前后](../../docs/water-evidence/20261126-world-shores/outcrop.jpg)

平水时原断面宽约 65 米，最深 5.87 米。离出生点最近约 614 米处，沿同一河谷有约 325 米连续深过 3 米，主要靠湖口托水。最枯 30 个正午，两个原潭位都与主河相通，共用的蓄水区留有约 16.35 万立方米。全星球 8000 个岛群已逐群检查源数据，另有 10 群做了实际湖岸几何核对。[真实开局画面](../../docs/water-evidence/20261126-world-shores/opening-game.png) · [现场量测](../../docs/water-evidence/20261126-world-shores/README.md)

## 11 月 25 日的高滩记录

在玩家第二张截图的位置（东 24.11、南 −32.25 公里）往坡下看，能看到上方的过水浅滩和下方的山湖。开局暴雨中，旧版一片 150 × 80 米的高滩上有 9764 平方米铺着 5～20 厘米深的水。按水流能带走多少新来砂砾重算地形后，这片浅水缩到 3301 平方米，原先 12 厘米深的高处测点露地，坡下原测点还有约 9.85 米水。[同机位修正前](../../docs/archive/evidence/water-evidence/20261125-terrace-repair/before.png) · [修正后](../../docs/archive/evidence/water-evidence/20261125-terrace-repair/after.png) · [沿坡剖面](../../docs/archive/evidence/water-evidence/20261125-terrace-repair/section.png)

平水时，原出生断面宽约 66 米、最深约 6 米。沿同一河谷向西约 0.9 公里，有约 419 米连续深过 3 米，深度主要靠湖口蓄水。最枯 30 个正午，两处原潭位都通过水面与主河相通，镜头前的老潭位是过水浅滩，较深的潭留有约 17 万立方米。重新细分地貌网格会改变松沙岸的位置。[现场量测与误差](../../docs/archive/evidence/water-evidence/20261125-terrace-repair/README.md)

游戏中三个水情各抽查 20 处地面和水深，并核对步行、飞行和原地调天气。下列三幅图使用原出生镜头。[开局实景](../../docs/archive/evidence/water-evidence/20261125-terrace-repair/opening-game.png) · [平水实景](../../docs/archive/evidence/water-evidence/20261125-terrace-repair/normal-game.png) · [枯水实景](../../docs/archive/evidence/water-evidence/20261125-terrace-repair/dry-game.png)

## 上一版的暴雨坡面记录

旧版把坡上流过的几毫米雨水画成一小片片水平水面，水集中到了每个三角形最低的一角。隐藏水面后，玩家报告的两处地面都连续。修正版根据水实际流过的边和坡度，让薄水贴着坡面，湖盆积水仍按实测水位绘制。出生谷平水时连续深过 3 米的 269.5 米河段已逐面核对。三种水情里，每个单元恢复的水量与源值相差均小于 5 微升。[地形、水量与实机核对](../../docs/archive/evidence/water-evidence/20261125-slope-runoff/evidence.json)

| 游戏中的坐标（东、南，公里） | 开局当天早上 7:30 的实机画面 |
|---|---|
| 24.21，−32.23 | [修正前](../../docs/archive/evidence/water-evidence/20261125-slope-runoff/A-baseline.png) · [修正后](../../docs/archive/evidence/water-evidence/20261125-slope-runoff/A-fixed.png) |
| 23.93，−32.23 | [修正前](../../docs/archive/evidence/water-evidence/20261125-slope-runoff/B-baseline.png) · [旧版仅隐藏水面](../../docs/archive/evidence/water-evidence/20261125-slope-runoff/B-baseline-ground.png) · [修正后](../../docs/archive/evidence/water-evidence/20261125-slope-runoff/B-fixed.png) |

## 重新准备

本机需有本次登记的初始岩面、演化床面、实际天气、三个水情快照，以及按 Rider 配置编好的当前游戏扩展。在生成器目录运行以下命令。导出使用三份实测水情，核对岩层、沉积物、地下通道和天气的指纹，并逐个单元比对画出来的水量和相邻水面。[当前试玩的来源记录](../../docs/water-evidence/20261126-world-shores/playable-sources.json)

```powershell
& "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe" -X utf8 ../../tools/river-roam/prepare.py
```

先前的整岛成谷与汇流对照保留在[原出生谷的地形研究](../../docs/archive/reports/REGIONAL-RIVER-VALLEYS-20261124.md)。
