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

// 稀疏 CSR 矩阵，用于 O(nnz) 矩阵向量乘与稀疏左乘 Taylor 展开
struct SparseMatrix {
    int n = 0;
    std::vector<int> row_ptr;
    std::vector<int> col_idx;
    std::vector<double> val;

    void from_dense(const DenseMatrix &m);
    void mul_vec(const double *x, double *y) const;
    void mul_dense_scaled(double scale, const DenseMatrix &b, DenseMatrix &out) const;
    double infinity_norm() const;
};

// 保留 F(h) = int_0^h exp(A*s) ds 的二进尺度缓存（支持按需惰性倍增到实际安全步长层级）
struct DyadicExp {
    int n = 0;
    double base_dt = 0.0;
    int max_level = 0;
    int built_level = 0;
    DenseMatrix e_top;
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
std::pair<DenseMatrix, DenseMatrix> exact_exp_EF_sparse(const DenseMatrix &a, const SparseMatrix &as, double h);

// 构建或按需惰性扩展覆盖 [base_dt, target_max_dt] 的二进积分指数缓存
DyadicExp init_dyadic_exp(const DenseMatrix &a, const SparseMatrix &as, double target_max_dt, int max_levels);
void extend_dyadic_exp(DyadicExp &de, int target_level);
DyadicExp build_dyadic_exp(const DenseMatrix &a, double target_max_dt, int max_levels);

} // namespace zhouzhu::liquid_water::container
