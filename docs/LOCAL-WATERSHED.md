# 局部守恒水域样板

2026-11-05用户授权：保持岛屿尺度，4398先做对局部守恒演化和河湖库存闭合，6068固定对照，不再事后拼接断面加深。生成器方案和模型边界见 [原生方案](../extern/skyisle-gen/docs/PLAN-LOCAL-CONSERVATIVE.md)。本工具不切换默认或正式故事包。

所有过程算法在生成器C++中，Python只组织输入、文件和量测。专用解释器为`%LOCALAPPDATA%\venvs\skyisle\Scripts\python.exe`，NumPy2.5.2；在项目根使用：

```text
python tools/local-watershed.py --help
python tools/local-watershed.py prepare --node 4398
python tools/local-watershed.py evolve --node 4398 --refinement 2
python tools/local-watershed.py hydraulic --node 4398 --refinement 2
python tools/local-watershed.py water --node 4398 --refinement 2 --days 2016 --warmup 3 --step 21600 --run-tag closed-v3 --whole-island
python tools/local-watershed.py appearance --node 4398
python tools/local-watershed-audit.py --node 4398 --refinement 2 --run-tag closed-v3
python tools/local-watershed-package.py --node 4398 --refinement 2 --run-tag closed-v3
```

6068使用相同命令；`--refinement 4`是同一初态和窗口的离散对照，不能接在2档末态继续侵蚀。初始源数组重新捕获自窗口开始前；上一轮粗版水系仅作固定加密域参考，其预算和重建断面不得进入新地形。

默认原始目录为`build/local-watershed-20261105/`。`solid-ledger.json`记固体去向及实际网格体积，`water-ledger.json`和`daily-summary.npz`记天气史、各日输入/出口/蒸发/渗漏/期末库存。逐日稀疏快照与干床基准共同恢复完整水面；不得逐日重置为定常河深。

`hydraulic/`沿用同一份演化地形，按下水平集连通性拆开含有多个隔绝湿区的控制体，保留原顶点和三角面。水头以高/低位保存；渗漏对实际湿床与源岩层的相交面积积分。检查点按运行、重算次数和日期单独保存，`latest-checkpoint.json`指向最新文件。重启保留库存、补偿水头、激活单元与步长，并回放完整天气史。

默认可选指定完整流域，并在接受水面漫越分水岭时扩大范围、从初态重算；本轮长期验收显式使用`--whole-island`，纳入两座样本岛全部流域。`--domain-hints`可复用同一输入已实测发现的扩域范围，仍从初态演算。文件由输入哈希和模型版本核对。`--resume-checkpoint`用于量测期开始前的真实库存续算。`SKYISLE_LOCAL_KERNEL`可指定隔离pyd，生产者哈希随产物记录。

封包读取同一共享三角网和实际库存，水体网格体积必须与库存一致。背景只替换原始栅格位置的实际演化顶点，岸线和掩膜继承初态。床下岩性从实际演化顶点读取，土地覆盖展示暂沿用原生窗口前分类；资源、聚落与崖壁细产品未模拟，隔离包明确标记缺失。该包不能冒充完整新生态或正式开局。

独立量测还按每个水力控制体汇总裁剪湿面的三维体积，报告最大单元误差及绝对误差总和，避免全岛正负误差抵消。用于携带控制体编号的临时面副本只改整数标签，不改任何坐标、水位或封包。

主河测站取量测期平均过流最大的实际地表水力面，沿实际通量主干追踪，地下段明确中断。该站流量由源高/低位水头调用同一原生通量公式读取，平水取逐日12点流量幅值中位日，枯水取最低30个正午样本均值的中间日。开局另按当前`StoryStart`和`WorldClock`的第85日7:30截取；水文步精确落到采样时刻。测站为一个离散过流面，报告同时给出其长度。

连续深水量测使用各控制体内地形最低通行鞍部路径，规则独立于1.5m/3m阈值；接边采用两侧较低水位，给出可核对的保守网格路径。旧湖盆对应源格区域作为固定地理对照，记录区域库存、连通明水分量及与主干的关系；分量可能包括相连河段，不能将其面积自动算作独立湖面积。

另记录各时刻库存最大的5个连通明水分量。平水库存最大分量的覆盖域固定后用于比较开局和枯水，并在其库存最大单元内设置同一地理观察点；报告水位范围，不能将包含河段的整个分量称为单个湖。完整封包先读取同一运行的`audit.json`，新增`largest_waterbody`观察点，与原湖盆对照并列。

明水分量按两侧实际水面均高于共享边最低床面判连片；跌水和地下转移不因此算作同一片水面。与所量主干的水路另按量测期有向净通量图追踪，分别记录纯地表路径和含地下转移的路径、最小沿路时均流量；该关系不等于每一时刻畅通或可供鱼类通过。

库存还单列下伏基岩已达到固定下界的实际湿床面积及其上方水柱体积。该处当前使用零渗漏数值边界，不能当作已标定的浮石物性；床上可能仍有松散层。这部分体积是边界条件下的实测库存，不能据此宣称已证明自然留水能力。

相机包含当前通量主干，以及上一轮固定河谷和湖盆位置。原生体积通过后，再用同一DLL顺序运行生产GroupWorld：

```text
python tools/watershed-view.py --package build/local-watershed-20261105/packages/refine-2/4398/normal --output build/local-watershed-20261105/game/refine-2/4398-normal
python tools/watershed-check-game.py --source build/local-watershed-20261105 --package build/local-watershed-20261105/packages/refine-2/4398/normal --game build/local-watershed-20261105/game/refine-2/4398-normal
```

实际像素使用既有屏外`--pixels`流程，不能新开可见窗口或固定有利天气；等待地形队列归零再保存。库存闭合、几何还原、流态适用性和目标河湖环境分别核对，不以其中一项代替另一项。

启动前核对隔离包清单，游戏回读核对该次运行记录的包哈希，避免把后来重封的包与旧画面混用。每次游戏记录DLL哈希；同轮比较必须相同。

`--preflight`仅封装预热前的零初始库存地形；`--snapshot-day`封装已接受的指定日正午状态，用于水面读入预验。这两种结果均有独立标签。完整样板按`opening / normal / dry`输出，运行标识、域重算次数和快照时刻逐份核对，拒绝复用旧批次残留水面。
