"""Generates GUIParamTemplatesData.cpp: the init params every type of object / instance has, with default values.

usage: python generate_param_templates.py <directory with the extracted .gui files> [output.cpp]

The list of a type is not always the same in the game's files, but what decides about it is (no exception in the files of MHW):
  header.attr & 2 ("3D" file)   RotationX/Y/Z instead of Rotation, no Mask / Alignment / ResolutionAdjust, SclZ next to SclX,
                                Foundation + Billboard for the instances that have a Mask in 2D files, GBuffer params of materials
  ColorControl                  ColorScale + AmbientColor if it is SCALING (0), Saturation if ATTRIBUTE (1), nothing if NONE (2)
  Mask (objects)                ScissorSize if it is ALPHA (3) or ALPHA_ADD (6)
  vertex colors                 one of VertexColor | Left + Right | Up + Down | LB + LT + RB + RT | VertexRGB + VertexAlpha
  text color                    one of FontStyleId + Alpha | Color | RGB + Alpha
The script checks that these rules give the list of every object and instance it reads and fails if they don't.

Objects have their params sorted by name (nearly always), instances in an order that depends on the type.
Defaults are the most common value, except where that would be arbitrary: position, rotation, scale and priority are neutral,
colors white, references to other entries of the file "none" (-1).
"""
import collections
import pathlib
import re
import struct
import sys

PARAM_TYPES = ['UNKNOWN', 'INT', 'FLOAT', 'BOOL', 'VECTOR', 'RESOURCE', 'STRING', 'TEXTURE', 'FONT', 'MESSAGE', 'VARIABLE',
               'ANIMATION', 'EVENT', 'GUIRESOURCE', 'FONT_FILTER', 'ANIMEVENT', 'SEQUENCE', 'INIT_BOOL', 'INIT_INT',
               'GENERALRESOURCE', 'INIT_INT32']

ONLY_2D = {'Rotation', 'Mask', 'Alignment', 'ResolutionAdjust'}
VERTEX_COLORS = [{'VertexColor'}, {'VertexColorLeft', 'VertexColorRight'}, {'VertexColorUp', 'VertexColorDown'},
                 {'VertexColorLB', 'VertexColorLT', 'VertexColorRB', 'VertexColorRT'}, {'VertexRGB', 'VertexAlpha'}]
TEXT_COLORS = [{'FontStyleId', 'Alpha'}, {'Color'}, {'RGB', 'Alpha'}]
WHITE = (255.0, 255.0, 255.0, 255.0)

# Params that hold the ID of an instance of the file or of an object of an animation
ID_PARAM = re.compile(r'(InstID(\[\d\])?|ObjID|CursorID|GaugeID|SyncListID|ChildItemGridId|ChildNewMarkId|ChildAnimCursorEffectID)$')

Entry = collections.namedtuple('Entry', 'file type is_object is_3d params')  # params: [(name, type, value)]


def object_types(header):
    text = header.read_text(encoding='utf-8')
    text = text[text.index('enum class ObjectType'):text.index('enum class FlowType')]
    return {int(value, 0): name for name, value in re.findall(r'^\s+(c\w+)\s*=\s*(\w+)', text, re.M)}


def read_entries(path, types):
    data = path.read_bytes()
    if data[:4] != b'GUI\0' or struct.unpack_from('<I', data, 4)[0] != 144150:
        return

    attr, = struct.unpack_from('<I', data, 12)
    counts = struct.unpack_from('<33I', data, 24)
    offsets = struct.unpack_from('<34Q', data, 160)
    object_num, init_param_num, instance_num = counts[6], counts[8], counts[11]
    object_offset, init_param_offset, instance_offset = offsets[3], offsets[5], offsets[7]
    string_offset, value8_offset, value32_offset, value128_offset = offsets[25], offsets[27], offsets[28], offsets[29]

    def string(offset):
        start = string_offset + offset
        return data[start:data.index(b'\0', start)].decode('utf-8', 'replace')

    def value(kind, offset):
        if kind == 'BOOL':
            return data[value8_offset + offset]
        if kind in ('INIT_BOOL', 'INIT_INT'):
            return struct.unpack('<i', struct.pack('<I', offset & 0xFFFFFFFF))[0]
        if kind == 'FLOAT':
            return struct.unpack_from('<f', data, value32_offset + offset)[0]
        if kind == 'VECTOR':
            return struct.unpack_from('<4f', data, value128_offset + offset)
        if kind in ('STRING', 'ANIMEVENT', 'UNKNOWN'):
            raise SystemExit(f'{path}: init param of type {kind}, the template table has no such values')
        return struct.unpack_from('<i', data, value32_offset + offset)[0]

    params = []
    for i in range(init_param_num):
        kind, _, name, offset = struct.unpack_from('<BB14xQq', data, init_param_offset + i * 32)
        params.append((string(name), PARAM_TYPES[kind], value(PARAM_TYPES[kind], offset)))

    for i in range(object_num):
        _, count, _, _, _, _, _, kind, _, first, _, _ = struct.unpack_from('<IBBHiiQIIQQq', data, object_offset + i * 56)
        yield Entry(path, types[kind], True, bool(attr & 2), params[first:first + count])

    for i in range(instance_num):
        _, _, _, _, count, _, _, kind, _, first, _ = struct.unpack_from('<IIiiIIQIIQq', data, instance_offset + i * 56)
        yield Entry(path, types[kind], False, bool(attr & 2), params[first:first + count])


def merge_order(lists):
    """One list with the names of all, in an order that fits them (as far as they agree)"""
    result = []
    for names in sorted(lists, key=len, reverse=True):
        position = 0
        for name in names:
            if name in result:
                position = result.index(name) + 1
            else:
                result.insert(position, name)
                position += 1
    return result


def insert_after(names, anchor, added):
    position = names.index(anchor) + 1
    for name in added:
        if name in names:
            position = names.index(name) + 1
        else:
            names.insert(position, name)
            position += 1


def full_list(entries):
    """Every param the type can have, also those of variants that aren't in the game's files (a 3D slider for example)"""
    names = merge_order({tuple(name for name, _, _ in e.params) for e in entries})
    is_object = entries[0].is_object

    if 'Rotation' in names:
        insert_after(names, 'Rotation', (['SclZ'] if 'SclX' in names else []) + ['RotationX', 'RotationY', 'RotationZ'])
    if 'ColorControl' in names:
        insert_after(names, 'ColorControl', ['ColorScale', 'AmbientColor', 'Saturation'])
    if 'Mask' in names:
        insert_after(names, 'Mask', ['ScissorSize'] if is_object else ['Foundation', 'Billboard'])
    for variants in (VERTEX_COLORS if 'VertexColor' in names else [], TEXT_COLORS if 'FontStyleId' in names else []):
        for name in sorted(set().union(*variants)):
            if name not in names:
                names.append(name)

    return sorted(names) if is_object else names


def condition(name, is_object, only_3d):
    """(2D / 3D, group, variants of the group that have the param)"""
    dimension = 'Only2D' if name in ONLY_2D else 'Only3D' if name in only_3d else 'Any'

    if name in ('ColorScale', 'AmbientColor'):
        return dimension, 'ColorControl', {0}
    if name == 'Saturation':
        return dimension, 'ColorControl', {1}
    if name == 'ScissorSize' and is_object:
        return dimension, 'Mask', {3, 6}

    for group, variants in (('VertexColor', VERTEX_COLORS), ('TextColor', TEXT_COLORS)):
        if any(name in v for v in variants):
            return dimension, group, {i for i, v in enumerate(variants) if name in v}

    return dimension, None, set()


def expected_params(names, conditions, entry):
    actual = {name: value for name, _, value in entry.params}
    variants = {'ColorControl': actual.get('ColorControl'), 'Mask': actual.get('Mask')}
    for group, sets in (('VertexColor', VERTEX_COLORS), ('TextColor', TEXT_COLORS)):
        everything = set().union(*sets)
        variants[group] = next((i for i, s in enumerate(sets) if s == everything & set(actual)), None)

    result = []
    for name in names:
        dimension, group, allowed = conditions[name]
        if dimension != 'Any' and (dimension == 'Only3D') != entry.is_3d:
            continue
        if group is None or variants[group] in allowed:
            result.append(name)
    return result


def default_value(name, kind, values):
    if name in ('PosX', 'PosY', 'PosZ', 'Rotation', 'RotationX', 'RotationY', 'RotationZ', 'Saturation'):
        return 0.0
    if name in ('SclX', 'SclY', 'SclZ'):
        return 1.0
    if name == 'Priority':
        return 0
    if name in ('Color', 'RGB') or (kind == 'VECTOR' and name.startswith('Vertex')):
        return WHITE
    if kind in ('TEXTURE', 'GUIRESOURCE', 'GENERALRESOURCE', 'ANIMATION') or ID_PARAM.search(name):
        return -1
    if kind == 'FONT_FILTER':
        # small IDs are font filters of the file, big ones (0x10000xx) belong to the game
        values = collections.Counter({v: n for v, n in values.items() if v == -1 or v >= 0x1000000})

    return min(values.items(), key=lambda item: (-item[1], item[0]))[0]


def number(value):
    text = repr(struct.unpack('<f', struct.pack('<f', value))[0])
    short = f'{value:.7g}'
    if struct.pack('<f', float(short)) == struct.pack('<f', value):
        text = short
    return text + ('f' if '.' in text or 'e' in text else '.0f')


def cpp_param(name, kind, default, cond):
    dimension, group, allowed = cond
    if kind == 'VECTOR':
        text = f'vector("{name}", {", ".join(number(v) for v in default)})'
    elif kind == 'FLOAT':
        text = f'number("{name}", {number(default)})'
    else:
        text = f'value(ParamType::{kind}, "{name}", {default})'

    if dimension != 'Any':
        text += '.only_3d()' if dimension == 'Only3D' else '.only_2d()'
    if group:
        text += f'.when(GUIParamGroup::{group}, {{ {", ".join(map(str, sorted(allowed)))} }})'
    return f'    {text},\n'


def main():
    if len(sys.argv) < 2:
        raise SystemExit(__doc__)

    root = pathlib.Path(__file__).resolve().parent.parent
    types = object_types(root / 'GUITypes.h')
    files = sorted(pathlib.Path(sys.argv[1]).rglob('*.gui'))
    entries = collections.defaultdict(list)
    for file in files:
        for entry in read_entries(file, types):
            entries[entry.type].append(entry)

    out = ['#include "pch.h"\n#include "GUIParamTemplates.h"\n\n'
           '// Generated by data/generate_param_templates.py, don\'t edit. See there for where the lists and defaults come from.\n\n'
           'namespace {\n\nusing namespace gui_param_templates;\n']
    table = []
    wrong_order = checked = 0
    failures = []

    # Types and values of params a type can have but never has in the game's files come from the other types
    common_kinds, common_values = {}, collections.defaultdict(collections.Counter)
    for list_ in entries.values():
        for entry in list_:
            for name, kind, value in entry.params:
                common_kinds[name] = kind
                common_values[name][value] += 1

    for type_name in sorted(entries):
        list_ = entries[type_name]
        names = full_list(list_)
        in_2d = {name for e in list_ if not e.is_3d for name, _, _ in e.params}
        in_3d = {name for e in list_ if e.is_3d for name, _, _ in e.params}
        only_3d = {'RotationX', 'RotationY', 'RotationZ', 'SclZ', 'Foundation', 'Billboard'}
        only_3d |= {name for name in in_3d - in_2d if name.startswith('GBuffer')}
        conditions = {name: condition(name, list_[0].is_object, only_3d) for name in names}

        for entry in list_:
            actual = [name for name, _, _ in entry.params]
            expected = expected_params(names, conditions, entry)
            checked += 1
            wrong_order += actual != expected
            if sorted(actual) != sorted(expected) or (not entry.is_object and actual != expected):
                failures.append(f'{entry.file}: {type_name} has {actual}, the rules say {expected}')

        kinds, values = {}, collections.defaultdict(collections.Counter)
        for entry in list_:
            for name, kind, value in entry.params:
                if kinds.setdefault(name, kind) != kind:
                    failures.append(f'{entry.file}: {type_name}.{name} is a {kind}, elsewhere a {kinds[name]}')
                values[name][value] += 1

        out.append(f'\n// {len(list_)} in the game\'s files\nconstexpr GUIParamTemplate {type_name}[] = {{\n' if names else '')
        for name in names:
            kind = kinds.get(name, common_kinds[name])
            out.append(cpp_param(name, kind, default_value(name, kind, values.get(name) or common_values[name]), conditions[name]))
        if names:
            out.append('};\n')
        table.append(f'    case ObjectType::{type_name}: return {type_name if names else "std::span<const GUIParamTemplate>{}"};\n')

    if failures:
        raise SystemExit(f'{len(failures)} entries don\'t follow the rules:\n' + '\n'.join(failures[:10]))

    out.append('\n} // namespace\n\nstd::optional<std::span<const GUIParamTemplate>> get_param_templates(ObjectType type) {\n    switch (type) {\n')
    out.extend(table)
    out.append('    default: return std::nullopt;\n    }\n}\n')
    out.append('\nstd::span<const ObjectType> get_template_types() {\n    static constexpr ObjectType TYPES[] = {\n')
    out.extend(f'        ObjectType::{type_name},\n' for type_name in sorted(entries))
    out.append('    };\n\n    return TYPES;\n}\n')

    target = pathlib.Path(sys.argv[2]) if len(sys.argv) > 2 else root / 'GUIParamTemplatesData.cpp'
    target.write_text(''.join(out), encoding='utf-8', newline='\r\n')
    print(f'{len(files)} files, {checked} objects / instances of {len(entries)} types follow the rules '
          f'({wrong_order} objects have their params in another order) -> {target}')


if __name__ == '__main__':
    main()
