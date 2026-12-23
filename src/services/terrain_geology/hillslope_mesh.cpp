#include "services/terrain_geology/hillslope_mesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <queue>
#include <stdexcept>

namespace zhouzhu::services::terrain {

void HillslopeSolidLedger::remove_alluvium(int k, double thickness, double solid_area) {
    if (k < 0 || static_cast<size_t>(k) >= direct_alluvium_m.size() || !(thickness > 0.0) || !(solid_area > 0.0)) {
        return;
    }
    const double taken = std::min(direct_alluvium_m[static_cast<size_t>(k)], thickness);
    direct_alluvium_m[static_cast<size_t>(k)] -= taken;
    labeled_solid_removed_m3 += taken * solid_area;
}

HillslopeRoute hillslope_routes(const HillslopeMesh &m, const std::vector<double> &z) {
    const size_t n = m.nodes.size();
    if (z.size() != n) throw std::invalid_argument("hillslope route: size mismatch");
    HillslopeRoute r;
    r.receiver.assign(n, -1);
    r.filled = z;
    r.length.assign(n, 1.0);
    r.water.assign(n, 0.0);
    std::vector<uint8_t> closed(n, 0);
    using Item = std::pair<double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> q;
    for (size_t k = 0; k < n; ++k) {
        if (m.nodes[k].boundary) {
            closed[k] = 1;
            q.push({ z[k], static_cast<int>(k) });
        }
    }
    while (!q.empty()) {
        const auto [height, k] = q.top();
        q.pop();
        r.order.push_back(k);
        for (int p = m.offsets[k]; p < m.offsets[k + 1]; ++p) {
            const int j = m.adjacent[p];
            if (closed[j]) continue;
            closed[j] = 1;
            const double length = m.edges[m.edge_index[p]].length;
            r.filled[j] = std::max(z[j], height + 1e-9 * length);
            r.receiver[j] = k;
            r.length[j] = length;
            q.push({ r.filled[j], j });
        }
    }
    if (r.order.size() != n) throw std::runtime_error("hillslope route: mesh component without open boundary");
    for (int k : r.order) {
        if (m.nodes[k].boundary) continue;
        double slope = -1.0;
        for (int p = m.offsets[k]; p < m.offsets[k + 1]; ++p) {
            const int j = m.adjacent[p];
            const double length = m.edges[m.edge_index[p]].length;
            const double s = (r.filled[k] - r.filled[j]) / length;
            if (s > slope && r.filled[j] < r.filled[k]) {
                slope = s;
                r.receiver[k] = j;
                r.length[k] = length;
            }
        }
    }
    std::sort(r.order.begin(), r.order.end(), [&](int a, int b) {
        return r.filled[a] != r.filled[b] ? r.filled[a] < r.filled[b] : a < b;
    });
    for (size_t k = 0; k < n; ++k) r.water[k] = m.nodes[k].runoff_mm * m.nodes[k].area / 1000.0;
    for (auto it = r.order.rbegin(); it != r.order.rend(); ++it) {
        if (r.receiver[*it] >= 0) r.water[r.receiver[*it]] += r.water[*it];
    }
    return r;
}

std::vector<double> hillslope_escape_levels(const HillslopeMesh &m, const std::vector<double> &ground, int stop_at) {
    const size_t n = m.nodes.size();
    std::vector<double> level(n, std::numeric_limits<double>::infinity());
    std::vector<uint8_t> closed(n, 0);
    if (ground.size() != n) throw std::invalid_argument("hillslope depression: wrong ground size");
    using Item = std::pair<double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> queue;
    for (size_t k = 0; k < n; ++k) {
        if (!std::isfinite(ground[k])) throw std::invalid_argument("hillslope depression: nonfinite bed");
        if (m.nodes[k].boundary) {
            level[k] = ground[k];
            queue.push({ level[k], static_cast<int>(k) });
        }
    }
    while (!queue.empty()) {
        const auto [height, k] = queue.top();
        queue.pop();
        if (closed[k]) continue;
        closed[k] = 1;
        if (k == stop_at) break;
        for (int p = m.offsets[k]; p < m.offsets[k + 1]; ++p) {
            const int j = m.adjacent[p];
            if (closed[j]) continue;
            const double next = std::max(height, ground[j]);
            if (next < level[j]) {
                level[j] = next;
                queue.push({ next, j });
            }
        }
    }
    return level;
}

} // namespace zhouzhu::services::terrain
