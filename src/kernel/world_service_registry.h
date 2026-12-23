#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "kernel/module_contract.h"

namespace sim {
class FoldRegistration;
class FoldRegistry;
} // namespace sim

namespace zhouzhu::kernel {

struct ResolvedDependencyEdge {
    std::string from_module_id;
    std::string to_module_id;
    std::string contract_name;
    std::string purpose_zh;
    bool required = true;
    bool connected = false;
    bool is_feedback_edge = false; // 目标在场且可借用视图，但强加排序边会成环，已按反馈边破环
};

struct ResolvedDependencyGraph {
    std::vector<ModuleDescriptor> modules; // 按 execution_order 排列
    std::vector<std::string> execution_order;
    std::vector<ResolvedDependencyEdge> edges;
    bool valid = false;
    std::string error;
};

// 顶层世界服务总注册表与依赖图引擎（纯 C++17，零 Godot 头文件）
class WorldServiceRegistry {
public:
    WorldServiceRegistry();
    ~WorldServiceRegistry();

    WorldServiceRegistry(const WorldServiceRegistry &) = delete;
    WorldServiceRegistry &operator=(const WorldServiceRegistry &) = delete;

    bool register_module(std::shared_ptr<IWorldModule> module, std::string &r_error);
    size_t module_count() const noexcept { return modules_.size(); }

    bool resolve_and_validate(ResolvedDependencyGraph &r_graph, std::string &r_error);
    bool bind_all(std::string &r_error);
    bool run_genesis_all(std::string &r_error);
    void step_runtime_all(double dt_s);

    // 将各模块可选返回的 IFoldProvider 安全代理注册到 FoldRegistry（自动随本对象析构或显式调用注销）
    size_t register_fold_providers(sim::FoldRegistry &fold_registry);
    void unregister_fold_providers();

    const ResolvedDependencyGraph &resolved_graph() const noexcept { return last_graph_; }
    std::string export_dependency_graph_json() const;
    std::string export_dependency_graph_mermaid() const;

private:
    struct RegisteredEntry {
        ModuleDescriptor descriptor;
        std::shared_ptr<IWorldModule> module;
    };
    struct FoldBinding;

    std::vector<RegisteredEntry> modules_;
    std::unordered_map<std::string, size_t> index_by_id_;
    ResolvedDependencyGraph last_graph_;
    bool resolved_ = false;
    bool bound_ = false;
    std::vector<std::unique_ptr<FoldBinding>> fold_bindings_;
};

} // namespace zhouzhu::kernel
