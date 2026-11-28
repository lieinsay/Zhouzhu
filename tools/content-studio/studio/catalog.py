"""只读导入游戏 C++ 字面量表。遇到未知表达式或结构变化立即报错。"""
import argparse
import hashlib
import json
import re
import sys
from dataclasses import dataclass
from pathlib import Path

SOURCE_PATHS = [
    'src/items/crops.cpp', 'src/items/crops.h', 'src/items/recipes.cpp', 'src/items/recipes.h',
    'src/placement/placeables.cpp', 'src/placement/placeables.h', 'src/construction/build_pieces.cpp', 'src/construction/build_pieces.h',
    'src/construction/buildings.cpp', 'src/construction/buildings.h', 'src/ships/ship_layout.cpp', 'src/ships/ship_layout.h',
    'src/resources/deposit_kinds.cpp', 'src/resources/deposit_kinds.h', 'src/construction/building_parts.h',
]
NUMBER = (int, float)
RELOCATED_INCLUDES = {
    'src/placement/placeables.cpp': ('items/crops.h',),
    'src/placement/placeables.h': ('items/item_slots.h', 'items/recipes.h', 'ships/wild_landing.h'),
    'src/construction/build_pieces.h': ('ships/wild_landing.h',),
    'src/resources/deposit_kinds.cpp': ('items/crops.h',),
}


@dataclass
class Node:
    value: object
    pos: int


class Parser:
    def __init__(self, text, path, at):
        self.text, self.path, self.at = text, path, at

    def error(self, message):
        line = self.text.count('\n', 0, self.at) + 1
        raise ValueError(f'{self.path}:{line}：{message}')

    def skip(self):
        while self.at < len(self.text):
            rest = self.text[self.at:]
            match = re.match(r'[\s\ufeff]+', rest)
            if match:
                self.at += len(match[0])
            elif rest.startswith('//'):
                end = self.text.find('\n', self.at)
                self.at = len(self.text) if end < 0 else end
            elif rest.startswith('/*'):
                end = self.text.find('*/', self.at + 2)
                if end < 0:
                    self.error('未结束的注释')
                self.at = end + 2
            else:
                return

    def value(self):
        self.skip()
        pos = self.at
        rest = self.text[pos:]
        if rest.startswith('{'):
            self.at += 1
            values = []
            self.skip()
            while self.at < len(self.text) and self.text[self.at] != '}':
                values.append(self.value())
                self.skip()
                if self.at < len(self.text) and self.text[self.at] == '}':
                    break
                if self.at >= len(self.text) or self.text[self.at] != ',':
                    self.error('初始化器缺少逗号，或使用了尚不支持的表达式')
                self.at += 1
                self.skip()
            if self.at >= len(self.text):
                self.error('未结束的初始化列表')
            self.at += 1
            return Node(values, pos)
        if rest.startswith('"'):
            self.at += 1
            result = ''
            escapes = {'"': '"', '\\': '\\', 'n': '\n', 'r': '\r', 't': '\t'}
            while self.at < len(self.text):
                char = self.text[self.at]
                self.at += 1
                if char == '"':
                    return Node(result, pos)
                if char == '\\':
                    char = self.text[self.at:self.at + 1]
                    self.at += 1
                    if char not in escapes:
                        self.error(f'尚不支持字符串转义 \\{char}')
                    result += escapes[char]
                elif char in '\r\n':
                    self.error('字符串中出现未转义换行')
                else:
                    result += char
            self.error('未结束的字符串')
        number = re.match(r'[+-]?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?[fF]?\b', rest)
        if number:
            self.at += len(number[0])
            value = float(number[0].rstrip('fF'))
            return Node(int(value) if value.is_integer() else value, pos)
        identifier = re.match(r'[A-Za-z_]\w*(?:::[A-Za-z_]\w*)*', rest)
        if identifier:
            word = identifier[0]
            self.at += len(word)
            if word == 'int':
                self.skip()
                if self.text[self.at:self.at + 1] != '(':
                    self.error('仅支持 int(枚举值)')
                self.at += 1
                inner = self.value()
                self.skip()
                if self.text[self.at:self.at + 1] != ')':
                    self.error('未结束的 int 转换')
                self.at += 1
                return Node(inner.value, pos)
            if word in ('true', 'false', 'nullptr'):
                return Node({'true': True, 'false': False, 'nullptr': None}[word], pos)
            if '::' in word:
                return Node({'enum': word}, pos)
        self.error(f'尚不支持的初始化器：{rest[:50]}')


def parse_initializer(text, declaration, path='source.cpp'):
    match = re.search(r'\b' + re.escape(declaration) + r'\s*\[\s*\]\s*=\s*', text)
    if not match:
        raise ValueError(f'{path}：找不到初始化表 {declaration}')
    parser = Parser(text, path, match.end())
    node = parser.value()
    parser.skip()
    if text[parser.at:parser.at + 1] != ';' or not isinstance(node.value, list):
        parser.error('数组声明格式不受支持')
    return node.value


def fields(node, counts, path):
    if not isinstance(node.value, list) or len(node.value) not in counts:
        raise ValueError(f'{path}：初始化行字段数错误（期望 {"/".join(map(str, counts))}）')
    return [value.value for value in node.value]


def enum(value, name, path):
    if not isinstance(value, dict) or not value.get('enum', '').startswith(name + '::'):
        raise ValueError(f'{path}：期望 {name} 枚举')
    return value['enum'][len(name) + 2:]


def literal(value, expected, path):
    types = expected if isinstance(expected, tuple) else (expected,)
    if type(value) not in types:
        raise ValueError(f'{path}：期望 {" / ".join(kind.__name__ for kind in types)} 字面量')
    return value


def enum_values(text, name, path):
    match = re.search(r'enum\s+class\s+' + name + r'\b[^{}]*\{([\s\S]*?)\}', text)
    if not match:
        raise ValueError(f'{path}：找不到枚举 {name}')
    body = re.sub(r'//[^\n]*|/\*[\s\S]*?\*/', '', match[1])
    values = [word.strip() for word in body.split(',') if word.strip()]
    if any(not re.fullmatch(r'[A-Z][A-Z_]*', word) for word in values):
        raise ValueError(f'{path}：{name} 的枚举声明格式尚不支持')
    return [word for word in values if word != 'COUNT']


def load_catalog(repository_root):
    return load_catalog_with_legacy_sources(repository_root)[0]


def load_catalog_with_legacy_sources(repository_root):
    source, hashes, legacy_hashes = {}, [], []
    for path in SOURCE_PATHS:
        raw = (Path(repository_root) / path).read_bytes()
        try:
            source[path] = raw.decode('utf-8')
        except UnicodeDecodeError as error:
            raise ValueError(f'{path}：源码不是完整有效的 UTF-8') from error
        hashes.append({'path': path, 'sha256': hashlib.sha256(raw).hexdigest()})
        # 只还原这次迁移改过的 include，源码其余字节仍参与旧草稿的漂移校验。
        legacy = raw
        for header in RELOCATED_INCLUDES.get(path, ()):
            old_header = header.rsplit('/', 1)[-1]
            legacy = legacy.replace(f'\n#include "{header}"'.encode(), f'\n#include "{old_header}"'.encode(), 1)
        legacy_hashes.append({'path': f'src/{Path(path).name}', 'sha256': hashlib.sha256(legacy).hexdigest()})
    if not re.search(r'int\s+levels\s*=\s*1\s*;', source['src/construction/buildings.h']) or not re.search(r'bool\s+house\s*=\s*true\s*;', source['src/construction/buildings.h']):
        raise ValueError('src/construction/buildings.h：BuildingDef 默认字段已变化，请更新导入器后再读取省略字段的行')

    def rows(path, declaration, count, columns, defaults=()):
        result = []
        for node in parse_initializer(source[path], declaration, path):
            line = source[path].count('\n', 0, node.pos) + 1
            location = f'{path}:{line}'
            values = fields(node, count, location)
            values.extend(defaults[len(values) - min(count):])
            row = {}
            for (key, expected), value in zip(columns, values):
                field_path = f'{location} {key}'
                row[key] = enum(value, expected, field_path) if isinstance(expected, str) else literal(value, expected, field_path)
            row['source'] = {'path': path, 'line': line}
            result.append(row)
        return result

    catalog = {'schemaVersion': 1}
    color = [('r', NUMBER), ('g', NUMBER), ('b', NUMBER)]
    catalog['items'] = rows('src/items/crops.cpp', 'ITEMS', [6], [('id', str), ('name', str), ('stack', NUMBER), *color])
    for row in catalog['items']:
        row['color'] = [row.pop(key) for key in ('r', 'g', 'b')]
    catalog['recipes'] = rows('src/items/recipes.cpp', 'RECIPES', [5], [
        ('id', str), ('product', str), ('yield', NUMBER), ('station', 'Station'), ('ingredients', list),
    ])
    for row in catalog['recipes']:
        path = f"{row['source']['path']}:{row['source']['line']} 配方材料"
        ingredients = []
        for node in row['ingredients']:
            item, count = fields(node, [2], path)
            ingredients.append({'item': literal(item, str, path), 'count': literal(count, NUMBER, path)})
        row['ingredients'] = ingredients
    catalog['props'] = rows('src/placement/placeables.cpp', 'PROPS', [8], [
        ('item', str), ('width', NUMBER), ('depth', NUMBER), ('height', NUMBER), ('look', 'PropLook'),
        ('slots', NUMBER), ('station', (int, dict)), ('light_m', NUMBER),
    ])
    for row in catalog['props']:
        row['id'] = row['item']
        row['station'] = None if row['station'] == -1 else enum(row['station'], 'Station', '可放置物')
    catalog['pieces'] = rows('src/construction/build_pieces.cpp', 'pieces::DEFS', [4], [
        ('item', str), ('role', 'PieceRole'), ('slot', 'PieceSlot'), ('material', 'PartMaterial'),
    ])
    for row in catalog['pieces']:
        row['id'] = row['item']
    catalog['buildings'] = rows('src/construction/buildings.cpp', 'DEFS', [7, 8, 9], [
        ('id', str), ('name', str), ('width_m', NUMBER), ('depth_m', NUMBER), ('plinth_m', NUMBER),
        ('wall_m', NUMBER), ('roof_m', NUMBER), ('levels', NUMBER), ('house', bool),
    ], defaults=(1, True))
    catalog['modules'] = rows('src/ships/ship_layout.cpp', 'DEFS', [18], [
        ('kind', 'ModuleKind'), ('id', str), ('name', str), ('size_x', NUMBER), ('size_y', NUMBER), ('size_z', NUMBER),
        ('mass', NUMBER), ('thrust', NUMBER), ('bay', NUMBER), ('cargo_deck', bool), ('top_only', bool), ('bottom_only', bool),
        ('max_count', NUMBER), ('required', (str, type(None))), ('removable', bool), ('enterable', bool), ('furnish', bool), ('look', 'ModuleLook'),
    ])
    catalog['deposits'] = rows('src/resources/deposit_kinds.cpp', 'KINDS', [13], [
        ('key', str), ('name', str), ('form', 'DepositForm'), ('site', str), ('verb', str), ('product', str),
        ('gather_s', NUMBER), ('base_stock', NUMBER), ('refill_hours', NUMBER), ('look', 'DepositLook'), *color,
    ])
    catalog['scatters'] = rows('src/resources/deposit_kinds.cpp', 'SCATTER', [13], [
        ('key', str), ('name', str), ('verb', str), ('product', str), ('gather_s', NUMBER), ('yield', NUMBER), ('refill_hours', NUMBER),
        ('look', 'ScatterLook'), ('solid', bool), ('radius', NUMBER), *color,
    ])
    for collection in ('deposits', 'scatters'):
        for row in catalog[collection]:
            row['id'] = row['key']
            row['color'] = [row.pop(key) for key in ('r', 'g', 'b')]
    catalog['tools'] = rows('src/items/crops.cpp', 'TOOLS', [3], [('item', str), ('products', str), ('speed', NUMBER)])
    for row in catalog['tools']:
        row['id'], row['products'] = row['item'], row['products'].split(',')
    catalog['crops'] = rows('src/items/crops.cpp', 'CROPS', [6], [
        ('id', str), ('name', str), ('seed', str), ('product', str), ('grow_factor', NUMBER), ('yield', NUMBER),
    ])
    catalog['stations'] = [{'id': key, 'name': name} for key, name in [('HAND', '随身'), ('WORKBENCH', '工作台'), ('KILN', '窑')]]
    deposit_path = 'src/resources/deposit_kinds.cpp'
    ores = rows(deposit_path, 'ORES', [2], [('subtype', str), ('item', str)])
    for row in ores:
        del row['source']
    raw_items = [literal(node.value, str, deposit_path + ' RAW_ITEMS') for node in parse_initializer(source[deposit_path], 'RAW_ITEMS', deposit_path)]
    products = {row['product'] for row in catalog['recipes']}
    specs = [('Station', 'src/items/recipes.h'), ('PropLook', 'src/placement/placeables.h'), ('PieceRole', 'src/construction/build_pieces.h'), ('PieceSlot', 'src/construction/build_pieces.h'), ('PartMaterial', 'src/construction/building_parts.h'), ('ModuleKind', 'src/ships/ship_layout.h'), ('ModuleLook', 'src/ships/ship_layout.h'), ('DepositForm', 'src/resources/deposit_kinds.h'), ('DepositLook', 'src/resources/deposit_kinds.h'), ('ScatterLook', 'src/resources/deposit_kinds.h')]
    catalog['meta'] = {
        'sources': hashes, 'rawItems': raw_items,
        'externalItems': [row['id'] for row in catalog['items'] if row['id'] not in products],
        'ores': ores, 'enums': {name: enum_values(source[path], name, path) for name, path in specs},
        'notes': ['直接导入当前 C++ 常量表；工具草稿不会被游戏加载。', '资源点的空 product 可能表示地标或由既有子类规则决定；工具不补猜采集产物。', 'externalItems 是基线中无制作配方的物品入口（采集、耕作、贸易、改地形等），不表示每样都可野外采集。', '新增 enum、机械行为、船模块类型及资源子类还需要游戏代码实现；草稿仅表达提案。'],
    }
    return catalog, legacy_hashes


def main():
    parser = argparse.ArgumentParser(description='从 C++ 源码读取工坊目录并输出 JSON')
    parser.add_argument('repository_root', type=Path)
    args = parser.parse_args()
    try:
        catalog = json.dumps(load_catalog(args.repository_root), ensure_ascii=False, allow_nan=False)
    except (OSError, ValueError) as error:
        print(f'读取游戏内容目录失败：{error}', file=sys.stderr)
        return 1
    print(catalog)
    return 0


if __name__ == '__main__':
    sys.exit(main())
