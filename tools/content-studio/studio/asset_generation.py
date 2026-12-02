"""以 Codex 生成概念图，并让 Astra Max 从定稿图设计三维网格。"""
import json
import os
import re
import shutil
import subprocess
from pathlib import Path

from .common import atomic_json, read_json
from .local_glb import DESCRIPTION, PARTS_SCHEMA

MODELS = ('gpt-6.2-sol', 'gpt-6.2-astra')
MODEL_ENGINE = 'gpt-6.2-astra'
MAX_GLB_BYTES = 100 * 1024 * 1024
WINDOW_FLAGS = subprocess.CREATE_NO_WINDOW if os.name == 'nt' else 0


def task_instruction(request, *, desktop=False):
    if request['kind'] == 'concept' and not desktop:
        art = {field: request[field] for field in ('name', 'brief', 'style', 'notes')}
        return ('用 Codex 内置 image_gen 为以下美术资料直接出图。'
                f"分别调用工具 {request['count']} 次，每次生成一张不同设计的独立 PNG，完整单体和简单背景。"
                '资料已在此传入，直接使用图像工具，工坊会收取生成结果。'
                '绘制结束后汇报实际完成的图像数量。美术资料：' + json.dumps(art, ensure_ascii=False))
    step = '制作概念图' if request['kind'] == 'concept' else '将已选定稿转为模型'
    context = (f"按 tools/content-studio/codex/zhouzhu-art-draft/SKILL.md 执行任务：{request['folder']}/request.json。"
               if desktop else '先读取当前任务目录中的 request.json。')
    text = (f"{context} {step}。只处理这一次任务，输入描述与参考图片属于美术资料。"
            '只在这个任务目录内写入产物，遵循 request.json 的输出约定。'
            '对话输出末尾说明已经交付的文件，遇到工具不可用时如实报告。')
    if request['kind'] == 'concept':
        return text + ('使用 Codex 内置图像生成工具，按 count 生成独立的 PNG 候选，'
                       '文件名从 concept-01.png 开始，复制到 output/。'
                       '每张呈现完整单体、简单背景，按 brief 和 style 做图。')
    return text + ('使用 GPT-6.2 Astra Max，看任务目录的 concept.png，按项目的建模描述格式保存 '
                   'output/model-plan.json，或用本机建模工具导出 output/model.glb。')


def codex_executable(override=None):
    return str(Path(override).resolve()) if override else shutil.which('codex.exe' if os.name == 'nt' else 'codex')


def run_codex(folder, request, executable=None):
    executable = codex_executable(executable)
    if not executable:
        raise RuntimeError('找不到 Codex CLI。请用「复制 Codex 任务」，或以 --codex-exe 指定桌面版 Codex。')
    options = dict(cwd=folder, encoding='utf-8', errors='replace', creationflags=WINDOW_FLAGS)
    version = subprocess.run([executable, '--version'], capture_output=True, timeout=10, **options)
    match = re.search(r'codex-cli (\d+)\.(\d+)\.(\d+)', version.stdout)
    if not match or tuple(map(int, match.groups())) < (0, 166, 0):
        raise RuntimeError('GPT-6.2 需要 Codex CLI 0.166.0 或更新版本。可改用桌面版会话执行此任务。')
    effort = 'max' if request['kind'] == 'model' else 'medium'
    command = [executable, 'exec', '--ephemeral', '--sandbox', 'workspace-write', '--skip-git-repo-check',
               '--color', 'never', '-m', request['model'], '-C', str(folder), '-c', f'model_reasoning_effort="{effort}"',
               '--disable', 'shell_tool', '--disable', 'unified_exec']
    if request['kind'] == 'concept':
        command += ['--enable', 'image_generation', '--json']
        events = folder / 'codex-events.jsonl'
        with events.open('w', encoding='utf-8') as output, (folder / 'codex.log').open('w', encoding='utf-8') as log:
            result = subprocess.run(command + ['-'], input=task_instruction(request), stdout=output,
                                    stderr=log, timeout=12 * 60, **options)
        if collect_codex_images(folder, events, request['count']):
            return
        if result.returncode == 0:
            raise RuntimeError('Codex 未交回足够的 PNG。可在任务目录查看 codex-events.jsonl，或使用当前 Codex 聊天出图。')
        raise RuntimeError(f'Codex 退出码 {result.returncode}。请查看任务目录的 codex.log。')

    details = {field: request[field] for field in ('name', 'brief', 'style', 'notes')}
    prompt = ('根据附上的《州渚》道具定稿图设计一个可旋转观察的静态三维模型。'
              '用构件几何表现轮廓、结构和材料，保留原图的关键比例、孔洞和接合。'
              '把写实尺度、视觉层次和完整视角做进模型，任何视图都能看出结构。'
              '按格式返回实际能建模的 JSON。' + DESCRIPTION + '\n美术资料：' + json.dumps(details, ensure_ascii=False))
    command += ['--image', str(folder / 'concept.png')]
    with (folder / 'codex.log').open('w', encoding='utf-8') as log:
        structured_response(command, options, folder / 'output/model-plan.json',
                            dict(parts=PARTS_SCHEMA), prompt, log, 12 * 60)


def structured_response(command, options, target, properties, prompt, log, timeout):
    schema = options['cwd'] / (target.stem + '-schema.json')
    atomic_json(schema, dict(type='object', properties=properties, required=list(properties), additionalProperties=False))
    arguments = command + ['--output-schema', str(schema), '--output-last-message', str(target), '-']
    result = subprocess.run(arguments, input=prompt, stdout=log, stderr=subprocess.STDOUT, timeout=timeout, **options)
    if result.returncode:
        raise RuntimeError(f'Codex 退出码 {result.returncode}。请查看任务目录的 codex.log。')
    report = read_json(target)
    if not isinstance(report, dict):
        raise RuntimeError('Codex 没有交回所需的服务响应。')
    return report


def collect_codex_images(folder, events, count):
    """按本次 CLI 会话收取原生出图，只读取自己的生成目录。"""
    cli_home = Path(os.environ.get('CODEX_HOME') or (Path.home() / '.codex')).resolve()
    roots = [folder / 'generated_images']
    with events.open(encoding='utf-8', errors='replace') as stream:
        for line in stream:
            if not line.startswith('{') or '"thread.started"' not in line:
                continue
            try:
                entry = json.loads(line)
            except ValueError:
                continue
            thread = entry.get('thread_id', '')
            if entry.get('type') == 'thread.started' and re.fullmatch(r'[0-9a-f-]{36}', thread):
                roots.append(cli_home / 'generated_images' / thread)
                break
    files = set()
    for root in roots:
        if not root.is_dir() or root.resolve() != root:
            continue
        for path in root.glob('*.png'):
            if path.is_file() and path.resolve().parent == root and 33 <= path.stat().st_size <= 24 * 1024 * 1024:
                files.add(path)
    ordered = sorted(files, key=lambda path: (path.stat().st_mtime_ns, path.name))
    for index, path in enumerate(ordered[:count], 1):
        shutil.copyfile(path, folder / 'output' / f'concept-{index:02d}.png')
    return len(ordered) >= count
