#pragma once

#include <cstdint>

namespace zhouzhu::kernel {

// 建筑聚落服务向地形等上游模块反向提供的只读改地反馈契约（CONTRACT_SETTLEMENT_OVERLAY，is_feedback = true）。
// 仅暴露纯数值高程叠层查询，避免 terrain_geology 反向依赖 src/human/ 头文件。
class ISettlementOverlayProvider {
public:
    virtual ~ISettlementOverlayProvider() = default;

    // 给定纯自然高程 raw_y_m，若 (x_m, z_m) 存在人类台基挖填则写出修正后高程并返回 true；否则返回 false。
    virtual bool shape_grading_elevation(double x_m, double z_m, double raw_y_m, double &r_eff_y_m) const = 0;
    virtual uint64_t overlay_revision() const noexcept = 0;
};

} // namespace zhouzhu::kernel
