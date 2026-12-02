# 岛屿地形调查台

[全岛地形](http://127.0.0.1:8648/) · [覆土曲线](http://127.0.0.1:8648/?source=terrain-sample-v3&node=6068&island=1&station=mantle&mode=trial&profile=delta) · [露岩坡折](http://127.0.0.1:8648/?source=terrain-sample-v3&node=6068&island=1&station=rock&mode=trial) · [反馈直角与溢口水位](http://127.0.0.1:8648/?source=terrain-sample-v3&node=6068&island=1&station=corner&mode=trial&level=1124.9499768318951) · [局部洼地出口](http://127.0.0.1:8648/?source=terrain-sample-v3&node=6068&island=1&station=depression&mode=trial)

## 启动与观察

在项目根运行 `& ./tools/terrain-view/Start-Web.ps1`。脚本使用生成器专用环境增量构建调查台原生核，服务监听本机 8648。现有源目录登记了 seed42 六个剧情群的 245 座岛，以及 6068 岛 1 的两份样板。开发新版本时可另设 `-Port 8650 -NativeDir ./build/terrain-lab/dev-native`，与正在使用的扩展分开构建。

- 在「源床面、曲面试验、高程差」之间切换会保留机位。左键拖动旋转，按住滚轮拖动平移，滚动滚轮缩放。右键拖动或 Shift 加左键也可平移。在图内按下后可以拖出图框再松手。鼠标移到图外滚动则可翻页。全岛使用原控制点和有高差的曲面质心预览。靠近地面后会加载调查窗，窗外显示淡化的全岛参照。
- 「观察位置」把镜头和剖面带到预设坐标。选中后会解释在这里看什么、怎样核对。可以先看「反馈直角」的水面交界，再用「覆土曲线」和「露岩坡折」比较该弯与该折的地段，最后到「反馈洼地」测排水门槛。
- 单击地面查看两版高程、岩性、基岩、覆土与坡度。坡度取命中的一个面，检查坎的两侧可画横剖线。「选取剖面」后在地面点两次，移动鼠标可联动查看沿线位置。「看高差」以毫米绘图。预设 B 拐点保留在两段剖面之间。
- 「固定水位切地形」按水平高程量取低地面积与可容体积。统计纳入包围盒与调查窗相交的完整源三角面，边缘略超出画框，分离低地也计入面积。只有低于切面的部分着色，等高且水柱为零的面保持露出。逐日水量、地下交换和真实湖体连通由另一个水系服务查看。
- 「测局部出口」沿两版实际细面，分别求从当前测点到 200 米宽调查窗外缘所需的最低最高高程。高度减去当前床高就是需抬水的深度。沿用整张原面纳入窗口，局部门槛与到全岛边缘的最终溢口属于不同口径。
- 「复制视图链接」保留源包、岛号、机位、剖面端点、设色、网格和切面高程。链接可以作为后续反馈现场。

## 当前试验

源床面直接解码游戏已有 ZWB 岩土归档。曲面规则在生成器 C++ `TerrainStudy` 中计算。两侧坡向可共用的覆土站位提供连续坡度目标。露岩和岛缘保留原坡面，盆底、峰顶及鞍点固定测得的高程，等高门槛还约束沿边坡度。形状推断按实际土量与排水方向限幅，受限区可以保留折痕。基岩上覆土量通过原面内部修正闭合，共边两侧共享边高程及独立中点修正。局部显示、测高、切面和最低外排沿同一套六等分细三角形求值；中央质心参与的全岛概览仅作定位。[源几何实现](../../extern/skyisle-gen/core/src/island/terrain_study.cpp) · [生成器数据契约](../../extern/skyisle-gen/docs/DATA-GUIDE.md#快速地貌验收样板)

本次为 6068 岛 1 另登记 **1.95 MB** 的独立复算观测。三处原调查窗共匹配 117,796 条同址边，使用 94,116 条，按百米位置留出 23,680 条。比较的是中点相对于两端连线的高差，可剔除两次成形的端点高程偏移。服务按需重建曲面并保留有限数量的响应缓存。调查台资料不进入游戏地形包。

| 实地对照 | 实测 |
| --- | --- |
| 反馈处 36 条原等高共边 | 7 条偏离溢口高程超过 1 mm，最大偏离约 17.1 mm。原 7 个直角中，5 个的两条边仍在容差内。 |
| 覆土曲线 | 在原观察窗中，筛选两档地面和候选两侧都有覆土、坡度均低于源配置 38° 摩擦角的断面。展示其中幅度最大且受到复算支持的例子。原线性中点的相对高差为 0，细档为 −1.269 m，候选为 −1.082 m。该段参与拟合。更陡的最大改变量另列为「陡坡覆土复查」。 |
| 露岩坡折 | 同址横断面的两档转角约 93.0° 和 104.6°。该例两侧都是石灰岩，候选保留原露岩断面；坡折的构造或侵蚀成因仍待细查。 |
| 反馈洼地 | 以原图范围内比相邻点低得最多的源点定位，两版到同一局部窗边界均需抬水约 0.712 m。 |
| 空间留出段 | 中点相对端点连线的平均绝对误差由 0.741 m 变为 0.759 m，90% 分位由 1.646 m 变为 1.700 m。当前试验尚未达到整体形状更准确的验收条件。 |

已通过实际 HTTP 对照五个站位的网格、点查、剖面、土量、固定水位积分与局部出口，并切换到另一份真实岛群源。95 个浏览器网格面心与双精度测点之间的最大高度差约 0.78 mm。上述形状判据只属于这一案例。整星占用仍需跨群实测。[核对记录](evidence/verification.json) · [全岛实拍](evidence/island.jpg) · [原位实拍](evidence/corner.jpg)

HTTP 请求使用四个可复用的工作线程。六个客户端的 210 次连续取样已完成。[覆土剖面实拍](evidence/mantle.jpg)

## 追加数据与复查

复查地图鼠标操作时，先启动服务，再从项目根运行 `node tools/terrain-view/test_navigation.cjs`。测试使用 Node 22 及以上版本和独立的无头 Chrome，可用 `CHROME_BIN` 指定浏览器路径，用 `TERRAIN_VIEW_URL` 指定本机调查台地址。

以下命令从生成器 `extern/skyisle-gen` 目录执行。新群目录应含 `编号/stamp.json` 和 `编号/watershed/bed-岛号.bin`。目录通过启动参数登记，网页按岛号与签名加载。

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
& $py core/build.py --test --extension-dir ../../build/terrain-lab/native-final
& $py ../../tools/terrain-view/serve.py --port 8650 --groups review=D:/data/review/groups
& $py ../../tools/terrain-view/verify.py --url http://127.0.0.1:8648
```

为另一座岛准备独立观测时，使用同种子、同群、同规则且最高调查密度加倍的两份成熟床面。下面的训练与留出分区在读取高程前按世界坐标确定。随后可用 `serve.py --survey <观测.npz>` 加载，旁边的 `<观测名>.sections.json` 提供对照站位。仅在床面字节指纹匹配时使用这些数据。

```powershell
& $py ../../tools/terrain-view/register_survey.py --reference D:/data/base/groups/6068 --trial D:/data/fine/groups/6068 --island 1 --output D:/data/observation.npz --sections D:/data/observation.sections.json
```

HTTP 入口为 `/api/catalog`、`/api/scene`、`/api/mesh`、`/api/probe`、`/api/section` 和 `/api/outlet`。网格使用 ZTV1，小端 JSON 长度和四字节对齐的头之后为七列 float32 与 uint32 三角索引。顶点依次存相对调查原点的 X、Z、源高程、候选高差、相对基岩高程、坡向权重和相对切面高差。切面高差在双精度源端先作差，浏览器只负责还原与着色。
