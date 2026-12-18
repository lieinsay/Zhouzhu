# 6068 群 1 号岛的地形与水系验收

## 岛缘河口与动态水独立样板

从主仓根目录开始，复用阶段六封存的 `original`、配置指纹与登记点。扩展和所有新产物放在独立的 `hydro2` 目录。每步成功后再执行下一步。

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$sample = Join-Path $PWD "build/island-body-6068-hydro2"
Set-Location extern/skyisle-gen
& $py -B core/build.py --test --extension-dir "$sample/native"
& $py -B ../../tools/terrain-sample/prepare_body3d_rework.py --hydro2
& $py -B ../../tools/terrain-sample/audit_connections.py --sample $sample --source ../../build/island-body-6068-phase6 --report "$sample/connections.json"
& $py -B ../../tools/terrain-sample/prepare_body3d_game.py --hydro2
& $py -B ../../tools/terrain-sample/prepare_hydro1.py --hydro2
Set-Location ../..
```

从根目录用 `tools/terrain-sample/Play-Body3D.cmd --hydro2` 启动。追加 `--hydro-steady` 开启天然稳态缓存。逐日历史对照始终读阶段六，供水与库存审计读新生成的岛体和同源天气。

## 一期 A0 天然水文输入

在仓库根目录使用生成器专用环境，先核对 NumPy 为 2.5.2。下列命令读取封存的 `build/island-body-6068-phase6/game/groups/6068/` 和[阶段六逐日河口流量](../terrain-view/evidence/6068-phase6/stage2/island-1-result.json)。主仓测试目标按 [Rider 说明](../../docs/BUILD-RIDER.md) 构建。

```powershell
$py = "$env:LOCALAPPDATA\venvs\skyisle\Scripts\python.exe"
Push-Location extern/skyisle-gen
& $py core/build.py --test
& $py -B ../../tools/terrain-sample/prepare_hydro1.py
& $py -B -m pytest -q tests/test_hydro_input.py
Pop-Location
.\cmake-build-debug\zhouzhu_core_tests.exe hydro_a0 dev_manual
```

产物位于 `build/island-body-6068-hydro1/`。脚本逐字节复制源群包，在 `game/groups/6068/watershed/` 增加 `island-1.hydro`，同目录下保留原岛体和天气。根目录 `hydro_audit.json` 的 `samples` 给出两侧同刻读数、逐湖和逐暗河差值以及河口出流差分解。`year0_integrated` 单列全年体积账。日号从零起。第 85 天 07:30 是开局。阶段六逐日数据的均值与封存摘要约 12.69 m³/s 有差异，报告保留两者和逐日复核误差。

`tools\terrain-sample\Play-Body3D.cmd --hydro1` 检查两份岛档后启动独立样板。A0 的 86400 秒只用于[伴生水文契约](../../extern/skyisle-gen/docs/DATA-GUIDE.md)与离线对账。游戏场景仍用原时钟和水面。主仓 C++ 入口为 [read_island_hydro](../../src/generation/island_hydro.h)，由调用者传入世界身份和三个文件的原始字节。

## 自然主河深段

[主河对照](http://127.0.0.1:8660/reach.html?case=terrain-sample-both6&day=94)默认对比下游逐步下切、坡面送土与河流搬沙交替的试算与原样板。原河岸保留玩家反馈的机位，第二条主河另登记最初河潭、上游浅滩与下游对照潭。可换第 72、74、79、85、94 天，比相同天气下的床面、湿面、宽度、通流与流速。表中的“贯穿 200 米”只针对原机位。其他位置各按真实深水的长度与中部湿宽报告。

启动地形页运行 `tools/terrain-sample/Start-River-Review.ps1`。用 `-Mode revised` 启动[修订版三维整岛水情](http://127.0.0.1:8664/water.html?run=seed42-river-revised&node=6068&island=1&year=0&day=94&seconds=27000)，用 `-Mode fine` 打开[旧的 4.51 米潭心](http://127.0.0.1:8662/water.html?run=seed42-river-pool-fine&node=6068&island=1&year=0&day=94&seconds=27000&station=9)。每个服务绑定各自的真实床面、天气和开局库存。第 94 天游戏入口是 `tools/terrain-sample/Play-River-Pool.cmd`，默认加载 `revised`，传入 `fine`、`receiver`、`coarse` 可进入对照。Alt+4 到原河岸，Alt+7、Alt+8 到最初河潭相距一米的两个测点，Alt+9 到上游潭心。人物在附近干岸落脚，读数取登记坐标。跨年速查借用同岛相似实测日，核对具体水面应选第 0 年精确水情。

从项目根使用生成器专用 Python，以 `tools/terrain-sample/reach_flow_trial.py --native <隔离核目录> --output <独立的 build 子目录> --profile <配置>` 复算一座岛，时间从历日零连到实际开局与各观测日。配置位于 `extern/skyisle-gen/config/`。在 `watershed_terrain_sample_pool.toml` 与 `watershed_terrain_sample_receiver.toml` 上各测一次原档和 `--fine`。第三档使用 `watershed_terrain_sample_focus.toml`，仅将固定的 600 × 450 米调查区进一步加密到 3.125 米。入水口堆积用 `watershed_terrain_sample_inlet.toml`。各次试算可用 `--generator` 指定与原生核相配的游戏制包器。

对每次试算，用 `reach_review.py --group <群目录> --states <试算目录>/states --native <原生核目录> --output <图集目录> --source <标识> --label <名称> --days 72 74 79 85 94` 导出同机位图集。同样的群、库存和内核参数传给 `river_pool_site.py`，按 `--station original` 或 `upstream` 输出 `<标识>-pool.json` 或 `<标识>-upstream.json`，`--map-dir` 指向图集目录。两处浅滩、正深度的共边、逐面流向与深水覆盖都取自原包。`through_pool_inventory.py --all-main-pools` 可沿两条最长主支核对不足八公顷、实际有来去水的河中潭。`river_geology.py` 和 `groundwater_section.py` 导出的 `<标识>-geology.json` 与 `<标识>-underground.json` 可一起登记。最后用 `reach_review.py --output <图集目录> --assemble <原样板标识> <其他标识…>` 组装，程序逐张校验指纹。`publish_pool_sample.py --trial <试算目录> --native <原生核目录> --profile <配置> --output <独立制包目录>` 同时制备网页和游戏包，`--run` 区分不同方案。各本机目录及端口见 [river-review-paths.json](river-review-paths.json)。

松土到达河床的先后也影响蓄水。用 `watershed_terrain_sample_coupled.toml` 和 `watershed_terrain_sample_coupled_focus.toml` 可在两个等长时段内交替计算风化、坡面输土和河流搬沙。再加上下游逐步下切时，使用 `watershed_terrain_sample_reach.toml` 与 `watershed_terrain_sample_reach_focus.toml`。两档从不同细分的原始岩土独立成形，原潭心可达的溢流高程和原门槛位置的土厚分别记录。地下栏的虚线仅是登记路线穿过所测岩面时的最短长度约束，不能用来定位洞壁。需要核对游戏中的上游测点时用 Alt+9，在三维水系选择“上游两处浅滩之间”。[暴雨时的 6.25 米源水面](../terrain-view/evidence/reach/upstream-6m-day85.png) · [同日 3.125 米源水面](../terrain-view/evidence/reach/upstream-3m-day85.png)

### 单独复测疑似深潭

发布带三维调查点的本机图集时，在 `reach_review.py --assemble` 的同一次调用传入 `--services tools/terrain-sample/river-review-paths.json`。制备修订版整岛包时，`publish_pool_sample.py` 使用 `--run seed42-river-revised --upstream-station`，由同一份原生档产生网页和游戏九个测点。游戏归档的原始字节、五日水量、程序检查与场景读数由 `reach_evidence.py --work build/reach-review-6068 --output tools/terrain-view/evidence/reach/measurements.json` 汇总。

“下游约 150 米的对照潭”来自有实测进出水的河中潭。在原来 50 米网距上，它的深水带在岛历五个时刻均出现，中部宽约 2～3 米。用 `storage_footprint.py --site <该测段 JSON> --group <加密群目录> --native <内核目录> --output <读数>`，将旧深水多边形逐面裁到新源床面，积分同址仍能蓄到目标水深的面积。新地形的最低溢流高程用原生连通算法计算。这个试验给出静水支撑和实际网距，流动引起的水位另看水文回放。[同址蓄水面积对照](http://127.0.0.1:8660/reach.html?case=terrain-sample-both3&day=94#storagePanel)

对整岛调查找到的其他河中潭，用 `storage_footprint.py --inventory <主河调查.json> --states <时刻目录> --day 94 --body <同日小潭编号> --group <来源群目录> --native <来源内核> --output <原湿面.json>` 登记全部深水面积及真实过流边，再以上述方式重算。合用修订的 3.125 米调查档在退水日找到两处有三米深水过流边的候选，两处都位于原调查窗以外，当地实际网距仍为 25 米。两处编号为 10378、10398。按进水浅滩、出水浅滩与原深水边界各留一个 100 米源单元，确定两块独立复测窗。把它们追加到 `watershed_terrain_sample_reach_focus.toml` 的 `survey_windows_m`，得到 6.25 米对照。再追加到 `focus_detail_windows_m`，得到 3.125 米对照。下游长潭使用位于原溢口周围的另一块固定窗，对照范围均已登记在服务配置中。各原湿面在两个新网距上的覆盖面积经过核对。[调查窗和来源](river-review-paths.json) · [全部测量、天气与游戏包指纹](../terrain-view/evidence/reach/measurements.json)

### 水深与实际用水

修订版第 94 天原中段向东流过 2.153 立方米/秒，两侧相通的过水面积为 9.336 平方米，平均法向流速为 0.231 米/秒。全岛地表出口同刻合计流出 11.27 立方米/秒。流速和水深由实际来水、河槽形状与下游水位共同决定。运河有专门维护的通航尺度，例如苏南运河常州段疏浚工程公布的最低通航水位下航道水深为至少 4 米。自然主河的玩法要求仍由实际河床和水情验证。[流速与断面流量测量](https://www.usgs.gov/water-science-school/science/how-streamflow-measured) · [常州段通航参数](https://jtj.changzhou.gov.cn/html/jtj/2026/PCJNBCAA_0626/221778.html)

## 单座样板岛的无损存储

从项目根用生成器专用 Python 运行 `tools/terrain-sample/compact_sample.py --source <样板群目录> --output <新群目录>`。正式制包器把原始字段的位差写入 ZWB3，天气、河表、地面和地图继续使用原数据。检查点重新绑定这份床面，接受的地表水量、逐面流量、地下逐块库存和步长逐字节相同。程序会核对整份新群后再发布，支持已有 ZWB1、ZWB2 和 ZWB3 床面。

在 6068 的一次细档试算中，床面从 27,594,756 降到 21,562,160 字节。第 94 天原验收群从 40,289,239 降到 37,734,440 字节，六个网页测点与紧凑游戏包的水深、地面、碰撞和地图完成同刻核对。这些数值只计本次样板。

## 整岛验收与任意岛历日期

运行 `tools/terrain-sample/Start-Web.ps1 -WholeIsland`。右侧可切换第 72、85、94 天的精确水情，或展开“这一天的主河有多深”。第 94 天 07:30 的整岛与游戏来自同一床面、天气和存水。双击 `tools/terrain-sample/Play-Island.cmd` 可在游戏里步行，Alt+4 回原机位。六个登记点的水深、地面、碰撞和 M 地图已经核对。[打开整岛退水日](http://127.0.0.1:8657/water.html?run=seed42-terrain-v6-history&node=6068&island=1&year=0&day=94&seconds=27000)

| 网页入口 | 用它看什么 |
| --- | --- |
| 相似水情速查 | 输入岛历年月日和时刻，按当地的雨、雪融水、快慢产流估计全岛地表存水。地图显示前期来水最接近的真实参考日，页面注明了日期。三次留出的对照日，估算总存水偏低约 26%～37%。 |
| 当日估算 | 取相近的午夜库存，用目标年当天的天气推进到所选时刻。第 85 天暴雨用了约三分钟，估出 6 个达到 8 公顷的湖盆，精确回放有 17 个。 |
| 精确回放 | 按正式包的真实水账推进。本样板登记第 0 年。已算过的完整午夜库存可以续用，首次访问缺少库存的时段仍要积分。 |

速查复用八个午夜的实测图。前一天、一周和 28 天的平均产流决定前期来水的相似程度，当天已过去的时长参与速查估计。第 37、800 年首次查询的后端速查约 1.1～1.2 秒，再查同一年约 0.02～0.04 秒。精确回放从已有第 94 天午夜库存重建当日 07:30 整岛约 15 秒，初次从第 85 天开局推进曾用 550 秒。地形、湿面、逐格流量和水量、湖盆及逐泉记录在两条精确路径上均一致。[逐次计时、误差与源数据指纹](../terrain-view/evidence/lowflow/calendar-review.json)

在第 94 天，岛上归为河道流水且水深超过 1 厘米的面积约 38.56 万平方米，其中超过 1 米的约 62 平方米。暴雨日对应约 102.81 万和 836 平方米，枯水日约 11.60 万和 0 平方米。湖盆、洼地、坡面不计入这个口径。每条主河另在最长连续地形支线长度的四分之一、二分之一、四分之三处取垂线，测穿过该中心线的连续流水。中心线没有水时，附近仍可能另有流水。[两条主河的坐标和逐断面宽深](../terrain-view/evidence/lowflow/island-water.json)

在生成器专用 venv 中运行 `python tools/terrain-sample/prepare_island_review.py --calendar` 可建立参考库存和八个参考视图。文件缺失时会复算一次。省略选项则准备三个验收日，使用 `--game` 则独立制包。八个参考库存合计约 34.8 MB，三维视图与至多 128 MiB 的续算缓存单独保存在本机开发目录。速查按年缓存小型每日来水数组。游戏样板只携带该次开局所需的群包，约 40.3 MB。

## 原河段的枯水补给

[枯水期水从哪里来](http://127.0.0.1:8656/lowflow.html?day=72&section=23900)在原机位比较两份游戏用水情，另有[带前期雨雪的三维水系](http://127.0.0.1:8657/water.html?run=seed42-terrain-v6-history&node=6068&island=1&day=72&seconds=27000&station=4)。地表和地下通路都从同样的日零空库存开始。其中一份的积雪和快、慢产流已接续上一年 336 天的真实雨温。两份保留同一床面及日零以后的逐日天气。上一年累计降水 1,320.91 毫米，群天气归档从 22,380 增至 25,739 字节。这个增量由整群岛屿共享。

表中的贯通湿宽要求水能到达该测线并继续流到河段另一端。沿河检查限于原来的 200 米河段、1,200 米跨谷宽。每个原生三角形内连续湿面可以通过。相邻三角的公共边必须有正长度的同深度湿段，跨水力单元还必须有同向实测过水。门槛提高到 30 厘米时，显示的是能否沿途保持这个水深。沿等深线只接触一个点不构成通路。

原 v6 群包为 40,324,095 字节，接入前期雨雪的独立重建包为 40,332,508 字节，含天气、全套源地形和开局水情。成熟床面逐字节相同，前期雨温与开局检查点从首次完整积分和正式版本重建中得到相同文件。第 85 天 07:30 的原画幅中，深过 1 厘米的湿面为 8.62 / 9.17 公顷，旧 v5 浅滩同日为 29.49 公顷。第 72 天同群面积最小的已发布副岛也按原气候测量，13 平方公里左右的 38 号岛整圈岛缘地表出流由约 3.6 增到 11.3 升/秒。

24 小时水账采用当日 07:30 至次日 07:30 的全岛物理积分。曲线另按午夜至午夜累计，第 49 至 73 天共 25 个完整无雨日。四周流入、流出分别累计，回流再次穿过边界也计入交换量。地下去向由真实水量交换边的储水编号和出泉单元配对，泉口流量含整个储水区的补给。[实测数据及源包指纹](../terrain-view/evidence/lowflow/report.json)

第 72 至 73 天 07:30，登记河段收到的地表越界来水从 4.41 立方米增加到 10,776.44 立方米。进入有记录的地下通路的水也从 49.26 增至 627.79 立方米，两个开局的区内泉口回补都为零。第 72 天中段源时刻的净流量为 109.12 升/秒，深过 1 厘米的贯通水带宽 34.52 米，断面最深 14.50 厘米。向西 100 米的贯通水带深处为 1.15 米，向东 100 米为 0.30 米。三维页的相机定位点在这一天为干地。

首轮逐晨接续会让观察时刻进入下一日的自适应步长。第 72 天区内地表库存与三维单次跳日相差 4.63 立方米。改成从自然午夜分支取样后，第 72 天和开局第 85 天两套入口的 217,414 个单元库存及地表进出量、蓄水体、地形与实际湿面负载均逐字节相同。

独立加密只改变调查窗的网距。按相同的 69、70、71、72 天上午连续停点复核，中段从 12.5 米到 6.25 米档，净流量为 110.77 / 78.33 升/秒，过水宽 34.56 / 40.76 米，最深 14.54 / 65.24 厘米。细档最深点位于 X=23900、Z=−32312.5 米。同坐标的床面降低 62.21 厘米，水面降低 1.72 厘米。下方均为石灰岩，岩面降低 4.94 厘米，覆盖层少 57.27 厘米，其中登记的河积物少 52.66 厘米。深过半米的连片水面占 6.23 平方米，八个三角形中只有一个源顶点深过半米。两档床面文件为 21.21 / 27.68 MB。这个点的河床精度尚未收敛。[同坐标的两张原位图](http://127.0.0.1:8656/lowflow.html?day=72&section=23900#finePanel)

两套重新编译的只读阶段观测逐字节重现各自的完整床面。该柱登记时两档岩面相同、覆土为零。第一时段的风化、下切、河岸侧蚀及陆面输沙结束时，覆土均为 5.46 厘米。此处床面至溢口的高差均为 73.77 厘米。节点代表面积为 104.17 / 26.04 平方米，沿当时水路分到这里的年均地表水量为 470,110 / 75 立方米，整个形成时段输入此节点的固体泥沙为 572,173 / 1.55 立方米。粗档的水流单元填满了自身 67.50 厘米的加权可容空间，细档自身截留 9.94 厘米。与邻近水底分配后，初拟厚度为 73.77 / 25.29 厘米，连通低地重分配后实际落下 67.47 / 8.73 厘米。这次落床拉开了 58.74 厘米覆土差，该时段随后进行的沙洲与湖岸处理在这根柱上没有改变厚度。第二时段风化出现 4.94 厘米岩面差。

在最终床面上，对圈中点周围固定的 100 × 100 米方窗做三角面裁切积分，粗细档河积物体积为 1,011.39 / 796.29 立方米，平均厚度为 10.11 / 7.96 厘米。单柱 52.66 厘米的河积物厚差比同一公顷的平均厚差大得多。下一项需核对形成期输沙通路在这片区域内的位置与承载宽度，再决定哪里值得保存更细的河床。

地表与地下起算时间的试验均使用同一份上年雨温、同一套全岛边界及相同的连续观测停点。检查点逐块保留孔隙存水。第 72 天 07:30 的中段结果如下。

| 日零前地表与地下实际运行 | 东向净流量 | 深过 1 厘米的贯通宽 | 断面最深 |
| --- | ---: | ---: | ---: |
| 0 天 | 110.82 升/秒 | 34.57 米 | 14.54 厘米 |
| 28 天 | 137.59 升/秒 | 35.43 米 | 15.54 厘米 |
| 336 天 | 137.81 升/秒 | 35.44 米 | 15.55 厘米 |

三个试算都有深过 1 厘米的水带贯通 200 米，深过 30 厘米的水带均在段内中断。在完整上一年的试算中，第 72 天到次日同刻，24 公顷区域四周地表流入 13,208.00 立方米、流出 12,620.38 立方米，进入登记地下通路 625.10 立方米，区内泉口回补为零。同一回放持续到第 85 天开局，画内深过 1 厘米的湿面为 9.24 公顷，中段净流量 9.19 立方米/秒。28 天与 336 天在本次枯水测点很接近，日零 07:30 的同一断面分别为 0.248 和 0.372 立方米/秒。观测尚不足以把 28 天用作所有岛或所有日期的起算长度。[完整前史的原位图和水账](http://127.0.0.1:8656/lowflow.html?day=72&section=23900#carryPanel)

夏威夷的低流量调查同样会分河段记录河水何处得到地下补给、何处失水，并用多年观测判断常流性。[美国地质调查局低流量实测，第 6–8 页](https://pubs.usgs.gov/sir/2016/5103/sir20165103.pdf)

在项目根用 `tools/terrain-view/Start-Web.ps1 -Lowflow` 打开原位对照，用 `tools/terrain-sample/Start-Web.ps1 -PreviousWeather` 打开三维水情。游戏的地形验收场景支持 `--terrain-package=<build/dry-season-6068/groups/6068 的绝对路径>`。生成器根下使用专用解释器可以重做正式样板和测量。

```powershell
& $py core/build.py --test --extension-dir ../../build/dry-season-6068/native
& $py ../../tools/terrain-sample/prepare.py --channel --previous-weather-year
& $py ../../tools/terrain-sample/verify_lowflow.py empty
& $py ../../tools/terrain-sample/verify_lowflow.py land
& $py ../../tools/terrain-sample/lowflow_island_control.py
& $py ../../tools/terrain-sample/verify_lowflow_views.py
& $py ../../tools/terrain-sample/verify_lowflow.py assemble
```

`lowflow_history.py --mode full --output <独立目录>` 可用同群前一年的天气，从上年第一天开始积分地表、通道及各块孔隙的实际库存。加 `--lead-days 28` 可单独检查上年最后一个月的地表与地下预运行。两种情况均保留整个上年的陆地产流记忆。中途停止时，重跑同一命令可从匹配内核、雨温、地形及起算日期的完整检查点接续。对 `verify_lowflow.py assemble` 传入 `--physical <目录>` 可登记已抵达第 72 天的对照。

要重建整段无雨期曲线，用 `lowflow_history.py` 的 `--mode empty` 和 `--mode weather` 分别输出到两个独立目录。两者均须算到第 74 天或更晚，再将两个目录依次传入 `verify_lowflow.py assemble --daily-pair <空开局> <有前期雨雪>`。

源时间复测以午夜作为接续点。原核在这里切换当日天气，每个 07:30 的观察从对应午夜分出，随后继续使用午夜的完整库存推进日期。制包时已登记的第 85 天开局直接读检查点。已有 v6 独立细档时，可在组装前运行 `lowflow_refinement.py`，把同一场旱期在两档真实床面上复查。

要重做单根岩土柱的阶段记录，在[已核对的 Rider 编译环境](../../docs/BUILD-RIDER.md)构建 `zhouzhu_gen_cli`，然后在项目根执行下列命令。只读观测记录当前成形器的源码指纹，每档都须逐字节重现该档的成熟床面，才接收中间数据。

```powershell
$study = "$PWD/build/dry-season-6068"
& $py tools/terrain-sample/trace_lowflow_column.py --output "$study/column-tool/column.cpp" --build
foreach ($grade in 'coarse','fine') {
    $base = if ($grade -eq 'fine') { 'build/terrain-sample-v6/fine' } else { 'build/terrain-sample-v6' }
    $dest = "$study/supply-runs/$grade"
    $env:ZHOUZHU_COLUMN_TRACE = [IO.Directory]::CreateDirectory("$dest/columns").FullName
    & "$study/column-tool/column.exe" group --config "$base/groups/6068/watershed/config.tsv" --seed 42 --node 6068 --watershed-island 1 --out "$dest/6068" --lod-layout game/planet/seed42/lods.bin --calendar-day 0
    if ($LASTEXITCODE) { throw "单柱观测失败 $grade" }
}
& $py tools/terrain-sample/lowflow_refinement.py --stage-source coarse "$study/supply-runs/coarse/columns" "$study/supply-runs/coarse/6068" --stage-source fine "$study/supply-runs/fine/columns" "$study/supply-runs/fine/6068"
```

## v6 河槽跨日复核

v6 作为未通过枯水验收的基线保留。第 72 天原位中段几乎干涸，主槽位置的重复验证尚不能证明平常或枯水时有足够宽深的河流。

在[原机位河槽跨日对比](http://127.0.0.1:8654/channel.html?day=85&section=23900)选历日和跨谷线。左栏默认选退回的 v5，开局也可切换到 v4。两侧都用原相机和完整正水深。虚线是同一世界坐标的断面，黄点是实测主方向流量的中点。地面高程、实际湿宽和过流集中程度分别读数。游戏包与[开局三维水系](http://127.0.0.1:8655/water.html?run=seed42-terrain-v6&node=6068&island=1&day=85&seconds=27000&station=4)读取同一套岩土和天气。

源天气第 85 天降水 63.16 mm。继承构造生长期谷地、按同层岩体的原生土地产流范围核算成熟阶段的化学损失后，原画幅内深过 1 cm 的湿面由 29.49 减到 8.62 公顷，5～20 cm 的浅水由 24.46 减到 2.00 公顷。X=23900 m 的跨谷线位置固定，开局净流量由 6.26 变为 6.67 m³/s，中间八成水量的跨度由约 455 变为 40 m。偏低来水的第 79 天和雨后第 94 天分别约 27、32 m，这三天的过流中点相差约 6 m。第 72 和 74 天该处地表净流量很小。第 74 天是基准全岛产流指标的中位来水日，源天气的产流强弱与当时某条河里的流量有时间差。这些结果限于实测日期。开局西段 X=23800 m 的八成过流仍跨 325 m，其中有分开的过水带。

开局独立细档在中段量到约 39 m，流量 6.46 m³/s，中点与粗档差约 2 m。原 120 m 窗的地面总高差为 2.29 / 2.58 m。新湿岸仍有另一排规则齿形。在实测的水边取 165 个位置，构造期风化前后 6.25 m 短剖面起伏由 3.2 mm 升为 22.1 cm，成熟地面为 12.1 cm，中位覆土 0.59 m。这部分继承误差仍影响整体验收。完整开局群包为 40.32 MB，v5 为 39.84 MB。季节观测与细档放在开发目录。

用 `tools/terrain-view/Start-Web.ps1 -Channel` 与 `tools/terrain-sample/Start-Web.ps1 -Channel` 启动两个本机服务。按 Rider 配置构建制包器后，在生成器目录运行下列命令可独立复算。v4、v5 的参考群目录需对应前两次样板。

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
& $py core/build.py --test --extension-dir ../../build/terrain-sample-v6/native
& $py ../../tools/terrain-sample/prepare.py --channel
& $py ../../tools/terrain-sample/prepare.py --channel-fine
& $py ../../tools/terrain-sample/verify_channel.py
& $py ../../tools/terrain-sample/verify.py --channel --web-only --days 85 --terrain-url http://127.0.0.1:8654
```

## 上方锯齿与河湖岸冲淤

v5 已退回。上方岸坡改善，开局主流扩散为大片浅水。以下 v4、v5 源包与网页保留作诊断基准。

在[原机位前后对比](http://127.0.0.1:8653/shore.html)选择水深、分类或裸地形。三维水情入口是[改前](http://127.0.0.1:8652/water.html?run=seed42-terrain-v4&node=6068&island=1&day=85&seconds=27000&station=4)和[改后](http://127.0.0.1:8652/water.html?run=seed42-terrain-v5&node=6068&island=1&day=85&seconds=27000&station=4)。分别用 `tools/terrain-view/Start-Web.ps1 -Shores` 和 `tools/terrain-sample/Start-Web.ps1 -Shores` 启动两项本机服务。

从生成器目录用项目专用 Python 执行下列命令。主仓库的制包工具先按 Rider 配置编译。旧参照在 `build/terrain-sample-v4`，粗细两档的原始生成观测随主仓库保存。

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
& $py core/build.py --test --extension-dir ../../build/terrain-sample-v5/native
& $py ../../tools/terrain-sample/prepare.py --shores
& $py ../../tools/terrain-sample/prepare.py --shore-controls
& $py ../../tools/terrain-sample/verify_shores.py
```

两项本机服务启动后，执行 `verify.py --shores --web-only --days 85 --terrain-url http://127.0.0.1:8653`，可复查网页实际取回的群栅格、原位床面高程和两份开局水情。

第 85 天原画幅里，达到 8 公顷的湖盆在画内实际蓄水面积由 9.74 公顷变为零。原湖内固定点当时仍有约 15 厘米地表水，旧版为 89 厘米。水深超过 1 厘米的面积由 13.24 增至 29.49 公顷，改后在画内达到 25 平方米的连续湿面合为一片。上方局部的 240 条横断线全部有水贯穿。齿距问题由同位置的裸地面短剖面验证。对 120 × 58.8 米窗口逐个裁切原生三角面，旧粗档的最大高差为 2.33 米，新粗、细档分别为 19.8 和 1.8 厘米。旧梳齿已经消退，两档对整块地面的起伏仍未收敛，连片浅水的范围也待独立验证。开局群包由 40.42 降至 39.84 MB，其中成熟床面由 21.19 降至 21.01 MB。

完整候选在 `build/terrain-sample-v5/groups/6068`。按同一份底床与天气从零库存回放到开局，受支持的 `--watershed-checkpoint` 可复核相同床面的重建。对照试算只在 `build/terrain-sample-v5/controls` 保存第零天的包。游戏已有的 F2 场景可以用 `--terrain-package=<候选群绝对目录>` 读取正式格式；本轮验收以网页为准。

## 坡面输土的真实床面对照

在[同机位地形对照](http://127.0.0.1:8650/?source=terrain-sample-v4&node=6068&island=1&station=corner&mode=base&level=1124.9499768318951)看源床面，也可以对照[改前水情](http://127.0.0.1:8651/water.html?run=seed42-terrain-v3&node=6068&island=1&day=85&seconds=27000&station=4)与[改后水情](http://127.0.0.1:8651/water.html?run=seed42-terrain-v4&node=6068&island=1&day=85&seconds=27000&station=4)。输入的岩面、构造、调查窗口和天气相同，v4 单独开启已有土坡输送系数。在两个构造时段的水沙成形前后，有限覆土从高处送往低处。岛群制包器重新形成岩土、测出溢口，再从空库存实际回放到开局。正式命令行第二次重建的床面、天气及复用的开局检查点逐字节一致。

原画幅内，沿湖盆自身溢口网格形成的七个直角全部消失。用真湿边重新判连通后，浅水碎片仍有增加，原露岩测点在新模型中埋土。加密一档确认了原位的起伏方向尚不完全收敛。开局样板群目录 40,423,533 字节，旧目录 40,451,457 字节。六个正式剧情群的整星容量核算另见下方发布说明。[逐项读数与来源指纹](../terrain-view/evidence/formation-6068.json)

在项目根用 `& ./tools/terrain-sample/Start-Web.ps1 -Creep` 启动本机 8651 水系服务。首次制作需要已有 Rider 目标 `zhouzhu_gen_cli`。要分步重建，在生成器根运行下列命令。两份实际群包可供游戏现有验收场景的 `--terrain-package=<群目录绝对路径>` 读取。本轮直接在网页验收。

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
& $py core/build.py --test --extension-dir ../../build/terrain-sample-v4/native
& $py ../../tools/terrain-sample/prepare.py --creep
& $py ../../tools/terrain-sample/verify.py --creep --web-only --days 85 --terrain-url http://127.0.0.1:8650
```

细档只将成形配置 TSV 的 `watershed.detail_refinement` 从 8 改成 16，用同一个岛群制包入口生成第 0 天成熟床面。用 `verify_creep.py --candidate <新群目录> --fine <细档群目录> --native-dir <原生扩展目录> --output <报告.json> --figure <原位图.png>` 可复核实际等高网边、整个连通湖的溢口等高线、固定位置的基岩覆土和两档调查结果。1 cm 是连通片复查的第二个读数，实色图保留全部正水深。

## 构造岩面样板记录

当前连续坡面与坡折试验使用独立的[岛屿地形调查台](http://127.0.0.1:8648/)。同一机位可比较源床面与曲面试验，在地面选剖面和测局部外排门槛。[启动、数据口径与实测](../terrain-view/README.md)

样板固定为 seed 42、第 85 天 07:30。第四个测点复现玩家退回第一版时的机位，图上的黄色河线包括干河床，实色水面显示当刻全部正水深。可以先在同一个窗口切换两个版本，再进入游戏走到对应地面。

| 打开位置 | 修订样板 | 退回的第一版 |
| --- | --- | --- |
| 截图原位，水系 3D | [第 85 天 07:30](http://127.0.0.1:8647/water.html?run=seed42-terrain-v3&node=6068&island=1&day=85&seconds=27000&station=4) | [同地同时](http://127.0.0.1:8647/water.html?run=seed42-terrain&node=6068&island=1&day=85&seconds=27000&station=4) |
| 全岛二维图 | [修订版](http://127.0.0.1:8647/island.html?run=seed42-terrain-v3&node=6068&island=1&day=85) | [第一版](http://127.0.0.1:8647/island.html?run=seed42-terrain&node=6068&island=1&day=85) |
| 截图原位次日水情 | [第 86 天 07:30](http://127.0.0.1:8647/water.html?run=seed42-terrain-v3&node=6068&island=1&day=86&seconds=27000&station=4) | [同地同时](http://127.0.0.1:8647/water.html?run=seed42-terrain&node=6068&island=1&day=86&seconds=27000&station=4) |

### 网页与游戏

本机服务关闭后，在项目根运行 `& ./tools/terrain-sample/Start-Web.ps1`。服务只监听本机。在 3D 页取消「当刻地表水」可看裸床面，单独切换「地形河网（含干段）」可检查黄线。二维图显示群级网格，岸线和浅水形状请看 3D。网页锁定所选时刻，游戏钟会继续走。

Rider 启动游戏后，按 **F2** 选「地形验收 · 6068 岛 1」。**Alt+4** 到这张反馈图的中心。**Alt+5** 到中间试验中出现过直条水痕的岩土断面。Alt+6 到支流汇口。这个站在加载天气前按床高选定，距截图中心约 1.06 公里。Alt+1 到先前的坡面，Alt+2 到原河槽，Alt+3 到原洼地出口。WASD 步行，M 看地图。也可从项目根直接运行场景。

```powershell
& 'D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe' --path game res://terrain_review/terrain_sample.tscn
```

### 截图里的三个问题

- 第一版把坡面水流在三角形两端的分配都登记成了河，还把洼地里用于寻找溢口的连线画进了河网。截图内的 556 段线组成 225 个闭环。修订版沿实床找谷底和两岸，遇到山湖分别记录入湖河段与湖口，汇水面积继续向下游传递。浅潭里确有两岸的连续河槽可以保留。
- 两个方坑能追溯到同一批来沙的落点。较深格心堆高 3.27 米，两个本来更低的邻点分别堆高 20.53、31.40 米，堵出了一个比四周低 13.11 米的坑。修订版让相通回水区内的这批泥沙共享剩余库容，旧岩底和原有土层都有记录。用旧网格重算，两个原坑均有向下出口。
- 左侧绿色三角形的原单元只存了 0.682 升水。原投影让它铺满 1,250 平方米。在同一份旧库存、原床面和原出流上，用实际坡降、糙率、湿宽和过水断面核算，湿面为 0.963 平方米。用新床面重放天气后，各单元可以获得不同的水量。

修完这三项，画面中曾留下近乎笔直的蓝色水痕。地貌核收到的起始基岩已经沿百米母格的行被旧刻谷器下切。把这片原地形从 25 米再加密一档，直槽仍在原位，槽底又降低 2.36 米。单独跳过旧刻谷时，X=23800 米的同一段原岩从两岸高、中间低恢复为连续下坡。发布样板从这一组构造岩面开始，并将完整截图范围加入早期岩面调查。第五站可查看当天实际水情。[直条水痕的同址断面](http://127.0.0.1:8647/water.html?run=seed42-terrain-v3&node=6068&island=1&day=85&seconds=27000&station=5)

[截图配准](../../docs/water-evidence/20261202-terrain-shapes/registration.json) · [同机位裸床面](../../docs/water-evidence/20261202-terrain-shapes/dry-beds.png) · [两版网页实拍](../../docs/water-evidence/20261202-terrain-shapes/comparison.png) · [第一版的实测记录](acceptance.json)

### 这次实测到的变化

| 反馈画幅内，第 85 天 07:30 | 退回版本 | 修订样板 |
| --- | ---: | ---: |
| 完整落在登记范围内的源三角面 | 5,222 | 9,290 |
| 调查河线段 / 无向闭环 | 556 / 225 | 0 / 0 |
| 格心比最低相邻点还低超过 1 米 | 11 处 | 0 处 |
| 被坡面径流完全覆盖的三角面 | 39 个，3,867 m² | 0 个 |
| 画幅内湿面积达到 25 m² 的小型蓄水区 | 38 处 | 5 处 |
| 所有正湿面积的小型蓄水区 | 419 处 | 470 处 |

本次上游从构造岩面重新生成，截图里成为一座湖的局部。湖体总湿面积 28.68 公顷，蓄水约 13.12 万 m³，画幅内约 11.02 公顷。实色模式仍能看到浅水细点和蓝边台阶。约 318 米蓝边贴着溢口等高的网边，另一侧还有其他类别的水。全岛调查得到约 894 km 河线，最长一条连续实测河路约 11.09 km。Alt+6 所在汇口开局水深约 1.5 cm。角色站在汇口西侧 2 米，面板和地图读数取原汇口。[逐面水量与分类](../../docs/water-evidence/20261202-terrain-shapes/measurements.json) · [湖体水量](../../docs/water-evidence/20261202-terrain-shapes/lake.json) · [汇口选点](../../docs/water-evidence/20261202-terrain-shapes/confluence.json)

用同一模型、同一湖面高程 1125.028 米复核网格尺度。增加整幅截图的调查覆盖，原两窗与三窗之间有 12.89 公顷相通低地改变了干湿判定。随后仅将最高细分加倍，原位岸边 364 个取样均落在更细的三角形上，代表边长从 12.5 米降至 6.25 米。同一连通低地的并集为 92,480 m²，其中 164 m² 的判定发生变化，约 0.18%。细版床面需 28.35 MB，本样板采用 21.17 MB 的床面。这个比较只检验固定水位下的蓄水边界，开局动态湖岸和全部细水痕另看实际水情。[调查范围对照](../../docs/water-evidence/20261202-terrain-shapes/shore-resolution.json) · [12.5 米与 6.25 米对照](../../docs/water-evidence/20261202-terrain-shapes/shore-12-to-6m.json)

### 成因与存储

在溢口那段约 318 米的分类边上，36 条完整共边各长 8.84 米，在 X/Z 平面只有 45° 与 135° 两个方向。30 个两边相接的顶点中有 7 个转了直角。这 36 条边两侧的地表平面夹角中位数为 0.86°，最大为 3.17°。42 个顶点都覆有松散层，厚度为 0.08～1.23 米。离截图中心最近的直角在（23950，−32350），图中 A、B、C 三点的地表都在 1124.95 米，依次量到的基岩高程为 1123.81、1123.72、1123.89 米。这里量的是湖盆蓄水与其他湿面的交界，两侧均有正水深。此前 0.18% 的固定水位面积差只衡量占地稳定性，坡面转折和边线方向要分别检查。运行 `audit_shape.py` 可重算这些角度和原点岩土。[俯视与沿线岩土断面](../../docs/water-evidence/20261202-terrain-shapes/shore-corner.png) · [形状读数与源顶点](../../docs/water-evidence/20261202-terrain-shapes/measurements.json)

样板从同一星球的两份早期岩面、区域褶皱和岩土柱起算，在两个构造时段直接积分成谷与送沙。整岛参与汇水，调查区按岩面、河谷和有连续面积的洼地加密。地下已提供岩层、有限孔隙蓄水和落水至返泉的等效通路，可步行洞穴仍待开发。床面、开局检查点和天气随游戏打包。网页与 Godot 共读 `game/planet/terrain-sample-v3/groups/6068/`，第一版留作原位对照。

床面使用无损 ZWB2，群栅格使用 ZZG1。第二版另以 `rivers.bin` 保存群级河表。其前四字节为 `ZZR1`，随后是八字节小端原长和 zlib 流，解开后是原 `rivers.tsv` 的逐字节内容。全星 5～10 GB 预算还需要用实际游玩覆盖的岛群、可再生缓存与长期存档一并检验。

整个验收群包为 **40.45 MB**，退回的版本为 30.51 MB，均只详细登记 1 号岛。河表从 8.51 MB 压至 3.31 MB。发布前独立生成的岩面和天气逐字节相同。从群请求到成熟床面约 55.8 秒。从空水量算至真实开局、含逐日检查点约 21 分 43 秒。随包自带开局检查点，本机一次未暂停的无头 F2 开局耗时 16.85 秒，按键移动 3.55 米。两个历日共十二组网页、游戏、M 地图读数通过 2 mm 容差核对，碰撞距源地面最大约 0.12 mm。原生自检、107 项水文与网页定向检查、157 项游戏核心检查和三种子检查均通过。较早的全套 Python 回归有 7 项既有失败，涉及禁用的浮高、旧桥字段和旧聚落管理字段。[版本、体积、时钟和逐点读数](../../docs/water-evidence/20261202-terrain-shapes/playback.json)

Windows 预设从打包内的 F2 场景读入相同床面和六个测点，原位数据已在实际 PCK 内核对。退回的第一版留在工作区，供两个网页版并排比较。本机产出的 `build/terrain-sample-v3/pck/Play-6068.cmd` 可直接进入修订样板。测试 PCK 为 2.175 GB，包括现有游戏资源、六个预制剧情群和修订样板。[Windows 包指纹与实机记录](../../docs/water-evidence/20261202-terrain-shapes/playback.json)

### 复现与核对

使用生成器专用环境，先按 [Rider 说明](../../docs/BUILD-RIDER.md) 构建 `zhouzhu_gen_cli` 和 `zhouzhu`。以下命令从 `extern/skyisle-gen` 执行。

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
& $py core/build.py --extension-dir ../../build/terrain-sample-v3/native-final --test
& $py ../../tools/terrain-sample/prepare.py
& $py ../../tools/terrain-sample/audit_shape.py
```

第一条构建网页版用的同版原生核。第二条用 `config/watershed_group.toml` 与 `config/watershed_terrain_sample_v3.toml` 冷生成新包。用 `--use-shipped` 可直接登记已随游戏提供的包。用 `--watershed-checkpoint <文件>` 可从核过床面、天气、岛号和时刻的实际检查点继续。第三条从两个原生包重算截图范围内的河段、闭环、坑深、湿面和水量误差。本机调试台运行时，`& $py ../../tools/terrain-sample/verify.py` 会打开无头 Godot，对照两天的网页、角色地面、碰撞和 M 地图。

要独立重做岸线尺度检查，复制样板 `watershed/config.tsv`，仅将 `watershed.detail_refinement` 从 8 改成 16，用 `zhouzhu_gen group` 为 seed 42、节点 6068、岛 1 输出到独立目录。此项只需第 0 天的成熟岩面。`shore_check.py <原包目录> <细包目录> --output <结果.json>` 会用同一湖内测点、固定湖面和 2 米统计格比较两份源三角床面。

### seed42 发布容量

从项目根运行以下命令，可在新目录得到游戏现有读包器支持的独立行星包。已有 ZZG1 群栅格和 ZZR1 河表直接复制。旧栅格和河表按相同格式压缩，逐个解开对照原始字节。其余文件逐份复制并核对 SHA-256，包括与床面绑定的水情检查点。

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
& $py tools/export_planet.py --compact-existing game/planet/seed42 build/terrain-lab/compact-seed42 --report build/terrain-lab/seed42-storage.json
```

这次实际发布了全星 8,000 群的远景与共享数据，以及六个剧情群的 245 座精细岛。源目录 2,041,794,118 字节，新目录 **1,799,670,001 字节**，紧凑栅格和河表共省 242,124,117 字节。共享数据占 195,716,453 字节，六群精细数据占其余部分。5 GB 与 10 GB 总预算各剩 3.20 GB 与 8.20 GB。若为剩下 7,994 群都常驻精细数据，连同存档与缓存，平均每群可用约 0.40 MB 至 1.03 MB。完整游玩后的常驻容量、重建等待时间与玩家改动的长期增量还需实测。6068 岛 1 的 40.45 MB 曲面验收源包另在开发目录中。[逐群与逐文件容量](../terrain-view/evidence/seed42-storage.json)

用游戏的 `parse_world_grid` 和 `parse_compact_rivers` 逐群读回六张压缩栅格和六份河表，得到 15,407 条登记河段。全星远景实际读回 8,000 群、16,026 条分档记录。正式游戏目录与这个独立发布目录可分别使用。

### 6068 岛 1 的阶段四分页验收

[8676 地形与地下台](http://127.0.0.1:8676/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&explode=1&structure=1) · [8676 水系台](http://127.0.0.1:8676/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4&above=1) · [阶段四口径](../../docs/archive/discussions/DISCUSS-TERRAIN-WATER-REWORK-20261212.md#九阶段四分页与容量实测) · [实测](../terrain-view/evidence/6068-phase4/acceptance.json) · [容量](../terrain-view/evidence/6068-phase4/budget.json)

已有样板与本次 DLL 时，在项目根运行 `.\tools\terrain-sample\Play-Body3D.cmd --phase4`。等左上出现站名，用 Alt+1 至 Alt+4 到主河深潭、半岛、陡崖和入湖口，M 打开地图。可以连续切站检查落脚，再在各站等待近景水面和整块地形接管。场景只将包路径指向 `build/island-body-6068-phase4/game/groups/6068`，未替换正式行星资料。无参数启动仍沿用原样板。

#### 复现分页和游戏验收

以阶段三通过的 `island-1.zib`、`body-generation.json`、`connections.json` 和原样板的 `baseline`、`game` 目录为输入。制包会校验 v4、天气和测点来源，整包读回后验证还原的 v4 每个字节相同。已有产物可跳过制包。重建时停止读取同一份源包的服务。命令均从项目根开始。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$sample = Join-Path $PWD "build/island-body-6068-phase4"
Push-Location extern/skyisle-gen
try {
    & $python -B core/build.py --jobs 8 --extension-dir "$sample/native" --test
    & $python -B ../../tools/terrain-sample/prepare_body3d_rework.py --phase4
    & $python -B ../../tools/terrain-sample/prepare_body3d_game.py --phase4
} finally {
    Pop-Location
}
```

按 [Rider 配置](../../docs/BUILD-RIDER.md) 构建 `zhouzhu` 与 `zhouzhu_core_tests`。下列命令沿用上方变量，按需选择。第一条会生成容量核算使用的五份改地测试存档。完整无头验收固定各个登记日期以便和网页原生读数比较。第二种无头命令保持时钟走动，连续换站，逐站核对当秒水情，省去水面等待和换年检查。两种报告分别保存在样板目录的 `game_verify_report.json` 和 `landings_report.json`。

```powershell
.\cmake-build-debug\zhouzhu_core_tests.exe island_body_pages island_body_contacts island_body_storage map_image planet_columns sea_descent
$env:ZHOUZHU_BODY3D_TRACE = "1"
& $python -B tools/terrain-sample/verify_body3d_game.py --phase4
& $python -B tools/terrain-sample/verify_body3d_game.py --phase4 --landings-only
```

8676 已在运行时直接使用上方链接。本次服务加载的是同一构建复制到 `serve-8676` 的扩展，避免占用原扩展。重新启动时可以直接指定 `native`。

```powershell
Push-Location extern/skyisle-gen
try {
    & $python -B ../../tools/water-view/serve.py --port 8676 --out "$sample/web" --native-dir "$sample/native" --water-cache "$sample/views-water" --water-sources "$sample/sources.json"
} finally {
    Pop-Location
}
```

#### 整星容量核算

上节给出的是早期发布快照。阶段四重新逐文件统计当前正式目录，并核对独立重包、样板群、旧版访问目录和改地存档。首次制备时用新目录，已有同版重包及报告可复用。选择实际存在的剧情目录，脚本只统计文件长度和版本，不写入剧情目录。输出为 `$sample/budget.json`，其中 `measured` 为文件实测，`stress_replay` 是六群实包大小循环回放。没有清理缓存、删除存档或自动生成其余 7,994 群。

```powershell
if (-not (Test-Path -LiteralPath "$sample/compact-seed42")) {
    & $python -B tools/export_planet.py --compact-existing game/planet/seed42 "$sample/compact-seed42" --report "$sample/seed42-storage.json"
}
$story = "$env:APPDATA/Godot/app_userdata/州渚/worlds/seed42-valley-v3-6d4b081"
& $python -B tools/terrain-sample/audit_body3d_budget.py --story $story
```

#### 普通群分页走访与重访

用 `.\tools\terrain-sample\Play-Body3D.cmd --visits` 进入独立走访档，按 F2 选「行星」，点群后按 T 或双击。正式六群照常读取。其他群第一次进入时由进程内生成器按岛写出 ZIB1 v5。可用 5760、6069 复核。关窗保存，下一次从剧情开局进入后再去原群查看。首次生成有等待时间，缓存命中也要等场景和碰撞就绪。

- 交互档放在 `build/island-body-6068-phase4/visits-v5/play`，按种子和配置指纹分开。默认开启沿途预取。只有此入口和专项测试启用分页走访，普通开局、旧版存档、`--phase4` 岛内四站和两个网页入口均沿用原路径。
- `groups` 最多常驻 800 MB，另有一个最多 256 MB 的暂存槽。按生成先后释放未占用的完整包，若空间不足且余下群仍被占用则拒绝发布。不会从正式剧情、旧缓存、营造 `works` 或记忆 `memory` 挪出空间。遇到来源不明的文件会报错并保留。
- [实测与分项账单](../terrain-view/evidence/6068-phase4/visits.json)使用同一场景，关闭沿途预取，把常驻和暂存各缩到 24 MB 以强制两次淘汰。启动两个独立无头进程，分别做首次访问、改地、开田、换群、重建、关档与重启后读回。首程先从 6068 去 5760，返回 6068，再到 6069，经 6329 转回 5760，最后返回 6068。绕行 6329 使 6069 离开近景保留区。各群均经真实请求进入，计至物理站稳并有可用碰撞。

使用上节的 `$python`、正式包、独立样板及 `island_body_storage` 的五份夹具。启动前构建本次 DLL，选一个未用过的目录名。仅复算账单可给第二条命令追加 `--audit-only`。已有另一轮同源账单时，可加 `--memory-run <旧目录名>`，记忆大小对两轮取较大值。归档用 `run13` 的最终计时及 `run11`、`run13` 的记忆读数。输出在 `$sample/visits-v5/<目录名>/`，包括两个进程的日志、退出码、逐群计时和 `visits.json`。容量审计只使用首次盘点归档的旧缓存字节数。

```powershell
.\cmake-build-debug\zhouzhu_core_tests.exe visit_cache watershed_archive job_pool dev_manual
& $python -B tools/terrain-sample/verify_body3d_visits.py --run review-01
```

### 6068 岛 1 的阶段三地下验收

[本机地形台](http://127.0.0.1:8675/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&explode=1&structure=1) · [第④层单看](http://127.0.0.1:8675/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&structure=1&layer=4) · [#0 洞厅剖面](http://127.0.0.1:8675/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&cavity=0&section=1) · [#36 矿脉](http://127.0.0.1:8675/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&cavity=36) · [#41 浮石巨洞](http://127.0.0.1:8675/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&cavity=41) · [水系台入湖口](http://127.0.0.1:8675/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4&above=1)

[19 张原图和逐项入口](../terrain-view/evidence/6068-phase3/review.html)读取本机 `build/island-body-6068-phase3/web-check/` 下的原始网页截图。截图不随 Git 分发，页面内的在线链接可独立使用。[测量与指纹](../terrain-view/evidence/6068-phase3/acceptance.json)和[水账口径、验证边界](../../docs/archive/discussions/DISCUSS-TERRAIN-WATER-REWORK-20261212.md#八阶段三地下地质体验收)随仓库保留。

在地形台右栏选择地下空间。岩溶通路可切到落水漏斗和返泉潭，点“回到地下体”查看廊道。点“过此处剖切”按本体高程窗口看局部，单击切面查岩柱。整岛剖面下点“重新点选 A-B”，在岛上单击两点，完成后自动转向剖面。用“正对剖面”恢复视角。结构放大和剖面垂向倍率分别控制分层示意和切面观察。

#### 从原样板复现阶段三

与阶段二共用原样板、原天气和生成器专用环境，另保留 `build/island-body-6068-phase2/island-1.zib` 作为逐站水账对照。已具备阶段三产物时直接使用下方启动命令。重建前先停止读取该产物的服务。以下命令从项目根开始，只写入独立样板和生成器构建目录，不替换游戏数据。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$sample = Join-Path $PWD "build/island-body-6068-phase3"
Push-Location extern/skyisle-gen
try {
    & $python -B core/build.py --jobs 8 --extension-dir "$sample/native" --test
    & $python -B ../../tools/terrain-sample/prepare_body3d_rework.py --phase3
    & $python -B ../../tools/terrain-sample/audit_subsurface.py --report "$sample/underground.json"
    & $python -B ../../tools/terrain-sample/audit_connections.py --sample $sample --report "$sample/connections.json"
    & $python -B ../../tools/terrain-sample/audit_water_mesh.py --sample $sample --report "$sample/aperture-mesh.json"
} finally {
    Pop-Location
}
```

从项目根启动 8675。已在运行时直接打开上方入口。本轮服务使用 `serve-8675` 中同一构建的扩展副本，以免占用 `native`。阶段二仍使用 8674。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$sample = Join-Path $PWD "build/island-body-6068-phase3"
Push-Location extern/skyisle-gen
try {
    & $python -B ../../tools/water-view/serve.py --port 8675 --out "$sample/web" --native-dir "$sample/native" --water-cache "$sample/views-water" --water-sources "$sample/sources.json"
} finally {
    Pop-Location
}
```

### 6068 岛 1 的阶段二游戏验收

从项目根运行 `.\tools\terrain-sample\Play-Body3D.cmd --phase2`。用 `Alt+1` 看主河深潭，`Alt+4` 看入湖口，`Alt+3` 看陡崖，`M` 切换地图，`F3` 飞行。脚本省略参数和 Rider 的 F2 入口都保留原包，`--phase1` 仍可打开阶段一。

打开[八组同机位对照](../terrain-view/evidence/6068-phase2/compare.html)，拖动分界线比较左侧阶段一与右侧阶段二，按 `1` 或 `2` 看对应整图。对照页直接读取本地 `build/island-body-6068-phase1/banks/` 和 `build/island-body-6068-phase2/banks/` 下的原图。深潭拍第 72、85、87 天，入湖口拍第 85、86、87、94、72 天。第 72、94 天的入湖口主要是露滩，可在 [8674 入湖口俯视与剖面](http://127.0.0.1:8674/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4&above=1) 查看水下展宽，再到 [8674 地形台](http://127.0.0.1:8674/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000) 看岛缘和底壳。

[实测摘要和逐帧指纹](../terrain-view/evidence/6068-phase2/acceptance.json) · [判读范围和六日测量](../../docs/archive/discussions/DISCUSS-TERRAIN-WATER-REWORK-20261212.md#七阶段二实机网格与水体复核)

#### 从原样板复现阶段二

沿用下节的原样板、配置、天气和生成器环境。还需要 `build/island-body-6068/` 内的 `baseline/groups/6068/` 与 `game/groups/6068/terrain_review.json`，核对机位时需保留阶段一的 `banks/frames.json`。重新制备前先停止使用阶段二产物的服务。以下命令从项目根开始，仅在独立样板开启冲积岸坡。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$sample = Join-Path $PWD "build/island-body-6068-phase2"
Push-Location extern/skyisle-gen
try {
    & $python -B core/build.py --jobs 8 --extension-dir "$sample/native" --test
    & $python -B ../../tools/terrain-sample/prepare_body3d_rework.py --phase2
    & $python -B ../../tools/terrain-sample/audit_connections.py --sample $sample --report "$sample/connections.json"
    & $python -B ../../tools/terrain-sample/audit_water_mesh.py --sample $sample --report "$sample/aperture-mesh.json"
    & $python -B ../../tools/terrain-sample/prepare_body3d_game.py --phase2
} finally {
    Pop-Location
}
```

按 [Rider 编译说明](../../docs/BUILD-RIDER.md) 构建 `zhouzhu` 与 `zhouzhu_core_tests`。先检查游戏网格与实挂场景，再用生产渲染器在屏外重拍。`--banks` 会覆盖阶段二目录里的同名图片与记录。保留旧结果时跳过重拍，直接核对已有文件。

```powershell
.\cmake-build-debug\zhouzhu_core_tests.exe island_body_view
.\cmake-build-debug\zhouzhu_core_tests.exe island_body_connections
& $python -B tools/terrain-sample/verify_body3d_game.py --phase2
& $python -B tools/terrain-sample/verify_body3d_game.py --phase2 --banks
Push-Location extern/skyisle-gen
try {
    & $python -B ../../tools/terrain-sample/audit_banks.py --sample $sample --report "$sample/bank-audit.json"
} finally {
    Pop-Location
}
```

已有完整样板时，只需设置上面的 `$python` 和 `$sample`，在 8674 未启动时执行下列命令。本轮服务使用单独的 `serve-8674` 扩展副本，阶段一仍使用 8673。

```powershell
Push-Location extern/skyisle-gen
try {
    & $python -B ../../tools/water-view/serve.py --port 8674 --out "$sample/web" --native-dir "$sample/native" --water-cache "$sample/views-water" --water-sources "$sample/sources.json"
} finally {
    Pop-Location
}
```

### 6068 岛 1 的阶段一水系网页

2026-12-12 三端验收驳回后的独立候选使用本机 8673 端口。打开 [暴雨入湖口](http://127.0.0.1:8673/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4&above=1) 或 [久旱深潭](http://127.0.0.1:8673/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=72&seconds=27000&station=1&above=1)。登记的世界坐标和岸边相机沿用旧包。依次核对实水、裸床、实色分类。选择「沿河纵剖」查看当前点前后各 250 米，勾选「沿整段深泓展开」可追到相连湖心。「过点横剖」沿深泓法线展开。「拉线 A–B」可拖动或依次点击两点，穿过陆地时水位线留空。图中沿线移动可在场景内定位。点击「定位一条正在出水的地下通路」，打开地形河网并转到低角度，检查切去一侧的地形、水面、河网和拾取是否一致。

**复现条件**。原样板的 `body-generation.json`、`island-1.zib`、`baseline/groups/6068`、`game/groups/6068` 和生成器 `out/seed42` 均在本机。旧版复测还需要原样板的 `native`。三个配置文件、天气、群签名和原岛体指纹须能匹配。下面从项目根进入生成器目录，使用专用环境和已有的 MSVC x64 配置。重建前停止同一份候选的服务。旧样板保持只读。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$sample = Join-Path $PWD "build/island-body-6068-phase1"
Set-Location extern/skyisle-gen
& $python -B core/build.py --jobs 8 --extension-dir "$sample/native" --test
& $python -B ../../tools/terrain-sample/prepare_body3d_rework.py
& $python -B ../../tools/terrain-sample/audit_connections.py --sample $sample --report "$sample/connections.json"
& $python -B ../../tools/terrain-sample/audit_water_mesh.py --sample $sample --report "$sample/aperture-mesh.json"
& $python -B ../../tools/water-view/serve.py --port 8673 --out "$sample/web" --native-dir "$sample/native" --water-cache "$sample/views-water" --water-sources "$sample/sources.json"
```

若已有完整候选，只需设好路径并执行最后一条命令。本轮验收服务使用同一扩展的 `serve-8673` 副本，便于隔离编译产物。旧版可将 `audit_connections.py` 的 `--sample` 改为原目录并将 `--report` 写入候选目录的 `baseline.json`。旧包会检出原问题并返回非零。旧内核缺少深泓样条接口，站间直线复测的旧档数量只用于定位。[六日摘要](../terrain-view/evidence/6068-phase1/acceptance.json) · [测量范围与验收状态](../../docs/archive/discussions/DISCUSS-TERRAIN-WATER-REWORK-20261212.md#五阶段一网页候选复核)

### 6068 岛 1 的阶段一游戏验收

在仓库根目录运行 `.\tools\terrain-sample\Play-Body3D.cmd --phase1`。用 `Alt+1` 看主河深潭，`Alt+4` 看河段 2 入湖 25，`M` 切换地图，`F3` 开启飞行。人物站在干岸，读数取登记点。无参数的脚本和 Rider 的 F2 入口仍选用下节的原包。

复现时先准备上节的独立候选和原样板的 `terrain_review.json`、`baseline/groups/6068`。按 [Rider 编译说明](../../docs/BUILD-RIDER.md) 构建 `zhouzhu` 和 `zhouzhu_core_tests`。以下命令从仓库根开始，用原岛体与天气指纹检查包来源，制包时保留网页四站及岸边相机，并重新定位新地形上的交互探针。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
Push-Location extern/skyisle-gen
try {
    & $python -B ../../tools/terrain-sample/prepare_body3d_game.py --phase1
} finally {
    Pop-Location
}
.\cmake-build-debug\zhouzhu_core_tests.exe island_body_view island_body_connections
& $python -B tools/terrain-sample/verify_body3d_game.py --phase1
& $python -B tools/terrain-sample/verify_body3d_game.py --phase1 --banks
```

`island_body_view` 和 `island_body_connections` 在阶段二包存在时优先检查阶段二，缺少时回到阶段一。后者逐日检查主河、河湖口、湖心路径和相邻分块。`--banks` 用生产渲染器在屏外拍摄，重拍会覆盖同名文件。新包、`game_verify_report.json` 与 `banks/` 都在 `build/island-body-6068-phase1/`，旧包和正式包保持原样。[实测摘要](../terrain-view/evidence/6068-phase1/game.json) · [画面判读与限制](../../docs/archive/discussions/DISCUSS-TERRAIN-WATER-REWORK-20261212.md#六阶段一游戏和地图复核)

### 6068 岛 1 的 ZIB1 游戏验收

在仓库根目录运行以下命令。脚本读取原独立样板的 `build/island-body-6068/island-1.zib`、同目录 `native` 和 6068 基础群包。只在 `build/island-body-6068/game/groups/6068/` 出包。其他岛的地形栅格逐字节保持，正式 seed42 包不参与写入。网页先登记同源底包，再制包校验岛屿签名、天气和 ZIB1 指纹。本机沿用上次独立样板的只读备份，保有最初底包时可将 `$group` 换成 `build/reach-review-6068/both-6m/groups/6068`。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$group = "build/island-body-6068/baseline/groups/6068"
& $python -B tools/terrain-sample/register_body3d_web.py --group $group --planet-run extern/skyisle-gen/out/seed42
& $python -B tools/terrain-sample/prepare_body3d_game.py --group $group
& $python -B tools/terrain-sample/audit_body3d.py
& $python -B tools/terrain-sample/verify_body3d_game.py
```

同一份岛体和天气只改了水位算法时，用 `& $python -B tools/terrain-sample/prepare_body3d_game.py --group $group --reuse-stations` 代替上面的制包命令。这会保留四站、交互探针和两台相机的眼位与视线，按同一批候选位置重新标出开局水深达到 12 厘米的网格检查点。12 厘米是覆盖检查的取样条件，实水建面门槛仍为 8 厘米。复用前检查岛体指纹、天气字节和六日落脚处水深。做新旧对照时先另存旧版 `banks/` 和报告，重拍会写入同名文件。

制包同时把四站位置和岛体指纹写回独立样板的 `sources.json`。在项目根运行 `.\tools\terrain-sample\Start-Web.ps1 -Body3D`，水系与地下视图共用本机 8672 端口。已启动时可直接打开[第 85 天入湖口](http://127.0.0.1:8672/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=85&seconds=27000&station=4)、[第 87 天主河深潭](http://127.0.0.1:8672/water.html?run=seed42-body3d&node=6068&island=1&year=0&day=87&seconds=27000&station=1)或[整岛五层爆炸全貌](http://127.0.0.1:8672/terrain3d.html?run=seed42-body3d&node=6068&island=1&year=0&day=86&seconds=27000&explode=1)。第一、四站可切换岸边平视、局部俯瞰、裸床与实水。切历日保持选定的测点与预设视角。地图上量的是测点水深，站立处在干岸。

制包完成后可通过以下任一方式在游戏实机进入 6068 岛 1 的 `ZIB1` 样板岛（非正式剧情 `world_seed42`）：

1. **Rider 直接启动 / 调试**。按 `zhouzhu` 配置启动游戏后，按 **`F2`** 选择 **`4  地形验收 · 6068 岛 1（快速地貌样板）`**。开发环境检测到 `build/island-body-6068/game/groups/6068/watershed/island-1.zib` 时自动载入独立包。`Alt+1/2/3/4` 依次前往主河深潭、非凸湖湾、裸岩崖、河段 2 入湖 25 的干岸。`F3` 开启飞行，`M` 查看地图。
2. **命令行或脚本直达样板场景**：双击运行 `tools/terrain-sample/Play-Body3D.cmd`，或在仓库根目录执行：

```powershell
$package = (Resolve-Path "build/island-body-6068/game/groups/6068").Path.Replace('\','/')
& "D:/Program Files/Godot/Godot_v4.4.1-stable_win64.exe" --path game res://terrain_review/terrain_sample.tscn -- "--terrain-package=$package"
```

验证前按 [Rider 编译说明](../../docs/BUILD-RIDER.md) 构建 `zhouzhu` 与 `zhouzhu_core_tests`，确认 Ninja 记录的 MSVC 依赖前缀与编译环境语言一致。全岛核心回归使用 `cmake-build-debug/zhouzhu_core_tests.exe "[island_body]"`。更换原生核或登记测点后重启样板服务，缓存键随源文件和测点更新。同一份床面供不同历日只读复用。

`verify_body3d_game.py` 默认无头，将四站落脚、碰撞、原生水深、游戏和地图的对照写入 `build/island-body-6068/game_verify_report.json`。需要对照实际光照和水面时，单独运行 `& $python -B tools/terrain-sample/verify_body3d_game.py --banks`。屏外 GPU 窗口沿用实际天气和开局时刻，复用网页登记的 1.65 米眼高与固定视线。等待地表和目标水块换代后，保存河口五日和深潭三日原图、`frames.json`、退出码及日志到同目录下的 `banks/`。画面中保留游戏时钟暂停提示。图像用于人工复核。

`audit_body3d.py` 输出 `build/island-body-6068/inlet-audit.json`。按群包真实天气的第 72、85、86、87、94、177 天 07:30 检查全部入湖河的回水、淹没岸线与退水通流。第 86、87 天在 Reach 2 → Lake 25 原窗口以 2 m 网格分别量湖面超高与相邻湿点阶差。第 85、86 天按 30 湖各自的连通湿域，量岸距超过 15 m 的湖床额外下切。裸床、断面和独立湖面均由原生扩展返回。

全岛回归由源档登记各湖的中心、岸线及框外涨水点，每条登记的入湖与出湖河段都有独立断面，另覆盖两处既有反馈窗口。水深至少 0.12 m 的源探针只允许被一张游戏水面覆盖。核心额外核对动水顶点法线和切线、覆土岸坡的硬拆面、实际地面顶点的草本季相，并在第 72、85、94 天及第 177 天末检查湖岸与截图窗口的散点，要求无水下乔木且跨日下标不变。无头场景再检查实挂网格和地面，不需要打开可见窗口。

无头报告位于 `build/island-body-6068/game_verify_report.json`。三站使用游戏完整的 80 米同步碰撞准备范围，另查四周 ±36 米的碰撞就绪。单站同步耗时应小于 180 ms，单格挖掘应小于 35 ms。报告也记录逆向换日时的碰撞体和水面保留、窄溪实际入网、超量程水工拒绝，以及挖深 30 米后没有地表水源的台地仍然无水。原固定台地点的山脊凸量为约 0.081 米，按新的 0.03 米门槛保持无雨洼。雨洼使用制包时同源实测的相邻低渗微凹点。

当前生成器支持河段坝槛、关闸和源汇。湖盆覆写与按正值闸宽调流没有源实现，游戏不接受这两类输入。
