#include "kernel/world_service_registry.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <queue>
#include <set>
#include <unordered_set>

#include "sim/fold_observability.h"

namespace zhouzhu::kernel {
namespace {

void append_json_escaped(std::string &out, const std::string &value) {
    out.push_back('"');
    for (unsigned char ch : value) {
        switch (ch) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (ch < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned int>(ch));
                out += buf;
            } else {
                out.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    out.push_back('"');
}

std::string mermaid_node_id(const std::string &id) {
    std::string out = "mod_";
    for (unsigned char ch : id) {
        const bool ok = (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
                        (ch >= '0' && ch <= '9') || ch == '_';
        out.push_back(ok ? static_cast<char>(ch) : '_');
    }
    return out;
}

std::string mermaid_label_text(const std::string &text) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        if (ch == '"') {
            out.push_back('\'');
        } else if (ch == '\r' || ch == '\n') {
            out.push_back(' ');
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

// 沿着依赖方 -> 被依赖方（target）执行确定性 DFS 检测硬依赖环路并构造完整路径 A -> B -> C -> A。
bool find_hard_cycle_dfs(const std::string &node,
                         const std::unordered_map<std::string, std::vector<std::string>> &deps_adj,
                         std::unordered_map<std::string, uint8_t> &color,
                         std::vector<std::string> &stack,
                         std::string &r_cycle_path) {
    color[node] = 1;
    stack.push_back(node);

    const auto it = deps_adj.find(node);
    if (it != deps_adj.end()) {
        for (const std::string &target : it->second) {
            const uint8_t c = color[target];
            if (c == 1) {
                const auto pos = std::find(stack.begin(), stack.end(), target);
                r_cycle_path.clear();
                for (auto jt = pos; jt != stack.end(); ++jt) {
                    if (!r_cycle_path.empty()) {
                        r_cycle_path += " -> ";
                    }
                    r_cycle_path += *jt;
                }
                r_cycle_path += " -> ";
                r_cycle_path += target;
                return true;
            }
            if (c == 0 && find_hard_cycle_dfs(target, deps_adj, color, stack, r_cycle_path)) {
                return true;
            }
        }
    }

    stack.pop_back();
    color[node] = 2;
    return false;
}

// 检查在当前执行图（provider -> dependent）中是否已存在从 start 到 goal 的路径。
bool can_reach(const std::string &start, const std::string &goal,
               const std::unordered_map<std::string, std::set<std::string>> &exec_adj) {
    if (start == goal) {
        return true;
    }
    std::unordered_set<std::string> visited;
    std::vector<std::string> queue;
    visited.insert(start);
    queue.push_back(start);
    for (size_t i = 0; i < queue.size(); ++i) {
        const auto it = exec_adj.find(queue[i]);
        if (it == exec_adj.end()) {
            continue;
        }
        for (const std::string &next : it->second) {
            if (next == goal) {
                return true;
            }
            if (visited.insert(next).second) {
                queue.push_back(next);
            }
        }
    }
    return false;
}

// 代理持有模块 shared_ptr，保证 FoldRegistry 在收集快照时目标模块对象必然存活。
class ModuleFoldProviderProxy final : public sim::IFoldProvider {
public:
    ModuleFoldProviderProxy(std::shared_ptr<const IWorldModule> owner, const sim::IFoldProvider *provider) :
            owner_(std::move(owner)), provider_(provider) {}

    std::string provider_id() const override {
        return provider_ != nullptr ? provider_->provider_id() : std::string();
    }

    std::string system_name() const override {
        return provider_ != nullptr ? provider_->system_name() : std::string();
    }

    sim::ProviderFoldSnapshot collect_fold_snapshot() const override {
        return provider_ != nullptr ? provider_->collect_fold_snapshot() : sim::ProviderFoldSnapshot{};
    }

private:
    std::shared_ptr<const IWorldModule> owner_;
    const sim::IFoldProvider *provider_ = nullptr;
};

} // namespace

struct WorldServiceRegistry::FoldBinding {
    std::shared_ptr<const sim::IFoldProvider> proxy;
    sim::FoldRegistration registration;
};

WorldServiceRegistry::WorldServiceRegistry() = default;

WorldServiceRegistry::~WorldServiceRegistry() {
    unregister_fold_providers();
}

bool WorldServiceRegistry::register_module(std::shared_ptr<IWorldModule> module, std::string &r_error) {
    r_error.clear();
    if (!module) {
        r_error = "注册模块失败：模块指针为空";
        return false;
    }

    ModuleDescriptor desc = module->descriptor();
    if (desc.module_id.empty()) {
        r_error = "注册模块失败：module_id 不能为空";
        return false;
    }
    if (index_by_id_.count(desc.module_id) > 0) {
        r_error = "注册模块失败：检测到重复的 module_id \"" + desc.module_id + "\"";
        return false;
    }

    const size_t idx = modules_.size();
    index_by_id_.emplace(desc.module_id, idx);
    modules_.push_back({ std::move(desc), std::move(module) });
    resolved_ = false;
    bound_ = false;
    return true;
}

bool WorldServiceRegistry::resolve_and_validate(ResolvedDependencyGraph &r_graph, std::string &r_error) {
    r_graph = ResolvedDependencyGraph{};
    r_error.clear();
    resolved_ = false;
    bound_ = false;

    std::vector<std::string> sorted_ids;
    sorted_ids.reserve(modules_.size());
    std::unordered_set<std::string> seen_ids;
    for (const auto &entry : modules_) {
        const std::string &id = entry.descriptor.module_id;
        if (id.empty()) {
            r_error = "依赖图校验失败：存在空 module_id";
            last_graph_.valid = false;
            last_graph_.error = r_error;
            r_graph = last_graph_;
            return false;
        }
        if (!seen_ids.insert(id).second) {
            r_error = "依赖图校验失败：存在重复 module_id \"" + id + "\"";
            last_graph_.valid = false;
            last_graph_.error = r_error;
            r_graph = last_graph_;
            return false;
        }
        sorted_ids.push_back(id);
    }
    std::sort(sorted_ids.begin(), sorted_ids.end());

    // 记录全量有向需求对 (from -> to)，用于区分单向可选边与双向互借边。
    std::set<std::pair<std::string, std::string>> declared_pairs;
    for (const auto &entry : modules_) {
        for (const auto &dep : entry.descriptor.dependencies) {
            declared_pairs.emplace(entry.descriptor.module_id, dep.target_module_id);
        }
    }

    // 1. 校验硬依赖齐备性，构建硬依赖图与边清单。
    std::unordered_map<std::string, std::vector<std::string>> hard_deps_adj; // from -> required target
    std::unordered_map<std::string, std::set<std::string>> exec_adj; // provider -> dependent
    std::vector<std::pair<size_t, bool>> connected_optional_edges; // {edge_idx, declared_feedback}

    for (const std::string &from_id : sorted_ids) {
        const RegisteredEntry &entry = modules_[index_by_id_.at(from_id)];
        for (const ModuleDependency &dep : entry.descriptor.dependencies) {
            ResolvedDependencyEdge edge;
            edge.from_module_id = from_id;
            edge.to_module_id = dep.target_module_id;
            edge.contract_name = dep.contract_name;
            edge.purpose_zh = dep.purpose_zh;
            edge.required = dep.required;

            const bool target_present = index_by_id_.count(dep.target_module_id) > 0;
            if (dep.required) {
                if (!target_present) {
                    r_error = "模块 \"" + from_id + "\" 缺少必须硬依赖 \"" + dep.target_module_id +
                              "\"（契约 " + dep.contract_name + "）";
                    r_graph.edges.push_back(std::move(edge));
                    r_graph.valid = false;
                    r_graph.error = r_error;
                    last_graph_ = r_graph;
                    return false;
                }
                edge.connected = true;
                hard_deps_adj[from_id].push_back(dep.target_module_id);
                exec_adj[dep.target_module_id].insert(from_id);
                r_graph.edges.push_back(std::move(edge));
            } else {
                edge.connected = target_present;
                const size_t edge_idx = r_graph.edges.size();
                r_graph.edges.push_back(std::move(edge));
                if (target_present) {
                    connected_optional_edges.emplace_back(edge_idx, dep.is_feedback);
                }
            }
        }
    }

    // 确定性排序硬依赖邻接表
    for (auto &kv : hard_deps_adj) {
        std::sort(kv.second.begin(), kv.second.end());
    }

    // 2. 严格检测硬依赖环路
    std::unordered_map<std::string, uint8_t> color;
    for (const std::string &id : sorted_ids) {
        color[id] = 0;
    }
    std::vector<std::string> stack;
    std::string cycle_path;
    for (const std::string &id : sorted_ids) {
        if (color[id] == 0 && find_hard_cycle_dfs(id, hard_deps_adj, color, stack, cycle_path)) {
            r_error = "检测到硬依赖循环: " + cycle_path;
            r_graph.valid = false;
            r_graph.error = r_error;
            last_graph_ = r_graph;
            return false;
        }
    }

    // 3. 引入在场的可选数据借用边：先接纳非反馈正向边（单向优先，再双向按字典序），再接纳显式反馈边；成环边保留 connected=true 并标为反馈边。
    std::vector<size_t> forward_one_way;
    std::vector<size_t> forward_mutual;
    std::vector<size_t> feedback_declared;
    for (const auto &[idx, declared_feedback] : connected_optional_edges) {
        const auto &e = r_graph.edges[idx];
        if (declared_feedback) {
            feedback_declared.push_back(idx);
            continue;
        }
        const bool is_mutual = declared_pairs.count({ e.to_module_id, e.from_module_id }) > 0;
        if (is_mutual) {
            forward_mutual.push_back(idx);
        } else {
            forward_one_way.push_back(idx);
        }
    }

    auto edge_order_cmp = [&](size_t a, size_t b) {
        const auto &ea = r_graph.edges[a];
        const auto &eb = r_graph.edges[b];
        if (ea.to_module_id != eb.to_module_id) {
            return ea.to_module_id < eb.to_module_id;
        }
        return ea.from_module_id < eb.from_module_id;
    };
    std::sort(forward_one_way.begin(), forward_one_way.end(), edge_order_cmp);
    std::sort(forward_mutual.begin(), forward_mutual.end(), edge_order_cmp);
    std::sort(feedback_declared.begin(), feedback_declared.end(), edge_order_cmp);

    auto try_apply_optional_edges = [&](const std::vector<size_t> &indices) {
        for (size_t idx : indices) {
            auto &e = r_graph.edges[idx];
            if (e.from_module_id == e.to_module_id || can_reach(e.from_module_id, e.to_module_id, exec_adj)) {
                e.is_feedback_edge = true;
            } else {
                exec_adj[e.to_module_id].insert(e.from_module_id);
            }
        }
    };
    try_apply_optional_edges(forward_one_way);
    try_apply_optional_edges(forward_mutual);
    try_apply_optional_edges(feedback_declared);

    // 4. 在无环执行图上执行 Kahn 拓扑排序（最小堆按 module_id 字典序破平局，保证 100% 确定性）
    std::unordered_map<std::string, size_t> indegree;
    for (const std::string &id : sorted_ids) {
        indegree[id] = 0;
    }
    for (const auto &kv : exec_adj) {
        for (const std::string &dependent : kv.second) {
            indegree[dependent] += 1;
        }
    }

    std::priority_queue<std::string, std::vector<std::string>, std::greater<std::string>> ready;
    for (const std::string &id : sorted_ids) {
        if (indegree[id] == 0) {
            ready.push(id);
        }
    }

    while (!ready.empty()) {
        const std::string cur = ready.top();
        ready.pop();
        r_graph.execution_order.push_back(cur);
        r_graph.modules.push_back(modules_[index_by_id_.at(cur)].descriptor);
        const auto it = exec_adj.find(cur);
        if (it == exec_adj.end()) {
            continue;
        }
        for (const std::string &next : it->second) {
            size_t &deg = indegree[next];
            if (deg > 0) {
                --deg;
                if (deg == 0) {
                    ready.push(next);
                }
            }
        }
    }

    if (r_graph.execution_order.size() != modules_.size()) {
        r_error = "依赖图拓扑排序未覆盖全部已注册模块（存在未知环路）";
        r_graph.valid = false;
        r_graph.error = r_error;
        last_graph_ = r_graph;
        return false;
    }

    r_graph.valid = true;
    last_graph_ = r_graph;
    resolved_ = true;
    return true;
}

bool WorldServiceRegistry::bind_all(std::string &r_error) {
    r_error.clear();
    if (!resolved_) {
        ResolvedDependencyGraph graph;
        if (!resolve_and_validate(graph, r_error)) {
            return false;
        }
    }

    for (const std::string &mod_id : last_graph_.execution_order) {
        RegisteredEntry &entry = modules_[index_by_id_.at(mod_id)];
        KernelContext ctx;
        ctx.set_execution_order(last_graph_.execution_order);
        for (const ModuleDependency &dep : entry.descriptor.dependencies) {
            const auto target_it = index_by_id_.find(dep.target_module_id);
            if (target_it == index_by_id_.end()) {
                continue;
            }
            ctx.add_connected_module(dep.target_module_id);
            const void *view = modules_[target_it->second].module->export_view(dep.contract_name);
            if (view != nullptr) {
                ctx.publish_view(dep.target_module_id, dep.contract_name, view);
            }
        }
        entry.module->bind_context(ctx);
    }

    bound_ = true;
    return true;
}

bool WorldServiceRegistry::run_genesis_all(std::string &r_error) {
    r_error.clear();
    if (!bound_) {
        if (!bind_all(r_error)) {
            return false;
        }
    }
    for (const std::string &mod_id : last_graph_.execution_order) {
        std::string mod_err;
        if (!modules_[index_by_id_.at(mod_id)].module->genesis_step(mod_err)) {
            r_error = "模块 \"" + mod_id + "\" 创世阶段失败：" + (mod_err.empty() ? "未知错误" : mod_err);
            return false;
        }
    }
    return true;
}

void WorldServiceRegistry::step_runtime_all(double dt_s) {
    if (!bound_ || !std::isfinite(dt_s) || dt_s < 0.0) {
        return;
    }
    for (const std::string &mod_id : last_graph_.execution_order) {
        modules_[index_by_id_.at(mod_id)].module->runtime_step(dt_s);
    }
}

size_t WorldServiceRegistry::register_fold_providers(sim::FoldRegistry &fold_registry) {
    unregister_fold_providers();
    std::vector<std::string> order = last_graph_.execution_order;
    if (order.empty()) {
        order.reserve(modules_.size());
        for (const auto &entry : modules_) {
            order.push_back(entry.descriptor.module_id);
        }
        std::sort(order.begin(), order.end());
    }

    size_t count = 0;
    for (const std::string &mod_id : order) {
        const auto &entry = modules_[index_by_id_.at(mod_id)];
        const sim::IFoldProvider *provider = entry.module->fold_provider();
        if (provider == nullptr) {
            continue;
        }
        auto binding = std::make_unique<FoldBinding>();
        binding->proxy = std::make_shared<ModuleFoldProviderProxy>(entry.module, provider);
        binding->registration = fold_registry.register_provider(binding->proxy);
        fold_bindings_.push_back(std::move(binding));
        ++count;
    }
    return count;
}

void WorldServiceRegistry::unregister_fold_providers() {
    for (auto &binding : fold_bindings_) {
        if (binding) {
            binding->registration.reset();
        }
    }
    fold_bindings_.clear();
}

std::string WorldServiceRegistry::export_dependency_graph_json() const {
    std::string out;
    out.reserve(1024);
    out += "{\"valid\":";
    out += last_graph_.valid ? "true" : "false";
    out += ",\"error\":";
    append_json_escaped(out, last_graph_.error);

    out += ",\"execution_order\":[";
    for (size_t i = 0; i < last_graph_.execution_order.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        append_json_escaped(out, last_graph_.execution_order[i]);
    }
    out += "],\"modules\":[";

    const auto emit_module = [&](const ModuleDescriptor &desc) {
        out += "{\"module_id\":";
        append_json_escaped(out, desc.module_id);
        out += ",\"display_name_zh\":";
        append_json_escaped(out, desc.display_name_zh);
        out += ",\"version\":";
        append_json_escaped(out, desc.version);
        out.push_back('}');
    };

    if (!last_graph_.modules.empty()) {
        for (size_t i = 0; i < last_graph_.modules.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            emit_module(last_graph_.modules[i]);
        }
    } else {
        for (size_t i = 0; i < modules_.size(); ++i) {
            if (i > 0) {
                out.push_back(',');
            }
            emit_module(modules_[i].descriptor);
        }
    }

    out += "],\"edges\":[";
    for (size_t i = 0; i < last_graph_.edges.size(); ++i) {
        if (i > 0) {
            out.push_back(',');
        }
        const auto &e = last_graph_.edges[i];
        out += "{\"from\":";
        append_json_escaped(out, e.from_module_id);
        out += ",\"to\":";
        append_json_escaped(out, e.to_module_id);
        out += ",\"contract\":";
        append_json_escaped(out, e.contract_name);
        out += ",\"purpose_zh\":";
        append_json_escaped(out, e.purpose_zh);
        out += ",\"required\":";
        out += e.required ? "true" : "false";
        out += ",\"connected\":";
        out += e.connected ? "true" : "false";
        out += ",\"is_feedback\":";
        out += e.is_feedback_edge ? "true" : "false";
        out.push_back('}');
    }
    out += "]}";
    return out;
}

std::string WorldServiceRegistry::export_dependency_graph_mermaid() const {
    std::string out;
    out.reserve(1024);
    out += "flowchart TD\n";
    out += "    world_kernel[\"总服务 WorldServiceRegistry\"]\n";

    std::unordered_set<std::string> emitted_nodes;
    const auto emit_node = [&](const ModuleDescriptor &desc) {
        if (!emitted_nodes.insert(desc.module_id).second) {
            return;
        }
        const std::string nid = mermaid_node_id(desc.module_id);
        out += "    " + nid + "[\"" + mermaid_label_text(desc.display_name_zh) + "\\n(" +
               mermaid_label_text(desc.module_id) + ")\"]\n";
        out += "    world_kernel --> " + nid + "\n";
    };

    if (!last_graph_.modules.empty()) {
        for (const auto &desc : last_graph_.modules) {
            emit_node(desc);
        }
    } else {
        for (const auto &entry : modules_) {
            emit_node(entry.descriptor);
        }
    }

    for (const auto &e : last_graph_.edges) {
        if (!emitted_nodes.count(e.to_module_id)) {
            emitted_nodes.insert(e.to_module_id);
            const std::string nid = mermaid_node_id(e.to_module_id);
            out += "    " + nid + "[\"" + mermaid_label_text(e.to_module_id) + "\\n(未挂载)\"]\n";
        }
        const std::string from_nid = mermaid_node_id(e.from_module_id);
        const std::string to_nid = mermaid_node_id(e.to_module_id);
        const std::string status = e.connected ? (e.is_feedback_edge ? "已接通·反馈" : "已接通") : "未挂载·已降级";
        const std::string label = mermaid_label_text(e.contract_name + " [" + status + "]");
        if (e.required) {
            out += "    " + from_nid + " ==>|\"" + label + "\"| " + to_nid + "\n";
        } else {
            out += "    " + from_nid + " -.->|\"" + label + "\"| " + to_nid + "\n";
        }
    }
    return out;
}

} // namespace zhouzhu::kernel
