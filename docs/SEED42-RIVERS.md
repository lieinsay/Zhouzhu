# seed42 正式发布包与 6068 开局契约

> 本文件仅记录当前仓库**只读正式发布包 `game/planet/seed42/`** 的有效契约与 6068 开局基线。  
> 2026-10-06 / 10-10 / 10-31 早期四群发布过程与旧哈希表已归档至 [SEED42-RIVERS-HISTORY-202610.md](archive/reports/SEED42-RIVERS-HISTORY-202610.md)。

## 当前正式岛群现状（只读基线）

- **发布范围**：`game/planet/seed42/` 包含行星基础数据（`planet.bin`、`lods.bin`、`weather.bin`、`config.tsv`）与 **6 个剧情岛群细版**（`6067`、`6068`、`6070`、`6071`、`6327`、`6329`，共 245 座岛）。
- **现行数据来源与版本**（核自 `game/planet/seed42/groups/6068/stamp.json`）：
  - 统一源整群生成提交：`extern/skyisle-gen @ 052734e`（2026-11-29 写入）；
  - 6068 岛 1 湖床沉积重演化更新：`6b5c28b`（第 85 日 07:30，20 万年演化）；
  - 导出契约：`terrain_version = 8`（`ZZWG v8`）、`river_version = 2`（`rivers.tsv v2`）、`lake_version = 1`（`lakes.tsv`），各岛另附 `watershed/*.bin`（`ZWB1`/`ZWC1`/`ZWW1`，6068 共 80 个文件）成熟岩土与水量检查点。
- **统一生成入口**：离线制包、游戏途中请求新群与新建世界出生群共用 `gen_core::make_group`（配置规则见 [watershed_group.toml](../extern/skyisle-gen/config/watershed_group.toml)，读包代码见 [ARCHITECTURE.md](ARCHITECTURE.md)）。剧情六群预制到第 85 天 07:30，玩家接近岛屿时从该岛检查点按当地逐日天气续算。

## 6068 正式开局基线

- **出生位置与时间**：默认入口（`boot.tscn`）进入 6068 群 1 号岛干岸坐标 **`(24790, -32330)`**，面向西，初始历日索引 **第 85 天**，地方时 **07:30**；船停泊于源主码头泊位，不补造内陆泊地。
- **开局实测水情口径**：第 85 天 07:30 向西逐米量测，首个湿点在 45 m 处，500 m 测线最大水深 0.283 m；含原测点 `(24531.25, -32260.42)` 的连通蓄水体面积 2.23 公顷、蓄水约 11.84 万 m³。
- **历史验收参考**：[四岛河湖验收图](water-evidence/20261128-unified-source/island-review.html) · [四岛验收说明](water-evidence/20261128-unified-source/README.md) · [6068 湖床沉积验收](archive/evidence/water-evidence/6068-lakebed-deposition/README.md) · [正式包与行星指纹](water-evidence/20261128-unified-source/seed42-publication.json)。

## 保护与隔离红线

1. **正式包只读零改动**：`game/planet/seed42/` 保持只读；所有 `ZIB1 v5` 阶段样板（`--phase6`）与动态水文样板（`--hydro1` / `--hydro2`）均隔离在忽略目录 `build/` 下独立运行，绝不覆盖正式包或玩家剧情存档。
2. **禁止倒退已撤回规则**：不恢复集水核（旧 C4 额外凝结供水）或历史河宽/水深倍率；缺失字段按契约报错或保留缺失，不在游戏端补猜地貌。
3. **Git LFS 完整性**：`game/planet/seed42/groups/*/terrain.bin`、`watershed/*.bin` 与 `lods.bin` 由 Git LFS 管理，启动前须确认不是 `version https://git-lfs...` 指针文件（详见 [BUILD-RIDER.md](BUILD-RIDER.md)）。
