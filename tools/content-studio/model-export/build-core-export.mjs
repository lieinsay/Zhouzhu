// 只描述独立导出器的 MSVC 构建，不调用 shell、不触碰游戏 CMake 缓存或 DLL。
import path from 'node:path';
import { fileURLToPath } from 'node:url';

export const CORE_SOURCES = Object.freeze([
  'src/construction/piece_mesh.cpp',
  'src/construction/build_pieces.cpp',
  'src/construction/building_mesh.cpp',
  'src/construction/building_parts.cpp',
  'src/construction/buildings.cpp',
  'src/construction/house_template.cpp',
  'src/construction/interior_rules.cpp',
  'src/construction/land_berth.cpp',
  'src/settlement/settlement_model.cpp',
  'src/terrain/map_ground.cpp',
  'src/ships/ship_layout.cpp',
]);

export const CORE_HEADERS = Object.freeze([
  'src/construction/piece_mesh.h', 'src/construction/build_pieces.h', 'src/construction/building_mesh.h',
  'src/construction/building_parts.h', 'src/construction/buildings.h', 'src/construction/house_template.h',
  'src/construction/interior_rules.h', 'src/construction/land_berth.h', 'src/settlement/settlement_model.h',
  'src/terrain/map_ground.h', 'src/terrain/ground_query.h', 'src/ships/ship_layout.h',
  'src/ships/wild_landing.h', 'src/support/mesh_kit.h', 'src/art/art_mesh_kit.h',
]);

export const CORE_TEMPLATES = Object.freeze([
  'game/buildings/house/sanjian.txt',
  'game/buildings/hall/citang.txt',
  'game/buildings/granary/cang.txt',
  'game/buildings/tower/wanglou.txt',
]);

const exporterSource = 'tools/content-studio/model-export/core-export.cpp';

/** 在已载入当前 Rider MSVC x64 环境的调用方中使用；此函数本身不执行构建。 */
export function coreExportBuildSpec(repoRoot, buildDirectory) {
  const root = path.resolve(repoRoot);
  const buildDir = path.resolve(buildDirectory);
  const output = path.join(buildDir, 'core-export.exe');
  return {
    command: 'cl.exe',
    cwd: buildDir,
    output,
    args: [
      '/nologo', '/std:c++17', '/EHsc', '/utf-8', '/MD', '/Zi', '/Od', '/W3',
      `/I${path.join(root, 'src')}`,
      `/Fe:${output}`,
      `/Fd:${path.join(buildDir, 'core-export.pdb')}`,
      path.join(root, exporterSource),
      ...CORE_SOURCES.map(source => path.join(root, source)),
      '/link', '/INCREMENTAL:NO',
    ],
    inputs: [exporterSource, ...CORE_SOURCES, ...CORE_HEADERS, ...CORE_TEMPLATES],
    instructions: '先核对当前 CMakeCache 的 MSVC x64 路径，载入对应 vcvars64；创建工具自己的忽略构建目录，再按本规格编译。游戏缓存及 DLL 保持不变。',
  };
}

if (process.argv[1] && path.resolve(process.argv[1]) === fileURLToPath(import.meta.url)) {
  const root = process.argv[2] || fileURLToPath(new URL('../../../', import.meta.url));
  const buildDir = process.argv[3] || path.join(root, 'tools/content-studio/.cache/model-export');
  process.stdout.write(`${JSON.stringify(coreExportBuildSpec(root, buildDir), null, 2)}\n`);
}
