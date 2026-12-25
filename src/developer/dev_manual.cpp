// 双击仓库根目录「州渚系统管理台.cmd」，从 http://127.0.0.1:4191/ 启动并进入自然世界生成器、纯容器液态水或世界数据管理。
// 选择启动组合可批量启停。外部实例只提供入口。关网页保留服务，退出管理台会停止托管的服务。
// python -X utf8 tools/system-hub/hub.py check 检查入口与构建产物。新系统按 tools/system-hub/README.md 在 services 下登记。
// 自然世界生成器：构建 zhouzhu_gen_cli 后运行 node tools/nature/server.mjs，打开 http://127.0.0.1:4195/。
// 填种子后点击「生成行星」，切换板块、降水和风带，输入岛群编号定位。关闭、复核和未覆盖项见 docs/NATURAL-WORLD-GENERATOR.md。
// 「参数与约束」可改轴倾角、画球面区域或指定永暴，点击「生成新版」后生效。「版本」提供复制草稿、同坐标对照、固定与 .zzn 导入导出。
// node tools/nature/test_workspace.mjs 复核旧人文键隔离、阶段复用和全量一致性。行星阶段的无岛区只核验群心，展开后再查岸线。
// 从 v2 行星点选岛群生成连续岛体，或从「样本库」打开 P1 的主河长弯、湖岸、入湖口与地下剖面。
// 岛群及单岛左键旋转、中键或右键平移、滚轮对准指针缩放、双击聚焦。F 聚焦，Home 复位，T/V/B 俯视、侧视、仰视。
// 单岛近景可选 200 米至 2 公里边长、锁定区域、显示边界，左上角显示水平比例尺。触屏支持双指平移和捏合。
// node tools/nature/test_groups.mjs --replay 复查换序展开与历史河口。第 85 日 07:30 只显示静态天然水情。
// 对准群心滚轮拉近到群和单岛，反向滚轮退回。「生成状态」切换覆盖图层，「预生成与验收」管理队列和缓存。
// 按群号或球面范围检查岸线，点「逐岛」查看近邻投影岸距或定位到岛。在「对照样本」按原参数新建并重验。
// node tools/nature/test_cases.mjs 验证旧配置与失败留档，node tools/nature/test_audit.mjs 验证空间检查，加 --batch 复跑多种子样本。
// 单岛「固定样本」保存离线包，供液态水实验台使用。node tools/nature/test_atlas.mjs 与 node tools/nature/test_browser.mjs --flight 复核。
// 浮岛起拔小样：node tools/nature/detachment/run.mjs 生成 build/nature-detachment/index.html，对照合成海床的分层与穿插浮石。
// 离水崩塌对照：node tools/nature/detachment/run.mjs --emerge 生成同目录 emergence.html，按原位置回看浸没断裂和逐步离水。
// 海床拱升对照：node tools/nature/detachment/run_flexure.mjs 生成同目录 flexure.html，对照慢加载、弹性和各方向的裂损。
// 独立液态水调试台：构建 zhouzhu_water_lab_worker 后，python tools/lab/lab.py serve，打开 http://127.0.0.1:4193/。
// python tools/lab/lab.py new 6070-43 compare 从相同开局比较连续轨与 ZHWS 恢复轨。操作、退出码见 docs/design/P3-LAB-20261224.md。
// 独立世界数据管理服务：构建 zhouzhu_world_data_cli 后，python tools/world_data_lab/world_data_lab.py serve，打开 http://127.0.0.1:4207/（默认端口被占时自动顺移）。
// python tools/world_data_lab/world_data_lab.py check-equivalence / check-faults 运行等价与故障恢复验收，见 docs/design/WORLD-DATA-SERVICE-DELIVERY-20261225.md。
// 独立开发者工具「舟渚·内容工坊」：见 docs/CONTENT-STUDIO.md。
// 四岛河湖单人验收：浏览器打开 docs/water-evidence/20261128-unified-source/island-review.html，选岛看整岛地形、流域走向和开局水面；可记录「通过」「存疑」并复制结果。
// 项目根目录启动：python tools/content-studio/server.py（浏览器访问 http://127.0.0.1:4176）。
// 只读游戏内容表，编辑结果保存在工具草稿；/art.html 独立管理正式美术并应用到 game/art/bindings.json。
// 图片与模型资产库 /asset-drafts.html：导入图片、BLEND 与 GLB，预览或下载原文件，已删除草稿可从回收站恢复。
// 美术制作登记：python tools/art-assets.py --help（原图、受控缩放、代理审图与小尺寸检查）。
// 真实模型预览：python tools/art-preview/render.py --help；家具导出与操作见 docs/CONTENT-STUDIO.md。
// 材质小样验收：res://tests/art_material_e2e.tscn；只验证尺度、映射、光照和天气，不修改世界源数据。
// 场景材质读取：res://tests/scene_materials_e2e.tscn；完整场景补齐说明见 docs/art-assets/SCENE-COMPLETION-20261027.md。
// 集中像素与同源模型预览：res://tests/scene_visuals_e2e.tscn；先无头预验，可见窗口须先获用户同意。
// tools/art-assets.py register-character登记人物透明贴图；sheet --namespace character审图，仍需曲面头部验收。
// tools/art-preview/render.py --rendered-directory登记真实Godot透明预览；/art.html可按版本旋转查看同源网格。
// 作者模型与蒙皮：tools/art-models/README.md；prepare_actors.py在Blender中运行，externalize_textures.py仅机械拆出原贴图。
// res://tests/actor_models_e2e.tscn检查真实蒙皮/动作/握点；res://tests/actor_world_e2e.tscn检查实际玩家与聚落模型。
// 实体工坊 /art.html → 三维实体模型，独立应用到game/art/model-bindings.json；不应用内容草稿。
// prepare_furniture.py / publish_furniture.py详见tools/art-models/README.md；furniture_models_e2e.tscn检查实际器物。
// --model-bindings=res://art/model-bindings-review.json仅供显式试接入，默认仍读取正式绑定；不要覆盖历史版本。
// NPC自然动作验收：python tools/observe-npc-visuals.py --help；npc_visual_observer.tscn只观察原任务、正常时钟与天气。
// --visible沿用可见窗口授权；--scene seed42 --village 24仅移动观察者到源聚落，禁止拨钟或改NPC来补截图。
// 衣裤余量精修：fit_workwear.py（Blender）与publish_workwear.py；保留作者原蒙皮/UV，按新版本独立登记和应用。
// 完整流域样板：专用venv运行 python tools/watershed-sample.py --help；输入为已捕获的原生源数组与逐日水账。
// 岛屿水系 3D 透视：在岛群调试台选岛和日期，打开 /water.html。点击主河流域高亮整片汇水陆地和出口，展开小河集水区可查看次级河流，无实测河流的区域标“其他”。右键平移、左键旋转，各类当刻水面可分别开关。点「定位一条正在出水的地下通路」追踪返泉。操作和实测见 tools/water-view/README.md。
// res://tests/watershed_view.gd -- --package=<隔离包> --output=<目录>：同版GroupWorld网格/碰撞及实际水位回读；离屏GPU检查不覆盖故事包。
// python tools/watershed-view.py --help：默认无头，--pixels只在屏幕外渲染；zhouzhu_core_tests.exe watershed_tiles仅显式检查实际4398包的全部目标地块。
// python tools/watershed-volume-audit.py --help：独立量测河床重建的体积偏差和采样收敛，不修改地形或水量；结果见docs/WATERSHED-RESULT-20261104.md。
// 局部守恒样板：专用venv运行 python tools/local-watershed.py --help；原生共享网格演化与河湖库存，见docs/LOCAL-WATERSHED.md。
// 用生成器专用 Python 运行 tools/check-world-water.py --help。--output 指定检查目录，--native-run 指向同一行星的 run 可逐群重建河湖源数据。shipped_lake_shores 会核对随游戏提供的所有细版湖岸；环境变量 ZHOUZHU_CHECK_WATER_GROUPS 可指向按需生成的群目录。
// 局部流域 prepare --survey-resolutions 50 25 登记两份真实细格初态。evolve 首次在参考湖盆的裸岩处核对地形，--rock-pilot 可复用同网格参考床面。后续加密直接复用已登记初态；跨试验目录用 --rock-registration 指定同岛同源的登记目录。
// evolve --loose-repose：显式条件试验，按既有摩擦先验守恒搬运砂砾，不切岩床；evolve-info.json/solid-progress.json记录来源、进程与接受年数。
// evolve --refinement-levels：同源四边形档位1/2/4/8/16；过渡共享边不留裂缝，初态与库存同源，不在旧末态追加侵蚀；本档位原文件随evolve-info记录SHA并复制。
// evolve使用带岩溶送沙点新高程上限和有限岩石供沙的原生核；model_id写入来源/固体账，旧无上限核显式拒绝；karst_cap_bypass是转出子项，不再额外加到外排。
// water --water-threads 4：并行计算独立面通量及各格残差，保持原逐格求和顺序、方程和接受阈值；默认单线程，旧内核不静默忽略此选项。
// water --water-active-set full/front：V5固定原几何的集水交接，默认全域可存水单元；front核对同一来源方程，旧内核拒绝显式选项。runoff_inlet和来源分账随产物保存，V4库存不能静默迁入。
// water --water-linear-solver blocks/global：新核默认按实际Jacobian依赖解同一线性系统，global保留核对；不足按原阈值回退。未完成的真实局部时段不能写成完整逐日水账。
// water --water-audit-region 区域.json：JSON含同一水力网格mesh_sha和唯一物理cells，被动记录该水域接受子步的库存、地表进出、蒸发、渗漏及概念地下交换；不裁剪求解域、不记录拒绝尝试，完整账见region_audit。
// hydraulic几何契约独立于水文版本；旧产物需逐数组与原生重建一致后写geometry-contract.json证明，保留旧生产者和源文件。
// python tools/local-watershed-package.py --help：封装同一演化网格和实际库存；随后沿用watershed-view.py与watershed-check-game.py逐点核对。
// package --snapshot-day：完成时序中的干态也可封包；无实际过流面不造测站，gauge_m3s为空；--preview-output按run-tag独立留包，完整平枯水审计仍要求可测水路。
// ZWS1源网格最多1600万面；长度和有限值检查不变，游戏不简化或补挖河床，以共同render-freeze核对同版结果。
// package --opening-only：只从已完成续算取实际开局时刻，独立写入previews，不替代完整平枯水审计或覆盖已拍正式样板包。
// python tools/local-watershed-audit.py --help：量测真实出口、谷底路径、原湖盆源格区域与实际水面体积；--case-gauge surface-outlet按主河地表出口选平枯水日，封包共用审计日期。
// python tools/local-watershed-refinement.py --help：按实际水路、蓄水范围和只读地形汇流生成加密提示；--refinements 8 16选择已有数据档，--focus-only仅加密目标水路与实测湿区，仍须复查覆盖；evolve --refinement-mask从同一初态重算，不导入末态高程。
// python tools/local-watershed-retention.py --help：按源三角网的真实出流坎量测深水洼地库存、枯水连通与最低库存界；只读量测，不改写游戏水面。
// python tools/river-roam/prepare.py --help：用已验收的 6068 整岛源面准备可步行的剧情试玩副本；Alt+1/2/3 在当前位置切换开局暴雨、平水、枯水，F3 可飞行。
#include "dev_manual.h"

#include "interaction/input_actions.h"

// 独立样板性能复查：在项目根用生成器 venv 执行 tools/terrain-sample/profile_body3d.py 测无头切站、步行与稳态。
// 加 --gpu 测第 85、94 天 1440×810 屏外实机，原始帧样本与截图在 build/island-body-6068-phase5/perf/。
// F2 地形验收使用 res://terrain_review/terrain_sample.tscn。Alt+1/2/3 定位坡面、河槽、洼地出口，Alt+4 到反馈截图原位，Alt+5 到直条水痕中段，Alt+6 到支流汇口。
// 独立 ZIB1 包由 tools/terrain-sample/prepare_body3d_game.py 登记。水系网页选择同一测点，切第 85、86、87 天对照固定岸边视角。
// 同源网页版、实际制包与检查点入口见 tools/terrain-sample/README.md。
// 逐岛天然供水用 zhouzhu_gen group --config <配置> --seed N --node G --visit-bytes B --hydro-island I --calendar-day D --out <全新目录>。
// I 可用 all 表示全群，D 是首年带小数的历日。zhouzhu_island_data_tests 独立校验 ZIB1、天气与 ZHY1，运行态另存 ZHWS。
// 坡面输土样板由 tools/terrain-sample/Start-Web.ps1 -Creep 提供真实开局水情。地形调查台的“同机位看改前床面”切换两份源包。
// 河湖岸原位对比由 tools/terrain-view/Start-Web.ps1 -Shores 提供。选“上方岸边”可叠放两次开局的水面或裸地形，下方分别显示河岸、湖岸造成的床面高差。
// tools/terrain-sample/Start-Web.ps1 -Shores 进入对应三维水系，按第 85 天 07:30 的水情复核。
// tools/terrain-view/Start-Web.ps1 -Channel 显示河槽跨日对比。选择历日和跨谷断面，点“水深”或“裸地形”核对主流位置、过流宽度与两岸湿面。
// “枯水期水从哪里来”可在同一断面对照上年雨雪、连续湿宽和两百米河段贯通情况。tools/terrain-sample/Start-Web.ps1 -PreviousWeather 打开带前期天气的水情。
// 地形调查台的“加密后，这段河有多深”按同坐标比较岩面、覆土和落沙阶段。trace_lowflow_column.py --build 在 Rider 开发环境生成独立的只读单柱观测程序。
// tools/terrain-sample/Start-Web.ps1 -Channel 提供同一候选开局的三维河湖。
// tools/terrain-sample/Start-Web.ps1 -WholeIsland 打开整岛的枯水、暴雨、退水。按历日看水可选相似水情速查、当日估算或精确回放。
// tools/terrain-sample/Play-Island.cmd 进入第 94 天 07:30 的同源游戏样板，Alt+4 到原机位。
// tools/terrain-sample/compact_sample.py 将单岛样板群无损重包为 ZWB3，同时核对岩土、网格及全部地表和地下库存。
// tools/terrain-sample/Start-River-Review.ps1 打开主河同机位对照。选左右床面、日期和“上游两处浅滩之间”，可核对三四米深段的长度和宽度。
// -Mode revised 打开下切和坡土搬运合用的三维水情，-Mode fine 打开曾有深潭的对照。Play-River-Pool.cmd 默认进入两项修订合用的样板，传入 fine 可进入对照。Alt+7、Alt+8 调查最初河潭的两个固定测点，Alt+9 到上游浅滩之间。
// tools/terrain-view/Start-Web.ps1 启动本机岛屿地形调查台。观察位置可选反馈直角、覆土曲线和露岩坡折。
// 同机位切换源床面、曲面试验和高程差；选取剖面后在地面点两次，测局部出口使用 200 米调查窗。
// tools/export_planet.py --compact-existing <源行星目录> <新发布目录> --report <容量报告.json> 可无损重包已有岛群并核算整星预算。

const std::vector<std::string> &dev_manual_intro() {
    static const std::vector<std::string> INTRO = {
        "开发者工具是给做游戏的人用的：换地图、飞、拨时间天气、摆村子、改房子、直接挖地盖房……哪张地图里都在（全局 autoload DeveloperTools）。",
        "场景根节点的 dev_tools 属性为假时这些键都不理；暂停菜单开着时也不理。",
        "下面每一条：键 · 名字 · 在哪儿能用，再是怎么用。",
    };
    return INTRO;
}

const std::vector<DevManualEntry> &dev_manual() {
    using namespace input_actions;
    static const std::vector<DevManualEntry> MANUAL = {
        { BUILD_MODE, "B / F1", "布置模式", "步行时，脚下有聚落（村子）的地方",
                { "相机跳到高处绕着地面光标转（鼠标转、滚轮远近），人站住不动。",
                        "WASD 挪光标、Q / R 转向、1–5 选建筑（5 是船台），E 放一座、X 拆光标下那座；能盖绿、不能盖红并说为什么。",
                        "光标在房子上时 V / Z 给它换一套房屋模板；F5 把清单存盘（岛群里存成对自动铺的村子的改动），Tab / B 合上。" } },
        { SWITCH_MAP, "F2", "换地图", "任何地图",
                { "从清单选择地图，也可按数字键切换。F2 或 Esc 合上。",
                        "选「地形验收 · 6068 岛 1」，M 查看地图水深。独立 ZIB1 样板按 Alt+1 到主河深潭、Alt+2 到湖湾、Alt+3 到裸岩崖、Alt+4 到入湖口干岸。",
                        "用 tools/terrain-sample/Play-Body3D.cmd --phase5 启动独立岸线精修样板。按 Alt+1～4 回到原机位，F6 换日复查雨涨与退水。",
                        "用 tools/terrain-sample/Play-Body3D.cmd --phase6 查看湖口、深湖与宽深河槽。Alt+1 看深潭，Alt+4 看入湖口，M 核对湿岸。",
                        "用生成器专用 Python 运行 tools/terrain-sample/prepare_hydro1.py 制包，再用 Play-Body3D.cmd --hydro1 进入独立样板。天然供水见 hydro_audit.json。物理钟跟随后台求解进度，512 米活跃区按三圈网格绘制动态水面。",
                        "用 Play-Body3D.cmd --hydro1 --hydro-steady 试验天然稳态缓存。冷启动在后台弛豫，达到上限仍有漂移的窗口不休眠。物理时间推进或操作水工后沿用当前库存，读档优先。",
                        "用 Play-Body3D.cmd --hydro2 查看贯通岛缘的河槽，可追加 --hydro-steady。Alt+1、Alt+2 往返保留局部水包。岛缘瀑布在静态样板按开局流量显示，动态样板按实际崖口外排变化。F9 闭闸可观察下游退水。",
                        "用 tools/terrain-sample/Play-Body3D.cmd --visits 启动独立走访档。F2 选「行星」，选中普通群后按 T。剧情群只读，缓存回收保留改地和田地。",
                        "快速地貌旧包按 Alt+1 到坡面、Alt+2 到原河槽、Alt+3 到原洼地出口、Alt+4 到反馈截图原位、Alt+5 到直条水痕、Alt+6 到支流汇口。",
                        "有行星数据时另有「行星」（地球仪：悬停读数，点选后 T / 双击瞬移过去、H 设为航向、C 换着色）、「新建世界（随机种子）」与最近五个「继续：世界 seedN」。",
                        "换场景、关窗前把载入着的岛群的账存进世界存档目录。" } },
        { GOD_MODE, "F3", "god 模式", "任何地图，换了地图照样开着",
                { "不受重力、能飞：空格升、Ctrl（或 C）降、WASD 按相机朝向飞，默认 30 m/s，按住 Shift ×5；离地越高越快，一分钟内升到 50 km。",
                        "碰撞照旧，降到地上就站住；飞到云带下、海面上不算坠落。右上角标着 GOD。",
                        "god 下挖垒、搭建不扣料不给料；开发者营造（F8）要先开 god。" } },
        { TIME_LAPSE, "F4", "时间快进", "任何地图",
                { "普通世界钟按 ×30 走，再按一下恢复；近处的村民、远处的账、地里的庄稼都跟着快。右上角标着「快进 ×30」。",
                        "动态水样板的物理钟按 F4 在 ×1 与最近选用的快进档之间切换，默认 ×10。右上角显示目标与实际完成倍率。" } },
        { WEATHER_PANEL, "F6", "时间与天气", "任何地图，换了地图照样生效",
                { "←→ 拨钟点（Shift 六小时），↑↓ 拨一天、PgUp / PgDn 一月、Home / End 一季，P 暂停 / 继续世界钟。",
                        "0 天气自动（此时此地该有的），1–9 覆盖成晴、多云、小雨……九种之一；− / = 偏气温（Shift 五度）。F6 / Esc 合上。",
                        "动态水模式不能拨钟或拨日。物理钟可选暂停、×1、×5、×10、×36、×100。天气覆盖仅视觉天气（不计入水账）。" } },
        { ORBIT_CAMERA, "F7", "轨道相机", "有行星数据的地图（世界 seed42 与新建的世界）",
                { "从当前相机起飞：鼠标 / 方向键转视角、WASD 沿大圆平飞、空格 / Ctrl 升降、滚轮一格 ×1.3、Shift ×4，半分钟从村口升到两万公里。",
                        "能一路穿过云带降到海面上 2 m。Esc / F7 落回人身上。" } },
        { DEV_WORKS, "F8", "开发者营造", "god 开着时，能改地形 / 搭建的地面上",
                { "右上出面板：空手、挖（土石都挖得动）、垒、十一种搭建件、每套整座样式。W/S 选、A/D 换笔刷、E 拿在手上，F8 / Tab 合上。",
                        "挖 / 垒：以准星那一格为心 1×1、3×3、5×5、9×9（[ ] 换），按一下 E 每格改半米，按住接着改；挖不了的格照规矩跳过。",
                        "搭建件、样式：背包里没有也照吸附摆下，样式摆完接着拿在手上。按 1–9 拿回快捷栏那格、关 god 都放下；不扣料、不进背包。" } },
        { HYDRO_PANEL, "F9", "动态水工调试台", "启用动态水的样板（Play-Body3D.cmd --hydro1）",
                { "F9 打开调试台，查看脚下水深、流速、床高、已接管库存（窗内精细和窗外宏观，不含待加载天然域）、分块缓存与岛缘外排。F9 / Esc 合上。显示等待预取分块时物理钟等待求解进度。",
                        "独立水体审图用 verify_water_v2_6b_sandbox.gd。无头模式核对四个考场的上传网格，Vulkan 模式输出正午、11° 逆光和孔口过曝统计，--out-dir 指定目录。",
                        "独立液态水验收用 zhouzhu_water_check --tank <新目录>，实岛用 --island <群目录> <种子> <群号> <岛号> <小数历日> <全配置SHA1> <岛群SHA1> <ZWW1或ZWW2> <新目录>。输出 JSON 水账、折叠观测和 accepted.zhws，核对注水、错配拒绝及读档续算。",
                        "在 hydro2 样板中，verify_water_v2_5c2_geometry_headless.gd 验证水面、实床和孔缘。patrol_water_pure_vulkan.gd 用第 20 层巡飞，--out-dir 指定报告目录，--terrain-package 指向群包。",
                        "512 米活跃窗默认自动跟随。离窗心超过 96 米后按 32 米网格移窗。可锁定当前窗或手动移到脚下。移走时水柱交还宏观层，保留登记，窗外水源、泵和坝继续生效。",
                        "M 地图查看河湖涨落和水深。点「全局水流图」或按 F10 查看全岛水账、流向和水工位置。",
                        "展开「宏观削山（二期 A）」，选择脚下或视线前方 32 米。选半径和切深后削山碗，或凿穿 16 / 32 米方孔直通云海。可先停钟并用 F3 飞行。面板显示脚下岩性、改地版次、块数和凿穿移除的水量。",
                        "恢复当前区按所选半径的外接方框清除，清空本岛改地恢复天然地形。保存改地和读取改地使用 user:// 下独立的 ZMTE 文件。恢复地形不会补回已流失的水，读取配套水情前先恢复对应改地。",
                        "削峰后按新海拔重算地形雨、气温、融雪和径流，岩性改变快慢分流。折叠区显示重算格数与累计供水。移除积雪按水当量计，和移除地下水、地表存水及洞口外排分别记账。改地列库存随 ZHWS v2 水情保存。",
                        "改地折叠区列出活跃暗河及腔体、连接口和有限管库。切露后按水头双向交换，水头反转可倒灌。贯穿云海的管道排水单独记账。削低湖坝会自然下泄，建议停钟操作后低倍观察下游。",
                        "保存水情、读档恢复与清除存档默认使用 user://hydro1-sandbox/，可用 --hydro-save=路径.zhws 指定槽位。离岛续算 +60 s 按宏观水流和水工推进后重新激活。",
                        "水源放在脚下，沿视线水平朝向出水。可选 +1、+30、+240、+2000、+5000 或抽水 −50 m³/s。列表中可启停、换档或删除。",
                        "选坝高和坝长，在前方 20 米横向筑坝。列表中可关闸、开 25%、半开、全开或撤坝。停钟时也可编辑，清空全部水工会移除所有源、泵和坝。" } },
        { HYDRO_VIEW, "F10", "全局水流图", "启用动态水的样板（Play-Body3D.cmd --hydro1）",
                { "F10 打开全岛观测，F10 / Esc 关闭。滚轮以指针为中心缩放，按住右键或中键拖动。可居中玩家、活跃窗或查看全岛。",
                        "「地下通路」只在 F10 显示紫色参考线与落水、返泉、断口。放大查看流量，正号为地表入管，负号为管内涌出。橙色代表贯穿外排。玩家 M 地图不显示这些工程标记。",
                        "按色阶查看接管区域的水深。可分别显示流向矢量、宏块网格、活跃窗和水工标记。箭头仅标示湿区内不低于 0.05 m/s 的流速。",
                        "悬停读取天然与当前床高、水位、水深、流速和历日。观测不移动活跃窗或更改水工。可见时约每 0.3 秒刷新，切窗、编辑及读档立即更新。" } },
        { EDIT_INTERIOR, "T", "室内编辑", "布置模式里光标在一座房子上，或人站在一座房子里",
                { "那座被剖开，相机从斜上方绕着光标看。WASD 挪光标、空格 / Ctrl 上下层、Z / V 换工具（隔墙、门、窗、梯子、家具）、Q / R 转向。",
                        "E 放、X 拆；N 另存为一套新模板，F5 写回 game/buildings；Tab 合上。改的是模板，用这套模板的房子都跟着变。" } },
        { "", "M", "地图与岛群跳转", "有岛群地图的地图（世界 seed42、平板岛）",
                { "M 开地图，默认显示当前岛群详情；顶部「行星总览」显示真实行星的全部岛群，可以拖动转动、滚轮缩放、点击选中目标。M / Esc 按一次合上地图。",
                        "已知编号时，在行星总览输入 3980（或 #3980）并按 Enter，只定位并选中目标；右侧目标卡显示粗版地形预览、编号、距离、气候和生成状态。没有行星数据时不能浏览行星总览。",
                        "开发者模式下点「跳转到此岛群」才发起跨群跳转；无需开启 god，掌舵时先下船。编号无效或越界会提示并保留地图，当前岛群不能重复跳转。开始后合上地图，HUD 报生成 / 加载进度，脚下地面与碰撞准备好才落地。",
                        "开发者模式下，在当前岛群详情左键一点：先同步建好落点周围的地面与村子，再把人放上去；点到云海就挪到最近的陆地。" } },
    };
    return MANUAL;
}

bool dev_manual_covers(const std::string &p_action) {
    for (const DevManualEntry &e : dev_manual()) {
        if (p_action == e.action) {
            return true;
        }
    }
    return false;
}
