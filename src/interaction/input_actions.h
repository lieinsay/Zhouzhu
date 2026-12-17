#pragma once

// 输入动作表。启动时用 InputMap 注册，不写进 project.godot：
// 动作名只在这里出现一次，C++ 这边拼错了编译不过，测试也经同一层动作来驱动。
// 开发者工具的动作注释写成「// 开发者：……」：暂停菜单的开发者工具说明（dev_manual.cpp）里得有它一条——单测扫这个文件查。
namespace input_actions {

constexpr const char *MOVE_FORWARD = "move_forward"; // 步行：前；掌舵：进车
constexpr const char *MOVE_BACK = "move_back"; // 步行：后；掌舵：倒车
constexpr const char *MOVE_LEFT = "move_left"; // 步行：左；掌舵：左舵
constexpr const char *MOVE_RIGHT = "move_right";
constexpr const char *JUMP = "jump";
constexpr const char *SPRINT = "sprint";
constexpr const char *ASCEND = "ascend";
constexpr const char *DESCEND = "descend";
constexpr const char *INTERACT = "interact";
constexpr const char *INVENTORY = "inventory"; // 开合背包
constexpr const char *REMOVE = "remove"; // 拆：改装时拆掉选中的节点、布置时拆建筑……
constexpr const char *KIND_1 = "kind_1"; // 布置时选第一种建筑
constexpr const char *KIND_2 = "kind_2"; // 布置时选第二种
constexpr const char *KIND_3 = "kind_3"; // 布置时选第三种
constexpr const char *KIND_4 = "kind_4"; // 布置时选第四种建筑
constexpr const char *KIND_5 = "kind_5"; // 布置时选第五种（船台）
constexpr const char *BUILD_MODE = "build_mode"; // 开发者：开合布置模式
constexpr const char *ROTATE_LEFT = "rotate_left"; // 布置时把建筑转向
constexpr const char *ROTATE_RIGHT = "rotate_right";
constexpr const char *SAVE = "save"; // 布置时把清单存盘
constexpr const char *MAP = "map"; // 开合岛群地图
constexpr const char *SWITCH_MAP = "switch_map"; // 开发者：开合换地图清单
constexpr const char *GOD_MODE = "god_mode"; // 开发者：开关 god 模式
constexpr const char *TIME_LAPSE = "time_lapse"; // 开发者：开关时间快进
constexpr const char *WEATHER_PANEL = "weather_panel"; // 开发者：开合「时间与天气」面板
constexpr const char *HYDRO_PANEL = "hydro_panel"; // 开发者：开合动态水工调试台
constexpr const char *HYDRO_VIEW = "dev_hydro_view"; // 开发者：开合全局水流观测图
constexpr const char *ORBIT_CAMERA = "orbit_camera"; // 开发者：开关轨道相机（行星计划 P2）
constexpr const char *GEAR_UP = "gear_up"; // 掌舵时升一档
constexpr const char *GEAR_DOWN = "gear_down"; // 掌舵时降一档
constexpr const char *NEXT_STYLE = "next_style"; // 布置时换下一套房屋模板；室内编辑时换下一样工具
constexpr const char *PREV_STYLE = "prev_style"; // 上一套 / 上一样
constexpr const char *EDIT_INTERIOR = "edit_interior"; // 开发者：开合室内编辑（改房屋模板）
constexpr const char *SAVE_AS = "save_as"; // 室内编辑时另存为新模板；样式面板里把看着的那一座另存成样式
constexpr const char *STYLE_PANEL = "style_panel"; // 开合整座样式面板（切片十一）
constexpr const char *DEV_WORKS = "dev_works"; // 开发者：god 下开合开发者营造面板（直接挖地、搭建）
constexpr const char *BRUSH_SMALLER = "brush_smaller"; // 开发者营造：笔刷小一档
constexpr const char *BRUSH_LARGER = "brush_larger"; // 开发者营造：笔刷大一档
constexpr const char *FLY_DOWN = "fly_down"; // god 模式下往下飞（Shift 已是加速，不能再用来降）
// 快捷栏 1–9：步行时选中那一格（拿在手上）；开着背包时把光标那一格放上快捷栏的那一格
inline constexpr const char *HOTBAR[9] = { "hotbar_1", "hotbar_2", "hotbar_3", "hotbar_4", "hotbar_5", "hotbar_6", "hotbar_7", "hotbar_8", "hotbar_9" };
constexpr const char *SPLIT = "split"; // 背包里：右键的键盘版（拿一半 / 放一份）
constexpr const char *QUICK_MOVE = "quick_move"; // 背包里：Shift 点的键盘版（整叠搬过去；配方上合到料用完）

// 幂等：已有的动作不重复注册
void register_all();

} // namespace input_actions
