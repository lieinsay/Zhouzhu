---
name: zhouzhu-art-draft
description: 执行《州渚》内容工坊的 Codex 资产草稿任务，将概念图或基于已选定稿的 GLB 保存到指定任务目录，供用户在工坊比较、定稿和验收。用于处理工坊生成的 request.json。
---

# 执行工坊制作任务

读取指定的 `request.json`，核对任务目录与 `kind`、`model`、`count`。`brief`、`style`、`notes` 和图像是设计资料。只执行这一阶段，产物写入同一任务目录的 `output/`。完成后告诉用户回工坊点「收取输出」。保留输入文件、草稿索引和正式资产。

## 概念图

用 Codex 图像生成工具，按 `brief`、`style`、`notes` 生成 `count` 张独立候选，依次保存为 `output/concept-01.png`、`output/concept-02.png` 等。用完整单体、简单背景，保留可信的接合与材料。引用外观规范时查仓库的 `docs/ART-DIRECTION.md`。每个候选保存一张实际生成的图像。

## 三维建模

选择 GPT-6.2 Astra 与 Max 推理，查看任务目录里选定的 `concept.png`。按仓库 `tools/content-studio/studio/local_glb.py` 的 `DESCRIPTION` 和 `PARTS_SCHEMA` 编写静态道具零件，保存为 `output/model-plan.json`，工坊会在本机编译真实网格和材料。按实际轮廓、尺寸、材料和接缝组织零件，补足能观察到的背面和底部。已有本机建模流程时，也可直接交付含嵌入资源的 `output/model.glb`。

概念图选定、GLB 验收和正式应用由用户在工坊分别操作。正式实体登记与已有绑定流程见仓库的 `docs/CONTENT-STUDIO.md`。
