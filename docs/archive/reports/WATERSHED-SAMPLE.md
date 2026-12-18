# 完整流域水域样板工具

这是复核稿8.12/8.13的4398、6068实验入口。生成器计算水量和几何；生产 `GroupWorld` 读取同一份床面/水位，仅在隔离包中查看。默认世界、正式开局、存档和全行星未替换。实验存在成因、三维物料账和水力未收敛项，不等于正式生成算法已经验收。

## 输入与边界

- 岛屿宏观尺度、掩膜、源气候输入保持；原生地形仍为100m。20万年地表窗口只计原来接受的剥蚀，不额外叠加侵蚀年数。
- 分散断块是受既有拱形、盖层厚度和角度约束的明确运动学初态先验，尚不是已验证的断裂应力史；没有湖数、面积、深度配额。
- 河槽采用既有剥蚀量、有限松散层及源岸坡参数的亚格闭合。原生格间与断面之间的重建不是新增细尺度地貌演化。断面一维体积闭合不能替代三维岩沙守恒；当前拼接有这一缺口。
- 湖的面积/体积来自实际PL三角形湖底，径流按控制面交叠分摊，湖口按真实边线积分出流。湖控制面优先，河槽不能在还原时另切穿坝口。
- 6个真实生成气象年，前3年预热、后3年评估。空湖/满湖初态对照；漏水是材料先验和单位向下水力梯度情景，另跑0.1/10倍包络，不把它称为实测渗透率。地下转出与地表出岛分别记账，尚未求解湖漏水的瞬态回流。
- 平水截图取主河出口后三年P50最接近的真实日期；枯水取最低30日平均流量窗中点。湖的最低储量另在全部评估日中量测，日期可能不同，不能把最低值冒充截图当天储量。

参数、限制及原理见生成器 [DATA-GUIDE 第七节](../extern/skyisle-gen/docs/DATA-GUIDE.md)；本轮能力判断由实际测量和画面另行记录。

## 重现

从项目根运行，使用生成器专用venv。示例输出在被忽略的 `build/watershed-20261104/`，不在游戏正式数据目录生成。

```powershell
$watershedPython = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$sampleRoot = 'build/watershed-20261104'
& $watershedPython tools/watershed-capture.py --output $sampleRoot --mode baseline --weather
& $watershedPython tools/watershed-capture.py --output $sampleRoot --mode budget
# 初态及消融按需分别加 --initial 或 --mode no-extension。
& $watershedPython tools/watershed-seasons.py --input "$sampleRoot/budget" --node 4398
& $watershedPython tools/watershed-seasons.py --input "$sampleRoot/budget" --node 4398 --initial 1
# 同样对6068执行，另以 --seep-scale 0.1 和10做漏水包络。
& $watershedPython tools/watershed-sample.py --input "$sampleRoot/budget" --node 4398
& $watershedPython tools/watershed-sample.py --input "$sampleRoot/budget" --node 6068
& $watershedPython tools/watershed-package.py --input "$sampleRoot/budget" --node 4398 --output "$sampleRoot/packages"
& $watershedPython tools/watershed-package.py --input "$sampleRoot/budget" --node 6068 --output "$sampleRoot/packages"
```

`watershed-sample`在完整源水路上保留所有入选流域的站点及失败状态。河流、湖与岩溶不得按画面需要相互替代。只有源输入和断面源码摘要一致的缓存才可复用；改变来水、材料、源地形后必须重算。大量断面按128站一批调用C++，Python只组织输入、产物和统计。

## 同版游戏检查

按 [Rider约定](BUILD-RIDER.md) 构建 `zhouzhu` 与 `zhouzhu_core_tests`，核对实际MSVC依赖前缀后使用对应语言。随后：

```powershell
& $watershedPython tools/watershed-view.py --package "$sampleRoot/packages/4398/normal" --output "$sampleRoot/game/4398-normal-headless"
# --pixels沿用屏外GPU流程；不显示可见窗口。按同一DLL顺序检查两节点的normal/dry。
& $watershedPython tools/watershed-view.py --package "$sampleRoot/packages/4398/normal" --output "$sampleRoot/game/4398-normal-gpu" --pixels
& $watershedPython tools/watershed-check-game.py --source "$sampleRoot/budget" --package "$sampleRoot/packages/4398/normal" --game "$sampleRoot/game/4398-normal-gpu"
& $watershedPython tools/watershed-report.py --input "$sampleRoot/budget" --output "$sampleRoot/report"
& $watershedPython tools/watershed-volume-audit.py --input "$sampleRoot/budget" --node 4398 --spacings 10 5 2.5
```

游戏入口为 `res://tests/watershed_view.gd`，实际使用生产地形、网格、碰撞、水面着色器及 `Atmosphere`；使用该次天气数据和当天正午，不覆盖晴天、不固定有利流量。相机只用于观察源位置。等待全部目标地形/水面任务完成后才截图，缺块画面拒绝验收。每次保留退出码、超时、DLL及包文件SHA和床面/水位/碰撞回读。图上明确标注诊断样板尚未通过生成验收。

这是逐日核心结果的两个游戏状态快照。尚未接入运行时完整季节水位切换；未生成的聚落、NPC与资源点不在隔离场景补造。它能检验同版还原，不充当完整剧情开局或水域生态验收。

`zhouzhu_core_tests.exe watershed_view dev_manual source_rivers world_lakes terrain_tiles` 检查表示及默认路径；`watershed_tiles` 仅显式读取实际4398包的 `terrain.bin/watershed.bin/sites.tsv/focus.tsv`，逐块验证两个观察范围的有限值和开销，不属于默认测试集。

## 数据契约

`terrain.bin`仍为v8，样板高程取源 `surface_ground_m` 的float32表示，岸线、岩性和资源场均来自原生数组。旧经验河宽/深在样板包不承担几何语义；`world.json` 的 `hydro.watershed_snapshot=1` 要求存在有效 `watershed.bin`，缺失或损坏时拒绝加载。

`watershed.bin`：`ZWS1`，小端u32面数，其后每面14个小端float64：岛号、类别（1河/2湖），再依次为3个顶点的 `(x,z,bed,stage)`。有限值、长度、类别和范围在读取时核对。源 `WatershedGeometry` 同时供量测与生产地形查询，湿面按同一床面裁切。10m查询桶只用于加速，不增加地貌分辨率。

游戏经 `FileAccess` 读取包，保留PCK路径能力；没有在游戏端添加水量、放宽河道或另挖湖盆。

首轮实测、失败边界、连通图、沿程剖面及8张同版GPU画面见 [结果记录](WATERSHED-RESULT-20261104.md)。
