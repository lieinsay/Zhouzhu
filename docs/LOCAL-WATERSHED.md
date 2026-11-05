# 局部守恒水域样板

2026-11-05用户授权：保持岛屿尺度，4398先做对局部守恒演化和河湖库存闭合，6068固定对照，不再事后拼接断面加深。生成器方案和模型边界见 [原生方案](../extern/skyisle-gen/docs/PLAN-LOCAL-CONSERVATIVE.md)。本工具不切换默认或正式故事包。

所有过程算法在生成器C++中，Python只组织输入、文件和量测。专用解释器为`%LOCALAPPDATA%\venvs\skyisle\Scripts\python.exe`，NumPy2.5.2；在项目根使用：

```text
python tools/local-watershed.py --help
python tools/local-watershed.py prepare --node 4398
python tools/local-watershed.py evolve --node 4398 --refinement 2
python tools/local-watershed.py water --node 4398 --refinement 2 --days 2016 --warmup 3 --step 21600
python tools/local-watershed.py appearance --node 4398
python tools/local-watershed-package.py --node 4398 --refinement 2
```

6068使用相同命令；`--refinement 4`是同一初态和窗口的离散对照，不能接在2档末态继续侵蚀。初始源数组重新捕获自窗口开始前；上一轮粗版水系仅作固定加密域参考，其预算和重建断面不得进入新地形。

默认原始目录为`build/local-watershed-20261105/`。`solid-ledger.json`记固体去向及实际网格体积，`water-ledger.json`和`daily-summary.npz`记天气史、各日输入/出口/蒸发/渗漏/期末库存。逐日稀疏快照与干床基准共同恢复完整水面；不得逐日重置为定常河深。

封包读取同一共享三角网和实际库存，水体网格体积必须与库存一致。背景只替换原始栅格位置的实际演化顶点，岸线和掩膜继承初态。土地覆盖/岩性展示暂沿用原生窗口前分类；资源、聚落与崖壁细产品未模拟，隔离包明确标记缺失。该包不能冒充完整新生态或正式开局。

平/枯水取量测期整个模型岛的边界出流中位日、最低30日均值的中间日，不能称为某一主河的测站平/枯水。相机沿用上一轮固定河谷和湖盆的地理位置。原生体积通过后，再用同一DLL顺序运行生产GroupWorld：

```text
python tools/watershed-view.py --package build/local-watershed-20261105/packages/4398/normal --output build/local-watershed-20261105/game/4398-normal
python tools/watershed-check-game.py --source build/local-watershed-20261105 --package build/local-watershed-20261105/packages/4398/normal --game build/local-watershed-20261105/game/4398-normal
```

实际像素使用既有屏外`--pixels`流程，不能新开可见窗口或固定有利天气；等待地形队列归零再保存。库存闭合、几何还原、流态适用性和目标河湖环境分别核对，不以其中一项代替另一项。
