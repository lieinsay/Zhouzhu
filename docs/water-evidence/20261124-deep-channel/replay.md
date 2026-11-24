# 复核 6068 出生河谷的深水实测

在主项目根目录，用生成器专用 Python 执行以下命令。复核只读本目录的证据包，需要 NumPy 2.5.2。

```powershell
& "$env:LOCALAPPDATA/venvs/skyisle/Scripts/python.exe" docs/water-evidence/20261124-deep-channel/verify.py
```

`observations.json` 记录原出生点、五个固定河段、天气日期、床面来源、逐日演化和洪水收支。`geometry.npz` 保存原生三角形、对应水面、路线、实际过水记录和流量序列。深水长度可由源三角形中的折线独立复算。地形蓄水时长和各年的真实水深分开保存。

完整重跑需要本机的大型原始岩土和天气数据、原生生成器提交 `d850521` 及上一轮的区域演化产物。两个脚本压缩包都以主项目根目录为解压基准。生成器工作目录是 `extern/skyisle-gen`。脚本包与大型依赖之间的文件散列在 `source-manifest.json` 和 `observations.json` 中。[上一轮输入与驱动](../20261123-ordinary/replay.md) · [本轮脚本](experiment-code.zip)

首先执行 `study_data.py` 固定原河谷，在单个流域运行 `paired.py 6068 section_mean mixed_strips stream_tubes` 做同量来水、来沙的对照。其他四座岛使用相同入口和各自的真实输入。`material_resolution.py` 用原始有限岩土重做细网格。`opening_trial.py` 先按开局前年份形成河床，`storm_check.py` 再把水流和砂砾一起推进到真实开局的第 85 天 7:30。`registered_pulse.py` 则把同一场雨施加到最初发现深段的床面。两类过洪试验各自有独立的输入、收支和之后的平水观测。

用 `season_witness.py` 检查两副冻结床面进入平水流量范围的所有日期。用 `spawn_distance.py` 计算从原角色坐标到各段连续深水的距离，`near_player.py` 复测靠近玩家的一段。全部试验结束后，`compile_evidence.py` 导出紧凑证据、画图并执行独立复算。
