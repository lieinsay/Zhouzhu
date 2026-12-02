# 舟渚·内容工坊

给游戏开发人员使用的独立内容管理器。浏览当前 C++ 内容表，在草稿中新增、修改或移除物品、采集资源、合成配方、可放置设施、建筑构件与船体模块。游戏继续读取原有内容表，工具草稿不会自动生效。

在 Zhouzhu 项目根目录运行：

```powershell
python tools/content-studio/server.py
```

需要 Python 3.10 或更新版本（本机已验证 3.12），仅使用标准库，无需 pip 安装依赖。浏览器打开 <http://127.0.0.1:4176>；服务只监听本机。结束时在启动终端按 `Ctrl+C`。

在「正式美术资源 → Codex 资产草稿」打开 <http://127.0.0.1:4176/asset-drafts.html>。依次生成概念候选、选择定稿、使用 GPT-6.2 Astra Max 设计三维网格、本机导出 GLB 并旋转验收。自动运行使用本机已登录的 Codex CLI 0.166.0 以上。Windows 找不到桌面版 CLI 时，启动命令加 `--codex-exe "完整的 codex.exe 路径"`。也可以把工坊准备好的任务复制到当前 Codex 聊天，完成后点击「收取输出」。[流程详解](../../docs/CONTENT-STUDIO.md#codex-资产草稿)

本次已授权 Work VPN 网段 `10.8.0.0/24` 访问本机 `10.8.0.2`。同时保留本机入口时，启动命令为：

```powershell
python tools/content-studio/server.py --network-address 10.8.0.2 --allow-network 10.8.0.0/24
```

VPN 客户端打开 <http://10.8.0.2:4176>。工具仅额外绑定这个实际本机 IPv4，来源限制为上述网段，不监听其他网卡；两个入口共享同一份草稿和冲突检测，保存仍按各自页面的同源校验。省略这两个选项时仍仅供本机访问。Windows 防火墙须允许 Python 的 TCP 4176 入站，限定本机地址 `10.8.0.2` 和来源 `10.8.0.0/24`。

更新工具源码后，需要在原启动终端按 `Ctrl+C`，再运行上述命令；正在运行的 Python 服务不会自动重新加载源码。如果打开页面仍显示旧的「只允许同源页面写入草稿」错误，重启服务后刷新页面。

先在「合成配方」选一条现有配方，调整材料、产出或工作站，再保存草稿；在「变更审阅」核对差异，在「内容校验」检查引用与约束。也可以新建条目，或通过 JSON 导入、导出整份草稿。批次物料估算按选定配方计算直接用料与产出，不模拟背包、设施距离或实际合成。`Ctrl+S` 保存，`Ctrl+K` 或 `/` 聚焦搜索。

在「道具目录 → 缩略图库」查看逐项生成的道具图。选中定义后进入「外观与模型」，可以查看游戏源网格、选择模型、拖动旋转、滚轮缩放，并编辑缩放、旋转和偏移；也可以上传 OBJ 几何作为工具模型。采集源与库存物品实体会明确区分，游戏尚无独立模型的道具不会补造网格。外观配置仍只存工具草稿。

界面采用浅色工作台，定义清单与编辑标题的缩略图已放大，外观页大图为 240～260 像素。切换物品保留当前适用页签与清单滚动；保存保留输入焦点、选区和页面位置，刷新同一模型保留视角与线框。缩略图库可以按名称或 ID 搜索。

生成缩略图、提示词与指纹位于 `public/assets/thumbnails/` 和 `assets-source/`。服务启动和日常编辑使用 Python。可选的 Node 模型导出及前端测试会调用同一目录读取器，Windows 从 `PATH` 查找 `python`，其他平台查找 `python3`。正式模型快照由 `assets/art/model-library.json` 选定，早期仓库可使用 `public/assets/models/` 回退。重新导出运行 `node tools/content-studio/model-export/export-models.mjs`，需要本机已验证的 Rider MSVC/Godot 配置，通过独立无头项目生成待核验的新版本。

本机草稿存放在 `tools/content-studio/workspace/draft.json`，该目录不进 Git。多浏览器保存冲突或源码基线变化时，工具会提示，保留现有文件；先导出待保留的编辑，再重新读取并处理差异。源码漂移后可在「变更审阅 → 重置全部草稿」建立当前基线草稿，旧文件会自动备份在同目录。

工具测试命令（项目根目录）：

```powershell
python -m unittest discover -s tools/content-studio/test_python -v
```

完整使用说明、源码对应关系与边界见 [docs/CONTENT-STUDIO.md](../../docs/CONTENT-STUDIO.md)。

本机已为 Python 添加上述范围的防火墙放行。其他机器可在管理员 PowerShell 中运行 `tools/content-studio/allow-work-vpn.ps1`；它不会覆盖已有同名规则。Python 路径变更后需相应核对规则。

可选前端与模型开发检查：`node --test tools/content-studio/test/*.test.mjs`。这些开发脚本不属于服务器运行依赖。
