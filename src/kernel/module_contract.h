#pragma once

#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace sim {
class IFoldProvider;
}

namespace zhouzhu::kernel {

// 现有 WorldKernel 注册 ID。目标职责见 docs/design/DISCUSS-WORLD-MODULE-ARCHITECTURE-20261223.md。
constexpr const char *MOD_PLANET_CLIMATE = "planet_climate";
constexpr const char *MOD_TERRAIN_GEOLOGY = "terrain_geology";
constexpr const char *MOD_WATER_HYDROLOGY = "water_hydrology";
constexpr const char *MOD_ECOLOGY_RESOURCES = "ecology_resources";
constexpr const char *MOD_BUILDING_SETTLEMENT = "building_settlement";

// 核心只读契约名
constexpr const char *CONTRACT_CLIMATE_FORCING = "IClimateForcingView";
constexpr const char *CONTRACT_TERRAIN_SURFACE = "ITerrainSurfaceView";
constexpr const char *CONTRACT_WATER_SURFACE = "IWaterSurfaceView";
constexpr const char *CONTRACT_ECOLOGY_RESOURCE = "IEcologyResourceView";
constexpr const char *CONTRACT_SETTLEMENT_OVERLAY = "ISettlementOverlayView";

// 模块依赖声明：显式区分必须硬依赖与可选数据借用
struct ModuleDependency {
    std::string target_module_id;
    bool required = true; // true=必须硬依赖，缺失则拦截启动；false=可选数据借用，缺失则安全降级
    std::string contract_name;
    std::string purpose_zh;
    bool is_feedback = false; // 仅用于可选借用：true 表示反向反馈/叠加贴片，排序优先级低于正向供给边
};

struct ModuleDescriptor {
    std::string module_id;
    std::string display_name_zh;
    std::string version = "0.1.0";
    std::vector<ModuleDependency> dependencies;
};

// 供模块在 bind_context 时按契约名或模块 ID 安全查询已接通的上游只读视图指针。
class KernelContext {
public:
    bool has_module(const std::string &module_id) const noexcept {
        return connected_modules_.count(module_id) > 0;
    }

    bool has_contract(const std::string &contract_name) const noexcept {
        return views_by_contract_.count(contract_name) > 0;
    }

    const void *find_view(const std::string &contract_name) const noexcept {
        const auto it = views_by_contract_.find(contract_name);
        return it == views_by_contract_.end() ? nullptr : it->second;
    }

    const void *find_view(const std::string &module_id, const std::string &contract_name) const noexcept {
        const auto mit = views_by_module_and_contract_.find(module_id);
        if (mit == views_by_module_and_contract_.end()) {
            return nullptr;
        }
        const auto cit = mit->second.find(contract_name);
        return cit == mit->second.end() ? nullptr : cit->second;
    }

    template <typename T>
    const T *view_as(const std::string &contract_name) const noexcept {
        return static_cast<const T *>(find_view(contract_name));
    }

    template <typename T>
    const T *view_as(const std::string &module_id, const std::string &contract_name) const noexcept {
        return static_cast<const T *>(find_view(module_id, contract_name));
    }

    const std::unordered_set<std::string> &connected_modules() const noexcept { return connected_modules_; }
    const std::vector<std::string> &execution_order() const noexcept { return execution_order_; }

    void add_connected_module(const std::string &module_id) {
        if (!module_id.empty()) {
            connected_modules_.insert(module_id);
        }
    }

    void publish_view(const std::string &module_id, const std::string &contract_name, const void *view_ptr) {
        if (module_id.empty() || contract_name.empty() || view_ptr == nullptr) {
            return;
        }
        connected_modules_.insert(module_id);
        views_by_module_and_contract_[module_id][contract_name] = view_ptr;
        if (views_by_contract_.find(contract_name) == views_by_contract_.end()) {
            views_by_contract_.emplace(contract_name, view_ptr);
        }
    }

    void set_execution_order(std::vector<std::string> order) { execution_order_ = std::move(order); }

private:
    std::unordered_set<std::string> connected_modules_;
    std::unordered_map<std::string, const void *> views_by_contract_;
    std::unordered_map<std::string, std::unordered_map<std::string, const void *>> views_by_module_and_contract_;
    std::vector<std::string> execution_order_;
};

// 纯 C++17 世界服务模块抽象接口（零 Godot 头文件）
class IWorldModule {
public:
    virtual ~IWorldModule() = default;

    virtual ModuleDescriptor descriptor() const = 0;
    virtual const void *export_view(const std::string &contract_name) const {
        (void)contract_name;
        return nullptr;
    }
    virtual void bind_context(const KernelContext &ctx) { (void)ctx; }
    virtual bool genesis_step(std::string &r_error) {
        (void)r_error;
        return true;
    }
    virtual void runtime_step(double dt_s) { (void)dt_s; }
    virtual const sim::IFoldProvider *fold_provider() const { return nullptr; }
};

// 五大标准服务描述符辅助构造函数

inline ModuleDescriptor make_planet_climate_descriptor() {
    ModuleDescriptor d;
    d.module_id = MOD_PLANET_CLIMATE;
    d.display_name_zh = "行星与气候服务";
    d.version = "0.1.0";
    d.dependencies = {
        { MOD_TERRAIN_GEOLOGY, false, CONTRACT_TERRAIN_SURFACE, "创世风化参数与削山地形雨重算(可选)", true },
    };
    return d;
}

inline ModuleDescriptor make_terrain_geology_descriptor() {
    ModuleDescriptor d;
    d.module_id = MOD_TERRAIN_GEOLOGY;
    d.display_name_zh = "地形与五层岩土服务";
    d.version = "0.1.0";
    d.dependencies = {
        { MOD_PLANET_CLIMATE, false, CONTRACT_CLIMATE_FORCING, "削山局地地形雨重算(可选)", false },
        { MOD_WATER_HYDROLOGY, false, CONTRACT_WATER_SURFACE, "河床水力冲淤耦合(可选)", true },
        { MOD_BUILDING_SETTLEMENT, false, CONTRACT_SETTLEMENT_OVERLAY, "台基挖填与水工改地贴片(可选)", true },
    };
    return d;
}

inline ModuleDescriptor make_water_hydrology_descriptor() {
    ModuleDescriptor d;
    d.module_id = MOD_WATER_HYDROLOGY;
    d.display_name_zh = "水系与水动力服务";
    d.version = "0.1.0";
    d.dependencies = {
        { MOD_TERRAIN_GEOLOGY, true, CONTRACT_TERRAIN_SURFACE, "床面高程与岩层孔隙", false },
        { MOD_PLANET_CLIMATE, false, CONTRACT_CLIMATE_FORCING, "逐日降水与融雪", false },
        { MOD_BUILDING_SETTLEMENT, false, CONTRACT_SETTLEMENT_OVERLAY, "水工闸坝与取水设施(可选)", true },
    };
    return d;
}

inline ModuleDescriptor make_ecology_resources_descriptor() {
    ModuleDescriptor d;
    d.module_id = MOD_ECOLOGY_RESOURCES;
    d.display_name_zh = "生态与天然矿脉服务";
    d.version = "0.1.0";
    d.dependencies = {
        { MOD_TERRAIN_GEOLOGY, true, CONTRACT_TERRAIN_SURFACE, "地面高程坡度与岩性", false },
        { MOD_WATER_HYDROLOGY, false, CONTRACT_WATER_SURFACE, "湿岸水深与潜水面", false },
        { MOD_PLANET_CLIMATE, false, CONTRACT_CLIMATE_FORCING, "季相温度与雪线", false },
        { MOD_BUILDING_SETTLEMENT, false, CONTRACT_SETTLEMENT_OVERLAY, "清树掩码与踩踏路痕(可选)", true },
    };
    return d;
}

inline ModuleDescriptor make_building_settlement_descriptor() {
    ModuleDescriptor d;
    d.module_id = MOD_BUILDING_SETTLEMENT;
    d.display_name_zh = "建筑群与聚落服务";
    d.version = "0.1.0";
    d.dependencies = {
        { MOD_TERRAIN_GEOLOGY, true, CONTRACT_TERRAIN_SURFACE, "地面高程与坡度尺子" },
        { MOD_WATER_HYDROLOGY, false, CONTRACT_WATER_SURFACE, "水深避洪/架桥/水车功率" },
        { MOD_ECOLOGY_RESOURCES, false, CONTRACT_ECOLOGY_RESOURCE, "林矿储量扣减与选址" },
        { MOD_PLANET_CLIMATE, false, CONTRACT_CLIMATE_FORCING, "降雨霉变与气温取暖" },
    };
    return d;
}

} // namespace zhouzhu::kernel
