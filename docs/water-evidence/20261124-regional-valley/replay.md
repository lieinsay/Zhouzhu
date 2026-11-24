# 复核整岛汇流与原出生河谷

在主仓库根目录使用生成器的 NumPy 2.5.2 环境。独立校验从每个顶点的面积和出流方向重建河网，再从过流路线上的原生三角形、床面高程及真实水面复算连续深水长度。潭水存量按三角形裁切积分，从两边都浸水的公共边寻找相通水面。

```powershell
& "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe" docs/water-evidence/20261124-regional-valley/verify.py
```

`observations.json` 汇总原坐标、地形、流域、时间序列、真实过流及留水调查。`geometry.npz` 保存与记录键对应的数值数组。原生 100 米土地掩膜、雨量场和逐日天气在 `input_receipts` 中有独立指纹。`replay-manifest.json` 列出试验脚本的内容散列及生成器提交。

完整演化需要本机的原始岩土、天气和两轮前置试验生成的本地大型产物。三个脚本包均按主仓库根目录解压，在生成器根目录 `extern/skyisle-gen` 下启动。试验采用本仓库指向的 `aa5447c` 原生内核。`core/build.py --test` 可使用通常的扩展位置，亦可用 `--extension-dir` 输出到独立目录并通过 `SKYISLE_LOCAL_KERNEL` 指向该扩展。[基础流域和天气驱动](../20261123-ordinary/replay.md) · [原生深水量测](../20261124-deep-channel/replay.md) · [本轮驱动](replay.zip)

```powershell
$py = "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe"
$study = '../../build/valley-network-20261124'
foreach ($island in 6068,6067,6070,6062,6320) {
    foreach ($mode in 'belt-parent','marker') {
        & $py "$study/prepare.py" $island $mode 100 50
    }
    & $py "$study/form_region.py" $island marker
    & $py "$study/survey.py" $island marker
    & $py "$study/valley_floor.py" $island marker
    & $py "$study/hydrology.py" $island marker normal-only
    & $py "$study/river_mouth.py" $island marker
}
& $py "$study/hydrology.py" 6068 marker dry-only
& $py "$study/follow.py" 6068 marker 4
& $py "$study/lake_check.py" marker
& $py "$study/direct_opening.py"
& $py "$study/storm_refinement.py"
& $py "$study/check_playable.py"
& $py "$study/opening_comparison.py"
& $py "$study/shared_drought_basin.py"
```

`registration.json` 依次记录最初的断层组合、增补的区域构造假设、固定的五处测试河段和开局历时的修订依据。`form_region.py --step 250` 从初态独立重做地貌步长对照。`follow.py` 依据实际主干布网，同时保留出生谷的细网。`direct_opening.py` 管理第 0 天至第 85 天 7:30 的水、孔隙水和砂砾。`storm_refinement.py` 从第 84 天留存的同一实体状态出发，把开局暴雨的床面更新时间间隔控制在半小时以内。`check_playable.py` 接续较细步长所得的真实存水，回放一整年，按该河流自身的 336 个正午流量选平水日和连续最枯的 30 天。`open_depth.py` 在原生三角形上进一步检查扣除蓄水后的连续水深。`spawn_bank.py` 在原角色脚下核对是否有水和离最近湿地面的距离。

`shared_drought_basin.py` 对最枯的每个正午，沿双方均浸水的原生三角形公共边寻找两个原潭位所属的蓄水区，并分别积分相通水体和整个地形湖盆的水量。完整对照产物齐备后，`export.py` 汇总源数组、原位三角形和脚本包。本页开头的 `verify.py` 可直接在已归档证据上运行。

早期的单向来沙试验、网格聚合测速和截短日历只作为诊断，保存在脚本包中。`multi-quad-research.patch` 是对独立测速扩展的记录。正式验收使用 `aa5447c` 的原生水网格。
