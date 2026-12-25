#include "liquid_water/container/linear_algebra.h"

#include <algorithm>
#include <cmath>

namespace zhouzhu::liquid_water::container {

void SparseMatrix::from_dense(const DenseMatrix &m) {
    n = m.n;
    row_ptr.resize(static_cast<size_t>(n) + 1);
    col_idx.clear();
    val.clear();
    for (int i = 0; i < n; ++i) {
        row_ptr[static_cast<size_t>(i)] = static_cast<int>(val.size());
        const double *row = m.d.data() + static_cast<size_t>(i) * n;
        for (int j = 0; j < n; ++j) {
            if (row[j] != 0.0) {
                col_idx.push_back(j);
                val.push_back(row[j]);
            }
        }
    }
    row_ptr[static_cast<size_t>(n)] = static_cast<int>(val.size());
}

void SparseMatrix::mul_vec(const double *x, double *y) const {
    for (int i = 0; i < n; ++i) {
        double s = 0.0;
        const int end = row_ptr[static_cast<size_t>(i + 1)];
        for (int p = row_ptr[static_cast<size_t>(i)]; p < end; ++p) {
            s += val[static_cast<size_t>(p)] * x[col_idx[static_cast<size_t>(p)]];
        }
        y[i] = s;
    }
}

void SparseMatrix::mul_dense_scaled(double scale, const DenseMatrix &b, DenseMatrix &out) const {
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(n);
    if (out.n != n || out.d.size() != total) {
        out.reset(n);
    } else {
        std::fill(out.d.begin(), out.d.end(), 0.0);
    }
    const double * __restrict pb = b.d.data();
    double * __restrict po = out.d.data();
    for (int i = 0; i < n; ++i) {
        double * __restrict out_row = po + static_cast<size_t>(i) * n;
        const int end = row_ptr[static_cast<size_t>(i + 1)];
        for (int p = row_ptr[static_cast<size_t>(i)]; p < end; ++p) {
            const double aik = val[static_cast<size_t>(p)] * scale;
            const double * __restrict b_row = pb + static_cast<size_t>(col_idx[static_cast<size_t>(p)]) * n;
            for (int j = 0; j < n; ++j) {
                out_row[j] += aik * b_row[j];
            }
        }
    }
}

void SparseMatrix::mul_block_scaled(int active_m, double scale, const double *b, double *out) const {
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(active_m);
    std::fill(out, out + total, 0.0);
    for (int i = 0; i < n; ++i) {
        double * __restrict out_row = out + static_cast<size_t>(i) * active_m;
        const int end = row_ptr[static_cast<size_t>(i + 1)];
        for (int p = row_ptr[static_cast<size_t>(i)]; p < end; ++p) {
            const int k = col_idx[static_cast<size_t>(p)];
            if (k >= active_m) continue;
            const double aik = val[static_cast<size_t>(p)] * scale;
            const double * __restrict b_row = b + static_cast<size_t>(k) * active_m;
            for (int j = 0; j < active_m; ++j) {
                out_row[j] += aik * b_row[j];
            }
        }
    }
}

void BlockF::finalize_csr() {
    nz_row_ptr.resize(static_cast<size_t>(n) + 1);
    nz_col_idx.clear();
    nz_val.clear();
    for (int i = 0; i < n; ++i) {
        nz_row_ptr[static_cast<size_t>(i)] = static_cast<int>(nz_val.size());
        const double *row = d.data() + static_cast<size_t>(i) * m;
        for (int j = 0; j < m; ++j) {
            const double v = row[j];
            if (v != 0.0) {
                nz_col_idx.push_back(j);
                nz_val.push_back(v);
            }
        }
    }
    nz_row_ptr[static_cast<size_t>(n)] = static_cast<int>(nz_val.size());
}

void BlockF::mul_vec(const double *x, double *y) const {
    for (int i = 0; i < n; ++i) {
        double s = 0.0;
        const int end = nz_row_ptr[static_cast<size_t>(i + 1)];
        for (int p = nz_row_ptr[static_cast<size_t>(i)]; p < end; ++p) {
            s += nz_val[static_cast<size_t>(p)] * x[nz_col_idx[static_cast<size_t>(p)]];
        }
        if (i >= m) s += h * x[i];
        y[i] = s;
    }
}

double SparseMatrix::infinity_norm() const {
    double best = 0.0;
    for (int i = 0; i < n; ++i) {
        double rs = 0.0;
        const int end = row_ptr[static_cast<size_t>(i + 1)];
        for (int p = row_ptr[static_cast<size_t>(i)]; p < end; ++p) {
            rs += std::abs(val[static_cast<size_t>(p)]);
        }
        if (rs > best) best = rs;
    }
    return best;
}

void mat_mul_into(const DenseMatrix &a, const DenseMatrix &b, DenseMatrix &out) {
    const int n = a.n;
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(n);
    if (out.n != n || out.d.size() != total) {
        out.reset(n);
    } else {
        std::fill(out.d.begin(), out.d.end(), 0.0);
    }
    if (n <= 0) return;

    const double * __restrict pa = a.d.data();
    const double * __restrict pb = b.d.data();
    double * __restrict po = out.d.data();

    // 预扫描右矩阵每行非零列区间 [col_lo, col_hi]，树状流域水网可跳过 ~80% 全零尾段且保持 IEEE-754 严格一致
    int stack_lo[128];
    int stack_hi[128];
    std::vector<int> heap_bounds;
    int *col_lo = stack_lo;
    int *col_hi = stack_hi;
    if (n > 128) {
        heap_bounds.resize(static_cast<size_t>(n) * 2);
        col_lo = heap_bounds.data();
        col_hi = heap_bounds.data() + n;
    }
    for (int k = 0; k < n; ++k) {
        const double *row = pb + static_cast<size_t>(k) * n;
        int lo = 0;
        while (lo < n && row[lo] == 0.0) ++lo;
        if (lo == n) {
            col_lo[k] = 1;
            col_hi[k] = 0;
        } else {
            int hi = n - 1;
            while (hi > lo && row[hi] == 0.0) --hi;
            col_lo[k] = lo;
            col_hi[k] = hi;
        }
    }

    for (int i = 0; i < n; ++i) {
        const size_t i_off = static_cast<size_t>(i) * n;
        double * __restrict out_row = po + i_off;
        for (int k = 0; k < n; ++k) {
            const double aik = pa[i_off + k];
            if (aik == 0.0) continue;
            const int lo = col_lo[k];
            const int hi = col_hi[k];
            if (lo > hi) continue;
            const double * __restrict b_row = pb + static_cast<size_t>(k) * n;
            for (int j = lo; j <= hi; ++j) {
                out_row[j] += aik * b_row[j];
            }
        }
    }
}

DenseMatrix mat_mul(const DenseMatrix &a, const DenseMatrix &b) {
    DenseMatrix c(a.n);
    mat_mul_into(a, b, c);
    return c;
}

void mat_vec(const DenseMatrix &a, const double *x, double *y) {
    const int n = a.n;
    const double * __restrict pa = a.d.data();
    for (int i = 0; i < n; ++i) {
        double s = 0.0;
        const double * __restrict row = pa + static_cast<size_t>(i) * n;
        for (int j = 0; j < n; ++j) s += row[j] * x[j];
        y[i] = s;
    }
}

void mat_vec_abs(const DenseMatrix &a, const double *x, double *y) {
    const int n = a.n;
    const double * __restrict pa = a.d.data();
    for (int i = 0; i < n; ++i) {
        double s = 0.0;
        const double * __restrict row = pa + static_cast<size_t>(i) * n;
        for (int j = 0; j < n; ++j) s += std::abs(row[j]) * std::abs(x[j]);
        y[i] = s;
    }
}

bool is_metzler_submatrix(const DenseMatrix &a, int active_m, double tol) {
    for (int i = 0; i < active_m; ++i) {
        for (int j = 0; j < active_m; ++j) {
            if (i != j && a(i, j) < -tol) return false;
        }
    }
    return true;
}

namespace {

double dense_infinity_norm(const DenseMatrix &a) {
    double best = 0.0;
    const int n = a.n;
    for (int i = 0; i < n; ++i) {
        double rs = 0.0;
        const double *row = a.d.data() + static_cast<size_t>(i) * n;
        for (int j = 0; j < n; ++j) rs += std::abs(row[j]);
        if (rs > best) best = rs;
    }
    return best;
}

} // namespace

std::pair<DenseMatrix, DenseMatrix> exact_exp_EF_sparse(const DenseMatrix &a, const SparseMatrix &as, double h) {
    const int n = a.n;
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(n);
    const double norm_a = as.infinity_norm();

    int halvings = 0;
    double h0 = h;
    while (norm_a * h0 > 0.05 && halvings < 40) {
        h0 *= 0.5;
        ++halvings;
    }

    DenseMatrix e0(n);
    DenseMatrix f0(n);
    DenseMatrix term(n);
    for (int i = 0; i < n; ++i) {
        e0(i, i) = 1.0;
        f0(i, i) = h0;
        term(i, i) = 1.0;
    }

    DenseMatrix tmp(n);
    for (int k = 1; k <= 12; ++k) {
        as.mul_dense_scaled(h0, term, tmp);
        std::swap(term, tmp);
        const double inv_k = 1.0 / static_cast<double>(k);
        const double inv_k1 = 1.0 / static_cast<double>(k + 1);
        double max_t = 0.0;
        double * __restrict pt = term.d.data();
        double * __restrict pe = e0.d.data();
        double * __restrict pf = f0.d.data();
        for (size_t i = 0; i < total; ++i) {
            pt[i] *= inv_k;
            pe[i] += pt[i];
            pf[i] += pt[i] * h0 * inv_k1;
            const double av = std::abs(pt[i]);
            if (av > max_t) max_t = av;
        }
        if (max_t < 1e-18) break;
    }

    for (int s = 0; s < halvings; ++s) {
        mat_mul_into(e0, f0, tmp);
        double * __restrict pf = f0.d.data();
        const double * __restrict ptmp = tmp.d.data();
        for (size_t i = 0; i < total; ++i) pf[i] += ptmp[i];
        mat_mul_into(e0, e0, tmp);
        std::swap(e0, tmp);
    }
    return {std::move(e0), std::move(f0)};
}

std::pair<DenseMatrix, DenseMatrix> exact_exp_EF(const DenseMatrix &a, double h) {
    SparseMatrix as;
    as.from_dense(a);
    return exact_exp_EF_sparse(a, as, h);
}

void mat_mul_block_into(int n, int m, const double * __restrict pa, const double * __restrict pb, double * __restrict po) {
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(m);
    std::fill(po, po + total, 0.0);
    if (n <= 0 || m <= 0) return;

    // 预扫描右矩阵 B 顶部 m 行的非零列区间 [col_lo, col_hi]
    // 同时对左矩阵 A 按行仅遍历非零元 (k, aik)，在 SCC 块下三角稀疏拓扑下跳过 ~85-92% 全零乘法
    int stack_lo[128];
    int stack_hi[128];
    std::vector<int> heap_bounds;
    int *col_lo = stack_lo;
    int *col_hi = stack_hi;
    if (m > 128) {
        heap_bounds.resize(static_cast<size_t>(m) * 2);
        col_lo = heap_bounds.data();
        col_hi = heap_bounds.data() + m;
    }
    for (int k = 0; k < m; ++k) {
        const double *row = pb + static_cast<size_t>(k) * m;
        int lo = 0;
        while (lo < m && row[lo] == 0.0) ++lo;
        if (lo == m) {
            col_lo[k] = 1;
            col_hi[k] = 0;
        } else {
            int hi = m - 1;
            while (hi > lo && row[hi] == 0.0) --hi;
            col_lo[k] = lo;
            col_hi[k] = hi;
        }
    }

    // 对较大稀疏块（m >= 24）预先压平左矩阵非零元，避免内层反复跳过零元素与分支误预测
    // 优先使用栈数组消除热循环内每行堆分配开销
    if (m >= 24) {
        int stack_nz_k[128];
        double stack_nz_v[128];
        std::vector<int> heap_nz_k;
        std::vector<double> heap_nz_v;
        int *nz_k = stack_nz_k;
        double *nz_v = stack_nz_v;
        if (m > 128) {
            heap_nz_k.resize(static_cast<size_t>(m));
            heap_nz_v.resize(static_cast<size_t>(m));
            nz_k = heap_nz_k.data();
            nz_v = heap_nz_v.data();
        }
        for (int i = 0; i < n; ++i) {
            const size_t i_off = static_cast<size_t>(i) * m;
            const double * __restrict a_row = pa + i_off;
            int cnt = 0;
            for (int k = 0; k < m; ++k) {
                const double aik = a_row[k];
                if (aik != 0.0 && col_lo[k] <= col_hi[k]) {
                    nz_k[cnt] = k;
                    nz_v[cnt] = aik;
                    ++cnt;
                }
            }
            if (cnt == 0) continue;
            double * __restrict out_row = po + i_off;
            for (int idx = 0; idx < cnt; ++idx) {
                const int k = nz_k[idx];
                const double aik = nz_v[idx];
                const int lo = col_lo[k];
                const int hi = col_hi[k];
                const double * __restrict b_row = pb + static_cast<size_t>(k) * m;
                for (int j = lo; j <= hi; ++j) {
                    out_row[j] += aik * b_row[j];
                }
            }
        }
        return;
    }

    for (int i = 0; i < n; ++i) {
        const size_t i_off = static_cast<size_t>(i) * m;
        double * __restrict out_row = po + i_off;
        for (int k = 0; k < m; ++k) {
            const double aik = pa[i_off + k];
            if (aik == 0.0) continue;
            const int lo = col_lo[k];
            const int hi = col_hi[k];
            if (lo > hi) continue;
            const double * __restrict b_row = pb + static_cast<size_t>(k) * m;
            for (int j = lo; j <= hi; ++j) {
                out_row[j] += aik * b_row[j];
            }
        }
    }
}

std::pair<std::vector<double>, BlockF> exact_exp_EF_block(const SparseMatrix &as, int n, int active_m, double h) {
    const int m = active_m;
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(m);
    const double norm_a = as.infinity_norm();

    int halvings = 0;
    double h0 = h;
    while (norm_a * h0 > 0.05 && halvings < 40) {
        h0 *= 0.5;
        ++halvings;
    }

    std::vector<double> e0(total, 0.0);
    std::vector<double> f0(total, 0.0);
    std::vector<double> term(total, 0.0);
    for (int i = 0; i < m; ++i) {
        const size_t diag = static_cast<size_t>(i) * m + i;
        e0[diag] = 1.0;
        f0[diag] = h0;
        term[diag] = 1.0;
    }

    std::vector<double> tmp(total, 0.0);
    for (int k = 1; k <= 12; ++k) {
        as.mul_block_scaled(m, h0, term.data(), tmp.data());
        term.swap(tmp);
        const double inv_k = 1.0 / static_cast<double>(k);
        const double inv_k1 = 1.0 / static_cast<double>(k + 1);
        double max_t = 0.0;
        double * __restrict pt = term.data();
        double * __restrict pe = e0.data();
        double * __restrict pf = f0.data();
        for (size_t i = 0; i < total; ++i) {
            pt[i] *= inv_k;
            pe[i] += pt[i];
            pf[i] += pt[i] * h0 * inv_k1;
            const double av = std::abs(pt[i]);
            if (av > max_t) max_t = av;
        }
        if (max_t < 1e-18) break;
    }

    const size_t mm = static_cast<size_t>(m) * static_cast<size_t>(m);
    for (int s = 0; s < halvings; ++s) {
        mat_mul_block_into(n, m, e0.data(), f0.data(), tmp.data());
        for (size_t i = 0; i < mm; ++i) f0[i] += tmp[i];
        for (size_t i = mm; i < total; ++i) f0[i] = 2.0 * f0[i] + tmp[i];
        mat_mul_block_into(n, m, e0.data(), e0.data(), tmp.data());
        for (size_t i = mm; i < total; ++i) tmp[i] += e0[i];
        e0.swap(tmp);
    }

    BlockF bf;
    bf.n = n;
    bf.m = m;
    bf.h = h;
    bf.d = std::move(f0);
    bf.finalize_csr();
    return {std::move(e0), std::move(bf)};
}

DyadicExp init_dyadic_exp(const SparseMatrix &as, int n, int active_m, double target_max_dt, int max_levels) {
    // F5: 自适应锚点层数——对平缓自然流域无需盲目铺满 18 层（0.0824s），按 ||A||_inf * h0 <= 0.025 动态定层，
    // 兼顾刚性微水容器（自动保持 18 层）与大型平缓水网（显著削减低层平方与二分爬行）
    const double norm_a = as.infinity_norm();
    int local_levels = std::min(6, max_levels);
    while (local_levels < max_levels &&
            norm_a * (target_max_dt / static_cast<double>(1 << local_levels)) > 0.025) {
        ++local_levels;
    }
    const double h0 = target_max_dt / static_cast<double>(1 << local_levels);
    auto [e_cur, f_cur] = exact_exp_EF_block(as, n, active_m, h0);

    DyadicExp res;
    res.n = n;
    res.m = active_m;
    res.base_dt = h0;
    res.max_level = local_levels;
    res.built_level = 0;
    res.e_top = std::move(e_cur);
    res.tmp.resize(static_cast<size_t>(n) * static_cast<size_t>(active_m));
    res.F.resize(static_cast<size_t>(local_levels) + 1);
    res.F[0] = std::move(f_cur);
    return res;
}

void extend_dyadic_exp(DyadicExp &de, int target_level) {
    const int cap = std::min(target_level, de.max_level);
    if (de.built_level >= cap) return;
    const int n = de.n;
    const int m = de.m;
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(m);
    const size_t mm = static_cast<size_t>(m) * static_cast<size_t>(m);
    if (de.tmp.size() != total) de.tmp.resize(total);
    while (de.built_level < cap) {
        const int next_lv = de.built_level + 1;
        const BlockF &prev = de.F[static_cast<size_t>(de.built_level)];
        BlockF next;
        next.n = n;
        next.m = m;
        next.h = prev.h * 2.0;
        next.d = prev.d;
        mat_mul_block_into(n, m, de.e_top.data(), prev.d.data(), de.tmp.data());
        for (size_t i = 0; i < mm; ++i) next.d[i] += de.tmp[i];
        for (size_t i = mm; i < total; ++i) next.d[i] = 2.0 * next.d[i] + de.tmp[i];
        next.finalize_csr();
        de.F[static_cast<size_t>(next_lv)] = std::move(next);
        // 上一层稠密矩阵 prev.d 仅用于倍增生成 next，完成后立即释放以减少缓存占用，后续读取全走 CSR
        {
            std::vector<double>().swap(de.F[static_cast<size_t>(de.built_level)].d);
        }
        if (next_lv < de.max_level) {
            mat_mul_block_into(n, m, de.e_top.data(), de.e_top.data(), de.tmp.data());
            for (size_t i = mm; i < total; ++i) de.tmp[i] += de.e_top[i];
            de.e_top.swap(de.tmp);
        } else {
            de.e_top.clear();
            de.e_top.shrink_to_fit();
            de.tmp.clear();
            de.tmp.shrink_to_fit();
        }
        de.built_level = next_lv;
    }
}

DyadicExp build_dyadic_exp(const DenseMatrix &a, double target_max_dt, int max_levels) {
    SparseMatrix as;
    as.from_dense(a);
    DyadicExp res = init_dyadic_exp(as, a.n, a.n, target_max_dt, max_levels);
    extend_dyadic_exp(res, max_levels);
    return res;
}

} // namespace zhouzhu::liquid_water::container
