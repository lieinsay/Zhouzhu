#pragma once

#include <utility>
#include <vector>

namespace zhouzhu::liquid_water::container {

// 行主序动态稠密方阵（支持任意大小连通流域）
struct DenseMatrix {
    int n = 0;
    std::vector<double> d;

    DenseMatrix() = default;
    explicit DenseMatrix(int dim) : n(dim), d(static_cast<size_t>(dim) * static_cast<size_t>(dim), 0.0) {}

    void reset(int dim) {
        n = dim;
        const size_t total = static_cast<size_t>(dim) * static_cast<size_t>(dim);
        if (d.size() == total) {
            std::fill(d.begin(), d.end(), 0.0);
        } else {
            d.assign(total, 0.0);
        }
    }

    double &operator()(int r, int c) { return d[static_cast<size_t>(r) * n + c]; }
    double operator()(int r, int c) const { return d[static_cast<size_t>(r) * n + c]; }
};

// 稀疏 CSR 矩阵，用于 O(nnz) 矩阵向量乘与 Taylor 子步
struct SparseMatrix {
    int n = 0;
    std::vector<int> row_ptr;
    std::vector<int> col_idx;
    std::vector<double> val;

    void from_dense(const DenseMatrix &m);
    void mul_vec(const double *x, double *y) const;
    double infinity_norm() const;
};

// 仅保留 F(h) = int_0^h exp(A*s) ds 的二进尺度缓存（E 仅在倍增阶段临时使用）
struct DyadicExp {
    int n = 0;
    double base_dt = 0.0;
    int max_level = 0;
    std::vector<DenseMatrix> F; // level L 对应 h = base_dt * 2^L
};

DenseMatrix mat_mul(const DenseMatrix &a, const DenseMatrix &b);
void mat_mul_into(const DenseMatrix &a, const DenseMatrix &b, DenseMatrix &out);
void mat_vec(const DenseMatrix &a, const double *x, double *y);
void mat_vec_abs(const DenseMatrix &a, const double *x, double *y);

// 判定前 active_m x active_m 子矩阵是否为 Metzler 矩阵（非对角元 >= -tol）
bool is_metzler_submatrix(const DenseMatrix &a, int active_m, double tol = 1e-15);

// 缩放平方 + Taylor 计算精确 E(h) = exp(A*h) 与 F(h) = int_0^h exp(A*s) ds
std::pair<DenseMatrix, DenseMatrix> exact_exp_EF(const DenseMatrix &a, double h);

// 构建覆盖 [base_dt, target_max_dt] 的二进积分指数缓存
DyadicExp build_dyadic_exp(const DenseMatrix &a, double target_max_dt, int max_levels);

} // namespace zhouzhu::liquid_water::container
