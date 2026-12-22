"""Tests of the commands that change the structure of a file: new, header, add, clone, delete.

    python test_structure.py --cli <mhw-gui-cli.exe> --chunk <extracted chunk directory> [--files N] [--jobs N] [--keep DIR]

The files of the chunk directory are only read. Exit code 0 if everything passes, else 1.
"""

import argparse
import collections
import concurrent.futures
import json
import pathlib
import random
import re
import subprocess
import sys
import tempfile
import traceback

INSTANCE_ID, FLOW_ID = 24, 28  # next free IDs in the header of a file, they don't go down again when something is deleted


class Failure(Exception):
    pass


def check(condition, message):
    if not condition:
        raise Failure(message)


class Cli:
    def __init__(self, exe):
        self.exe = str(exe)

    def run(self, *args):
        return subprocess.run([self.exe, *map(str, args)], capture_output=True, encoding='utf-8', errors='replace')

    def ok(self, *args):
        result = self.run(*args)
        check(result.returncode == 0, f'{" ".join(map(str, args))}: exit code {result.returncode}: {result.stderr.strip()[:400]}')
        return json.loads(result.stdout)

    def fails(self, output, expected, *args):
        """The command has to fail with an explanation, and without writing anything"""
        result = self.run(*args, '-o', output)
        text = ' '.join(map(str, args))
        check(result.returncode not in (0, 3) and result.returncode < 100, f'{text}: exit code {result.returncode}, expected an error')
        check(expected in result.stderr, f'{text}: "{expected}" is not in the message: {result.stderr.strip()[:400]}')
        check(not pathlib.Path(output).exists(), f'{text}: wrote a file in spite of the error')

    def validate(self, file):
        """The problems validate finds, without the infos"""
        result = self.run('validate', file, '--limit', 0, '--compact')
        check(result.returncode in (0, 4), f'validate {file}: {result.stderr.strip()[:400]}')
        return [p for p in json.loads(result.stdout)['files'][0]['problems'] if p['severity'] != 'info']

    def dump(self, file):
        return self.ok('dump', file, '--compact')


DANGLING = {'texture-missing', 'font-filter-missing', 'resource-missing', 'general-resource-missing', 'animation-missing', 'sequence-missing',
            'instance-missing', 'object-missing', 'reference-dangling'}


def check_dangling(cli, before, file, result):
    """The warnings of delete are the references that validate finds, and nothing else is wrong with the file"""
    problems = cli.validate(file)
    check(not any(p['severity'] == 'error' and p['code'] not in DANGLING for p in problems), f'errors after deleting: {problems[:3]}')
    if any(p['code'] in DANGLING for p in before):
        return  # not only the new ones
    places = sorted(p['place'] for p in problems if p['code'] in DANGLING)
    warned = sorted(re.split(r' \(|: ', w)[0] for w in result.get('warnings', []) if not w.startswith('The flow '))
    check(places == warned, f'dangling references: validate has {places[:8]}, delete {warned[:8]}')


def values(entry):
    return {p['name']: p['value'] for p in entry['initParams']}


def tree(table, index):
    """Indices of the entry and everything below it"""
    result, open_ = [], [index]
    while open_:
        i = open_.pop()
        check(0 <= i < len(table), f'index {i} is out of range')
        result.append(i)
        check(len(result) <= len(table), 'the children form a loop')
        child = table[i]['child']
        while child != -1:
            open_.append(child)
            child = table[child]['next']
            check(len(open_) <= len(table), 'the siblings form a loop')
    return result


def check_structure(d):
    """What is true for every file of the game"""
    owner = collections.Counter()
    sequence_owner = collections.Counter()
    for a in d['animations']:
        root = d['objects'][a['rootObjectIndex']]
        check(root['type'] == 'cGUIObjRoot' and root['name'] == a['name'] and root['id'] == 1 and root['next'] == -1, f'root of {a["name"]}')
        objects = tree(d['objects'], a['rootObjectIndex'])
        check(sorted(objects) == list(range(a['rootObjectIndex'], a['rootObjectIndex'] + a['objectCount'])), f'objects of {a["name"]}')
        check(len({d['objects'][i]['id'] for i in objects}) == len(objects), f'object IDs of {a["name"]}')
        owner.update(objects)
        drawable = sum(d['objects'][i]['type'] not in ('cGUIObjRoot', 'cGUIObjNull', 'cGUIObjHitRect') for i in objects)
        check(drawable == a['drawableObjectCount'], f'drawable objects of {a["name"]}')
        for i in objects:
            o = d['objects'][i]
            sequences = range(o['objectSequenceIndex'], o['objectSequenceIndex'] + a['sequenceCount'])
            sequence_owner.update(sequences)
            animated = set()
            for s in sequences:
                s = d['objectSequences'][s]
                animated |= {p['name'] for p in s['initParams']} | {p['name'] for p in s['params']}
            for p in o['initParams']:
                check(p.get('use', True) == (p['name'] in animated), f'use flag of {o["name"]}.{p["name"]}')
    check(len(owner) == len(d['objects']) and set(owner.values()) <= {1}, 'every object belongs to one animation')
    check(len(sequence_owner) == len(d['objectSequences']) and set(sequence_owner.values()) <= {1}, 'every object sequence belongs to one object')

    process = [f for f in d['flows'] if f['type'] == 'PROCESS']
    check(sorted(f['flowProcessIndex'] for f in process) == list(range(len(d['flowProcesses']))), 'flow processes')
    check(sum(f['type'] == 'START' for f in d['flows']) == 1, 'START flow')
    check(bool(process) == bool(d['instances']), 'PROCESS flows without instances or the other way round')
    for table in ('animations', 'instances', 'textures', 'resources', 'generalResources', 'flows'):
        check(len({x['id'] for x in d[table]}) == len(d[table]), f'IDs of the {table}')
    if d['instances']:
        start = d['header']['startInstanceIndex']
        reached = []
        while start != -1:
            reached += tree(d['instances'], start)
            start = d['instances'][start]['next']
        check(sorted(reached) == list(range(len(d['instances']))), 'every instance is reached from the start instance')


def same_bytes(a, b, ignore):
    a, b = bytearray(pathlib.Path(a).read_bytes()), bytearray(pathlib.Path(b).read_bytes())
    for start, end in [(16, 24), *((i, i + 4) for i in ignore)]:  # 16: time of saving
        a[start:end] = b[start:end] = bytes(end - start)
    return a == b


# ---------------------------------------------------------------------------------------------------------------------
# files from nothing
# ---------------------------------------------------------------------------------------------------------------------

OBJECT_TYPES = ['Null', 'ColorAdjust', 'ScissorMask', 'Texture', 'TextureSet', 'Polygon', 'Message', 'SizeAdjustMessage', 'Text',
                'ChildAnimationRoot', 'Effect', 'Material', 'HitRect']


def build_window(cli, directory, chunk, is_3d):
    f = directory / ('window3d.gui' if is_3d else 'window.gui')
    made = cli.ok('new', '-o', f, '--size', '1280x720', '--flows', 'in,main,out', *(['--3d'] if is_3d else []))
    check(made['is3D'] == is_3d and made['viewSize'] == [1280, 720] and [x['name'] for x in made['flows']] == ['in', 'main', 'out'], 'result of new')

    def add(*args):
        result = cli.ok('add', f, *args, '--in-place')
        d = cli.dump(f)
        check_structure(d)
        return result, d

    texture, d = add('texture', '--path', 'ui/common/tex/common00_ID', '--size', '512x256')
    entry = d['textures'][texture['index']]
    check(entry['path'] == 'ui\\common\\tex\\common00_ID' and entry['name'] == 'common00_ID' and entry['id'] == texture['id'] and
          entry['invSize'] == [1 / 512, 1 / 256] and entry['clamp'] == [0, 0, 1, 1], 'texture entry')
    child, d = add('animation', '--name', 'child')
    check([s['name'] for s in d['sequences'][-1:]] == ['DEFAULT'], 'sequence of a new animation')
    add('resource', '--path', 'ui/common/parts')
    add('general-resource', '--path', 'ui/effect/cursor')

    for t in OBJECT_TYPES:
        extra = []
        if t == 'Texture':
            extra = [f'Texture={texture["id"]}']
        elif t == 'TextureSet':
            extra = [f'Texture={texture["id"]}', '--quad', '-10,-20,30,40,0,0,64,32', '--quad=50,0,90,40,64,32,0,0', '--quad', '0,0,1,1,0,0,8,8']
        elif t == 'ChildAnimationRoot':
            extra = ['--child-animation', 'child']
        made, d = add('object', '--type', 'cGUIObj' + t, '--name', t, '--animation', 'main', *extra)
        o = d['objects'][made['index']]
        check((o['id'], o['name'], o['type']) == (made['id'], t, 'cGUIObj' + t), f'result of adding {t}')
        check(values(o) == made['params'], f'params of {t}')
        check(('Rotation' in made['params'], 'RotationX' in made['params']) != (is_3d, not is_3d) or 'PosX' not in made['params'], f'rotation of {t}')
        if t == 'Texture':
            check(made['params']['mTextureRect'] == [0, 0, 512, 256] and made['params']['Size'][:2] == [512, 256] and
                  set(made['derived']) == {'mTextureRect', 'Size'}, 'derived texture rect')
        if t == 'TextureSet':
            v = cli.ok('dump', f, '-s', 'vertices', '--compact')['vertices']
            y = -1 if is_3d else 1
            check(len(v) == (3 * 6 - 2) * 2, 'number of vertices')
            check(v[0][:2] == [-10, -20 * y] and v[6][:2] == [30, 40 * y] and v[1] == [.5 / 512, .5 / 256, 0, 0] and
                  v[7] == [63.5 / 512, 31.5 / 256, 1, 1] and v[8:10] == v[6:8] and v[10:12] == v[12:14], f'vertices {v[:14]}')
            check(v[13][:2] == [63.5 / 512, 31.5 / 256] and v[19][:2] == [.5 / 512, .5 / 256], 'flipped quad')

    # Every instance type the CLI knows
    message = cli.run('add', f, 'instance', '--type', '?', '--name', 'x', '--dry-run').stderr
    types = [t.strip() for t in message.split('the types are: ')[1].split('\n')[0].split(',')]
    check(len(types) > 10, 'instance types')
    for t in types:
        made, d = add('instance', '--type', t, '--name', t, *(['--animation', 'main'] if t == 'cGUIInstAnimation' else []))
        check(made['runsInFlows'] == ['in', 'main', 'out'] and made['parent'] == 0, f'result of adding {t}')
        check(values(d['instances'][made['index']]) == made['params'], f'params of {t}')

    made, d = add('instance', '--type', 'cGUIInstAnimation', '--name', 'only_main', '--animation', 'child', '--parent', '1', '--flows', 'main', 'PosX=-5.5', 'Visible=false')
    check(made['runsInFlows'] == ['main'] and made['params']['PosX'] == -5.5 and made['params']['Visible'] is False and
          made['params']['AnimationId'] == child['id'], 'options of a new instance')
    below, d = add('instance', '--type', 'cGUIInstNull', '--name', 'below', '--parent', made['index'])
    check(below['runsInFlows'] == ['main'], 'a new instance runs when its parent does')
    flow, d = add('flow', '--name', 'extra')
    check(flow['endCondition'] == 'FLOW_ANIMATION_END' and d['flows'][flow['index']]['name'] == 'extra', 'new flow')

    # Params that depend on others
    for name, args, there, gone in [
        ('scaled', ['ColorScale=2,2,2,1'], ['ColorScale', 'AmbientColor'], ['Saturation']),
        ('gray', ['Saturation=0.5'], ['Saturation'], ['ColorScale']),
        ('control', ['ColorControl=SCALING'], ['ColorScale'], ['Saturation']),
    ]:
        made, _ = add('instance', '--type', 'cGUIInstNull', '--name', name, *args)
        check(all(p in made['params'] for p in there) and not any(p in made['params'] for p in gone), f'params of {name}')
    made, _ = add('object', '--type', 'cGUIObjPolygon', '--name', 'gradient', '--parent', 0, 'VertexColorLeft=255,0,0,255')
    check('VertexColorRight' in made['params'] and 'VertexColor' not in made['params'], 'vertex colors')

    check(cli.ok('roundtrip', f, '--compact')['sameContentAfterReload'], 'roundtrip')
    check(not cli.validate(f), f'problems of a file from nothing: {cli.validate(f)[:4]}')
    if not is_3d:
        drawn = cli.ok('render', f, '-o', directory / 'window.png', '--animation', 'main', '--software', '--chunk', chunk, '--compact')
        check(drawn['stats']['quads'] >= 4 and not drawn['stats']['missingTextures'], f'nothing to see: {drawn["stats"]}')
        drawn = cli.ok('render', f, '-o', directory / 'whole.png', '--software', '--chunk', chunk, '--compact')
        check(drawn['mode'] == 'window' and drawn['stats']['quads'] >= 4, f'nothing to see in the window: {drawn["stats"]}')
    return f


def test_new(cli, directory, chunk):
    for is_3d in (False, True):
        build_window(cli, directory, chunk, is_3d)


def test_header(cli, directory, chunk):
    f = directory / 'header.gui'
    cli.ok('new', '-o', f)
    cli.ok('add', f, 'instance', '--type', 'cGUIInstNull', '--name', 'second', '--parent', '-1', '--in-place')
    cli.ok('add', f, 'instance', '--type', 'cGUIInstNull', '--name', 'below', '--in-place')
    changed = cli.ok('header', f, '--size', '640x480', '--start-instance', 'second', '--in-place')['changes']
    check([c['new'] for c in changed] == [[640, 480], {'index': 1, 'id': 3, 'name': 'second'}], f'result of header: {changed}')
    header = cli.dump(f)['header']
    check(header['viewSize'] == [640, 480] and header['startInstanceIndex'] == 1, 'header')
    out = directory / 'no.gui'
    cli.fails(out, 'is a child of instance', 'header', f, '--start-instance', 'below')
    cli.fails(out, 'Nothing to change', 'header', f)
    cli.fails(out, 'Invalid size', 'header', f, '--size', '0x5')


def test_errors(cli, directory, chunk):
    f = directory / 'errors.gui'
    out = directory / 'error-output.gui'
    cli.ok('new', '-o', f)
    cli.ok('add', f, 'animation', '--name', 'child', '--in-place')
    cli.ok('add', f, 'object', '--type', 'cGUIObjChildAnimationRoot', '--name', 'shows', '--child-animation', 'child', '--animation', 'main', '--in-place')
    before = f.read_bytes()
    obj = ['add', f, 'object', '--name', 'x', '--type']
    inst = ['add', f, 'instance', '--name', 'x', '--type']
    for expected, args in [
        ("Can't add a 'window'", ['add', f, 'window', '--name', 'x']),
        ('Unknown type', [*obj, 'cGUIObjImage', '--parent', 0]),
        ('exactly one cGUIObjRoot', [*obj, 'cGUIObjRoot', '--parent', 0]),
        ('Say where', [*obj, 'cGUIObjNull']),
        ("There is no object '99'", [*obj, 'cGUIObjNull', '--parent', 99]),
        ("There is no object '-1'", [*obj, 'cGUIObjNull', '--parent', -1]),
        ('is not a child of', [*obj, 'cGUIObjNull', '--parent', 1, '--before', 0]),
        ('needs a name', ['add', f, 'object', '--type', 'cGUIObjNull', '--parent', 0]),
        ('already has an object', ['add', f, 'object', '--type', 'cGUIObjNull', '--parent', 0, '--name', 'shows']),
        ('already used', [*obj, 'cGUIObjNull', '--parent', 0, '--id', 1]),
        ("has no init param 'Nope'", [*obj, 'cGUIObjNull', '--parent', 0, 'Nope=1']),
        ('Invalid assignment', [*obj, 'cGUIObjNull', '--parent', 0, 'PosX']),
        ('assigned twice', [*obj, 'cGUIObjNull', '--parent', 0, 'PosX=1', 'PosX=2']),
        ('together', [*obj, 'cGUIObjPolygon', '--parent', 0, 'VertexColor=1,2,3,4', 'VertexColorLB=1,2,3,4']),
        ('ColorControl', [*inst, 'cGUIInstNull', 'ColorControl=SCALING', 'Saturation=1']),
        ('needs a texture', [*obj, 'cGUIObjTextureSet', '--parent', 0, '--quad', '0,0,1,1,0,0,1,1']),
        ('at least one --quad', [*obj, 'cGUIObjTextureSet', '--parent', 0]),
        ('needs --child-animation', [*obj, 'cGUIObjChildAnimationRoot', '--parent', 0]),
        ('contain itself', [*obj, 'cGUIObjChildAnimationRoot', '--animation', 'child', '--child-animation', 'main']),
        ('contain itself', [*obj, 'cGUIObjChildAnimationRoot', '--animation', 'main', '--child-animation', 'main']),
        ("doesn't apply to object", [*obj, 'cGUIObjNull', '--parent', 0, '--path', 'a']),
        ('already is a', ['add', f, 'animation', '--name', 'child']),
        ('No animation', [*inst, 'cGUIInstAnimation', '--animation', 'nope']),
        ("doesn't play an animation", [*inst, 'cGUIInstNull', '--animation', 'main']),
        ('no PROCESS flow', [*inst, 'cGUIInstNull', '--flows', 'main,nope']),
        ('already is a', ['add', f, 'instance', '--name', 'null_all', '--type', 'cGUIInstNull']),
        ('--path is needed', ['add', f, 'texture', '--size', '1x1']),
        ('without the extension', ['add', f, 'texture', '--path', 'ui/a.tex', '--size', '1x1']),
        ('has to be relative', ['add', f, 'texture', '--path', 'C:/ui/a', '--size', '1x1']),
        ('either --size', ['add', f, 'texture', '--path', 'ui/a']),
        ('found no texture file', ['add', f, 'texture', '--path', 'ui/nope', '--fit-textures', '--chunk', directory]),
        ('Unknown end condition', ['add', f, 'flow', '--name', 'x', '--end', 'NEVER']),
        ('Invalid target', ['clone', f, 'texture:0']),
        ('is the root of an animation', ['clone', f, 'object:0']),
        ('contain itself', ['clone', f, 'object:1', '--animation', 'child']),
        ('has no parent', ['clone', f, 'animation:0', '--parent', 0]),
        ('already is', ['clone', f, 'instance:0', '--name', 'null_all']),
        ("There is no instance '7'", ['clone', f, 'instance:7']),
        ('is the root of animation', ['delete', f, 'object:0']),
        ('every file has one of those', ['delete', f, 'flow:0']),
        ('all PROCESS flows', ['delete', f, 'flow:2']),
        ('all instances', ['delete', f, 'instance:0']),
        ("There is no texture '0'", ['delete', f, 'texture:0']),
        ('Invalid target', ['delete', f, 'object']),
        ("There is no object '9'", ['delete', f, 'object:1', 'object:9']),
        ('--flows needs', ['new', '--flows', '']),
    ]:
        cli.fails(out, expected, *args)
    check(f.read_bytes() == before, 'an error changed the input file')

    no_output = cli.run('add', f, 'animation', '--name', 'y')
    check(no_output.returncode != 0 and '--output' in no_output.stderr, 'a command without a place for the result')
    dry = cli.ok('add', f, 'animation', '--name', 'y', '--dry-run')
    check('output' not in dry and f.read_bytes() == before, '--dry-run')


def test_delete(cli, directory, chunk):
    f = directory / 'delete.gui'
    cli.ok('new', '-o', f)
    for args in [
        ['texture', '--path', 'ui/a', '--size', '8x8'],
        ['texture', '--path', 'ui/b', '--size', '8x8'],
        ['animation', '--name', 'child'],
        ['object', '--type', 'cGUIObjNull', '--name', 'group', '--animation', 'main'],                          # 1
        ['object', '--type', 'cGUIObjTexture', '--name', 'picture', '--parent', 1, 'Texture=2'],                # 2
        ['object', '--type', 'cGUIObjChildAnimationRoot', '--name', 'shows', '--animation', 'main', '--child-animation', 'child'],  # 3
        ['object', '--type', 'cGUIObjNull', '--name', 'last', '--animation', 'main'],                           # 4
        ['instance', '--type', 'cGUIInstAnimation', '--name', 'plays', '--animation', 'child'],
        ['flow', '--name', 'in'],
    ]:
        cli.ok('add', f, *args, '--in-place')

    out = directory / 'deleted.gui'
    result = cli.ok('delete', f, 'texture:1', 'animation:1', '-o', out)
    text = '\n'.join(result.get('warnings', []))
    check_dangling(cli, [], out, result)
    check(len(result['removed']) == 2 and "(picture)" in text and "(shows)" in text and "(plays)" in text and len(result['warnings']) == 3, f'warnings: {text}')
    check_structure(cli.dump(out))

    # An object together with its parent, and one behind them: the indices are the ones before the call
    result = cli.ok('delete', f, 'object:4', 'object:2', 'object:1', 'flow:3', 'texture:0', '-o', out)
    check([r['target'] for r in result['removed']] == ['object:1', 'object:4', 'flow:3', 'texture:0'], f'removed: {result["removed"]}')
    check([b['target'] for b in result['removed'][0]['below']] == ['object:2'] and 'warnings' not in result, 'what was below')
    d = cli.dump(out)
    check_structure(d)
    check([o['name'] for o in d['objects']] == ['main', 'shows', 'child'] and [t['path'] for t in d['textures']] == ['ui\\b'], 'what is left')

    # A clone in another animation keeps the sequences they share
    cloned = cli.ok('clone', f, 'object:1', '--animation', 'child', '--name', 'copy', '-o', out)
    check(cloned['animation']['name'] == 'child' and cloned['count'] == 2 and cloned['sequences'] == {'matched': ['DEFAULT'], 'empty': [], 'dropped': []} and
          cloned['renamed'] == [{'old': 'group', 'new': 'copy'}], f'clone: {cloned}')
    check_structure(cli.dump(out))


def test_clone(cli, directory, chunk):
    f = directory / 'clone.gui'
    cli.ok('new', '-o', f)
    for args in [
        ['instance', '--type', 'cGUIInstNull', '--name', 'group'],                                               # 1, ID 3
        ['instance', '--type', 'cGUIInstCursor', '--name', 'cursor', '--parent', 1, '--animation', 'main'],      # 2, ID 4
        ['instance', '--type', 'cGUIInstButtonList', '--name', 'list', '--parent', 1, 'CursorInstID=4'],             # 3, ID 5
        ['instance', '--type', 'cGUIInstNull', '--name', 'last'],                                                # 4, ID 6
        ['object', '--type', 'cGUIObjPolygon', '--name', 'bar', '--animation', 'main'],                          # 1, ID 2
        ['object', '--type', 'cGUIObjNull', '--name', 'end', '--animation', 'main'],                             # 2, ID 3
        ['texture', '--path', 'ui/a', '--size', '16x16'],
        ['object', '--type', 'cGUIObjTextureSet', '--name', 'set', '--animation', 'main', '--quad', '-1,-1,1,1,0,0,16,16', '--id', 40, 'Texture=1'],
    ]:
        cli.ok('add', f, *args, '--in-place')

    # Instances that refer to each other
    out = directory / 'cloned.gui'
    result = cli.ok('clone', f, 'instance:1', '-o', out, 'PosX=-7')
    d = cli.dump(out)
    check_structure(d)
    names = {i['name']: i for i in d['instances']}
    check(result['count'] == 3 and [r['new'] for r in result['renamed']] == ['group_2', 'cursor_2', 'list_2'], f'renamed: {result}')
    check(values(names['list_2'])['CursorInstID'] == names['cursor_2']['id'] != 4 and values(names['list'])['CursorInstID'] == 4, 'reference to the cloned cursor')
    check(len(result['remappedReferences']) == 1 and values(names['group_2'])['PosX'] == -7 and values(names['group'])['PosX'] == 0, 'params of the clone')
    check(names['group']['next'] == result['index'] and d['instances'][result['index']]['next'] == 4, 'right behind the original')
    alone = cli.ok('clone', f, 'instance:3', '-o', out)
    check('remappedReferences' not in alone, 'the cursor was not cloned')

    check(not cli.validate(f), 'problems of the file')

    # Position, dependent params
    result = cli.ok('clone', f, 'object:1', '--name', 'gradient', '-o', out, 'VertexColorUp=1,2,3,255')
    d = cli.dump(out)
    check([o['name'] for o in d['objects']] == ['main', 'bar', 'gradient', 'end', 'set'] and result['index'] == 2, 'right behind the original')
    params = values(d['objects'][2])
    check(params['VertexColorUp'] == [1, 2, 3, 255] and params['VertexColorDown'] == [255] * 4 and 'VertexColor' not in params, 'vertex colors')
    cli.ok('clone', f, 'object:1', '--before', -1, '-o', out)
    check([o['name'] for o in cli.dump(out)['objects']] == ['main', 'bar', 'end', 'set', 'bar_2'], '--before -1')
    cli.ok('clone', f, 'object:3', '--parent', 1, '-o', out)
    d = cli.dump(out)
    check_structure(d)
    check(d['objects'][1]['child'] == 2 and d['objects'][2]['name'] == 'set_2' and d['header']['counts']['vertices'] == 16, '--parent')
    cli.fails(directory / 'no-clone.gui', "has no init param 'Nope'", 'clone', f, 'object:1', 'Nope=1')

    # The color that is animated in a file of the game can't go away
    game = cli.dump(chunk / 'ui/title/title.gui')
    for a in game['animations']:
        for i in range(a['rootObjectIndex'], a['rootObjectIndex'] + a['objectCount']):
            o = game['objects'][i]
            animated = {p['name'] for s in range(a['sequenceCount']) for p in game['objectSequences'][o['objectSequenceIndex'] + s]['params']}
            if 'VertexColor' in animated:
                cli.fails(directory / 'no-clone.gui', 'is animated', 'clone', chunk / 'ui/title/title.gui', f'object:{i}', 'VertexColorUp=1,2,3,4')
                return
    raise Failure('no animated VertexColor in title.gui')


# ---------------------------------------------------------------------------------------------------------------------
# files of the game
# ---------------------------------------------------------------------------------------------------------------------

def pick_animation(d, index):
    for i, a in enumerate(d['animations']):
        if a['rootObjectIndex'] <= index < a['rootObjectIndex'] + a['objectCount']:
            return i
    raise Failure(f'object {index} has no animation')


def test_game_file(cli, directory, file):
    """Clones and deletes the clone again: the same bytes as without. The clone has the content of the original."""
    rng = random.Random(file.stem)
    base, cloned, restored = (directory / f'{file.stem}-{kind}.gui' for kind in ('base', 'clone', 'restored'))
    cli.run('roundtrip', file, '-o', base)  # what the writer makes of the file
    d = cli.dump(base)
    known = cli.validate(base)
    if d['header']['format'] != 'MHW':
        cli.fails(cloned, 'MHGU', 'clone', file, 'animation:0')
        cli.fails(cloned, 'MHGU', 'add', file, 'animation', '--name', 'x')
        cli.fails(cloned, 'MHGU', 'delete', file, 'animation:0')
        return 0

    roots = {a['rootObjectIndex'] for a in d['animations']}
    objects = [i for i in range(len(d['objects'])) if i not in roots]
    targets = [('object', i) for i in rng.sample(objects, min(2, len(objects)))]
    quads = [i for i in objects if d['objects'][i]['type'] == 'cGUIObjTextureSet']
    targets += [('object', rng.choice(quads))] if quads else []
    targets += [('animation', rng.randrange(len(d['animations'])))] if d['animations'] else []
    targets += [('instance', i) for i in rng.sample(range(len(d['instances'])), min(2, len(d['instances'])))]

    for kind, index in targets:
        where = f'{kind}:{index}'
        result = cli.ok('clone', base, where, '-o', cloned)
        c = cli.dump(cloned)
        check_structure(c)
        problems = [p for p in cli.validate(cloned) if p['code'] not in {k['code'] for k in known}]
        check(not problems, f'{where}: problems of the clone: {problems[:3]}')
        table = kind + 's'
        entry = c[table][result['index']]
        check((entry['id'], entry['name']) == (result['id'], result['name']), f'{where}: result')
        if kind == 'animation':
            pairs = [(d['animations'][index]['rootObjectIndex'], entry['rootObjectIndex'])]
            sequences = (d['animations'][index]['sequenceCount'],) * 2
        else:
            pairs = [(index, result['index'])]
            sequences = (d['animations'][pick_animation(d, index)]['sequenceCount'],) * 2 if kind == 'object' else (0, 0)
        compare(d, c, 'instances' if kind == 'instance' else 'objects', *pairs[0], sequences[0], where)

        deleted = cli.ok('delete', cloned, f'{kind}:{result["index"]}', '-o', restored)
        check('warnings' not in deleted, f'{where}: deleting the clone left references: {deleted.get("warnings")}')
        check(same_bytes(base, restored, [INSTANCE_ID] if kind == 'instance' else []), f'{where}: cloning and deleting changed the file')

    # Clone an object into another animation
    if objects and len(d['animations']) > 1:
        index = rng.choice(objects)
        source = pick_animation(d, index)
        target = rng.choice([i for i in range(len(d['animations'])) if i != source])
        run = cli.run('clone', base, f'object:{index}', '--animation', d['animations'][target]['id'], '-o', cloned)
        if 'contain itself' not in run.stderr:
            check(run.returncode == 0, f'object:{index} to animation {target}: {run.stderr[:300]}')
            result = json.loads(run.stdout)
            c = cli.dump(cloned)
            check_structure(c)
            names = [[s['name'] for s in x['sequences'][a['sequenceIndex']:a['sequenceIndex'] + a['sequenceCount']]]
                     for x, a in ((d, d['animations'][source]), (c, c['animations'][target]))]
            check(result['sequences'] == {'matched': [n for n in names[1] if n in names[0]], 'empty': [n for n in names[1] if n not in names[0]],
                                          'dropped': [n for n in names[0] if n not in names[1]]}, f'sequences: {result["sequences"]} {names}')
            old, new = d['objects'][index], c['objects'][result['index']]
            for position, name in enumerate(names[1]):
                sequence = c['objectSequences'][new['objectSequenceIndex'] + position]
                if name in names[0]:
                    check(content(d['objectSequences'][old['objectSequenceIndex'] + names[0].index(name)]) == content(sequence), f'sequence {name}')
                else:
                    check(not sequence['params'] and not sequence['initParams'] and sequence['frameCount'] == 0, f'sequence {name} should be empty')

    # Delete a few things at once
    victims = [('object', i) for i in rng.sample(objects, min(5, len(objects)))]
    victims += [('texture', rng.randrange(len(d['textures'])))] if d['textures'] else []
    victims += [('animation', rng.randrange(len(d['animations'])))] if len(d['animations']) > 1 else []
    children = [i for i in range(len(d['instances'])) if i != d['header']['startInstanceIndex']]
    victims += [('instance', rng.choice(children))] if children else []
    if victims:
        deleted = cli.ok('delete', base, *(f'{k}:{i}' for k, i in victims), '-o', cloned)
        check_dangling(cli, known, cloned, deleted)
        c = cli.dump(cloned)
        check_structure(c)
        gone = {i for k, v in victims if k == 'object' for i in tree(d['objects'], v)}
        gone |= {i for k, v in victims if k == 'animation' for i in tree(d['objects'], d['animations'][v]['rootObjectIndex'])}
        check([o['name'] for i, o in enumerate(d['objects']) if i not in gone] == [o['name'] for o in c['objects']], 'the wrong objects were deleted')
        gone = {i for k, v in victims if k == 'instance' for i in tree(d['instances'], v)}
        check([o['name'] for i, o in enumerate(d['instances']) if i not in gone] == [o['name'] for o in c['instances']], 'the wrong instances were deleted')
        check(cli.ok('roundtrip', cloned, '--compact')['sameContentAfterReload'], 'roundtrip after deleting')
    return len(targets)


def content(sequence):
    """An object sequence without the indices"""
    def strip(value):
        if isinstance(value, dict):
            return {k: strip(v) for k, v in value.items() if k not in ('index', 'parentId', 'id')}
        return [strip(v) for v in value] if isinstance(value, list) else value
    return strip(sequence)


def compare(d, c, table, old, new, sequence_count, where):
    """The entry and everything below it are the same in both"""
    a, b = d[table][old], c[table][new]
    check(a['type'] == b['type'], f'{where}: type')
    references = table == 'instances'  # to other instances, they can point to the clones
    for p, q in zip(a['initParams'], b['initParams'], strict=True):
        check(p == q or references and p['name'] == q['name'] and p['type'] == 'INT', f'{where}: {p} != {q}')
    for i in range(sequence_count):
        check(content(d['objectSequences'][a['objectSequenceIndex'] + i]) == content(c['objectSequences'][b['objectSequenceIndex'] + i]), f'{where}: sequence {i}')
    check((a['child'] == -1) == (b['child'] == -1), f'{where}: children')
    x, y = a['child'], b['child']
    while x != -1 and y != -1:
        compare(d, c, table, x, y, sequence_count, where)
        x, y = d[table][x]['next'], c[table][y]['next']
    check(x == y == -1, f'{where}: number of children')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--cli', required=True, type=pathlib.Path)
    parser.add_argument('--chunk', required=True, type=pathlib.Path)
    parser.add_argument('--files', type=int, default=30, help='number of (not too large) game files to test with, 0 = all files')
    parser.add_argument('--jobs', type=int, default=8)
    parser.add_argument('--keep', type=pathlib.Path, help='write the files here and keep them')
    args = parser.parse_args()

    cli = Cli(args.cli.resolve())
    files = sorted(args.chunk.rglob('*.gui'))
    if not files:
        sys.exit(f'No .gui files in {args.chunk}')
    if args.files:
        files = [f for f in files if f.stat().st_size < 500_000]  # loading the largest ones takes a second per command
        files = random.Random(1).sample(files, min(args.files, len(files)))

    failures = 0
    with tempfile.TemporaryDirectory(prefix='mhw-gui-structure-') as temporary:
        directory = args.keep or pathlib.Path(temporary)
        directory.mkdir(parents=True, exist_ok=True)
        with concurrent.futures.ProcessPoolExecutor(args.jobs) as pool:
            tests = {}
            for test in (test_new, test_header, test_errors, test_delete, test_clone):
                tests[pool.submit(test, cli, directory, args.chunk)] = test.__name__
            for i, file in enumerate(files):
                sub = directory / str(i)  # several files have the same name
                sub.mkdir(exist_ok=True)
                tests[pool.submit(test_game_file, cli, sub, file)] = str(file)
            clones = 0
            for future in concurrent.futures.as_completed(tests):
                try:
                    clones += future.result() or 0
                except Failure as e:
                    failures += 1
                    print(f'FAILED {tests[future]}: {e}')
                except Exception:
                    failures += 1
                    print(f'FAILED {tests[future]}:\n{traceback.format_exc()}')
    print(f'{len(tests) - failures} of {len(tests)} tests passed ({len(files)} game files, {clones} clones deleted again)')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
