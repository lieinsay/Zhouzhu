#pragma once

#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <vector>

namespace zhouzhu::liquid_water::container {

constexpr double kSecPerHour = 3600.0;
constexpr double kSecPerDay = 86400.0;
constexpr double kDaysPerYear = 365.0;
constexpr double kSecPerYear = kDaysPerYear * kSecPerDay;
constexpr double kWaterRhoG = 9810.0; // 1000 kg/m^3 * 9.81 m/s^2

// 分段线性容器几何折点（体积严格递增，水位严格递增，v[0] == 0）
struct Knot {
    double volume_m3 = 0.0;
    double head_m = 0.0;
    double area_m2 = 0.0;      // 蒸发暴露水面面积
    double seep_area_m2 = 0.0; // 湿润底面渗水面积
};

// 绑定在几何折点或精确物理阈值上的事件定义（不带经验偏移量）
struct ThresholdEventDef {
    std::string label;
    int32_t knot_index = -1;     // >= 0 时直接绑定到 knots[knot_index].volume_m3
    double threshold_volume_m3 = 0.0; // knot_index < 0 时使用的精确体积阈值
    bool trigger_on_rising = true;
    bool trigger_on_falling = true;
};

// 唯一装水实体：湖、库、河段、水渠、洪泛洼地、土壤/含水层、水桶、湿地面均可统一表达
struct ContainerDef {
    std::string name;
    std::vector<Knot> knots;
    double rain_area_m2 = 0.0;
    double evap_factor = 1.0;    // 0.0 = 盖盖/封闭零蒸发，1.0 = 全露天
    double seep_rate_ms = 0.0;   // m/s（乘以 seep_area_m2 得到 m^3/s）
    int32_t seep_target = -1;    // -1 表示渗入深层地下总账导出
    int32_t rain_zone = 0;       // 降雨分区索引，支持局地暴雨差异
    bool is_movable = false;     // 移动容器标识（如水桶）
    std::vector<ThresholdEventDef> threshold_events;
    bool retired = false;        // 填平归档标识（永久零水零输入零开销休眠，不改变容器下标）
};

// 相邻容器接触边（门）：河道交界、坝、溢洪道、河堤、闸门、悬崖口、湿膜溢流边统一表达
struct DoorDef {
    std::string name;
    int32_t a = -1;
    int32_t b = -1;              // -1 表示离岛导出（或进入悬崖瀑布滑窗）
    double sill_m = 0.0;
    double conductance = 0.0;    // m^2/s：Q = conductance * dH
    bool two_way = false;        // false = 单向自由跌水，true = 双向淹没顶托/倒流
    bool feeds_waterfall = false;
    double waterfall_delay_s = 0.0; // >0 时按刚性自由落体延迟结算落地与在途水

    // 可选堤坝冲刷/水压溃坝参数
    bool is_dam = false;
    double base_sill_m = 0.0;
    double max_conductance = 0.0;
    double pressure_limit_head_m = std::numeric_limits<double>::infinity();
    double erode_rate = 0.0;     // m/s per m 超顶水头
    double collapse_wear_frac = 0.30;
};

// 耦合机械回环端口（PowerPort）：水车落水驱动水泵回抽
// 约束：0 <= lift_ratio < 1.0，确保严格单调耗散、杜绝数值永动机
struct PumpLoopDef {
    std::string name;
    int32_t drive_door = -1;
    int32_t pump_src = -1;
    int32_t pump_dst = -1;
    double lift_ratio = 0.0;
};

// 显式因果组绑定（例如把跨岛强串联的上下两岛容器锁进同一个求解组，杜绝均速涂抹）
struct CausalGroupLink {
    int32_t container_a = -1;
    int32_t container_b = -1;
};

// 分段天气输入（单向外部环境供给）
struct WeatherSegment {
    double t0_s = 0.0;
    double t1_s = 0.0;
    double evap_rate_ms = 0.0;
    std::vector<double> rain_rates_ms; // 按 rain_zone 下标取值；缺省取下标 0 或 0
};

// 指定时刻天气只读采样结果
struct WeatherSample {
    double evap_rate_ms = 0.0;
    std::vector<double> rain_rates_ms;
};

enum class ActionKind : uint8_t {
    TransferVolume = 0,       // src_idx -> dst_idx，最多搬运 value（如舀水/倒水）
    SetEvapFactor = 1,        // target = idx1，evap_factor = value（如盖盖/开盖）
    InjectExternalVolume = 2, // target = idx1，注入 value 并计入 total_external_in_m3
    SetDoorConductance = 3,   // door = idx1，conductance = value（开关闸/挖渠口）
    RebuildDam = 4,           // door = idx1，重置至初始坝顶与导水率；value 为新的 erode_rate，aux_value 为新的 pressure_limit_head_m
    SetDoorSill = 5,          // door = idx1，直接设置门槛高程 sill_m = init_sill_m = value
    SetDoorBoundaryStub = 6,  // door = idx1，恢复初始门槛与导水率并切换刚性（value=0）或外部边界响应桩（value=erode_rate, aux_value=pressure_limit_head_m）
    SetPointSource = 7,       // target = idx1，设置持续定点源汇（value = rate_m3s，正值注入，负值抽取，0 关闭）
    ReshapeContainer = 8,     // container = idx1，替换容器几何折点表（可选同时修改 rain_area_m2），严格保持水量不变
    SplitContainer = 9,       // container = idx1，按拆前水位守恒拆分为 part_a(idx1) 与 part_b(N)，新增 split_door 并重定向 move_doors_to_b
    AddTopology = 10,         // 动态追加干容器与接触边界（可桥接原本不连通的分组）
    RetireContainer = 11,     // container = idx1, drain_target = idx2（-1 要求当前已排干；否则将残水转移至 idx2 后填平归档）
    MergeContainers = 12,     // keep = idx1, from = idx2（合并两个活动容器，水量与点源精确相加，对外门重定向，from 归档）
};

struct TopologyMutation {
    // ReshapeContainer (idx1 = container_idx)
    std::vector<Knot> new_knots;
    double new_rain_area_m2 = -1.0; // < 0 保持原值

    // SplitContainer (idx1 = src_container_idx)
    ContainerDef split_part_a;
    ContainerDef split_part_b;
    DoorDef split_door;
    std::vector<int32_t> move_doors_to_b;

    // AddTopology
    std::vector<ContainerDef> add_containers;
    std::vector<DoorDef> add_doors;

    // ReshapeContainer 可选底面渗漏率（< 0 保持原值）
    double new_seep_rate_ms = -1.0;

    // AddTopology 可选同步划拨已有容器受水面积（{container_idx, new_rain_area_m2}）
    std::vector<std::pair<int32_t, double>> rain_area_adjustments;

    // MergeContainers (idx1 = keep_idx, idx2 = from_idx)
    ContainerDef merged_container;
};

struct ActionDef {
    double t_s = 0.0;
    ActionKind kind = ActionKind::TransferVolume;
    int32_t idx1 = -1;
    int32_t idx2 = -1;
    double value = 0.0;
    double aux_value = 0.0;
    std::string label;
    std::shared_ptr<const TopologyMutation> mutation;
};

enum class EventKind : uint8_t {
    ThresholdUp = 0,
    ThresholdDown = 1,
    DamOvertopStart = 2,
    DamOvertopStopped = 3,
    DamCollapsed = 4,
    DamPressureBreach = 5,
    ActionApplied = 6,
};

struct SimEvent {
    double t_s = 0.0;
    EventKind kind = EventKind::ThresholdUp;
    int32_t subject_id = -1; // 阈值事件为容器下标，坝事件为门下标，动作事件为动作序号
    int32_t sub_id = -1;     // 阈值事件为 threshold_events 下标，其余为 -1
    double value = 0.0;
    std::string detail;
};

struct WaterfallSlice {
    double t0_s = 0.0;
    double t1_s = 0.0;
    double volume_m3 = 0.0;
};

struct DoorState {
    double sill_m = 0.0;
    double init_sill_m = 0.0;
    double conductance = 0.0;
    double init_conductance = 0.0;
    double erode_rate = 0.0;
    double pressure_limit_head_m = std::numeric_limits<double>::infinity();
    bool breached = false;
    bool eroding = false;
};

// 全图统一规范状态（可完整存读、跨核汇总、三轨对照）
struct WorldState {
    double t_s = 0.0;
    uint32_t next_action_idx = 0;

    std::vector<double> volumes_m3;
    std::vector<double> evap_factors;
    std::vector<double> point_sources_m3s;
    std::vector<DoorState> doors;

    // 阈值事件激活状态（平铺，长度等于所有容器 threshold_events 总数）
    std::vector<uint8_t> threshold_active;
    // 每道瀑布门的在途延迟队列（长度等于 graph.doors.size()）
    std::vector<std::vector<WaterfallSlice>> waterfall_queues;
    std::vector<double> waterfall_inflight_m3;

    // 统一质量守恒总账
    double total_rain_in_m3 = 0.0;
    double total_external_in_m3 = 0.0;
    double total_point_in_m3 = 0.0;
    double total_evap_out_m3 = 0.0;
    double total_deep_seep_out_m3 = 0.0;
    double total_point_out_m3 = 0.0;
    double total_cliff_in_m3 = 0.0;
    double total_waterfall_landed_m3 = 0.0;
    double total_island_export_m3 = 0.0; // 直接导出 + 已落地离岛瀑布总量

    std::vector<SimEvent> events;
};

// 静态图定义
struct GraphDef {
    std::vector<ContainerDef> containers;
    std::vector<DoorDef> doors;
    std::vector<PumpLoopDef> pumps;
    std::vector<CausalGroupLink> causal_links;
};

// 分段线性几何求值结果
struct LinearProp {
    double h0 = 0.0;
    double dh_dv = 0.0;
    double a0 = 0.0;
    double da_dv = 0.0;
    double s0 = 0.0;
    double ds_dv = 0.0;
    double v_lo = 0.0;
    double v_hi = 0.0;
    int32_t knot_idx = 0;
};

// 边界校验：验证全部几何、拓扑、单位、泵效上限与阈值引用，失败返回中文原因
bool validate_graph(const GraphDef &graph, std::string &r_error);
bool validate_weather(const std::vector<WeatherSegment> &weather, std::string &r_error);
bool validate_single_action(const GraphDef &graph, const ActionDef &action, std::string &r_error);
bool validate_actions(const GraphDef &graph, const std::vector<ActionDef> &actions, std::string &r_error);

// 拓扑结构指纹：用于存档读回时防止错图载入
uint64_t graph_schema_hash(const GraphDef &graph);

// 解析阈值事件的精确体积门槛
double resolve_threshold_volume(const ContainerDef &c, const ThresholdEventDef &ev);

// 分段线性纯函数工具
int32_t find_knot_interval(const ContainerDef &c, double volume_m3, double dv_hint = 0.0);
LinearProp eval_linear_prop(const ContainerDef &c, int32_t knot_idx);
double volume_to_head(const ContainerDef &c, double volume_m3);
double head_to_volume(const ContainerDef &c, double head_m);
double container_potential_energy_j(const ContainerDef &c, double volume_m3);

// 辅助：计算当前总质量与相对初态的质量守恒残差（m^3）
double compute_total_stored_volume(const WorldState &state);
double compute_mass_residual(const WorldState &state, double initial_volume_m3);

const char *event_kind_name(EventKind kind);

} // namespace zhouzhu::liquid_water::container
