// 与 terrain_tile.cpp 的 Builder 共用同一条顶点、索引及碰撞提交路径。
namespace {
namespace rock = skyisle::island;
GroundColor cut_color(uint8_t mat) {
    switch (mat) {
        case rock::SUB_ALLUVIUM: return GRAVEL;
        case rock::SUB_REGOLITH: return { .55f,.39f,.24f };
        case rock::SUB_TALUS: return { .49f,.45f,.39f };
        case rock::SUB_LIMESTONE: return lith_color(rock::LI_LIME);
        case rock::SUB_MARL: return lith_color(rock::LI_MARL);
        case rock::SUB_GABBRO: return lith_color(rock::LI_GABBRO);
        case rock::SUB_SERPENTINITE: return lith_color(rock::LI_SERP);
        case rock::SUB_ORE_VEIN: return { .88f,.51f,.17f }; // 铜金色的热液矿带
        case rock::SUB_PUMICE: return { .78f,.70f,.61f };
        default: return UNDERSIDE;
    }
}

GroundSeason cut_surface(uint8_t mat) {
    GroundSeason s;
    // UV.x 的天然雨洼份额非负。负值标记剖面，矿带再区分金属反射。
    s.puddle_weight=mat==rock::SUB_ORE_VEIN ? -2.f : -1.f;
    return s;
}

// 远景仅沿有改动的四叉树分支细分到原生 2 m 足迹，粗面不能跨过小天窗。
// 岛体表面按格心采样。削顶/抬底是格内常量，未切的一侧保留天然节点。
struct CutPatch {
    struct Cell {
        int x,z;
        const IslandBodySnapshot *island;
        ResolvedColumn col;
    };
    using Pair = std::array<double,2>;
    double west,north;
    int stride;
    std::vector<Cell> cells;
    std::unordered_map<int64_t,size_t> index;
    std::vector<std::unordered_set<int64_t>> split;

    static int64_t key(int x,int z) { return EditGrid::chunk_key(z,x); }
    CutPatch(const IslandBodySources &sources,double x,double z,double step,bool parallel)
        : west(x),north(z),stride(int(step/2)) {
        const double size=step*TileLayout::CELLS;
        for (int d=1;d<=stride;d*=2) split.emplace_back();
        for (const auto &[id,ib]:sources) {
            if (!ib->macro || ib->macro->empty()) continue;
            ib->macro->visit({x-2,z-2,x+size+2,z+size+2},[&](double u,double v,const MacroEdit &) {
                const int j=int(std::floor((u-x)/2)),i=int(std::floor((v-z)/2));
                index.emplace(key(j,i),cells.size());
                cells.push_back({j,i,ib.get(),{}});
                if (j<0 || i<0 || j>=stride*64 || i>=stride*64) return;
                for (size_t k=0;k<split.size();++k) split[k].insert(key(j>>k,i>>k));
            });
        }
        auto sample=[&](int first,int end) {
            for (int k=first;k<end;++k) {
                auto &c=cells[k];
                c.col=MacroGeology::resolve(*c.island->body,c.island->macro.get(),west+2*c.x+1,north+2*c.z+1);
            }
        };
        if (parallel) bake_island_body_rows(int(cells.size()),sample,false);
        else sample(0,int(cells.size()));
    }
    const Cell *find(int x,int z) const {
        auto it=index.find(key(x,z));
        return it==index.end()?nullptr:&cells[it->second];
    }
    // 上边从左至右，挖去部分在外法线方向。采样高度来自实际三角带中线，
    // 按 ZIB1 赋色。地层分界限定分层步长，裂隙附近加密以保留薄矿脉。
    void wall(Builder &b,const rock::IslandBody3D &body,int x,int z,int ex,int ez,
              Pair top,Pair bottom) const {
        const double drop=std::max(top[0]-bottom[0],top[1]-bottom[1]);
        if (drop<1.e-5) return;
        const double u=west+x+ex, v=north+z+ez;
        const auto sf=body.sample_surface(u,v);
        const auto &s=body.strat;
        std::vector<double> levels;
        const double hi=std::max(top[0],top[1]),lo=std::min(bottom[0],bottom[1]);
        auto level=[&](double h) { if (h>lo && h<hi) levels.push_back(h); };
        level(sf.rock_y); level(sf.skel_top_y);
        if (s.on) {
            level(sf.strat_top_y-s.t_sed*s.scale);
            level(sf.strat_top_y-(s.t_sed+s.t_gab)*s.scale);
            const double period=s.bed_lime+s.bed_marl;
            level(sf.strat_top_y-s.t_cap*s.scale);
            if (period>0) for (double d=s.t_cap-s.bed_phase;d<s.t_sed;d+=period) {
                if (d>=s.t_cap) level(sf.strat_top_y-d*s.scale);
                if (d+s.bed_lime>=s.t_cap && d+s.bed_lime<s.t_sed)
                    level(sf.strat_top_y-(d+s.bed_lime)*s.scale);
            }
        }
        // 只对覆盖这根柱的断层高度范围加密。矿脉和围岩的最终判据仍由三维查询给出。
        for (const auto &cv:body.cavities) if (cv.kind==1) cv.each_path([&](const auto &path) {
            for (size_t i=1;i<path.size();++i) {
                const auto &a=path[i-1], &q=path[i];
                const double dx=q.x-a.x,dz=q.z-a.z;
                const double t=((u-a.x)*dx+(v-a.z)*dz)/std::max(1.e-9,dx*dx+dz*dz);
                if (t<0 || t>1) continue;
                const double radius=std::max(a.ry_m,q.ry_m)+std::max(a.rx_m,q.rx_m);
                if (std::hypot(u-a.x-t*dx,v-a.z-t*dz)>radius) continue;
                const double mid=a.y+t*(q.y-a.y);
                for (double y=std::max(lo,mid-radius);y<std::min(hi,mid+radius);y+=2.) level(y);
            }
        });
        std::sort(levels.begin(),levels.end(),std::greater<double>());
        levels.push_back(lo);
        const float nx=float(ez-z)/2,nz=float(x-ex)/2;
        Pair last=top;
        for (double y:levels) {
            Pair next={std::clamp(y,bottom[0],top[0]),std::clamp(y,bottom[1],top[1])};
            if (last==next) continue;
            const double h=.25*(last[0]+last[1]+next[0]+next[1]);
            auto g=body.sample_geology_3d(u,std::clamp(h,sf.bottom_y,sf.ground_y),v);
            const auto color=cut_color(g.mat);
            const auto material=cut_surface(g.mat);
            const int a=b.vertex(float(x),float(last[0]),float(z),nx,0,nz,color,material);
            const int c=b.vertex(float(ex),float(last[1]),float(ez),nx,0,nz,color,material);
            const int d=b.vertex(float(x),float(next[0]),float(z),nx,0,nz,color,material);
            const int e=b.vertex(float(ex),float(next[1]),float(ez),nx,0,nz,color,material);
            if (last[0]>next[0]) b.triangle(a,d,c,true);
            if (last[1]>next[1]) b.triangle(c,d,e,true);
            last=next;
        }
    }

    // 每个单元只出属于自己的顶底面。对侧没有编辑时，补出对侧被截露的壁。
    void draw(Builder &b,const WorldTerrain &natural,int j,int i,int level) const {
        const int size=2<<level, x=j*size,z=i*size;
        const bool touched=split[level].count(key(j,i))!=0;
        if (level && touched) {
            for (int r=0;r<2;++r) for (int c=0;c<2;++c) draw(b,natural,j*2+c,i*2+r,level-1);
            return;
        }
        const Cell *cell=touched ? find(j,i) : nullptr;
        const auto *cut=cell && cell->col.edited ? &cell->col : nullptr;
        const int xs[]={x,x+size,x+size,x}, zs[]={z,z,z+size,z+size};
        double top[4],bottom[4];
        int a[4],d[4];
        const bool land=!cut || cut->valid_land;
        for (int k=0;k<4;++k) {
            const double u=west+xs[k], v=north+zs[k];
            const auto sf=natural.sample(u,v,false);
            top[k]=sf.top; bottom[k]=sf.bottom;
            if (!land) continue;
            GroundSeason season;
            const bool lowered=cut && cut->top_cut_m>0;
            if (lowered) season=cut_surface(cut->surface_mat);
            const auto color=lowered ? cut_color(cut->surface_mat) :
                ground_color(natural,sf,u,v,sf.source_surface[1],size,season);
            const auto &n=sf.source_surface;
            const double high=lowered ? std::min(cut->top_y,sf.top) : sf.top;
            const double low=cut && cut->bottom_cut_m>0 ? std::max(cut->bottom_y,sf.bottom) : sf.bottom;
            a[k]=b.vertex(float(xs[k]),float(high),float(zs[k]),lowered?0:n[0],lowered?1:n[1],lowered?0:n[2],color,season);
            d[k]=b.vertex(float(xs[k]),float(low),float(zs[k]),0,-1,0,UNDERSIDE);
        }
        if (land) {
            const bool cut_slope=cut && cut->top_cut_m>0 &&
                *std::min_element(top,top+4)<cut->top_y;
            b.top_face(a[0],a[1],a[3],cut_slope); b.top_face(a[1],a[2],a[3],cut_slope);
            b.triangle(d[0],d[3],d[1],true); b.triangle(d[1],d[3],d[2],true);
        }
        if (!cut) return;
        const int dx[]={0,1,0,-1}, dz[]={-1,0,1,0};
        for (int k=0;k<4;++k) {
            const int l=(k+1)%4;
            const auto *other=find(j+dx[k],i+dz[k]);
            const auto *q=other && other->col.edited ? &other->col : nullptr;
            if (q && q->through_void) continue;
            Pair high={top[l],top[k]},low={bottom[l],bottom[k]};
            for (int p=0;p<2;++p) {
                if (q && q->top_cut_m>0) high[p]=std::min(high[p],q->top_y);
                if (q && q->bottom_cut_m>0) low[p]=std::max(low[p],q->bottom_y);
                high[p]=std::max(high[p],low[p]);
            }
            const auto face=[&](Pair upper,Pair lower) {
                wall(b,*cell->island->body,xs[l],zs[l],xs[k],zs[k],upper,lower);
            };
            if (!land) face(high,low);
            else {
                if (cut->top_cut_m>0) {
                    Pair limit=high;
                    for (int p=0;p<2;++p) limit[p]=std::clamp(cut->top_y,low[p],high[p]);
                    face(high,limit);
                }
                if (cut->bottom_cut_m>0) {
                    Pair limit=low;
                    for (int p=0;p<2;++p) limit[p]=std::clamp(cut->bottom_y,low[p],high[p]);
                    face(limit,low);
                }
            }
        }
    }
};
} // namespace
