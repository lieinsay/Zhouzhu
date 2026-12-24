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
    for (int i = 0; i < n; ++i) {
        const size_t i_off = static_cast<size_t>(i) * n;
        for (int k = 0; k < n; ++k) {
            const double aik = a.d[i_off + k];
            if (aik == 0.0) continue;
            const size_t k_off = static_cast<size_t>(k) * n;
            for (int j = 0; j < n; ++j) {
                out.d[i_off + j] += aik * b.d[k_off + j];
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
    for (int i = 0; i < n; ++i) {
        double s = 0.0;
        const double *row = a.d.data() + static_cast<size_t>(i) * n;
        for (int j = 0; j < n; ++j) s += row[j] * x[j];
        y[i] = s;
    }
}

void mat_vec_abs(const DenseMatrix &a, const double *x, double *y) {
    const int n = a.n;
    for (int i = 0; i < n; ++i) {
        double s = 0.0;
        const double *row = a.d.data() + static_cast<size_t>(i) * n;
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

std::pair<DenseMatrix, DenseMatrix> exact_exp_EF(const DenseMatrix &a, double h) {
    const int n = a.n;
    const size_t total = static_cast<size_t>(n) * static_cast<size_t>(n);
    const double norm_a = dense_infinity_norm(a);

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

    DenseMatrix ah(n);
    DenseMatrix tmp(n);
    for (size_t i = 0; i < total; ++i) ah.d[i] = a.d[i] * h0;

    for (int k = 1; k <= 12; ++k) {
        mat_mul_into(term, ah, tmp);
        std::swap(term, tmp);
        const double inv_k = 1.0 / static_cast<double>(k);
        const double inv_k1 = 1.0 / static_cast<double>(k + 1);
        double max_t = 0.0;
        for (size_t i = 0; i < total; ++i) {
            term.d[i] *= inv_k;
            e0.d[i] += term.d[i];
            f0.d[i] += term.d[i] * h0 * inv_k1;
            const double av = std::abs(term.d[i]);
            if (av > max_t) max_t = av;
        }
        if (max_t < 1e-18) break;
    }

    for (int s = 0; s < halvings; ++s) {
        mat_mul_into(e0, f0, tmp);
        for (size_t i = 0; i < total; ++i) f0.d[i] += tmp.d[i];
        mat_mul_into(e0, e0, tmp);
        std::swap(e0, tmp);
    }
    return {std::move(e0), std::move(f0)};
}

DyadicExp build_dyadic_exp(const DenseMatrix &a, double target_max_dt, int max_levels) {
    const double h0 = target_max_dt / static_cast<double>(1 << max_levels);
    auto [e_cur, f_cur] = exact_exp_EF(a, h0);
    const size_t total = static_cast<size_t>(a.n) * static_cast<size_t>(a.n);
    DenseMatrix tmp(a.n);

    DyadicExp res;
    res.n = a.n;
    res.base_dt = h0;
    res.max_level = max_levels;
    res.F.resize(static_cast<size_t>(max_levels) + 1);
    res.F[0] = f_cur;

    for (int level = 1; level <= max_levels; ++level) {
        mat_mul_into(e_cur, f_cur, tmp);
        for (size_t i = 0; i < total; ++i) f_cur.d[i] += tmp.d[i];
        res.F[static_cast<size_t>(level)] = f_cur;
        if (level < max_levels) {
            mat_mul_into(e_cur, e_cur, tmp);
            std::swap(e_cur, tmp);
        }
    }
    return res;
}

} // namespace zhouzhu::liquid_water::container
