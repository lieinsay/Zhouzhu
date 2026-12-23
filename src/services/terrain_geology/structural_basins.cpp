#include "services/terrain_geology/structural_basins.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>

namespace zhouzhu::services::terrain {
namespace {

// 纯 C++17 定长列主元 Householder QR 求解器（替代 Eigen/QR，避免引入 6 MB 第三方头文件，保持 ~1e-14 精度）
template <int R, int C>
struct SmallMat {
    double d[R][C]{};
    static SmallMat Zero() { return SmallMat{}; }
    double &operator()(int r, int c) { return d[r][c]; }
    double operator()(int r, int c) const { return d[r][c]; }
    SmallMat operator+(const SmallMat &o) const {
        SmallMat out;
        for (int r = 0; r < R; ++r)
            for (int c = 0; c < C; ++c) out.d[r][c] = d[r][c] + o.d[r][c];
        return out;
    }
    SmallMat &operator+=(const SmallMat &o) {
        for (int r = 0; r < R; ++r)
            for (int c = 0; c < C; ++c) d[r][c] += o.d[r][c];
        return *this;
    }
};

template <int N>
struct ColPivQR {
    double a[N][N]{};
    int perm[N]{};
    int rank_val = 0;

    explicit ColPivQR(const SmallMat<N, N> &src) {
        for (int i = 0; i < N; ++i) {
            perm[i] = i;
            for (int j = 0; j < N; ++j) a[i][j] = src.d[i][j];
        }
        double col_norm_sq[N]{};
        for (int j = 0; j < N; ++j) {
            double s = 0.0;
            for (int i = 0; i < N; ++i) s += a[i][j] * a[i][j];
            col_norm_sq[j] = s;
        }
        double max_diag = 0.0;
        double diag_vals[N]{};
        for (int k = 0; k < N; ++k) {
            int piv = k;
            double best = col_norm_sq[k];
            for (int j = k + 1; j < N; ++j) {
                if (col_norm_sq[j] > best) {
                    best = col_norm_sq[j];
                    piv = j;
                }
            }
            if (piv != k) {
                std::swap(perm[k], perm[piv]);
                std::swap(col_norm_sq[k], col_norm_sq[piv]);
                for (int i = 0; i < N; ++i) std::swap(a[i][k], a[i][piv]);
            }
            double xnorm2 = 0.0;
            for (int i = k; i < N; ++i) xnorm2 += a[i][k] * a[i][k];
            const double xnorm = std::sqrt(xnorm2);
            if (xnorm <= 0.0) {
                diag_vals[k] = 0.0;
                continue;
            }
            const double alpha = (a[k][k] >= 0.0) ? -xnorm : xnorm;
            const double v0 = a[k][k] - alpha;
            double v[N]{};
            v[k] = v0;
            double vnorm2 = v0 * v0;
            for (int i = k + 1; i < N; ++i) {
                v[i] = a[i][k];
                vnorm2 += v[i] * v[i];
            }
            const double beta = (vnorm2 > 0.0) ? (2.0 / vnorm2) : 0.0;
            a[k][k] = alpha;
            diag_vals[k] = std::abs(alpha);
            max_diag = std::max(max_diag, diag_vals[k]);
            for (int i = k + 1; i < N; ++i) a[i][k] = (v0 != 0.0) ? (v[i] / v0) : 0.0;
            for (int j = k + 1; j < N; ++j) {
                double dot = v[k] * a[k][j];
                for (int i = k + 1; i < N; ++i) dot += v[i] * a[i][j];
                const double fac = beta * dot;
                for (int i = k; i < N; ++i) a[i][j] -= fac * v[i];
                double rem = 0.0;
                for (int i = k + 1; i < N; ++i) rem += a[i][j] * a[i][j];
                col_norm_sq[j] = rem;
            }
            a[k][k] = alpha;
            // Store normalized Householder tail scaled with beta via recomputation on solve
            // Save v0 implicitly as 1 after scaling: overwrite tail directly for apply
            if (v0 != 0.0) {
                for (int i = k + 1; i < N; ++i) a[i][k] = v[i] / v0;
            }
        }
        const double tol = 1e-12 * max_diag * static_cast<double>(N);
        rank_val = 0;
        for (int k = 0; k < N; ++k) {
            if (diag_vals[k] > tol) ++rank_val;
        }
    }

    int rank() const { return rank_val; }

    std::array<double, N> solve(const std::array<double, N> &rhs) const {
        std::array<double, N> b = rhs;
        for (int k = 0; k < N; ++k) {
            double vnorm2 = 1.0;
            for (int i = k + 1; i < N; ++i) vnorm2 += a[i][k] * a[i][k];
            const double beta = 2.0 / vnorm2;
            double dot = b[k];
            for (int i = k + 1; i < N; ++i) dot += a[i][k] * b[i];
            const double fac = beta * dot;
            b[k] -= fac;
            for (int i = k + 1; i < N; ++i) b[i] -= fac * a[i][k];
        }
        std::array<double, N> y{};
        for (int i = N - 1; i >= 0; --i) {
            if (i >= rank_val || std::abs(a[i][i]) <= 0.0) {
                y[i] = 0.0;
                continue;
            }
            double s = b[i];
            for (int j = i + 1; j < N; ++j) s -= a[i][j] * y[j];
            y[i] = s / a[i][i];
        }
        std::array<double, N> x{};
        for (int i = 0; i < N; ++i) x[perm[i]] = y[i];
        return x;
    }
};

using FoldRow = std::array<double, 5>;
using FoldGram = SmallMat<5, 5>;

struct MarkerSection {
    FoldGram gram = FoldGram::Zero();
    FoldRow marker{};
    double low = INFINITY, high = -INFINITY;
    std::array<double, 2> wave{0.0, 0.0};

    bool fit() {
        if (high - low < 1.0) return false;
        const ColPivQR<5> qr(gram);
        if (qr.rank() != 5) return false;
        const FoldRow coefficients = qr.solve(marker);
        wave = {coefficients[3], coefficients[4]};
        return std::hypot(wave[0], wave[1]) > 1e-8;
    }

    double transferred_gain(const std::array<double, 2> &other) const {
        SmallMat<3, 3> plane;
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 3; ++c) plane(r, c) = gram(r, c);
        const ColPivQR<3> pqr(plane);
        double cross_solve[3][2]{};
        for (int col = 0; col < 2; ++col) {
            const std::array<double, 3> rhs{gram(0, 3 + col), gram(1, 3 + col), gram(2, 3 + col)};
            const auto sol = pqr.solve(rhs);
            for (int r = 0; r < 3; ++r) cross_solve[r][col] = sol[r];
        }
        double harm[2][2]{};
        for (int r = 0; r < 2; ++r)
            for (int c = 0; c < 2; ++c) {
                double prod = 0.0;
                for (int k = 0; k < 3; ++k) prod += gram(k, 3 + r) * cross_solve[k][c];
                harm[r][c] = gram(3 + r, 3 + c) - prod;
            }
        const double v0 = 2.0 * wave[0] - other[0];
        const double v1 = 2.0 * wave[1] - other[1];
        const double h0 = harm[0][0] * v0 + harm[0][1] * v1;
        const double h1 = harm[1][0] * v0 + harm[1][1] * v1;
        return (other[0] * h0 + other[1] * h1) / gram(0, 0);
    }
};
}

LandformRec fold_regional_cover(GridD& ground,GridD& top,GridD& skeleton,const Shape& shape,
    double strike,double phase,double amplitude,double wavelength,bool match_relief,bool inherited_phase,GridD* displacement) {
    if(!(wavelength>0 && amplitude>=0) || !std::isfinite(wavelength+amplitude+strike+phase)
        || shape.mask.size()!=ground.size() || top.size()!=ground.size() || skeleton.size()!=ground.size())
        throw std::invalid_argument("regional fold: invalid cover or wave");
    const double nx=-std::sin(strike),ny=std::cos(strike);
    double marker_amplitude=0,surface_projection=0;
    std::array<double,2> transfer_gain{};
    bool tested_sections=false;
    const double amplitude_budget=amplitude;
    if(inherited_phase) {
        // Fit the subsurface marker over the entire island, removing a regional
        // plane. No river, drainage area, water level or player location enters.
        std::array<MarkerSection,2> sections;
        double along_sum=0., samples=0.;
        for(size_t k=0;k<ground.size();++k) if(shape.mask.v[k]) {
            const int i=int(k/ground.W),j=int(k%ground.W);
            along_sum+=ny*shape.X(i,j)-nx*shape.Y(i,j);
            ++samples;
        }
        const double split=samples ? along_sum/samples : 0.;
        FoldRow surface{};
        for(size_t k=0;k<ground.size();++k) if(shape.mask.v[k]) {
            const int i=int(k/ground.W),j=int(k%ground.W);
            const double x=shape.X(i,j)/wavelength,y=shape.Y(i,j)/wavelength,across=nx*x+ny*y;
            auto& section=sections[ny*shape.X(i,j)-nx*shape.Y(i,j) < split ? 0 : 1];
            section.low=std::min(section.low,across);section.high=std::max(section.high,across);
            const FoldRow row{1.,x,y,std::cos(2*PI*across),std::sin(2*PI*across)};
            for(int rr=0;rr<5;++rr){for(int cc=0;cc<5;++cc)section.gram(rr,cc)+=row[rr]*row[cc];section.marker[rr]+=row[rr]*top.v[k];surface[rr]+=row[rr]*ground.v[k];}
        }
        amplitude=0;
        if(sections[0].fit() && sections[1].fit()) {
            tested_sections=true;
            transfer_gain={sections[0].transferred_gain(sections[1].wave),
                           sections[1].transferred_gain(sections[0].wave)};
            const FoldGram gram=sections[0].gram+sections[1].gram;
            const ColPivQR<5> fit(gram);
            const FoldRow marker=fit.solve(FoldRow{sections[0].marker[0]+sections[1].marker[0],sections[0].marker[1]+sections[1].marker[1],sections[0].marker[2]+sections[1].marker[2],sections[0].marker[3]+sections[1].marker[3],sections[0].marker[4]+sections[1].marker[4]});
            marker_amplitude=std::hypot(marker[3],marker[4]);
            if(marker_amplitude>1e-8) {
                phase=std::atan2(-marker[4],marker[3]);
                const FoldRow relief=fit.solve(surface);
                surface_projection=relief[3]*std::cos(phase)-relief[4]*std::sin(phase);
                if(transfer_gain[0]>0. && transfer_gain[1]>0.)
                    amplitude=std::max(0.,amplitude_budget-std::max(0.,surface_projection));
            }
        }
    }
    std::vector<double> lift(ground.size(),0);
    double sum=0,ground_sum=0,count=0;
    double low=INFINITY,high=-INFINITY,fold_low=INFINITY,fold_high=-INFINITY;
    for(size_t k=0;k<ground.size();++k) if(shape.mask.v[k]) {
        const int i=int(k/ground.W),j=int(k%ground.W);
        const double across=nx*shape.X(i,j)+ny*shape.Y(i,j);
        lift[k]=amplitude*std::cos(2*PI*across/wavelength+phase);
        const double z=ground.v[k];
        sum+=lift[k];ground_sum+=z;++count;
        low=std::min(low,z);high=std::max(high,z);
        fold_low=std::min(fold_low,z+lift[k]);fold_high=std::max(fold_high,z+lift[k]);
    }
    const double mean=count>0 ? sum/count : 0.;
    const double average=count>0 ? ground_sum/count : 0.;
    const double scale=match_relief && fold_high>fold_low ? (high-low)/(fold_high-fold_low) : 1.;
    double residual=0;
    if (displacement) *displacement = GridD(ground.H, ground.W, 0.);
    for(size_t k=0;k<ground.size();++k) if(shape.mask.v[k]) {
        // Keep both the original island relief and its mean elevation when
        // comparing source terrains; translate each solid column without thinning it.
        const double change=(scale-1.)*(ground.v[k]-average)+scale*(lift[k]-mean);
        ground.v[k]+=change;top.v[k]+=change;skeleton.v[k]+=change;residual+=change;
        if (displacement) displacement->v[k] = change;
    }
    LandformRec rec;rec.kind="regional_fold_prior";rec.r=shape.mask.H*.5;rec.c=shape.mask.W*.5;
    rec.attr.set("axis_rad",strike);rec.attr.set("phase_rad",phase);rec.attr.set("initial_amplitude_m",amplitude);
    rec.attr.set("wave_km",wavelength);rec.attr.set("relief_scale",scale);
    rec.attr.set("mean_displacement_residual_m",count ? residual/count:0.);
    if(inherited_phase) {
        rec.attr.set("phase_source","whole_island_detrended_stratigraphic_marker");
        rec.attr.set("input_amplitude_budget_m",amplitude_budget);
        rec.attr.set("fitted_marker_amplitude_m",marker_amplitude);
        rec.attr.set("existing_ground_projection_m",surface_projection);
        rec.attr.set("marker_sections_tested",tested_sections);
        if(tested_sections) {
            rec.attr.set("marker_first_holdout_gain_m2",transfer_gain[0]);
            rec.attr.set("marker_second_holdout_gain_m2",transfer_gain[1]);
        }
    }
    return rec;
}

double dome_extension(double radius,double relief) {
    if(!(radius>0 && relief>=0) || !std::isfinite(radius+relief))
        throw std::invalid_argument("structure: invalid source dome");
    if(relief==0) return 0;
    const double a=2*relief/radius;
    return radius*(std::sqrt(1+a*a)+std::asinh(a)/a-2);
}
LandformRec distributed_extension(Sculpt& out,const Shape& shape,Rng& rng,
    double radius,double relief,double phi,bool linked) {
    if(!out.strat.on || !(phi>0 && phi<60) || out.top.size()!=out.h.size()
       || out.skel.size()!=out.h.size() || shape.mask.size()!=out.h.size())
        throw std::invalid_argument("structure: needs source cover and layers");
    const double dip=(45+.5*phi)*PI/180;
    const double thickness=(out.strat.t_sed+out.strat.t_gab)*out.strat.scale;
    if(!(thickness>0)) throw std::invalid_argument("structure: invalid mechanical cover");
    // Conjugate planes reaching the cover base give the block scale. A 2:1
    // along-strike/down-dip aspect is an explicit geometric prior.
    const double spacing=2*thickness/std::tan(dip);
    const double trace_length=2*thickness/std::sin(dip);
    const int count=std::max(1,int(std::ceil(2*radius/spacing)));
    const double extension=dome_extension(radius,relief);
    const double throw_m=extension*std::tan(dip)/(2*count);
    const double angle=rng.uniform(0,2*PI),co=std::cos(angle),si=std::sin(angle);
    const double phase=rng.uniform(0,spacing);
    std::vector<double> centers(count);
    for(double& v:centers) v=rng.uniform(-radius*.5,radius*.5);
    // Preserve the along-strike integral of the source heave when fault segments link.
    // For an elliptical slip profile the factor pi/4 cancels on both sides.
    // 0.02 is a measured modal maximum-slip/length ratio for kilometre-scale normal
    // faults (Lathrop et al. 2022), used as an end member, not a measured island fault.
    constexpr double slip_to_length=.02;
    const double source_length=std::min(2*radius,trace_length);
    const double heave_length=extension*source_length;
    const double linked_length=std::min(2*radius,std::max(source_length,
        std::sqrt(heave_length/(2*slip_to_length*std::cos(dip)))));
    const double slip=std::min(slip_to_length*linked_length,
        heave_length/(2*linked_length*std::cos(dip)));
    double strike_center=0;
    for(double value:centers) strike_center+=value/count;
    const double across_center=-radius-phase+.5*count*spacing;
    const double sample_width=shape.xs.size()>1 ? std::fabs(shape.xs[1]-shape.xs[0])*1000 : spacing;
    std::vector<double> displacement(out.h.size(),0);
    double sum=0;size_t cells=0;
    for(size_t k=0;k<out.h.size();++k) if(shape.mask.v[k]) {
        const int i=int(k/out.h.W),j=int(k%out.h.W);
        const double xx=shape.X(i,j)*1000,yy=shape.Y(i,j)*1000;
        const double x=co*xx+si*yy,y=-si*xx+co*yy;
        const double position=(x+radius+phase)/spacing;
        const int b=int(std::floor(position));
        if(linked) {
            // Conjugate planes meet at the mapped base of the mechanical cover.
            // Translate the existing hanging-wall relief and the two geological
            // contacts together. The interior keeps its original hills and valleys.
            const double along=2*(y-strike_center)/linked_length;
            const double edge=std::clamp(.5+(.5*spacing-std::fabs(x-across_center))/sample_width,0.,1.);
            if(std::fabs(along)<1)
                displacement[k]=-slip*std::sin(dip)*edge*std::sqrt(1-along*along);
        } else if(b>=0 && b<count) {
            const double along=2*(y-centers[b])/trace_length;
            const double radial=(xx*xx+yy*yy)/(radius*radius);
            if(std::fabs(along)<1 && radial<1)
                displacement[k]=throw_m*(position-b-.5)*std::sqrt(1-along*along)*(1-radial);
        }
        sum+=displacement[k];++cells;
    }
    const double offset=cells ? sum/cells : 0;
    double residual=0,maximum=0,minimum=0;
    for(size_t k=0;k<out.h.size();++k) if(shape.mask.v[k]) {
        const double dz=displacement[k]-offset;
        out.h.v[k]+=dz;out.top.v[k]+=dz;out.skel.v[k]+=dz;
        residual+=dz;maximum=std::max(maximum,dz);minimum=std::min(minimum,dz);
    }
    LandformRec rec;rec.kind=linked ? "linked_extension_prior" : "distributed_extension_prior";
    rec.r=shape.mask.H*.5;rec.c=shape.mask.W*.5;
    rec.attr.set("source","kinematic_initial_condition_not_measured_fault_history");
    rec.attr.set("extension_m",extension);rec.attr.set("mechanical_cover_m",thickness);
    rec.attr.set("dip_deg",dip*180/PI);rec.attr.set("block_spacing_m",spacing);
    rec.attr.set("trace_length_m",trace_length);rec.attr.set("throw_budget_per_pair_m",throw_m);
    rec.attr.set("blocks",count);rec.attr.set("max_up_m",maximum);rec.attr.set("max_down_m",-minimum);
    rec.attr.set("mean_displacement_residual_m",cells ? residual/cells : 0);
    if(linked) {
        rec.attr.set("linked_length_m",linked_length);
        rec.attr.set("linked_max_slip_m",slip);
        rec.attr.set("linked_max_throw_m",slip*std::sin(dip));
        rec.attr.set("strain_axis_rad",angle);
        rec.attr.set("center_across_m",across_center);
        rec.attr.set("center_along_m",strike_center);
        rec.attr.set("available_heave_integral_m2",heave_length*PI/4);
        rec.attr.set("allocated_heave_integral_m2",2*slip*std::cos(dip)*linked_length*PI/4);
    }
    return rec;
}
}
