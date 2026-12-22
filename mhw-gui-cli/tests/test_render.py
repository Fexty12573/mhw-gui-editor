"""Tests `mhw-gui-cli render` with files made for it and with the files of the game.

usage: python test_render.py --cli <mhw-gui-cli.exe> --chunk <chunk dir> [--files 60] [--jobs 8] [--keep DIR]

 - small windows made with new / add / set, whose pixels are known: positions, colors, order, masks, visibility, sequences
 - windows of the game: animations of other files, texts, materials, flows, 3D files, collections of animations
 - missing and damaged files that are referred to, a file that contains itself
 - a sample of the game's files (--files 0 for all of them) renders without an error, and everything that isn't drawn is reported
 - errors of the command line

Exit code 0 if everything passed, 1 otherwise.
"""

import argparse
import concurrent.futures
import json
import pathlib
import random
import struct
import subprocess
import sys
import tempfile
import traceback
import zlib


class Failure(Exception):
    pass


def check(condition, message):
    if not condition:
        raise Failure(message)


class Cli:
    def __init__(self, exe, chunk):
        self.exe = str(exe)
        self.chunk = chunk

    def run(self, *args):
        return subprocess.run([self.exe, *map(str, args)], capture_output=True, encoding='utf-8', errors='replace', timeout=120)

    def ok(self, *args):
        result = self.run(*args)
        check(result.returncode == 0, f'{" ".join(map(str, args))}: exit code {result.returncode}: {result.stderr.strip()[:400]}')
        return json.loads(result.stdout)

    def render(self, file, output, *args):
        result = self.ok('render', file, '-o', output, '--chunk', self.chunk, '--compact', *args)
        check('renders' in result or pathlib.Path(output).is_file(), f'{file}: no picture')
        return result

    def fails(self, output, expected, *args):
        result = self.run(*args, '-o', output)
        text = ' '.join(map(str, args))
        check(result.returncode in (1, 2), f'{text}: exit code {result.returncode}, expected an error')
        check(expected in result.stderr, f'{text}: "{expected}" is not in the message: {result.stderr.strip()[:400]}')
        check(not pathlib.Path(output).exists(), f'{text}: wrote a file in spite of the error')


class Picture:
    """Just enough of a PNG reader for the 8 bit RGBA files of the CLI"""

    def __init__(self, path):
        data = pathlib.Path(path).read_bytes()
        check(data[:8] == b'\x89PNG\r\n\x1a\n', f'{path} is not a PNG file')
        position, compressed = 8, b''
        while position < len(data):
            length, kind = struct.unpack_from('>I4s', data, position)
            body = data[position + 8:position + 8 + length]
            if kind == b'IHDR':
                self.width, self.height, depth, color = struct.unpack_from('>IIBB', body)
                check((depth, color) == (8, 6), f'{path}: not RGBA')
            elif kind == b'IDAT':
                compressed += body
            position += length + 12

        raw, stride = zlib.decompress(compressed), self.width * 4
        previous, self.rows = bytearray(stride), []
        for y in range(self.height):
            start = y * (stride + 1)
            kind, row = raw[start], bytearray(raw[start + 1:start + 1 + stride])
            for i in range(stride):
                a = row[i - 4] if i >= 4 else 0
                b = previous[i]
                if kind == 1:
                    row[i] = (row[i] + a) & 255
                elif kind == 2:
                    row[i] = (row[i] + b) & 255
                elif kind == 3:
                    row[i] = (row[i] + (a + b) // 2) & 255
                elif kind == 4:
                    c = previous[i - 4] if i >= 4 else 0
                    p = a + b - c
                    pa, pb, pc = abs(p - a), abs(p - b), abs(p - c)
                    row[i] = (row[i] + (a if pa <= pb and pa <= pc else b if pb <= pc else c)) & 255
            self.rows.append(row)
            previous = row

    def expect(self, x, y, color, what):
        found = tuple(self.rows[y][x * 4:x * 4 + 3])
        check(all(abs(a - b) <= 3 for a, b in zip(found, color)), f'{what}: ({x}, {y}) is {found}, expected {color}')


OFFSET_OF_ANIMATIONS = 168  # in the header
BACKGROUND, RED, GREEN, BLUE = (32, 32, 32), (255, 0, 0), (0, 255, 0), (0, 0, 255)


def near(a, b, tolerance=1.0):
    return len(a) == len(b) and all(abs(x - y) <= tolerance for x, y in zip(a, b))


def new_window(cli, file, *args):
    cli.ok('new', '-o', file, '--size', '200x100', '--animation', 'a', *args)

    def add(kind, *arguments):
        return cli.ok('add', file, kind, *arguments[:-1], '--in-place', *arguments[-1])

    return add


def polygon(add, name, color, x, y, w, h, *more, animation='a', parent=None):
    where = ['--animation', animation] if parent is None else ['--parent', parent]
    return add('object', '--type', 'cGUIObjPolygon', '--name', name, *where,
               ['ControlPoint=0', f'PosX={x}', f'PosY={y}', f'Size={w},{h},0,0', f'VertexColor={",".join(map(str, color))},255', *more])


# ---------------------------------------------------------------------------------------------------------------------
# files with known pixels
# ---------------------------------------------------------------------------------------------------------------------

def test_geometry(cli, directory):
    f, png = directory / 'geometry.gui', directory / 'geometry.png'
    add = new_window(cli, f)
    polygon(add, 'red', RED, 0, 0, 20, 10)
    polygon(add, 'green', GREEN, 10, 0, 20, 10)
    polygon(add, 'below', BLUE, 0, 0, 30, 5, 'Priority=-1')
    polygon(add, 'hidden', BLUE, 0, 0, 200, 100, 'Visible=false')
    add('instance', '--type', 'cGUIInstAnimation', '--name', 'one', '--animation', 'a', ['PosX=10', 'PosY=20'])
    add('instance', '--type', 'cGUIInstAnimation', '--name', 'two', '--animation', 'a', ['PosX=100', 'PosY=20', 'SclX=2', 'SclY=2'])

    result = cli.render(f, png, '--details')
    check(result['mode'] == 'window' and result['size'] == [200, 100] and [x['name'] for x in result['flows']] == ['main'], 'result of a window')
    check(result['stats']['quads'] == 6 and [i['name'] for i in result['instances']] == ['one', 'two'], f'instances {result["instances"]}')
    check(near(result['instances'][0]['bounds']['min'], [10, 20]) and near(result['instances'][0]['bounds']['max'], [40, 30]), 'bounds of an instance')
    check(near(result['stats']['bounds']['min'], [10, 20]) and near(result['stats']['bounds']['max'], [160, 40]), 'bounds of the window')
    p = Picture(png)
    for x, y, color in [(12, 25, RED), (25, 22, GREEN), (38, 25, GREEN), (42, 25, BACKGROUND), (9, 25, BACKGROUND), (12, 32, BACKGROUND),
                        (105, 38, RED), (150, 38, GREEN), (162, 30, BACKGROUND)]:
        p.expect(x, y, color, 'window')

    # A single instance stays where it is, a single animation is at the origin
    only = cli.render(f, png, '--window', '--instance', 'two', '--details')
    check([i['name'] for i in only['instances']] == ['two'] and near(only['stats']['bounds']['min'], [100, 20]), '--window --instance')
    single = cli.render(f, png, '--instance', 'two')
    check(single['mode'] == 'animation' and single['sequence'] is None and near(single['stats']['bounds']['max'], [30, 10]), '--instance')
    Picture(png).expect(2, 2, RED, 'animation')
    cli.render(f, png, '--animation', 'a', '--offset', '50,60', '--scale', '2', '--background', '#0000FF')
    p = Picture(png)
    p.expect(52, 62, RED, '--offset')
    p.expect(108, 78, GREEN, '--scale')
    p.expect(5, 5, BLUE, '--background')
    fitted = cli.render(f, png, '--fit', '--size', '50x50')
    check(fitted['fitted'] and fitted['size'] == [50, 50] and fitted['stats']['bounds']['min'][0] >= 0 and fitted['stats']['bounds']['max'][0] <= 50, '--fit')
    both = cli.render(f, directory / 'all', '--all')
    check([pathlib.Path(r['output']).is_file() for r in both['renders']] == [True, True], '--all')


def test_colors(cli, directory):
    f, png = directory / 'colors.gui', directory / 'colors.png'
    add = new_window(cli, f)
    # ColorScale is a factor in linear space, 186 is half as bright as 255
    parent = add('object', '--type', 'cGUIObjColorAdjust', '--name', 'half', '--animation', 'a', ['ColorScale=0.5,0.5,0.5,1'])
    polygon(add, 'white', (255, 255, 255), 0, 0, 50, 50, parent=parent['index'])
    add('object', '--type', 'cGUIObjColorAdjust', '--name', 'gray', '--animation', 'a', ['Saturation=1'])
    gray = next(o['index'] for o in cli.ok('dump', f, '--compact')['objects'] if o['name'] == 'gray')
    polygon(add, 'red', RED, 50, 0, 50, 50, parent=gray)
    # A mask isn't drawn, it cuts off its children
    mask = polygon(add, 'mask', RED, 100, 0, 20, 20, 'Mask=ALPHA')
    polygon(add, 'masked', GREEN, 0, 0, 80, 80, parent=mask['index'])
    clip = add('object', '--type', 'cGUIObjScissorMask', '--name', 'scissor', '--animation', 'a', ['ControlPoint=0', 'PosX=150', 'Size=20,20,0,0'])
    polygon(add, 'clipped', BLUE, 0, 0, 80, 80, parent=clip['index'])
    add('instance', '--type', 'cGUIInstAnimation', '--name', 'i', '--animation', 'a', [])

    cli.render(f, png)
    p = Picture(png)
    p.expect(25, 25, (186, 186, 186), 'ColorScale 0.5')
    p.expect(75, 25, (147, 147, 147), 'Saturation 1')
    p.expect(110, 10, GREEN, 'inside of a mask')
    p.expect(130, 10, BACKGROUND, 'outside of a mask')
    p.expect(160, 10, BLUE, 'inside of a scissor mask')
    p.expect(180, 10, BACKGROUND, 'outside of a scissor mask')


def test_references(cli, directory):
    """Animations of other files: found in the native directory, missing, damaged, not in the file, containing themselves"""
    native = directory / 'native'
    (native / 'ui' / 'test').mkdir(parents=True)
    other, png = native / 'ui' / 'test' / 'other.gui', directory / 'references.png'
    add = new_window(cli, other)
    polygon(add, 'green', GREEN, 0, 0, 20, 20)
    animation = cli.ok('dump', other, '--compact')['animations'][0]['id']

    f = directory / 'references.gui'
    add = new_window(cli, f)
    resource = add('resource', '--path', 'ui/test/other', [])['id']
    add('object', '--type', 'cGUIObjChildAnimationRoot', '--name', 'child', '--animation', 'a', '--child-animation', animation, '--resource', resource, ['PosX=50'])
    add('instance', '--type', 'cGUIInstAnimation', '--name', 'i', '--animation', 'a', [])

    result = cli.render(f, png, '--native', native)
    check(result['stats']['quads'] == 1 and not result['stats']['missingFiles'], f'animation of another file: {result["stats"]}')
    Picture(png).expect(60, 10, GREEN, 'animation of another file')

    def stats():
        return cli.render(f, png, '--native', native)['stats']

    # The other file contains this one again and so on
    data = other.read_bytes()
    loop = native / 'ui' / 'test' / 'loop.gui'
    loop.write_bytes(f.read_bytes())
    resource = cli.ok('add', other, 'resource', '--path', 'ui/test/loop', '--in-place')['id']
    cli.ok('add', other, 'object', '--type', 'cGUIObjChildAnimationRoot', '--name', 'child', '--animation', 'a', '--child-animation', animation, '--resource', resource,
           '--in-place')
    check(1 <= stats()['quads'] <= 3, 'files that contain each other')

    other.write_bytes(data[:len(data) // 2])
    broken = stats()
    check(broken['quads'] == 0 and len(broken['missingFiles']) == 1 and broken['missingFiles'][0]['reason'], f'truncated file: {broken}')

    # An index that is out of range: the object of the only animation
    header = bytearray(data)
    table = struct.unpack_from('<Q', data, OFFSET_OF_ANIMATIONS)[0]
    struct.pack_into('<I', header, table + 12, 100000)
    other.write_bytes(header)
    broken = stats()
    check(broken['quads'] == 0 and len(broken['missingFiles']) == 1 and broken['missingFiles'][0]['reason'], f'file with a broken index: {broken}')

    other.unlink()
    broken = stats()
    check([m['path'] for m in broken['missingFiles']] == ['ui\\test\\other'] and broken['missingFiles'][0]['reason'], f'missing file: {broken}')

    new_window(cli, other, '--flows', 'main')
    cli.ok('add', other, 'animation', '--name', 'b', '--id', animation + 10, '--in-place')
    cli.ok('delete', other, 'animation:0', '--in-place')
    broken = stats()
    check(sum(broken['missingAnimations'].values()) == 1, f'missing animation: {broken}')


# ---------------------------------------------------------------------------------------------------------------------
# windows of the game
# ---------------------------------------------------------------------------------------------------------------------

def test_quest_select(cli, directory):
    f, png = cli.chunk / 'ui/quest/quest_select.gui', directory / 'quest.png'
    result = cli.render(f, png, '--details')
    stats = result['stats']
    check(result['mode'] == 'window' and result['view'] == '3d' and stats['quads'] > 300, f'quest_select: {result["view"]}, {stats["quads"]} quads')
    # The game's files don't have this texture either
    check({t['path'] for t in stats['missingTextures']} <= {'ui\\common\\tex\\button_ps4_ID'} and not stats['missingFiles'], f'quest_select: {stats}')
    check(any('file' in i for i in result['instances']), 'animations of other files')
    check(len(result['texts']) > 20 and all(t['source'] == 'runtime' and t['font']['path'] for t in result['texts']), 'texts')

    text = result['texts'][0]
    name = text['object']['name']
    changed = cli.render(f, directory / 'quest2.png', '--text', f'{name}=WWWWWWWW')
    found = [t for t in changed['texts'] if t['object']['name'] == name]
    check(found and all(t['shown'] == 'WWWWWWWW' and t['source'] == 'option' for t in found), '--text')
    check(png.read_bytes() != (directory / 'quest2.png').read_bytes(), '--text changes the picture')
    check(any('nothing_is_called_that' in w for w in cli.render(f, png, '--text', 'nothing_is_called_that=x')['warnings']), 'warning about --text')
    without = cli.render(f, png, '--no-text')
    check(not without['texts'] and without['stats']['unsupportedObjects'].get('cGUIObjMessage', 0) > 20 and without['stats']['quads'] < stats['quads'], '--no-text')


def test_select_window(cli, directory):
    f = cli.chunk / 'ui/common/selectWindow_plural.gui'
    result = cli.render(f, directory / 'select.png')
    check(result['stats']['quads'] > 20 and result['texts'] and result.get('centered'), f'selectWindow_plural: {result["stats"]}')
    start = cli.render(f, directory / 'select_in.png', '--flow', 'in', '--frame', '0')
    check([x['name'] for x in start['flows']] == ['in'] and start['frame'] == 0, f'--flow in --frame 0: {start["flows"]}')


def test_materials(cli, directory):
    """The parameters of a material change the picture"""
    f = cli.chunk / 'ui/common/moneyWindow.gui'
    d = cli.ok('dump', f, '--compact')
    material = next(o for o in d['objects'] if o['type'] == 'cGUIObjMaterial')
    result = cli.render(f, directory / 'money.png')
    check('cGUIObjMaterial' not in result['stats']['unsupportedObjects'], 'materials are drawn')
    size = next(p['value'] for p in material['initParams'] if p['name'] == 'Size')
    changed = directory / 'money.gui'
    cli.ok('set', f, f'object:{material["index"]}.Size={size[0] * 3},{size[1] * 3},0,0', '-o', changed)
    bigger = cli.render(changed, directory / 'money2.png')
    check((directory / 'money.png').read_bytes() != (directory / 'money2.png').read_bytes(), 'a larger material')
    check(bigger['stats']['quads'] == result['stats']['quads'], 'number of quads')


def test_states(cli, directory):
    # A collection of animations, a window that starts hidden
    result = cli.render(cli.chunk / 'ui/common/page_dot.gui', directory / 'dot.png')
    check(result['mode'] == 'animation' and any('first animation' in w for w in result['warnings']), f'collection of animations: {result.get("warnings")}')

    f = cli.chunk / 'ui/common/cursor_box.gui'
    hidden = cli.render(f, directory / 'cursor.png')
    check(hidden['stats']['quads'] == 0 and any('cursor_box=FOCUS' in w for w in hidden['warnings']), f'hidden window: {hidden.get("warnings")}')
    focus = cli.render(f, directory / 'cursor.png', '--sequence', 'cursor_box=FOCUS')
    check(focus['stats']['quads'] > 0 and 'warnings' not in focus, '--sequence of an instance')


def test_errors(cli, directory):
    f, out = cli.chunk / 'ui/common/selectWindow_plural.gui', directory / 'error.png'
    for expected, *args in [
        ('PROCESS flow', '--flow', 'nothing'),
        ('INSTANCE=SEQUENCE', '--sequence', 'IN'),
        ('INSTANCE=FRAME', '--fix-frame', '3'),
        ('is not a frame', '--fix-frame', '0=x'),
        ('OBJECT=TEXT', '--text', 'hello'),
        ('negative', '--frame=-1'),
        ('--window', '--window', '--all'),
        ('nothing', '--instance', 'nothing'),
        ('nothing', '--animation', 'nothing'),
        ('--sequence', '--animation', '0', '--frame', '3'),
        ('for windows', '--animation', '0', '--flow', 'main'),
        ('size', '--size', 'big'),
    ]:
        if args[:2] == ['--animation', '0']:
            args[1] = cli.ok('dump', f, '--compact')['animations'][0]['name']
        cli.fails(out, expected, 'render', f, '--chunk', cli.chunk, *args)
    cli.fails(out, '', 'render', directory / 'does_not_exist.gui')


def test_game_file(cli, directory, file):
    result = cli.run('render', file, '-o', directory / 'window.png', '--chunk', cli.chunk, '--compact', '--details')
    if result.returncode == 1 and 'no animations' in result.stderr:
        return
    check(result.returncode == 0, f'exit code {result.returncode}: {result.stderr.strip()[:400]}')
    result = json.loads(result.stdout)
    stats = result['stats']
    check(not stats['missingFiles'], f'{stats["missingFiles"]}')
    check(set(stats['unsupportedObjects']) <= {'cGUIObjEffect'}, f'{stats["unsupportedObjects"]}')
    check(stats['quads'] > 0 or any('shows nothing' in w for w in result.get('warnings', [])), 'nothing was drawn and nothing says so')
    bounds = stats['bounds']
    # The red outlines of missing textures aren't counted as quads
    check((bounds is None) == (stats['quads'] == 0 and not stats['missingTextures']), f'bounds {bounds} of {stats["quads"]} quads')


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--cli', required=True, type=pathlib.Path)
    parser.add_argument('--chunk', required=True, type=pathlib.Path)
    parser.add_argument('--files', type=int, default=60, help='number of game files to test with, 0 = all files')
    parser.add_argument('--jobs', type=int, default=8)
    parser.add_argument('--keep', type=pathlib.Path, help='write the files into this (new) directory and keep them')
    args = parser.parse_args()

    cli = Cli(args.cli.resolve(), args.chunk.resolve())
    files = sorted((cli.chunk / 'ui').rglob('*.gui'))
    if not files:
        sys.exit(f'No .gui files in {cli.chunk / "ui"}')
    if args.files:
        files = random.Random(1).sample(files, min(args.files, len(files)))

    failures = 0
    with tempfile.TemporaryDirectory(prefix='mhw-gui-render-') as temporary:
        directory = args.keep or pathlib.Path(temporary)
        directory.mkdir(parents=True, exist_ok=True)
        with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
            tests = {}
            for i, (test, *arguments) in enumerate([(t,) for t in (test_quest_select, test_geometry, test_colors, test_references, test_select_window, test_materials,
                                                                   test_states, test_errors)] + [(test_game_file, f) for f in files]):
                sub = directory / str(i)
                sub.mkdir(exist_ok=True)
                tests[pool.submit(test, cli, sub, *arguments)] = ' '.join([test.__name__, *map(str, arguments)])
            for future in concurrent.futures.as_completed(tests):
                try:
                    future.result()
                except Failure as e:
                    failures += 1
                    print(f'FAILED {tests[future]}: {e}')
                except Exception:
                    failures += 1
                    print(f'FAILED {tests[future]}:\n{traceback.format_exc()}')
    print(f'{len(tests) - failures} of {len(tests)} tests passed ({len(files)} game files)')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
