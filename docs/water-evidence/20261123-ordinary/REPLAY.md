# 复核普通河谷试验

在生成器专用 Python 环境运行本目录的 `verify.py`，即可用保存的原生断面、过水面和潭底三角形重新计算结论。项目环境为 numpy 2.5.2，复核这些观测不需要启动游戏。

`replay-inputs.json` 登记五座岛的原始岩土、逐日天气和参考床面文件散列。`replay-drivers.zip` 保留本次用到的测量脚本。解压时以主项目根目录为基准。完整的大型网格、逐日状态和原生内核存放在本机 `build/ordinary-valleys-20261123` 和 `build/river-trial-20261120`。单独下载这份小证据包，可以复算观测，重新演化整个世界还需要相应的大型源数据或重新从种子生成。

完整试验从 `extern/skyisle-gen` 工作目录运行。`prepare_peers.py` 和 `register_valleys.py` 先登记对照岛与固定河谷，`independent_rock.py` 生成独立分辨率的早期岩面，`long_bank.py` 演化 20 万年地形并保存水沙来源。`strip_inputs.py` 量取同一地形上的横断面，`run_landform.py` 根据天气分布、真实出口与有限松散料更新河床，`formed_case.py` 将新床面和覆土孔隙转回原生网格。每份试验目录的 `setup.json` 记录它的起点、参数和所用断面。

`water_trial.py` 连续回放天气，`observe_noons.py` 从完整流量序列选平水、枯水和洪峰。`coupled_flood.py` 可在一场雨内交替解水流和搬沙，`observe_flood.py` 复核实际钟点的原生水面。`pond_flux.py` 和 `pool_origin.py` 分别追踪水从哪里进出和出口地形怎样形成。`fixed_lake.py` 在同一处湖底只统计实际连通的水体，再量各条横截线的连续湿宽。

画面验证使用独立游戏副本。`story_capture.py` 加载正式角色、相机和渲染材质，将源网格水面显示、隐藏、再显示。每幅原图对应的日期、天气、角色眼位、像素信号和源数据读回误差见 `observations.json`。

六年前史试验使用 `stable_study.py`、`calendar_reach.py` 和 `birth_year_bed.py`。其中 `face_feeder.py` 在原生过水面量砂砾通量，`gravity_strip.py` 扩展砂砾可滑到的地形。`selected-tests.json` 汇总所选方案与同一批普通岛的结果。`triangle-witnesses.npz` 给出深水路线依次穿过的真实床面三角形、两端的世界坐标和当地水位。`verify.py` 在原三角形中分别计算两端深度，逐段验证相接并重算长度。`6068-fixed-sites.json` 单独追踪登记潭底和深段的固定坐标，`6068-pool-paths.json` 追踪枯水时经过跌水面的实际流量。

本机的原始输入、来沙记录和区域地貌已生成后，可在生成器根目录重放下列两个试验。驱动默认使用生成器当前编译的 `_core`。需要指定相同版本的隔离内核时，将 `SKYISLE_LOCAL_KERNEL` 设为对应扩展的完整路径。

```powershell
$python = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$trial = '../../build/ordinary-valleys-20261123'
& $python -B "$trial/stable_study.py" 6068 network-feed-50 before-wide-history stable-wide-six --years 6 --rings 24 --birth-series year0-wide-weather
& $python -B "$trial/lake_fill_trial.py" 30
& $python -B '../../docs/water-evidence/20261123-ordinary/verify.py'
```

`6320-lake.json` 与 `6320-lake-geometry.npz` 同时保存三档地形试验和两档实体回填压力试验。`fines_budget.py` 追踪成熟地貌年的真实细泥来源，`lake_fill_trial.py` 将有限来沙全数回填到原湖最低处，在新床面上解同一段枯水天气。复算脚本检查三角形积分得到的水量、水宽、细料与水的局部收支。

`6068-valley-map.png` 从真正的 7:30 水面和岩土三角形生成。`6068-flood-locations.json` 分别登记雨前潭底、雨后最近的小洼和原镜头中能看见的小潭。`6068-nearby-hollow.json` 及同名 `.npz` 另外保存原镜头之外深潭的单一连通水体和横截线。`grain-conditions.json` 检验岩性供料和同一水流面在不同砂砾粒径下的活动情况。

`post_storm_study.py` 在洪水后的同一张床面回放实际开局和六年水情，`season_pool.py` 逐个正午复核固定潭的水量和局地通流。`moving_lowflows.py` 从 7:30 接手同一份砂砾及外部库存，把河床继续演化到第 321、1045 天的实际枯水，`measure_moving_dry.py` 检验三个先前登记的固定坐标。`moving-dry-321.json`、`moving-dry-1045.json` 是动床档案。两种试验的水量按各自真实床面解释。

第 1045 天的离屏相机第一次在 Godot 载入阶段以异常信号退出。同一数据、时钟和相机再次启动成功，截图由成功运行的地形读回与水面开关证实，首次失败日志的散列保存在 `observations.json`。对应日期是小雪天气，雪地和水面的颜色接近。

`wet_control.py` 对 4398 原登记西侧湖盆执行当前的全岛岩土地貌演化，`wet_certificate.py` 在包含所有湖盆单元和地下通路、遇到真实跨界水位便扩展的水文域复算。`--warm 7` 与 `--warm 40` 都从空水量起算到第 1434 天正午，分别建立 7.5、40.5 天窗口。`4398-wet-control-geometry.npz` 可复算各自单一连通湖体的体积、深度和最大连续横宽。
