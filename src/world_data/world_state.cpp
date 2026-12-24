#include "world_data/world_state.h"

#include <cmath>

namespace zhouzhu::world_data {

JsonValue IslandKey::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["group_node"] = JsonValue::make_int(group_node);
    j["island_id"] = JsonValue::make_int(island_id);
    return j;
}

bool IslandKey::from_json(const JsonValue &p_j, IslandKey &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "IslandKey 必须是 JSON 对象";
        return false;
    }
    IslandKey k;
    if (!p_j.get_i32("group_node", k.group_node) || !p_j.get_i32("island_id", k.island_id)) {
        r_error = "IslandKey 缺少 group_node 或 island_id";
        return false;
    }
    r_out = k;
    return true;
}

JsonValue SpatialAddress::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["group_node"] = JsonValue::make_int(group_node);
    j["island_id"] = JsonValue::make_int(island_id);
    j["x"] = JsonValue::make_double(x);
    j["y"] = JsonValue::make_double(y);
    j["z"] = JsonValue::make_double(z);
    j["x_bits"] = JsonValue::make_string(u64_to_hex(double_to_bits(x)));
    j["y_bits"] = JsonValue::make_string(u64_to_hex(double_to_bits(y)));
    j["z_bits"] = JsonValue::make_string(u64_to_hex(double_to_bits(z)));
    return j;
}

bool SpatialAddress::from_json(const JsonValue &p_j, SpatialAddress &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "SpatialAddress 必须是 JSON 对象";
        return false;
    }
    SpatialAddress a;
    if (!p_j.get_i32("group_node", a.group_node) || !p_j.get_i32("island_id", a.island_id)) {
        r_error = "SpatialAddress 缺少 group_node 或 island_id";
        return false;
    }
    auto read_coord = [&](const char *bits_k, const char *val_k, double &out) -> bool {
        std::string hx;
        if (p_j.get_string(bits_k, hx)) {
            uint64_t b = 0;
            if (!hex_to_u64(hx, b)) return false;
            out = bits_to_double(b);
            return std::isfinite(out);
        }
        return p_j.get_double(val_k, out);
    };
    if (!read_coord("x_bits", "x", a.x) || !read_coord("y_bits", "y", a.y) || !read_coord("z_bits", "z", a.z)) {
        r_error = "SpatialAddress 坐标字段无效";
        return false;
    }
    r_out = a;
    return true;
}

JsonValue RegionClockState::to_json(bool p_include_presentation) const {
    JsonValue j = JsonValue::make_object();
    j["key"] = key.to_json();
    if (p_include_presentation) {
        j["natural_detail_generated"] = JsonValue::make_bool(natural_detail_generated);
        j["scene_loaded"] = JsonValue::make_bool(scene_loaded);
        j["settled_at_us"] = JsonValue::make_int(settled_at_us);
        j["valid_until_us"] = JsonValue::make_int(valid_until_us);
        j["next_event_due_us"] = JsonValue::make_int(next_event_due_us);
    }
    return j;
}

bool RegionClockState::from_json(const JsonValue &p_j, RegionClockState &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "RegionClockState 必须是 JSON 对象";
        return false;
    }
    RegionClockState r;
    const JsonValue *kj = p_j.find("key");
    if (!kj || !IslandKey::from_json(*kj, r.key, r_error)) return false;
    p_j.get_bool("natural_detail_generated", r.natural_detail_generated);
    p_j.get_bool("scene_loaded", r.scene_loaded);
    p_j.get_i64("settled_at_us", r.settled_at_us);
    p_j.get_i64("valid_until_us", r.valid_until_us);
    p_j.get_i64("next_event_due_us", r.next_event_due_us);
    r_out = r;
    return true;
}

JsonValue EntityRecord::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["entity_id"] = JsonValue::make_string(u64_to_hex(entity_id));
    j["entity_id_dec"] = JsonValue::make_int(static_cast<int64_t>(entity_id));
    j["kind"] = JsonValue::make_string(kind);
    j["is_natural"] = JsonValue::make_bool(is_natural);
    j["natural_key"] = JsonValue::make_string(natural_key);
    j["tombstoned"] = JsonValue::make_bool(tombstoned);
    j["location"] = location.to_json();
    j["holder_entity_id"] = JsonValue::make_string(u64_to_hex(holder_entity_id));
    JsonValue st = JsonValue::make_object();
    for (const auto &kv : stocks) {
        st[kv.first] = JsonValue::make_int(kv.second);
    }
    j["stocks"] = std::move(st);
    j["payload"] = JsonValue::make_string(payload);
    return j;
}

bool EntityRecord::from_json(const JsonValue &p_j, EntityRecord &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "EntityRecord 必须是 JSON 对象";
        return false;
    }
    EntityRecord e;
    if (!p_j.get_u64("entity_id", e.entity_id) || e.entity_id == 0) {
        r_error = "EntityRecord 缺少合法 entity_id";
        return false;
    }
    if (!p_j.get_string("kind", e.kind)) {
        r_error = "EntityRecord 缺少 kind";
        return false;
    }
    p_j.get_bool("is_natural", e.is_natural);
    p_j.get_string("natural_key", e.natural_key);
    p_j.get_bool("tombstoned", e.tombstoned);
    if (const JsonValue *lj = p_j.find("location"); !lj || !SpatialAddress::from_json(*lj, e.location, r_error)) {
        if (r_error.empty()) r_error = "EntityRecord 缺少 location";
        return false;
    }
    p_j.get_u64("holder_entity_id", e.holder_entity_id);
    if (const JsonValue *st = p_j.find("stocks"); st && st->is_object()) {
        for (const auto &kv : st->object_val) {
            if (!kv.second.is_int()) {
                r_error = "EntityRecord.stocks 数量必须为整数";
                return false;
            }
            e.stocks[kv.first] = kv.second.int_val;
        }
    }
    p_j.get_string("payload", e.payload);
    r_out = std::move(e);
    return true;
}

JsonValue TransitShipment::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["transit_id"] = JsonValue::make_int(static_cast<int64_t>(transit_id));
    j["origin"] = origin.to_json();
    j["dest"] = dest.to_json();
    j["item_id"] = JsonValue::make_string(item_id);
    j["amount"] = JsonValue::make_int(amount);
    j["depart_us"] = JsonValue::make_int(depart_us);
    j["arrive_us"] = JsonValue::make_int(arrive_us);
    j["seq"] = JsonValue::make_int(static_cast<int64_t>(seq));
    return j;
}

bool TransitShipment::from_json(const JsonValue &p_j, TransitShipment &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "TransitShipment 必须是 JSON 对象";
        return false;
    }
    TransitShipment t;
    if (!p_j.get_u64("transit_id", t.transit_id) ||
            !p_j.find("origin") || !IslandKey::from_json(*p_j.find("origin"), t.origin, r_error) ||
            !p_j.find("dest") || !IslandKey::from_json(*p_j.find("dest"), t.dest, r_error) ||
            !p_j.get_string("item_id", t.item_id) ||
            !p_j.get_i64("amount", t.amount) || t.amount <= 0 ||
            !p_j.get_i64("depart_us", t.depart_us) ||
            !p_j.get_i64("arrive_us", t.arrive_us) ||
            !p_j.get_u64("seq", t.seq)) {
        if (r_error.empty()) r_error = "TransitShipment 字段无效";
        return false;
    }
    r_out = std::move(t);
    return true;
}

JsonValue ForwardingRule::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["rule_id"] = JsonValue::make_string(rule_id);
    j["hub"] = hub.to_json();
    j["next_dest"] = next_dest.to_json();
    j["item_id"] = JsonValue::make_string(item_id);
    j["keep_amount"] = JsonValue::make_int(keep_amount);
    j["leg_duration_us"] = JsonValue::make_int(leg_duration_us);
    return j;
}

bool ForwardingRule::from_json(const JsonValue &p_j, ForwardingRule &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "ForwardingRule 必须是 JSON 对象";
        return false;
    }
    ForwardingRule r;
    if (!p_j.get_string("rule_id", r.rule_id) || r.rule_id.empty() ||
            !p_j.find("hub") || !IslandKey::from_json(*p_j.find("hub"), r.hub, r_error) ||
            !p_j.find("next_dest") || !IslandKey::from_json(*p_j.find("next_dest"), r.next_dest, r_error) ||
            !p_j.get_string("item_id", r.item_id) || r.item_id.empty() ||
            !p_j.get_i64("keep_amount", r.keep_amount) || r.keep_amount < 0 ||
            !p_j.get_i64("leg_duration_us", r.leg_duration_us) || r.leg_duration_us < 0) {
        if (r_error.empty()) r_error = "ForwardingRule 字段无效";
        return false;
    }
    r_out = std::move(r);
    return true;
}

JsonValue WorldEventRecord::to_json() const {
    JsonValue j = JsonValue::make_object();
    j["event_id"] = JsonValue::make_int(static_cast<int64_t>(event_id));
    j["seq"] = JsonValue::make_int(static_cast<int64_t>(seq));
    j["kind"] = JsonValue::make_string(kind);
    j["occurred_us"] = JsonValue::make_int(occurred_us);
    j["deliver_us"] = JsonValue::make_int(deliver_us);
    j["source"] = source.to_json();
    j["target"] = target.to_json();
    j["item_id"] = JsonValue::make_string(item_id);
    j["amount"] = JsonValue::make_int(amount);
    j["detail"] = JsonValue::make_string(detail);
    return j;
}

bool WorldEventRecord::from_json(const JsonValue &p_j, WorldEventRecord &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "WorldEventRecord 必须是 JSON 对象";
        return false;
    }
    WorldEventRecord e;
    if (!p_j.get_u64("event_id", e.event_id) ||
            !p_j.get_u64("seq", e.seq) ||
            !p_j.get_string("kind", e.kind) ||
            !p_j.get_i64("occurred_us", e.occurred_us) ||
            !p_j.get_i64("deliver_us", e.deliver_us) ||
            !p_j.find("source") || !IslandKey::from_json(*p_j.find("source"), e.source, r_error) ||
            !p_j.find("target") || !IslandKey::from_json(*p_j.find("target"), e.target, r_error)) {
        if (r_error.empty()) r_error = "WorldEventRecord 字段无效";
        return false;
    }
    p_j.get_string("item_id", e.item_id);
    p_j.get_i64("amount", e.amount);
    p_j.get_string("detail", e.detail);
    r_out = std::move(e);
    return true;
}

int64_t WorldSnapshotState::get_stock(const IslandKey &p_island, const std::string &p_item) const noexcept {
    auto it = island_stocks.find(p_island);
    if (it == island_stocks.end()) return 0;
    auto it2 = it->second.find(p_item);
    return it2 == it->second.end() ? 0 : it2->second;
}

int64_t WorldSnapshotState::total_in_transit(const std::string &p_item) const noexcept {
    int64_t sum = 0;
    for (const auto &kv : transits) {
        if (kv.second.item_id == p_item) sum += kv.second.amount;
    }
    return sum;
}

JsonValue WorldSnapshotState::to_json(bool p_include_presentation) const {
    JsonValue j = JsonValue::make_object();
    j["world_time_us"] = JsonValue::make_int(world_time_us);
    j["next_entity_id"] = JsonValue::make_int(static_cast<int64_t>(next_entity_id));
    j["next_event_id"] = JsonValue::make_int(static_cast<int64_t>(next_event_id));
    j["next_event_seq"] = JsonValue::make_int(static_cast<int64_t>(next_event_seq));
    j["next_transit_id"] = JsonValue::make_int(static_cast<int64_t>(next_transit_id));

    if (p_include_presentation) {
        JsonValue regs = JsonValue::make_array();
        for (const auto &kv : regions) {
            regs.array_val.push_back(kv.second.to_json(true));
        }
        j["regions"] = std::move(regs);
    }

    JsonValue ents = JsonValue::make_array();
    for (const auto &kv : entities) {
        ents.array_val.push_back(kv.second.to_json());
    }
    j["entities"] = std::move(ents);

    JsonValue nidx = JsonValue::make_object();
    for (const auto &kv : natural_key_index) {
        nidx[kv.first] = JsonValue::make_string(u64_to_hex(kv.second));
    }
    j["natural_key_index"] = std::move(nidx);

    JsonValue stocks = JsonValue::make_object();
    for (const auto &kv : island_stocks) {
        JsonValue items = JsonValue::make_object();
        bool any = false;
        for (const auto &ikv : kv.second) {
            if (ikv.second != 0 || p_include_presentation) {
                items[ikv.first] = JsonValue::make_int(ikv.second);
                any = true;
            }
        }
        if (any || p_include_presentation) {
            stocks[kv.first.label()] = std::move(items);
        }
    }
    j["island_stocks"] = std::move(stocks);

    JsonValue trs = JsonValue::make_array();
    for (const auto &kv : transits) {
        trs.array_val.push_back(kv.second.to_json());
    }
    j["transits"] = std::move(trs);

    JsonValue fws = JsonValue::make_array();
    for (const auto &kv : forwarding_rules) {
        fws.array_val.push_back(kv.second.to_json());
    }
    j["forwarding_rules"] = std::move(fws);

    JsonValue evs = JsonValue::make_array();
    for (const auto &e : event_log) {
        evs.array_val.push_back(e.to_json());
    }
    j["event_log"] = std::move(evs);

    JsonValue parts = JsonValue::make_object();
    for (const auto &kv : partition_blobs) {
        parts[kv.first] = JsonValue::make_string(kv.second);
    }
    j["partition_blobs"] = std::move(parts);

    JsonValue mregs = JsonValue::make_object();
    for (const auto &kv : module_records) {
        mregs[kv.first] = kv.second.to_json();
    }
    j["module_records"] = std::move(mregs);
    return j;
}

bool WorldSnapshotState::from_json(const JsonValue &p_j, WorldSnapshotState &r_out, std::string &r_error) {
    if (!p_j.is_object()) {
        r_error = "WorldSnapshotState 必须是 JSON 对象";
        return false;
    }
    WorldSnapshotState s;
    if (!p_j.get_i64("world_time_us", s.world_time_us) ||
            !p_j.get_u64("next_entity_id", s.next_entity_id) ||
            !p_j.get_u64("next_event_id", s.next_event_id) ||
            !p_j.get_u64("next_event_seq", s.next_event_seq) ||
            !p_j.get_u64("next_transit_id", s.next_transit_id)) {
        r_error = "WorldSnapshotState 计数或时间字段无效";
        return false;
    }
    if (const JsonValue *regs = p_j.find("regions"); regs && regs->is_array()) {
        for (const auto &rj : regs->array_val) {
            RegionClockState r;
            if (!RegionClockState::from_json(rj, r, r_error)) return false;
            s.regions[r.key] = r;
        }
    }
    if (const JsonValue *ents = p_j.find("entities"); ents && ents->is_array()) {
        for (const auto &ej : ents->array_val) {
            EntityRecord e;
            if (!EntityRecord::from_json(ej, e, r_error)) return false;
            s.entities[e.entity_id] = std::move(e);
        }
    }
    if (const JsonValue *nidx = p_j.find("natural_key_index"); nidx && nidx->is_object()) {
        for (const auto &kv : nidx->object_val) {
            uint64_t id = 0;
            if (kv.second.is_string() && hex_to_u64(kv.second.string_val, id)) {
                s.natural_key_index[kv.first] = id;
            } else {
                r_error = "natural_key_index 条目损坏";
                return false;
            }
        }
    }
    if (const JsonValue *stocks = p_j.find("island_stocks"); stocks && stocks->is_object()) {
        for (const auto &kv : stocks->object_val) {
            const size_t sep = kv.first.find(':');
            if (sep == std::string::npos) {
                r_error = "island_stocks 键格式无效: " + kv.first;
                return false;
            }
            IslandKey ik;
            try {
                ik.group_node = std::stoi(kv.first.substr(0, sep));
                ik.island_id = std::stoi(kv.first.substr(sep + 1));
            } catch (...) {
                r_error = "island_stocks 键数值无效: " + kv.first;
                return false;
            }
            if (!kv.second.is_object()) {
                r_error = "island_stocks 物品表必须为对象";
                return false;
            }
            for (const auto &ikv : kv.second.object_val) {
                if (!ikv.second.is_int()) {
                    r_error = "island_stocks 库存数量必须为整数";
                    return false;
                }
                s.island_stocks[ik][ikv.first] = ikv.second.int_val;
            }
        }
    }
    if (const JsonValue *trs = p_j.find("transits"); trs && trs->is_array()) {
        for (const auto &tj : trs->array_val) {
            TransitShipment t;
            if (!TransitShipment::from_json(tj, t, r_error)) return false;
            s.transits[t.transit_id] = std::move(t);
        }
    }
    if (const JsonValue *fws = p_j.find("forwarding_rules"); fws && fws->is_array()) {
        for (const auto &fj : fws->array_val) {
            ForwardingRule f;
            if (!ForwardingRule::from_json(fj, f, r_error)) return false;
            s.forwarding_rules[f.rule_id] = std::move(f);
        }
    }
    if (const JsonValue *evs = p_j.find("event_log"); evs && evs->is_array()) {
        for (const auto &ej : evs->array_val) {
            WorldEventRecord e;
            if (!WorldEventRecord::from_json(ej, e, r_error)) return false;
            s.event_log.push_back(std::move(e));
        }
    }
    if (const JsonValue *parts = p_j.find("partition_blobs"); parts && parts->is_object()) {
        for (const auto &kv : parts->object_val) {
            if (!kv.second.is_string() || kv.second.string_val.size() != 64u) {
                r_error = "partition_blobs 摘要格式无效: " + kv.first;
                return false;
            }
            s.partition_blobs[kv.first] = kv.second.string_val;
        }
    }
    if (const JsonValue *mregs = p_j.find("module_records"); mregs && mregs->is_object()) {
        for (const auto &kv : mregs->object_val) {
            ModuleRecordMeta meta;
            if (!ModuleRecordMeta::from_json(kv.second, meta, r_error)) {
                r_error = "module_records[" + kv.first + "] 无效: " + r_error;
                return false;
            }
            if (meta.record_key() != kv.first) {
                r_error = "module_records 键与元数据不一致: " + kv.first;
                return false;
            }
            s.module_records[kv.first] = std::move(meta);
        }
    }
    r_out = std::move(s);
    return true;
}

std::string WorldSnapshotState::logical_canonical_digest() const {
    return sha256_hex(dump_json(to_json(false), false));
}

std::string WorldSnapshotState::full_digest() const {
    return sha256_hex(dump_json(to_json(true), false));
}

} // namespace zhouzhu::world_data
