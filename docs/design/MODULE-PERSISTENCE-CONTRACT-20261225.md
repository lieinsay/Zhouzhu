# 全系统通用模块存档与序列化/反序列化接入规范

2026-12-25 · 适用于《州渚》所有需要持久化能力的业务模块（纯容器液态水 `ZZCW`、旧版 `ZHWS`、固体力学、物质分布、生态、天气、聚落、玩家与船只）。

核心实现位于纯 C++17 独立静态库 `zhouzhu_world_data`（零 Godot、零 `WorldKernel`、零业务服务反向依赖）：
- [binary_codec.h](../../src/world_data/binary_codec.h)：通用小端二进制编解码、0 ULP `f64`、防 OOM 长度上限、IEEE CRC32。
- [module_persistence.h](../../src/world_data/module_persistence.h)：`SaveScope`、`ModuleRecordMeta`、`SchemaMigrationRegistry`、`IModuleSaveParticipant`、`WorldSaveCoordinator`。

---

## 一、核心设计保证

1. **原生二进制直存，零 JSON 转义破坏**：业务模块把自身序列化后的原生字节流（可含 `\0`、可自定魔数/CRC，如 `.zzcw` / `.zhws` / `.zmte`）作为内容寻址 blob 直接落盘，世界清单只记录元数据与 SHA-256。
2. **脏作用域增量去重**：`collect_save_records` 仅需提交本次新增或改动的 `SaveScope`；未修改的作用域自动沿用上一提交的 blob SHA-256，零重复序列化、零重复写盘。
3. **跨模块两阶段加载（2PC）**：`WorldSaveCoordinator::load_all` 先逐模块读取、按需走版本迁移链并调用 `prepare_load`（写入内部 staging）；**任一模块失败则全员 `abort_load`，运行态零污染**；全员成功才统一 `commit_loaded`。
4. **未挂载模块记录保全**：调试台或局部工具只挂载自己关心的模块并调用 `save_all` 时，世界内其他未挂载模块的既有记录与原生二进制 blob 100% 原样保留。
5. **休眠欠账与按需单作用域加载**：每条 `ModuleRecordMeta` 显式携带 `settled_at_us`（微秒整数），支持休眠岛十年零写入；因果触达时通过 `load_scope` 只读回该岛/因果组快照并补演至当前权威 `world_time_us`。
6. **链式格式迁移与未知高版本拒收**：`SchemaMigrationRegistry` 支持 `(module_id, codec_id, v_from -> v_to)` 最短路径内存升级（不修改磁盘原档）；存档版本高于当前模块支持版本时严格拒收。

---

## 二、标准接口契约（`IModuleSaveParticipant`）

每个业务模块（或其宿主薄适配器）只需实现 6 个方法：

- `module_id()`：全局唯一稳定标识，如 `"liquid_water"`、`"solid_mechanics"`、`"settlement"`。
- `codec_id()`：编解码格式标识，如 `"zzcw"`、`"zhws"`、`"zmte"`、`"wd_bin"`。
- `current_schema_version()`：当前模块支持的格式版本号（正整数，如纯容器液态水当前 `kStateFormatVersion = 2`）。
- `collect_save_records(ctx, r_writes, r_deletes, r_error)`：输出脏记录与需删除的 `SaveScope`。
- `prepare_load(ctx, records, r_error)`：只读反序列化、核对 `dependency_digest`（如拓扑指纹/床面摘要）与业务不变量，写入 staging。
- `commit_loaded()` / `abort_load()`：无异常生效或丢弃 staging。

推荐新模块直接复用 `BinaryWriter` / `BinaryReader` 编写自己的二进制格式：

```cpp
BinaryWriter w;
w.write_header("ZSOL", 1);
w.str(dependency_digest);
w.f64_finite(value);     // 0 ULP IEEE 754 小端写入，拒绝 NaN/Inf
w.bytes(raw_chunk);      // u32 长度 + 原字节（支持 '\0'）
w.append_crc32();        // 追加末尾 IEEE CRC32
```

---

## 三、示例：纯容器液态水（`.zzcw`）零侵入薄适配器

并行会话 `684cd5e9` 的纯容器液态水模块已有完备的 `ContainerWorld::save_state / load_state` 与 `kStateFormatVersion = 2`（含魔数、版本、拓扑指纹与 CRC32）。**无需改动液态水核心库任何一行代码**，在集成层写约 40 行适配器即可接入全系统统一存档：

```cpp
#include "liquid_water/container/solver.h"
#include "liquid_water/container/state_codec.h"
#include "world_data/module_persistence.h"

namespace wd = zhouzhu::world_data;
namespace cw = zhouzhu::liquid_water::container;

class ContainerWaterSaveAdapter final : public wd::IModuleSaveParticipant {
public:
    struct Slot {
        wd::SaveScope scope;
        std::string graph_digest;
        const cw::ContainerWorld *world = nullptr;
        cw::WorldState live_state;
        cw::WorldState staging_state;
        bool has_staging = false;
        bool dirty = false;
    };

    std::vector<Slot> slots;

    std::string module_id() const override { return "liquid_water"; }
    std::string codec_id() const override { return "zzcw"; }
    uint32_t current_schema_version() const override { return cw::kStateFormatVersion; }

    bool collect_save_records(const wd::SaveContext &,
            std::vector<wd::ModuleRecordWrite> &r_writes,
            std::vector<wd::SaveScope> &, std::string &) const override {
        for (const auto &s : slots) {
            if (!s.dirty || !s.world) continue;
            wd::ModuleRecordWrite w;
            w.meta.module_id = module_id();
            w.meta.scope = s.scope;
            w.meta.codec_id = codec_id();
            w.meta.schema_version = current_schema_version();
            w.meta.dependency_digest = s.graph_digest;
            w.meta.settled_at_us = static_cast<wd::WorldTimeUs>(s.live_state.t_s * 1e6);
            w.meta.disposition = wd::ModuleRecordDisposition::AuthoritativeSnapshot;
            w.raw_bytes = s.world->save_state(s.live_state);
            r_writes.push_back(std::move(w));
        }
        return true;
    }

    bool prepare_load(const wd::LoadContext &,
            const std::vector<wd::ModuleRecordView> &p_records,
            std::string &r_error) override {
        abort_load();
        for (const auto &rv : p_records) {
            for (auto &s : slots) {
                if (!(s.scope == rv.meta.scope)) continue;
                if (!s.graph_digest.empty() && rv.meta.dependency_digest != s.graph_digest) {
                    r_error = "液态水拓扑指纹不匹配: " + s.scope.canonical_key();
                    return false;
                }
                if (!s.world->load_state(rv.raw_bytes, s.staging_state, r_error)) return false;
                s.has_staging = true;
            }
        }
        return true;
    }

    void commit_loaded() noexcept override {
        for (auto &s : slots) {
            if (s.has_staging) {
                s.live_state = std::move(s.staging_state);
                s.has_staging = false;
                s.dirty = false;
            }
        }
    }

    void abort_load() noexcept override {
        for (auto &s : slots) s.has_staging = false;
    }
};
```

跨岛强串联的上下双浮空岛只需将 `scope` 设为 `SaveScope::causal_group("6068:1+6068:2")`，独立单岛设为 `SaveScope::island(6068, 0)`；休眠十年后首次触达时调用 `coordinator.load_scope(service, "liquid_water", scope, err)` 即可读出 `settled_at_us` 并按十年天气账单补演至 `world_time_us`。

---

## 四、已核实与待接入

- **已验证（独立服务侧）**：`zhouzhu_world_data_service_tests` 中的 `binary_codec_roundtrip_and_bounds` 与 `module_persistence_multi_module_2pc_and_migration`（6/6 项），以及 HTTP 控制台 `POST /api/checks/module-persistence`。
- **待接入（业务侧合入时）**：将并行会话 `684cd5e9` 的 `src/liquid_water/container/` 合入主仓后，挂载上述 `ContainerWaterSaveAdapter` 与真实 `ZIB1`/`ZHY1` 岛体跑实岛断电存读闭环；旧版 `ZHWS` 同样可按 `codec_id = "zhws"` 作为独立参与者并行挂载。
