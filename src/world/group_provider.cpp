#include "group_provider.h"

#include <algorithm>
#include <cmath>

#include <godot_cpp/classes/dir_access.hpp>
#include <godot_cpp/classes/engine.hpp>
#include <godot_cpp/classes/file_access.hpp>
#include <godot_cpp/classes/json.hpp>
#include <godot_cpp/classes/project_settings.hpp>
#include <godot_cpp/classes/time.hpp>
#include <godot_cpp/core/class_db.hpp>
#include <godot_cpp/variant/utility_functions.hpp>

#include "generation/gen_core.h"
#include "skyisle/island/territory.hpp"
#include "farming/farm.h"
#include "group_stream.h"
#include "settlement/hinterland.h"
#include "planet/planet_jobs.h"
#include "planet/planet_view.h"
#include "world.h"
#include "environment/world_clock.h"
#include "world_session.h"

using namespace godot;

namespace {

constexpr double PREFETCH_EVERY_S = 1.0;
constexpr double LODS_EVERY_S = 2.0;
constexpr double TRACE_S = 3.0; // 船头方向按焦点近 3 秒的挪动算
// 排着的（瞬移要的除外）离焦点远过这么多就撤掉：高空飞过去时顺路排上的一长串，落地那一处要的不用排在它们后面（撤掉的走近了照样再要）
constexpr double STALE_M = 1000000.0;

// 进程内生成岛群的活在任务池里的优先级（任务池按离焦点的米数排）：瞬移要的排在一切前面；焦点 60 km 内的排在 20 km 内的地面块之后；
// 预取的排在 200 km 内的活之后。粗版那条活与备行星层不进任务池、各开一条线程（同 P4 的第二个进程）：排在远处的活后面，开局那几十秒轮不到它们
double job_priority(int p_priority) {
    return p_priority == GroupProvider::URGENT ? -1.0 : (p_priority == GroupProvider::NEAR ? 20000.0 : 200000.0);
}

String abs_path(const String &p_path) {
    return ProjectSettings::get_singleton()->globalize_path(p_path);
}

bool has_package(const String &p_dir) {
    return FileAccess::file_exists(p_dir.path_join("terrain.bin")) && FileAccess::file_exists(p_dir.path_join("world.json")) &&
            FileAccess::file_exists(p_dir.path_join("sites.tsv"));
}

double angle_diff(double p_a, double p_b) {
    double d = std::fmod(std::fabs(p_a - p_b), 360.0);
    return d > 180.0 ? 360.0 - d : d;
}

} // namespace

void GroupProvider::_bind_methods() {
    ClassDB::bind_method(D_METHOD("find_group", "node"), &GroupProvider::find_group);
    ClassDB::bind_method(D_METHOD("is_available", "node"), &GroupProvider::is_available);
    ClassDB::bind_method(D_METHOD("available_nodes"), &GroupProvider::available_nodes);
    ClassDB::bind_method(D_METHOD("can_generate"), &GroupProvider::can_generate);
    ClassDB::bind_method(D_METHOD("get_problem"), &GroupProvider::get_problem);
    ClassDB::bind_method(D_METHOD("request", "node", "priority"), &GroupProvider::request);
    ClassDB::bind_method(D_METHOD("get_request", "node"), &GroupProvider::get_request);
    ClassDB::bind_method(D_METHOD("get_group_info", "node"), &GroupProvider::get_group_info);
    ClassDB::bind_method(D_METHOD("get_stats"), &GroupProvider::get_stats);
    ClassDB::bind_method(D_METHOD("get_world"), &GroupProvider::get_world);
    ClassDB::bind_method(D_METHOD("set_world_dir", "value"), &GroupProvider::set_world_dir);
    ClassDB::bind_method(D_METHOD("get_world_dir"), &GroupProvider::get_world_dir);
    ClassDB::bind_method(D_METHOD("enable_paged_visits", "cache_bytes"), &GroupProvider::enable_paged_visits, DEFVAL(int64_t(800000000)));
    ClassDB::bind_method(D_METHOD("get_island_data_dir"), &GroupProvider::get_island_data_dir);
    ClassDB::bind_method(D_METHOD("get_dynamic_water_path","node","island"),&GroupProvider::get_dynamic_water_path);
    ClassDB::bind_method(D_METHOD("save_group_water","world"),&GroupProvider::save_group_water);
    ClassDB::bind_method(D_METHOD("restore_group_water","world"),&GroupProvider::restore_group_water);
    ClassDB::bind_method(D_METHOD("set_repo_dir", "value"), &GroupProvider::set_repo_dir);
    ClassDB::bind_method(D_METHOD("get_repo_dir"), &GroupProvider::get_repo_dir);
    ClassDB::bind_method(D_METHOD("set_story", "value"), &GroupProvider::set_story);
    ClassDB::bind_method(D_METHOD("get_story"), &GroupProvider::get_story);
    ClassDB::bind_method(D_METHOD("set_gen_run", "value"), &GroupProvider::set_gen_run);
    ClassDB::bind_method(D_METHOD("get_gen_run"), &GroupProvider::get_gen_run);
    ClassDB::bind_method(D_METHOD("set_full_lods", "value"), &GroupProvider::set_full_lods);
    ClassDB::bind_method(D_METHOD("get_full_lods"), &GroupProvider::get_full_lods);
    ClassDB::bind_method(D_METHOD("set_prefetch", "value"), &GroupProvider::set_prefetch);
    ClassDB::bind_method(D_METHOD("get_prefetch"), &GroupProvider::get_prefetch);
    ClassDB::bind_method(D_METHOD("set_prefetch_radius", "value"), &GroupProvider::set_prefetch_radius);
    ClassDB::bind_method(D_METHOD("get_prefetch_radius"), &GroupProvider::get_prefetch_radius);
    ClassDB::bind_method(D_METHOD("set_near_radius", "value"), &GroupProvider::set_near_radius);
    ClassDB::bind_method(D_METHOD("get_near_radius"), &GroupProvider::get_near_radius);
    ClassDB::bind_method(D_METHOD("set_lod_radius", "value"), &GroupProvider::set_lod_radius);
    ClassDB::bind_method(D_METHOD("get_lod_radius"), &GroupProvider::get_lod_radius);
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "world_dir"), "set_world_dir", "get_world_dir");
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "repo_dir", PROPERTY_HINT_DIR), "set_repo_dir", "get_repo_dir");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "story"), "set_story", "get_story");
    ADD_PROPERTY(PropertyInfo(Variant::STRING, "gen_run"), "set_gen_run", "get_gen_run");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "full_lods"), "set_full_lods", "get_full_lods");
    ADD_PROPERTY(PropertyInfo(Variant::BOOL, "prefetch"), "set_prefetch", "get_prefetch");
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "prefetch_radius", PROPERTY_HINT_RANGE, "0,1000000,1000,suffix:m"), "set_prefetch_radius", "get_prefetch_radius");
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "near_radius", PROPERTY_HINT_RANGE, "0,500000,1000,suffix:m"), "set_near_radius", "get_near_radius");
    ADD_PROPERTY(PropertyInfo(Variant::FLOAT, "lod_radius", PROPERTY_HINT_RANGE, "0,3000000,1000,suffix:m"), "set_lod_radius", "get_lod_radius");
    ADD_SIGNAL(MethodInfo("group_ready", PropertyInfo(Variant::INT, "node"), PropertyInfo(Variant::STRING, "dir")));
    ADD_SIGNAL(MethodInfo("group_failed", PropertyInfo(Variant::INT, "node"), PropertyInfo(Variant::STRING, "why")));
    ADD_SIGNAL(MethodInfo("lods_added", PropertyInfo(Variant::PACKED_INT32_ARRAY, "nodes")));

    BIND_ENUM_CONSTANT(NONE);
    BIND_ENUM_CONSTANT(QUEUED);
    BIND_ENUM_CONSTANT(RUNNING);
    BIND_ENUM_CONSTANT(READY);
    BIND_ENUM_CONSTANT(FAILED);
    BIND_CONSTANT(URGENT);
    BIND_CONSTANT(NEAR);
    BIND_CONSTANT(PREFETCH);
}

double GroupProvider::now_s() const {
    return double(Time::get_singleton()->get_ticks_usec()) * 1e-6;
}

PlanetView *GroupProvider::view() const {
    return Object::cast_to<PlanetView>(get_node_or_null(planet_path));
}

GroupStream *GroupProvider::stream() const {
    return Object::cast_to<GroupStream>(get_node_or_null(stream_path));
}

const GenSettings &GroupProvider::gen_settings() {
    if (!settings_read) {
        settings = GenSettings::resolve();
        settings_read = true;
    }
    return settings;
}

String GroupProvider::run_dir() {
    return gen_run.is_empty() ? gen_settings().story_run : gen_run;
}

String GroupProvider::planet_dir() const {
    return planet_package_dir;
}

uint64_t GroupProvider::world_seed() const {
    return uint64_t(seed);
}

const std::shared_ptr<const GenConfig> &GroupProvider::gen_cfg() const {
    if (!gen_config_read) {
        gen_config = load_gen_config(planet_dir(), gen_config_problem);
        gen_config_read = true;
    }
    return gen_config;
}

PlanetJobs *GroupProvider::jobs() const {
    return PlanetJobs::find(this);
}

bool GroupProvider::uses_python_groups() {
    return gen_backend_is_python(gen_cfg().get());
}

bool GroupProvider::enable_paged_visits(int64_t p_cache_bytes) {
    if (is_inside_tree() || p_cache_bytes <= 0) return false;
    visit_budget = p_cache_bytes;
    return true;
}

String GroupProvider::get_island_data_dir() const {
    if (world_dir.is_empty() || !story) return world_dir;
    const auto &config = gen_cfg();
    if (!config || !config->generates_watersheds()) return world_dir;
    if (has_paged_visits()) return world_dir.path_join("visits-v5-" + itos(seed) + "-" + String::utf8(config->sha1.c_str()));
    return world_dir.path_join("islands-" + String::utf8(config->island_sha1.c_str()));
}

String GroupProvider::get_dynamic_water_path(int node,int island) const {
    if (world_dir.is_empty() || node<0 || island<0) return {};
    return get_island_data_dir().path_join("dynamic_water").path_join("node-"+itos(node)+"-island-"+itos(island)+".zhws");
}

bool GroupProvider::save_group_water(GroupWorld *world) const {
    if (!world || !world->is_loaded() || !world->has_dynamic_water() || world_dir.is_empty()) return false;
    const String path=get_dynamic_water_path(world->get_node_id(),world->dynamic_water_island());
    return !path.is_empty() && world->save_dynamic_water_file(path);
}

bool GroupProvider::restore_group_water(GroupWorld *world) const {
    return world && !world_dir.is_empty() && world->restore_group_water(get_island_data_dir());
}

void GroupProvider::warm_up(double p_delta) {
    // 这个世界的行星层（①–⑨ + PlanetView，C++ 约 1 s）：有存档目录（会按需生成）的场景开了、载入站稳以后（岛群流就绪再过 5 s，
    // 不跟开局的地面块、村子抢后台）在后台算好、进程里留着，第一群不用等它；在那之前就要生成的，那件活自己先算
    if (warm_started || world_dir.is_empty() || uses_python_groups()) {
        return;
    }
    GroupStream *gs = stream();
    if (!gs || !gs->is_ready()) {
        return;
    }
    warm_wait += p_delta;
    if (warm_wait < 5.0) {
        return;
    }
    warm_started = true;
    const std::shared_ptr<const GenConfig> cfg = gen_cfg();
    if (!cfg) {
        return;
    }
    const uint64_t seed = world_seed();
    String error;
    const bool visit = has_paged_visits();
    if (visit && group_job.is_running()) return; // 首个真实请求已负责预热。
    warm_job.start_cpp(nullptr, 0.0, [cfg, seed, visit](gen_core::GenStatus &st) {
        st.progress("planet", 0.0, "行星层");
        const auto ps = gen_core::planet_state(*cfg, seed);
        const auto &c = cfg->island;
        if (visit && !st.cancelled() && c.get("territory.enabled",1.) != 0.) {
            st.progress("territory", 0.1, "预热全星群界");
            skyisle::island::capacity_model(ps->view,c.get("territory.gap_km",3.),
                    c.get("territory.reach",3.),c.get("territory.reach_km",40.));
        }
        st.finish({});
    }, error);
}

// ---------------------------------------------------------------- 世界的配置

void GroupProvider::configure_world(const WorldConfig &p_config) {
    gen_config_read = false;
    gen_config.reset();
    gen_config_problem = String();
    world_dir = p_config.world_dir;
    world_name = p_config.name;
    mode = p_config.mode;
    story = p_config.story;
    gen_run = p_config.gen_run;
    full_lods = p_config.full_lods;
    planet_package_dir = p_config.planet_dir;
    seed = p_config.seed;
    spawn_node = p_config.spawn_node;
    configured = true;
}

void GroupProvider::_ready() {
    if (Engine::get_singleton()->is_editor_hint()) {
        set_process(false);
        return;
    }
    add_to_group(GROUP);
    if (story && !world_dir.is_empty()) gen_cfg(); // 后台登记岛群前，在主线程解析存档关联的地貌版本。
    if (has_paged_visits()) {
        try {
            if (!story || !full_lods || world_dir.is_empty() || world_dir.begins_with("res://") ||
                    !gen_cfg() || !gen_cfg()->generates_watersheds())
                throw std::invalid_argument("独立分页走访需要可写世界目录和带全星远景的流域配置");
            visits.open(abs_path(get_island_data_dir().path_join("groups")).utf8().get_data(), uint64_t(visit_budget));
            restoring = visits.nodes();
        } catch (const std::exception &e) {
            visit_problem = String::utf8(e.what());
            ERR_PRINT(visit_problem);
        }
    }
    set_process_priority(95); // GroupStream（90）之后
    if (visit_problem.is_empty()) restore_home();
}

void GroupProvider::restore_home() {
    // 场景里那一群上回离开时存下的账（退出游戏前人在别的群）：World 已经读完、账房还没开账——交给它们
    GroupWorld *w = Object::cast_to<GroupWorld>(get_node_or_null(world_path));
    if (world_dir.is_empty() || !w || !w->is_loaded()) {
        return;
    }
    GroupMemory memory;
    if (!load_memory(w->get_node_id(), memory)) {
        return;
    }
    if (Hinterland *h = Object::cast_to<Hinterland>(get_node_or_null(hinterland_path)); h && !memory.ledgers.empty()) {
        h->set_saved(memory.ledgers, memory.ledgers_at);
    }
    if (memory.has_world) {
        if (Farm *farm = w->host_farm()) {
            farm->restore_plots(memory.plots, memory.plots_at);
        }
        if (memory.stocks.size() == w->get_resource_stocks().size()) {
            w->set_resource_stocks(memory.stocks);
        }
        w->get_scatter_ledger() = memory.scatter;
    }
    print_line(vformat(String(U"GroupProvider：群 #%d 上回离开时的账从存档目录补回（%d 处村子%s）"), w->get_node_id(), int(memory.ledgers.size()),
            memory.has_world ? String(U"、农田采场散布") : String()));
    // 独立档保留上次完整快照，等显式保存或卸载后再替换。
    if (!has_paged_visits()) save_memory(w->get_node_id(), GroupMemory());
}

// ---------------------------------------------------------------- 查

String GroupProvider::find_group(int p_node) const {
    if (p_node < 0) {
        return String();
    }
    if (story) {
        const String dir = repo_dir.path_join(itos(p_node));
        if (has_package(dir)) {
            return dir;
        }
    }
    if (!world_dir.is_empty() && visit_problem.is_empty()) {
        const String cache = get_island_data_dir();
        const String dir = cache.path_join("groups").path_join(itos(p_node));
        const String lod = has_paged_visits() ? dir.path_join("lod.bin") : cache.path_join("lods").path_join(itos(p_node) + ".bin");
        const PlanetView *pv = view();
        // full_lods 故事细版不能搭配尚未载入的新粗包；不消费完整粗版的旧生存/全细场景保留原可用性。
        if (has_package(dir) && (!full_lods || (FileAccess::file_exists(lod) && pv && pv->lod_file_loaded(lod, p_node)))) {
            return dir;
        }
    }
    return String();
}

PackedInt32Array GroupProvider::available_nodes() const {
    std::set<int> nodes;
    auto scan = [&](const String &p_dir) {
        // 不转成磁盘路径：导出的游戏里 res:// 在 .pck 里，只有 DirAccess 认得
        if (!DirAccess::dir_exists_absolute(p_dir)) {
            return;
        }
        const PackedStringArray names = DirAccess::get_directories_at(p_dir);
        for (int64_t k = 0; k < names.size(); k++) {
            if (names[k].is_valid_int() && is_available(int(names[k].to_int()))) {
                nodes.insert(int(names[k].to_int()));
            }
        }
    };
    if (story) {
        scan(repo_dir);
    }
    if (!world_dir.is_empty()) {
        scan(get_island_data_dir().path_join("groups"));
    }
    PackedInt32Array out;
    for (int n : nodes) {
        out.push_back(n);
    }
    return out;
}

bool GroupProvider::can_generate() {
    return get_problem().is_empty();
}

String GroupProvider::get_problem() {
    if (!visit_problem.is_empty()) return visit_problem;
    if (world_dir.is_empty()) {
        return String(U"这个场景没有世界存档目录（测试、工具直接开的场景），只能去仓库里有的岛群");
    }
    if (!uses_python_groups()) {
        return gen_cfg() ? String() : gen_config_problem; // 进程内：只要行星包里的 config.tsv
    }
    const GenSettings &s = gen_settings();
    if (!s.ok()) {
        return s.problem;
    }
    const String run = run_dir();
    if (!FileAccess::file_exists(run.path_join("config.resolved.toml")) || !FileAccess::file_exists(run.path_join("manifest.json"))) {
        return vformat(String(U"生成器的 run 目录不对（%s：没有 config.resolved.toml / manifest.json）"), run);
    }
    return String();
}

int GroupProvider::request(int p_node, int p_priority) {
    if (is_available(p_node)) {
        return READY;
    }
    Request &r = requests[p_node];
    if (r.state == RUNNING) {
        r.priority = std::min(r.priority, p_priority);
        return r.state;
    }
    if (r.state == FAILED && p_priority != URGENT) {
        return FAILED; // 失败过的不再预取；瞬移再点一回就重试
    }
    if (r.state == QUEUED) {
        r.priority = std::min(r.priority, p_priority);
        return QUEUED;
    }
    r.node = p_node;
    r.priority = p_priority;
    r.state = QUEUED;
    r.progress = 0.0;
    r.error = String();
    r.text = String(U"排队等生成");
    r.queued_at = now_s();
    return QUEUED;
}

const GroupProvider::Request *GroupProvider::find_request(int p_node) const {
    const auto it = requests.find(p_node);
    return it == requests.end() ? nullptr : &it->second;
}

GroupProvider::RequestStatus GroupProvider::describe_request(const Request *p_record, bool p_available) {
    if (p_record) {
        return {p_record->state, p_record->progress, p_record->text, p_record->error};
    }
    return {p_available ? READY : NONE, p_available ? 1.0 : 0.0, {}, {}};
}

GroupProvider::RequestStatus GroupProvider::request_status(int p_node) const {
    const Request *record = find_request(p_node);
    return describe_request(record, !record && is_available(p_node));
}

Dictionary GroupProvider::get_request(int p_node) const {
    const Request *record = find_request(p_node);
    const RequestStatus status = describe_request(record, !record && is_available(p_node));
    Dictionary d;
    d["state"] = int(status.state);
    if (!record) {
        d["progress"] = status.progress;
        return d;
    }
    const Request &r = *record;
    d["priority"] = r.priority;
    d["progress"] = status.progress;
    d["stage"] = r.stage;
    d["text"] = status.text;
    d["error"] = status.error;
    d["seconds"] = r.seconds;
    d["queued_s"] = r.started_at > 0.0 ? r.started_at - r.queued_at : now_s() - r.queued_at;
    d["run_s"] = r.finished_at > 0.0 ? r.finished_at - r.started_at : (r.started_at > 0.0 ? now_s() - r.started_at : 0.0);
    return d;
}

Dictionary GroupProvider::get_group_info(int p_node) {
    Dictionary d;
    const String dir = find_group(p_node);
    const bool available = !dir.is_empty();
    d["available"] = available;
    d["dir"] = dir;
    d["source"] = available ? (dir.begins_with("res://") ? String("repo") : String("cache")) : String();
    if (available && dir.begins_with("user://")) {
        auto it = stamp_commits.find(p_node);
        if (it == stamp_commits.end()) {
            const Variant v = JSON::parse_string(FileAccess::get_file_as_string(dir.path_join("stamp.json")));
            String commit = "?";
            if (v.get_type() == Variant::DICTIONARY) {
                const Dictionary gen = Dictionary(v).get("generator", Dictionary());
                commit = gen.get("commit", "?");
            }
            it = stamp_commits.emplace(p_node, commit).first;
        }
        d["commit"] = it->second;
        d["stale"] = !current_commit.is_empty() && it->second != current_commit;
    }
    const RequestStatus status = describe_request(find_request(p_node), available);
    d["state"] = int(status.state);
    d["progress"] = status.progress;
    d["text"] = status.text;
    d["error"] = status.error;
    return d;
}

Dictionary GroupProvider::get_stats() {
    Dictionary d;
    int queued = 0;
    for (const auto &kv : requests) {
        queued += kv.second.state == QUEUED ? 1 : 0;
    }
    d["generated"] = generated;
    if (has_paged_visits()) {
        d["visit_budget"] = visit_budget;
        d["visit_staging_limit"] = int64_t(visits.write_limit());
        d["visit_bytes"] = int64_t(visits.bytes());
        d["visit_peak_bytes"] = int64_t(visits.peak_bytes());
        d["visit_evicted"] = evicted;
        d["visit_restoring"] = int(restoring.size());
    }
    d["failed"] = failed;
    d["queued"] = queued;
    d["prefetched"] = prefetched;
    d["dropped"] = dropped;
    d["running"] = group_job.is_running() ? group_job_node : -1;
    d["lods_added"] = lods_added;
    d["lod_running"] = lod_job.is_running();
    d["lod_failed"] = int(lod_failed.size());
    d["busy_s"] = busy_s;
    d["world_dir"] = world_dir;
    d["story"] = story;
    d["full_lods"] = full_lods;
    d["can_generate"] = can_generate();
    d["backend"] = uses_python_groups() ? String("python") : String("cpp");
    return d;
}

Dictionary GroupProvider::get_world() const {
    Dictionary d;
    d["name"] = world_name;
    d["mode"] = mode;
    d["world_dir"] = world_dir;
    d["seed"] = seed;
    d["spawn"] = spawn_node;
    d["story"] = story;
    d["full_lods"] = full_lods;
    d["configured"] = configured;
    return d;
}

// ---------------------------------------------------------------- 离开的岛群的账

String GroupProvider::ledger_path(const String &p_kind, int p_node) const {
    if (world_dir.is_empty() || !visit_problem.is_empty()) return {};
    return get_island_data_dir().path_join(p_kind).path_join(itos(p_node) + String(has_paged_visits() ? ".gcz" : ".txt"));
}

namespace {
PackedByteArray read_ledger(const String &path, bool compressed) {
    if (!compressed) return FileAccess::get_file_as_bytes(path);
    Ref<FileAccess> f = FileAccess::open_compressed(path, FileAccess::READ, FileAccess::COMPRESSION_ZSTD);
    if (f.is_null()) return {};
    const int64_t length = int64_t(f->get_length());
    if (length <= 0) return {};
    auto bytes = f->get_buffer(length);
    return bytes.size() == length ? bytes : PackedByteArray();
}
}

bool GroupProvider::write_ledger(const String &path, const std::string &text) const {
    if (path.is_empty()) return false;
    if (text.empty()) return !FileAccess::file_exists(path) || DirAccess::remove_absolute(abs_path(path)) == OK;
    DirAccess::make_dir_recursive_absolute(abs_path(path.get_base_dir()));
    const String tmp = path + String(".tmp");
    const bool compress = has_paged_visits();
    Ref<FileAccess> f = compress ? FileAccess::open_compressed(tmp, FileAccess::WRITE, FileAccess::COMPRESSION_ZSTD)
                                 : FileAccess::open(tmp, FileAccess::WRITE);
    PackedByteArray bytes;
    bytes.resize(int64_t(text.size()));
    std::copy(text.begin(), text.end(), bytes.ptrw());
    const bool written = f.is_valid() && f->store_buffer(bytes);
    if (f.is_valid()) f->close();
    // 分页走访目录内的两类账均在 groups 之外。先关流、解压回读，再替换旧账。
    if (!written || (compress && read_ledger(tmp, true) != bytes) ||
            DirAccess::rename_absolute(abs_path(tmp), abs_path(path)) != OK) {
        ERR_PRINT(vformat(String(U"GroupProvider：未能完整写入 %s，已保留原账"), path));
        return false;
    }
    return true;
}

bool GroupProvider::load_memory(int p_node, GroupMemory &r_memory) const {
    const auto path = ledger_path("memory", p_node);
    if (path.is_empty() || !FileAccess::file_exists(path)) return false;
    const auto bytes = read_ledger(path, has_paged_visits());
    std::string error;
    if (bytes.is_empty() || !load_group_memory(std::string(reinterpret_cast<const char *>(bytes.ptr()), size_t(bytes.size())), r_memory, error)) {
        ERR_PRINT(vformat(String(U"GroupProvider：%s 读不回来（%s）"), path, String::utf8(error.c_str())));
        return false;
    }
    return !r_memory.empty();
}

void GroupProvider::save_memory(int p_node, const GroupMemory &p_memory) const {
    const auto path = ledger_path("memory", p_node);
    if (!path.is_empty()) write_ledger(path, p_memory.empty() ? std::string() : save_group_memory(p_memory));
}

bool GroupProvider::load_works(int p_node, GroundWorks &r_works) const {
    const auto path = ledger_path("works", p_node);
    if (path.is_empty() || !FileAccess::file_exists(path)) return false;
    const auto bytes = read_ledger(path, has_paged_visits());
    std::string error;
    if (bytes.is_empty() || !load_ground_works(std::string(reinterpret_cast<const char *>(bytes.ptr()), size_t(bytes.size())), r_works, error)) {
        ERR_PRINT(vformat(String(U"GroupProvider：%s 读不回来（%s）"), path, String::utf8(error.c_str())));
        r_works = GroundWorks();
        return false;
    }
    return true;
}

bool GroupProvider::save_works(int p_node, const std::string &p_text) const {
    return write_ledger(ledger_path("works", p_node), p_text);
}

// ---------------------------------------------------------------- 生成

void GroupProvider::_process(double p_delta) {
    warm_up(p_delta);
    warm_job.poll();
    // 天气场的初始后台读取结束后再写 PlanetData，每帧只附加一群。
    if (!restoring.empty()) {
        PlanetView *pv = view();
        if (!pv || !pv->get_planet_weather()) return;
        const int node = restoring.back();
        restoring.pop_back();
        const String dir = get_island_data_dir().path_join("groups").path_join(itos(node));
        if (pv->add_lod_file(dir.path_join("lod.bin")) && is_available(node)) {
            emit_signal("group_ready", node, dir);
        } else {
            visit_problem = vformat(String(U"无法恢复走访群 #%d 的同源粗版"), node);
            ERR_PRINT(visit_problem);
        }
        return;
    }
    poll_group_job();
    if (!group_job.is_running()) {
        start_next_group();
    }
    update_prefetch(p_delta);
    update_lods(p_delta);
}

void GroupProvider::start_next_group() {
    // 同一档里先做离焦点近的（此刻的焦点：飞过去顺路排上的，不比落地那一处先做）；量不了焦点就按先来后到
    GroupStream *gs = stream();
    PlanetView *pv = view();
    const bool located = gs && gs->is_ready() && pv && pv->is_active();
    const Vector2 ll = located ? pv->latlon_at(gs->get_focus()) : Vector2();
    const auto dist = [&](const Request &r) {
        if (!located) {
            return 0.0;
        }
        if (r.node < 0 || r.node >= pv->get_planet()->node_count()) {
            return 0.0;
        }
        const PlanetNode &n = pv->get_planet()->node(r.node);
        return great_circle_m(ll.x, ll.y, n.lat, n.lon, pv->get_radius());
    };
    Request *best = nullptr;
    double best_d = 0.0;
    for (auto &kv : requests) {
        Request &r = kv.second;
        if (r.state != QUEUED) {
            continue;
        }
        const double d = dist(r);
        if (!best || r.priority < best->priority || (r.priority == best->priority && (d < best_d || (d == best_d && r.queued_at < best->queued_at)))) {
            best = &r;
            best_d = d;
        }
    }
    if (!best) {
        return;
    }
    if (is_available(best->node)) {
        best->state = READY;
        best->progress = 1.0;
        emit_signal("group_ready", best->node, find_group(best->node));
        return;
    }
    const String problem = get_problem();
    if (!problem.is_empty()) {
        best->state = FAILED;
        best->error = problem;
        best->text = problem;
        failed++;
        emit_signal("group_failed", best->node, problem);
        return;
    }
    String error;
    bool started = false;
    std::vector<double> resolutions;
    if (full_lods) {
        if (PlanetView *pv = view()) {
            resolutions = pv->get_planet()->lod_resolutions(best->node);
        }
    }
    if (resolutions.empty()) {
        resolutions.push_back(2000.0); // 生存模式保留单档；没有粗版的故事群也从 2 km 开始。
    }
    const String cache = get_island_data_dir();
    const String lod_dir = abs_path(cache.path_join("lods"));
    if (uses_python_groups()) {
        PackedStringArray args;
        args.push_back("group");
        args.push_back("--generator");
        args.push_back(gen_settings().root);
        args.push_back("--run");
        args.push_back(run_dir());
        args.push_back("--node");
        args.push_back(itos(best->node));
        args.push_back("--out");
        args.push_back(abs_path(cache.path_join("groups").path_join(itos(best->node))));
        args.push_back("--lod-dir");
        args.push_back(lod_dir);
        String res_list;
        for (double res : resolutions) {
            if (!res_list.is_empty()) {
                res_list += ",";
            }
            res_list += String::num(res);
        }
        args.push_back("--lod-resolutions");
        args.push_back(res_list);
        started = group_job.start_python(gen_settings(), args, world_dir.path_join("logs").path_join(vformat("group_%d.jsonl", best->node)), group_timeout, error);
    } else {
        // 进程内（P6e）：同一次原生生成出细包与该群现有全部粗版档，先写 .tmp 再改名。
        const std::shared_ptr<const GenConfig> cfg = gen_cfg();
        const uint64_t seed = world_seed();
        const int64_t node = best->node;
        const uint64_t visit_bytes = visits.write_limit();
        const std::string out = visit_bytes ? visits.incoming() :
                abs_path(cache.path_join("groups").path_join(itos(best->node))).utf8().get_data();
        const std::string lod = visit_bytes ? "" : lod_dir.utf8().get_data();
        const std::string cfg_file = abs_path(planet_dir().path_join("config.tsv")).utf8().get_data();
        const WorldClock *clock = WorldClock::get_singleton();
        const double calendar_day = clock ? clock->get_calendar_day() : 0.0;
        started = group_job.start_cpp(jobs(), job_priority(best->priority), [cfg, seed, node, out, lod, cfg_file, resolutions, calendar_day, visit_bytes](gen_core::GenStatus &st) {
            if (!gen_core::has_planet_state(*cfg, seed)) {
                st.progress("planet", 0.02, "这个世界的行星层（进程里第一回用，算一次）");
            }
            const std::shared_ptr<const gen_core::PlanetState> ps = gen_core::planet_state(*cfg, seed);
            gen_core::GroupTimes t;
            std::string err;
            if (!gen_core::make_group(*ps, node, out, lod, cfg_file, &st, 0.1, 1.0, t, err, resolutions, calendar_day, -1, {}, false, visit_bytes)) {
                st.fail(err);
                return;
            }
            std::vector<std::pair<std::string, double>> secs = { { "generate", t.generate }, { "write", t.write } };
            if (!lod.empty() || visit_bytes) {
                secs.push_back({ "lod", t.lod });
            }
            secs.push_back({ "total", t.total });
            st.finish(secs);
        }, error);
    }
    if (!started) {
        best->state = FAILED;
        best->error = error;
        best->text = error;
        failed++;
        emit_signal("group_failed", best->node, error);
        return;
    }
    best->state = RUNNING;
    best->started_at = now_s();
    best->text = uses_python_groups() ? String(U"起了生成进程") : String(U"排进后台生成");
    group_job_node = best->node;
}

void GroupProvider::poll_group_job() {
    if (group_job_node < 0) {
        return;
    }
    group_job.poll();
    Request &r = requests[group_job_node];
    r.progress = group_job.get_progress();
    r.stage = group_job.get_stage();
    r.text = group_job.get_text();
    if (group_job.is_running()) {
        return;
    }
    const int node = group_job_node;
    group_job_node = -1;
    r.finished_at = now_s();
    busy_s += group_job.elapsed_s();
    String lod_error;
    const String cache = get_island_data_dir();
    const String dir = cache.path_join("groups").path_join(itos(node));
    if (group_job.is_done() && has_paged_visits()) {
        std::vector<int> removed;
        const GroupStream *gs = stream();
        try {
            visits.publish(node, [&](int n) {
                return n == spawn_node || (gs && gs->uses_package(n));
            }, removed);
        } catch (const std::exception &e) {
            lod_error = String::utf8(e.what());
        }
        for (int n : removed) {
            requests.erase(n);
            stamp_commits.erase(n);
            ++evicted;
        }
    }
    if (group_job.is_done() && lod_error.is_empty() && has_package(dir)) {
        if (PlanetView *pv = view()) {
            const String lod = has_paged_visits() ? dir.path_join("lod.bin") : cache.path_join("lods").path_join(itos(node) + ".bin");
            // 同一进程的重访仍持有该配置生成的远景与天气，重复挂载会让行星索引持续增长。
            const bool reuse = has_paged_visits() && pv->lod_file_loaded(lod, node);
            if (!FileAccess::file_exists(lod) || (!reuse && (!pv->add_lod_file(lod) || !pv->lod_file_loaded(lod, node)))) {
                lod_error = String(U"细包已生成，但同源粗版没有加载成功");
            } else if (!reuse) {
                lods_added++;
                PackedInt32Array nodes;
                nodes.push_back(node);
                emit_signal("lods_added", nodes);
            }
        }
    }
    if (group_job.is_done() && is_available(node) && lod_error.is_empty()) {
        r.state = READY;
        r.progress = 1.0;
        r.seconds = Dictionary(group_job.get_result()).get("seconds", Dictionary());
        generated++;
        const Variant v = JSON::parse_string(FileAccess::get_file_as_string(find_group(node).path_join("stamp.json")));
        if (v.get_type() == Variant::DICTIONARY) {
            current_commit = Dictionary(Dictionary(v).get("generator", Dictionary())).get("commit", "");
        }
        print_line(vformat(String(U"GroupProvider：群 #%d 生成好了，%.1f s（排队 %.1f s）→ %s"), node, r.finished_at - r.started_at, r.started_at - r.queued_at, find_group(node)));
        emit_signal("group_ready", node, find_group(node));
    } else {
        r.state = FAILED;
        r.error = !lod_error.is_empty() ? lod_error : (group_job.is_done() ? String(U"生成器说好了，包却不全") : group_job.get_error());
        r.text = String(U"生成失败：") + r.error;
        failed++;
        ERR_PRINT(vformat(String(U"GroupProvider：群 #%d 生成失败——%s"), node, r.error));
        emit_signal("group_failed", node, r.error);
    }
}

void GroupProvider::update_prefetch(double p_delta) {
    since_prefetch += p_delta;
    if (!prefetch || since_prefetch < PREFETCH_EVERY_S) {
        return;
    }
    since_prefetch = 0.0;
    GroupStream *gs = stream();
    PlanetView *pv = view();
    if (!gs || !gs->is_ready() || !pv || !pv->is_active() || !can_generate()) {
        return;
    }
    const PlanetData *pd = pv->get_planet();
    const Vector3 f = gs->get_focus();
    const int anchor = gs->get_anchor_node();
    const double t = now_s();
    // 焦点的轨迹（换了锚、平面坐标规范化了就从头记）：近 3 秒挪了多远、往哪
    const int shifts = gs->get_shift_count() + gs->get_rebase_count();
    if (!trace.empty() && (trace.back().anchor != anchor || trace.back().shifts != shifts)) {
        trace.clear();
    }
    trace.push_back(Trace{ t, f, anchor, shifts });
    while (trace.size() > 2 && t - trace.front().t > TRACE_S) {
        trace.erase(trace.begin());
    }
    const Vector2 ll = pv->latlon_at(f);
    // 排着的离焦点远了（高空飞过去时顺路排上的）：撤掉，走近了再要
    for (auto &kv : requests) {
        Request &r = kv.second;
        if (r.state != QUEUED || r.priority == URGENT || r.node < 0 || r.node >= pd->node_count()) {
            continue;
        }
        const PlanetNode &n = pd->node(r.node);
        if (great_circle_m(ll.x, ll.y, n.lat, n.lon, pv->get_radius()) > STALE_M) {
            r.state = NONE;
            r.text = String(U"离得远了，撤了");
            dropped++;
        }
    }
    const double dt = trace.back().t - trace.front().t;
    const Vector3 d = trace.back().p - trace.front().p;
    const double speed = dt > 0.5 ? std::hypot(d.x, d.z) / dt : 0.0;
    const double heading = std::atan2(double(d.x), -double(d.z)) * 180.0 / Math_PI; // 北起顺时针（锚群平面 x 东 z 南，近处与地理的东南差一个收敛角）
    for (int node : pd->nodes_within(ll.x, ll.y, std::max(prefetch_radius, near_radius))) {
        if (node == anchor || is_available(node)) {
            continue;
        }
        const auto it = requests.find(node);
        if (it != requests.end() && it->second.state != NONE && it->second.state != FAILED) {
            continue;
        }
        const PlanetNode &n = pd->node(node);
        const double dist = great_circle_m(ll.x, ll.y, n.lat, n.lon, pv->get_radius());
        if (dist <= near_radius) {
            request(node, NEAR);
            prefetched++;
        } else if (speed >= prefetch_speed && dist <= prefetch_radius && angle_diff(bearing_deg(ll.x, ll.y, n.lat, n.lon), heading) <= prefetch_cone_deg) {
            request(node, PREFETCH);
            prefetched++;
        }
    }
}

void GroupProvider::update_lods(double p_delta) {
    poll_lod_job();
    since_lods += p_delta;
    if (full_lods || lod_job.is_running() || since_lods < LODS_EVERY_S) {
        return;
    }
    since_lods = 0.0;
    PlanetView *pv = view();
    if (!pv || !pv->is_active() || !can_generate()) {
        return;
    }
    const PlanetData *pd = pv->get_planet();
    const Vector2 ll = pv->get_camera_latlon();
    std::vector<int> todo;
    for (int node : pd->nodes_within(ll.x, ll.y, lod_radius)) { // 由近及远
        if (pd->has_lod(node) || lod_failed.count(node)) {
            continue;
        }
        if (group_job.is_running() && group_job_node == node) {
            continue; // 生成细版时顺带出它的粗版
        }
        todo.push_back(node);
        if (int(todo.size()) >= lod_batch) {
            break;
        }
    }
    if (todo.empty()) {
        return;
    }
    String error;
    bool started = false;
    if (uses_python_groups()) {
        PackedStringArray args;
        args.push_back("lods");
        args.push_back("--generator");
        args.push_back(gen_settings().root);
        args.push_back("--run");
        args.push_back(run_dir());
        String nodes;
        for (size_t k = 0; k < todo.size(); k++) {
            nodes += (k ? "," : "") + itos(todo[k]);
        }
        args.push_back("--nodes");
        args.push_back(nodes);
        args.push_back("--lod-dir");
        args.push_back(abs_path(get_island_data_dir().path_join("lods")));
        started = lod_job.start_python(gen_settings(), args, world_dir.path_join("logs").path_join("lods.jsonl"), 60.0 + 20.0 * double(todo.size()), error);
    } else {
        // 进程内：一群一群做（由近及远），做好一群报一条 lod_done，做不出来的报 lod_failed、接着做下一群
        const std::shared_ptr<const GenConfig> cfg = gen_cfg();
        const uint64_t seed = world_seed();
        const std::string lod_dir = abs_path(get_island_data_dir().path_join("lods")).utf8().get_data();
        const std::vector<int> nodes = todo;
        started = lod_job.start_cpp(nullptr, 0.0, [cfg, seed, lod_dir, nodes](gen_core::GenStatus &st) {
            const std::shared_ptr<const gen_core::PlanetState> ps = gen_core::planet_state(*cfg, seed);
            for (size_t k = 0; k < nodes.size() && !st.cancelled(); k++) {
                st.progress("lod", double(k) / double(nodes.size()),
                        "粗版 " + std::to_string(k + 1) + " / " + std::to_string(nodes.size()) + "：群 #" + std::to_string(nodes[k]));
                double sec = 0.0;
                std::string err;
                if (gen_core::make_lod(*ps, nodes[k], lod_dir, sec, err)) {
                    st.event("lod_done", nodes[k], "群 #" + std::to_string(nodes[k]) + " 的粗版好了");
                } else {
                    st.event("lod_failed", nodes[k], "群 #" + std::to_string(nodes[k]) + " 的粗版做不出来：" + err);
                }
            }
            st.finish({});
        }, error);
    }
    if (!started) {
        ERR_PRINT(String(U"GroupProvider：粗版生成起不来——") + error);
        for (int n : todo) {
            lod_failed.insert(n);
        }
        return;
    }
    lod_job_nodes = todo;
}

void GroupProvider::poll_lod_job() {
    if (lod_job_nodes.empty()) {
        return;
    }
    std::vector<Dictionary> lines;
    lod_job.poll(&lines);
    PackedInt32Array added;
    PlanetView *pv = view();
    for (const Dictionary &d : lines) {
        if (d.has("lod_done") && pv) {
            const int node = int(d["lod_done"]);
            if (pv->add_lod_file(get_island_data_dir().path_join("lods").path_join(itos(node) + ".bin"))) {
                added.push_back(node);
                lods_added++;
            }
        } else if (d.has("lod_failed")) {
            lod_failed.insert(int(d["lod_failed"]));
        }
    }
    if (!added.is_empty()) {
        emit_signal("lods_added", added);
    }
    if (!lod_job.is_running()) {
        busy_s += lod_job.elapsed_s();
        if (lod_job.is_failed()) {
            ERR_PRINT(String(U"GroupProvider：粗版这一批没做完——") + lod_job.get_error());
            for (int n : lod_job_nodes) {
                if (pv && !pv->get_planet()->has_lod(n)) {
                    lod_failed.insert(n);
                }
            }
        }
        lod_job_nodes.clear();
    }
}
