// 私有逐行协议。一个进程只持有一个实验，文件名只接受本实验内的帧序号。
#include "../water_host.h"

namespace {
using namespace water_host;
using Clock = std::chrono::steady_clock;
using Domain = std::unique_ptr<TiledMacroWater>;

double elapsed_ms(Clock::time_point start) {
    return std::chrono::duration<double, std::milli>(Clock::now() - start).count();
}

fs::path frame_path(int sequence) {
    require(sequence > 0, "无效帧号");
    return std::to_string(sequence) + ".zhws";
}

void map_samples(std::ostream &out, const TiledMacroWater &water, const Scene &scene) {
    out << '[';
    for (int j = -12; j <= 12; ++j) {
        for (int i = -20; i <= 20; ++i) {
            if (i != -20 || j != -12) out << ',';
            auto p = water.read(scene.x + .5 * i, scene.z + .5 * j);
            if (!p) out << "null";
            else out << '[' << p->depth_m << ',' << p->vx_m_s << ',' << p->vz_m_s << ',' << p->bed_m << ']';
        }
    }
    out << ']';
}

struct Experiment {
    Scene scene;
    JobPool pool;
    Domain live, resumed;

    Domain restore(int sequence) {
        const auto &opening = scene.opening;
        DynamicWaterState state;
        std::string error;
        if (!try_read_water_state(read(frame_path(sequence)), opening.identity, state, error))
            throw std::runtime_error(error);
        auto candidate = std::make_unique<TiledMacroWater>(opening.terrain, pool, budget, 0.);
        candidate->import_state(state, opening.identity, state.has_shape);
        sample(*candidate, scene);
        return candidate;
    }

    void save(int sequence) const {
        const auto path = frame_path(sequence);
        const auto bytes = encode_water_state(live->snapshot().export_state(scene.opening.identity, false));
        require(!fs::exists(path), "帧已保存");
        std::ofstream file(path, std::ios::binary);
        file.write(bytes.data(), bytes.size());
        file.close();
        require(file.good() && read(path) == bytes, "ZHWS 写入或回读失败");
    }

    void apply(const std::string &op, double value) {
        if (op == "open" || op == "reset") {
            live = scene.opening.start(pool, budget, scene.x, scene.z, 0.);
            resumed.reset();
        } else if (op == "save") {
            save(int(value));
        } else if (op == "restore") {
            live = restore(int(value));
            resumed.reset();
        } else if (op == "checkpoint") {
            if (live->fine()) live->sleep();
            save(int(value));
            resumed = restore(int(value));
        } else if (op == "macro") {
            require(resumed && value > 0 && value <= 60, "需先撤窗存档");
            live->catchup_macro(value);
            resumed->catchup_macro(value);
        } else if (op == "advance") {
            require(value > 0 && value <= 60, "无效时长");
            resumed.reset();
            if (live->fine()) advance(*live, value);
            else live->catchup_macro(value);
        } else if (op == "step") {
            resumed.reset();
            const auto timeout = Clock::now() + std::chrono::minutes(2);
            for (;;) {
                const auto step = live->advance_time(.125, !live->fine());
                if (!step.waiting_for_tiles) {
                    require(step.dt > 0, "未接受物理步");
                    break;
                }
                require(Clock::now() < timeout, "等待瓦片超时");
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        } else if (op == "inject") {
            require(value >= 0 && value <= 10, "流量越界");
            WaterWorks works = *live->snapshot().works();
            works.sources.clear();
            if (value > 0) {
                WaterWorkSource source{scene.x, scene.z, 0., 4., 4., value};
                source.start_s = live->audit().elapsed_s;
                works.sources.emplace(works.next_id++, source);
            }
            ++works.revision;
            live->install(works);
            resumed.reset();
        } else throw std::invalid_argument("未知操作");
    }

    void publish(const std::string &op, double value) {
        const auto start = Clock::now();
        std::ostringstream out;
        out << std::setprecision(17) << std::boolalpha;
        if (op == "map") {
            out << R"({"cols":41,"rows":25,"pitch_m":0.5,"a":)";
            map_samples(out, *live, scene);
            if (resumed) {
                out << R"(,"b":)";
                map_samples(out, *resumed, scene);
            }
            out << R"(,"map_ms":)" << elapsed_ms(start);
        } else {
            apply(op, value);
            const auto observed = Clock::now();
            const auto &id = scene.opening.identity;
            const auto a = sample(*live, scene);
            out << R"({"x_m":)" << scene.x << R"(,"z_m":)" << scene.z
                << R"(,"terrain_version":")" << id.terrain_version << R"(","hydro_version":")" << id.hydro_version
                << R"(","fine":)" << bool(live->fine()) << R"(,"a":)" << a
                << R"(,"steps":)" << live->audit().steps << R"(,"waits":)" << live->audit().waiting_steps
                << R"(,"action_ms":)" << std::chrono::duration<double, std::milli>(observed - start).count();
            if (resumed) {
                const auto b = sample(*resumed, scene);
                const double delta = b.stock - a.stock;
                const bool stock_ok = std::abs(delta) / std::max(1., a.stock) < mass_tolerance;
                out << R"(,"b":)" << b << R"(,"stock_delta_m3":)" << delta
                    << R"(,"stock_ok":)" << stock_ok
                    << R"(,"consistent":)" << (stock_ok && a.readings() == b.readings());
            }
            out << R"(,"observe_ms":)" << elapsed_ms(observed);
        }
        std::cout << out.str() << '}' << std::endl;
    }
};
} // namespace

int main(int argc, char **argv) try {
    using namespace water_host;
    const bool synthetic = argc == 2 && std::string_view(argv[1]) == "--tank";
    require(synthetic || (argc == 10 && std::string_view(argv[1]) == "--island"), "输入参数错误");
    Experiment experiment{synthetic ? tank() : island(argv)};
    experiment.pool.start(4);
    experiment.publish("open", 0);
    std::string op;
    double value;
    while (std::cin >> op >> value) {
        require(std::isfinite(value) && value >= 0 && value < INT32_MAX, "无效参数");
        experiment.publish(op, value);
    }
    return 0;
} catch (const std::exception &e) {
    std::cerr << e.what() << std::endl;
    return 1;
}
