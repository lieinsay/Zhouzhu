---
name: zhouzhu-art-draft
description: 将用户选定的生成图片、Blender 源文件或 GLB 保存到《州渚》内容工坊的资产库，或整理已有的资产草稿。
---

# 归档资产文件

从 `tools/content-studio` 导入 `studio.asset_drafts.AssetDrafts`，用 `AssetDrafts(Path('tools/content-studio/workspace'))` 打开现有资产库（示例以仓库根为当前目录）。用 `snapshot()` 查草稿 ID；新建时用 `create({'name': ..., 'brief': ...})`。按草稿 ID 用 `import_path(asset_id, original_path)` 归档用户选定的 PNG、JPG、WebP、BLEND 或 GLB。核对返回记录并给出 `http://127.0.0.1:4176/asset-drafts.html?asset=<id>`，原文件保留。每座建筑可用独立草稿存参考图、可编辑源文件和游戏导出件。

已经确认的主参考图可以用 `select(asset_id, {'id': image_id})` 登记。只有用户指明草稿并要求删除时才用 `set_trashed(asset_id, True, {})`，它可以通过 `False` 恢复。资产制作与正式登记独立，项目流程见 `docs/CONTENT-STUDIO.md`。
