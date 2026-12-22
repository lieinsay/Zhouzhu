# 舟渚资产台（Asset Hub）

面向日常开发的统一本地资产管理工具，一站式管理 **2D 图片、PBR 材质、3D 模型、音频**，零外部依赖、零命令行操作、不干扰 C++ 编译与水系统开发。

## 启动方式

在项目根目录运行：

```powershell
# 仅本机访问
python tools/asset-hub/server.py --open

# 同时开启本机 + EasyTier 局域网访问（10.144.144.3，允许 10.144.144.0/24，如 10.144.144.2）
python tools/asset-hub/server.py --network-address 10.144.144.3 --allow-network 10.144.144.0/24
```

也可以直接双击运行 `tools/asset-hub/Start-AssetHub-LAN.cmd`。

### 首次开启局域网防火墙放行（管理员 PowerShell）

由于 EasyTier 网卡在 Windows 中默认属于 `Private` 网络配置，首次从 `10.144.144.2` 访问前需在**管理员 PowerShell** 运行一次放行脚本（仅放行本机 Python TCP 4180、限 `10.144.144.0/24` 来源）：

```powershell
powershell -ExecutionPolicy Bypass -File tools/asset-hub/allow-easytier-lan.ps1
```

默认访问地址：本机 <http://127.0.0.1:4180> / 局域网 <http://10.144.144.3:4180>（可通过 `--port` 调整端口）。仅依赖 Python 3.10+ 标准库（若安装了 Pillow 则自动读取图片像素尺寸与透明通道）。

## 核心用法（两页搞定）

1. **素材库（衣柜）**：
   - 把本地文件直接拖进浏览器窗口即可入库：
     - **2D 图片**：`.png / .jpg / .webp / .svg`（支持棋盘/白/灰/黑底与 32/48/64px 图标尺寸核对）。
     - **PBR 材质**：直接拖入 Poly Haven / ambientCG 下载的 `.zip` 压缩包，或一次拖入多张贴图（自动按文件名识别 `albedo / normal / roughness / metallic / ao / height`），网页内实时 3D 看材质球/立方体/地面平铺。
     - **3D 模型**：`.glb / .obj`（可同时拖入 `.blend` 附挂为可编辑工程源），内置 WebGL 旋转预览 + **1.7m 人形比例尺** + 线框切换。
     - **音频**：`.wav / .ogg / .mp3 / .flac`，内置波形点击跳转、循环试听、实时 dB 音量试听。
   - 顺手记录版权（`CC0 / 自制 / CC-BY / 仅占位`）与质量阶段（`临时占位 / 免费过渡 / 正式精修`）。

2. **游戏装配表（穿搭）**：
   - 自动发现游戏现有的材质、3D 模型与 2D 图标坑位，并预置水体/天气/脚步/劳作常用音频坑位；随时可点击「+ 新建坑位」。
   - 点开坑位从素材库挑选，或直接把文件拖到坑位卡片上一步入库并装配。
   - 右侧支持实时微调：
     - **3D 模型**：缩放（含厘米转米 `0.01×` 快捷按钮）、`0°/90°/180°/270°` 朝向、一键落地（`Y=0`）。
     - **PBR 材质**：世界平铺尺寸（米）、粗糙度微调、色调叠加。
     - **音频**：音量增益（dB）、循环开关、随机音高微扰、支持一个坑位绑定多个变体并「随机试听」。
   - 每次更换素材自动保存历史，随时一键切回旧版对比。

3. **同步到游戏**：
   - 点击右上角「同步到游戏」，先做一次版权体检，确认后只把当前已装配的文件干净导出到 `game/assets/manifest.json` 与自动生成的署名表 `game/assets/CREDITS.md`。
   - 如需立刻覆盖旧版 `game/art/bindings.json` / `model-bindings.json`，可在同步弹窗中手动勾选（会自动备份原文件，并完整保留人物骨骼 `gripPose` 与动画列表）。

## 目录边界

- `tools/asset-hub/library/` 与 `tools/asset-hub/workspace/` 已加入 `.gitignore`，原始素材与本地草稿不会污染 Git。
- 定向单元测试：`python -m unittest discover -s tools/asset-hub/tests -v`
