"""Tests `mhw-gui-cli copy` with the files of the game.

usage: python test_copy.py --cli <mhw-gui-cli.exe> --chunk <chunk dir> [--out DIR] [--jobs 8] [--count 240] [--renders 40] [--seed 1]

Copies random parts between random files and compares the written file with the source file. Both are read by the small parser below
and not by the tool, so that something its reader loses doesn't go unnoticed. IDs aren't compared, what they refer to is.
`validate` must not find anything in the written files that it doesn't find in the source or the target.
Plain Python 3. Exit code 1 if something is wrong.
"""
import argparse
import collections
import concurrent.futures
import functools
import json
import pathlib
import random
import re
import struct
import subprocess
import sys
import tempfile

NONE = 0xFFFFFFFF
INT, FLOAT, BOOL, VECTOR, STRING, TEXTURE, ANIMATION, GUIRESOURCE, FONT_FILTER, ANIMEVENT, SEQUENCE, INIT_BOOL, INIT_INT, GENERALRESOURCE = \
    1, 2, 3, 4, 6, 7, 11, 13, 14, 15, 16, 17, 18, 19
CHILD_ANIMATION_ROOT, TEXTURE_SET, ROOT = 663214884, 1332881660, 473969240
FONT_FILTER_SIZES = {0: 8, 1670580032: 64, 1998668322: 16, 1844685598: 20, 1601192516: 20}
INSTANCE_PARAM = re.compile(r'(CursorInstID|GridInstID\[\d+\]|MsgInstID|NextArrowInstID|PrevArrowInstID|SyncCursorID|SyncListID)$')

MESSAGE_OBJECT_PARAMS = ('MsgNumObjID', 'MsgMaxNumObjID')  # of the animation that the instance MsgInstID plays

Param = collections.namedtuple('Param', 'type parent name keys')  # keys: [(frame, mode, curve, value)]


class Gui:
    """The tables of a .gui file as they are stored, with strings and values resolved"""

    def __init__(self, path):
        self.path = path
        self.data = b = pathlib.Path(path).read_bytes()
        assert b[:4] == b'GUI\0' and struct.unpack_from('<I', b, 4)[0] == 144150, f'{path} is not an MHW file'
        self.attr, = struct.unpack_from('<I', b, 12)
        c = struct.unpack_from('<34I', b, 24)
        o = struct.unpack_from('<33Q', b, 168)
        self.next_instance_id, self.next_flow_id, self.start_instance = c[0], c[1], c[3]
        self.strings, self.kv8, self.kv32, self.kv128, self.extend, self.execution_start, self.vertex_offset = o[24], o[26], o[27], o[28], o[29], o[30], o[31]
        self.vertex_size = c[30]

        def table(offset, count, layout):
            size = struct.calcsize(layout)
            return [struct.unpack_from(layout, b, offset + i * size) for i in range(count)]

        s = self.string
        # id, object count, sequence count, drawable, animated, root object, name, first sequence
        self.animations = [a[:6] + (s(a[6]), a[7]) for a in table(o[0], c[4], '<IHHHHIQQ')]
        self.sequences = [(q[0], q[1], s(q[2])) for q in table(o[1], c[5], '<IIQ')]
        # id, init params, animated params, next, child, name, type, first init param, first object sequence, extend data
        self.objects = [(x[0], x[1], x[2], x[3], x[4], s(x[5]), x[6], x[7], x[8], x[9]) for x in table(o[2], c[6], '<IBBxxiiQI4xQQq')]
        self.object_sequences = table(o[3], c[7], '<HBBhhQQ')
        self.keys = table(o[25], c[10], '<IIQ')
        self.init_params = [(t, use, s(n), self.init_value(t, v)) for t, use, n, v in table(o[4], c[8], '<BB14xQQ')]
        self.param_rows = table(o[5], c[9], '<BB14xQQQQ')
        self.params = [Param(t, parent & NONE, s(n), self.read_keys(t, count, k, v)) for t, count, parent, n, k, v in self.param_rows]
        # id, attr, next, child, init params, name, type, first init param
        self.instances = [(i[0], i[1], i[2], i[3], i[4], s(i[6]), i[7], i[9]) for i in table(o[6], c[11], '<IIiiIIQIIQq')]
        # id, type, attr, name, process
        self.flows = [(f[0], f[1], f[2], s(f[3]), f[4] & NONE) for f in table(o[7], c[12], '<IIQQQ')]
        # loop, total frames, param count, first param, action count, end condition, its param, next flow, action
        self.processes = table(o[8], c[13], '<IIIIIIIII12x')
        self.textures = [(t[0], t[1:-2] + (s(t[-2]),), s(t[-1])) for t in table(o[17], c[22], '<IIHHHH6f8xQQ')]
        self.resources = [(r[0], s(r[1])) for r in table(o[21], c[26], '<I12xQ')]
        self.general_resources = [(r[0], (r[1], s(r[2]))) for r in table(o[22], c[27], '<II8xQ')]

        self.font_filters = []
        at = o[19]
        for _ in range(c[24]):
            kind, id_ = struct.unpack_from('<II', b, at)
            content = b[at + 8:at + FONT_FILTER_SIZES[kind]]
            self.font_filters.append((id_, (kind, content[:4] + s(struct.unpack_from('<I', content, 4)[0]).encode() if kind == 1998668322 else content)))
            at += FONT_FILTER_SIZES[kind]

    def string(self, offset):
        offset &= NONE
        if offset == NONE:
            return ''
        start = self.strings + offset
        return self.data[start:self.data.index(b'\0', start)].decode('utf-8', 'surrogateescape')

    def value(self, kind, offset, i=0):
        if kind == BOOL:
            return self.data[self.kv8 + offset + i]
        if kind in (FLOAT, ANIMEVENT):
            return struct.unpack_from('<f', self.data, self.kv32 + offset + i * 4)[0]
        if kind == VECTOR:
            return struct.unpack_from('<4f', self.data, self.kv128 + offset + i * 16)
        if kind == STRING:
            return self.string(struct.unpack_from('<Q', self.data, self.kv32 + offset + i * 8)[0])
        return struct.unpack_from('<I', self.data, self.kv32 + offset + i * 4)[0]

    def init_value(self, kind, offset):
        return offset & NONE if kind in (INIT_BOOL, INIT_INT) else self.value(kind, offset & NONE)

    def read_keys(self, kind, count, first, offset):
        result = []
        for i in range(count):
            data, _, curve = self.keys[(first & NONE) + i]
            points = struct.unpack_from('<16f', self.data, self.extend + curve) if curve else None
            value = self.value(BOOL if kind in (INIT_BOOL, INIT_INT) else kind, offset & NONE, i)
            result.append((data & 0xFFFFFF, data >> 24, points, value))
        return result

    # --- access

    def by_id(self, table, id_):
        return next((e for e in getattr(self, table) if e[0] == id_), None)

    def animation_index(self, id_):
        return next((i for i, a in enumerate(self.animations) if a[0] == id_), None)

    def animation_of(self, obj):
        return next(i for i, a in enumerate(self.animations) if a[5] <= obj < a[5] + a[1])

    def sequences_of(self, animation):
        a = self.animations[animation]
        return self.sequences[a[7]:a[7] + a[2]]

    def children(self, table, index):
        rows, result = getattr(self, table), []
        i = rows[index][4 if table == 'objects' else 3]
        while i != -1:
            result.append(i)
            i = rows[i][3 if table == 'objects' else 2]
        return result

    def tree(self, table, index):
        return [index] + [x for c in self.children(table, index) for x in self.tree(table, c)]

    def process_flows(self):
        return {f[3]: f for f in self.flows if f[1] == 2}

    def execution(self, index):
        """flow name -> does the instance run in it"""
        names = {f[0]: f[3] for f in self.flows}
        param = next(p for p in self.params[self.execution_start:self.execution_start + len(self.instances)] if p.parent == self.instances[index][0])
        return {names[k[0]]: k[3] for k in param.keys}

    def flow_params(self, index):
        """flow name -> params that animate the instance"""
        result = {}
        for name, flow in self.process_flows().items():
            process = self.processes[flow[4]]
            result[name] = [p for p in self.params[process[3]:process[3] + process[2]] if p.parent == self.instances[index][0]]
        return result


# ---------------------------------------------------------------------------------------------------------------------
# Comparison
# ---------------------------------------------------------------------------------------------------------------------

class Difference(Exception):
    pass


def near(a, b):
    # Colors are divided by and multiplied with 255 by the tool
    return a == b or (a != a and b != b) or abs(a - b) <= 1e-5 * max(abs(a), abs(b))


class Comparison:
    """`renamed`: names that may differ, new name -> old name"""

    def __init__(self, source, target, renamed=None):
        self.source, self.target = source, target
        self.renamed = renamed or {}
        self.animations = {}  # pairs that are equal or being compared
        self.references = collections.Counter()

    def equal(self, what, a, b):
        if a != b:
            raise Difference(f'{what}: {str(a)[:200]} became {str(b)[:200]}')

    def entry(self, what, table, a, b):
        self.references[table] += 1
        x, y = self.source.by_id(table, a), self.target.by_id(table, b)
        if x is None or y is None:
            raise Difference(f'{what}: {table} {a} became {b}, one of them does not exist')
        self.equal(f'{what}: {table} {a} -> {b}', x[1], y[1])

    def value(self, what, kind, a, b, resource):
        """`resource`: the GUI resource that the animation of an ANIMATION value is in, NONE = the file itself"""
        if kind == VECTOR:
            if not all(near(x, y) for x, y in zip(a, b)):
                raise Difference(f'{what}: {a} became {b}')
        elif kind == FLOAT and a != a:
            self.equal(what, b != b, True)
        elif kind == TEXTURE and a != NONE:
            self.entry(what, 'textures', a, b)
        elif kind == GUIRESOURCE and a != NONE:
            self.entry(what, 'resources', a, b)
        elif kind == GENERALRESOURCE and a != NONE:
            self.entry(what, 'general_resources', a, b)
        elif kind == FONT_FILTER and a != NONE and a >> 24 != 1:
            self.entry(what, 'font_filters', a, b)
        elif kind == ANIMATION and a != NONE and resource == NONE:
            self.animation(what, a, b)
        else:
            self.equal(what, a, b)

    def param(self, what, a, b, resource=NONE):
        self.equal(what + ' param', (a.type, a.name, len(a.keys)), (b.type, b.name, len(b.keys)))
        for i, (x, y) in enumerate(zip(a.keys, b.keys)):
            self.equal(f'{what} {a.name} key {i}', x[:3], y[:3])
            self.value(f'{what} {a.name} key {i}', a.type, x[3], y[3], resource)

    def init_params(self, what, first, first_count, second, second_count, resource=NONE, use=True, skip=lambda name: False):
        a = self.source.init_params[first:first + first_count]
        b = self.target.init_params[second:second + second_count]
        self.equal(what + ' init params', [p[:3:2] for p in a], [p[:3:2] for p in b])
        for x, y in zip(a, b):
            if use:
                self.equal(f'{what} {x[2]} use', x[1], y[1])
            if not skip(x[2]):
                self.value(f'{what} {x[2]}', x[0], x[3], y[3], resource)

    def object_sequence(self, what, a, b):
        x, y = self.source.object_sequences[a], self.target.object_sequences[b]
        self.equal(what, (x[0],) + x[1:5], (y[0],) + y[1:5])
        self.init_params(what, x[5], x[1], y[5], y[1])
        for i in range(x[2]):
            self.param(what, self.source.params[x[6] + i], self.target.params[y[6] + i])

    def object(self, a, b, sequences=None, ids=True):
        """`sequences`: per sequence of the target's animation the position in the source's one, None = empty"""
        s, t = self.source, self.target
        x, y = s.objects[a], t.objects[b]
        what = f'object {a} {x[5]!r} -> {b}'
        self.equal(what + ' name', x[5], self.renamed.get(y[5], y[5]))
        self.equal(what + ' type', x[6], y[6])
        if ids:
            self.equal(what + ' id', x[0], y[0])
            self.equal(what + ' AnimateParamNum', x[2], y[2])
        if sequences is None:
            sequences = range(s.animations[s.animation_of(a)][2])

        self.init_params(what, x[7], x[1], y[7], y[1], use=ids)
        for i, j in enumerate(sequences):
            if j is None:
                self.equal(what + ' new sequence', t.object_sequences[y[8] + i][:5], (0, 0, 0, 0, 0))
            else:
                self.object_sequence(f'{what} sequence {j}', x[8] + j, y[8] + i)

        for p in range(t.animations[t.animation_of(b)][2]):
            o = t.object_sequences[y[8] + p]
            for q in t.params[o[6]:o[6] + o[2]]:
                self.equal(what + ' ParentID', q.parent, y[0])

        self.equal(what + ' extend data', x[9] == -1, y[9] == -1)
        if x[6] == CHILD_ANIMATION_ROOT:
            (r, i), (r2, i2) = struct.unpack_from('<II', s.data, s.extend + x[9]), struct.unpack_from('<II', t.data, t.extend + y[9])
            self.value(what + ' extend data', GUIRESOURCE, r, r2, NONE)
            self.value(what + ' extend data', ANIMATION, i, i2, r)
        elif x[6] == TEXTURE_SET:
            count, first = struct.unpack_from('<II', s.data, s.extend + x[9])
            count2, first2 = struct.unpack_from('<II', t.data, t.extend + y[9])
            self.equal(what + ' quads', count, count2)
            if count:
                size = (count * 6 - 2) * 32
                self.equal(what + ' vertices', s.data[s.vertex_offset + first * 32:][:size], t.data[t.vertex_offset + first2 * 32:][:size])
                self.equal(what + ' rects', s.data[s.extend + x[9] + 8:][:count * 16], t.data[t.extend + y[9] + 8:][:count * 16])

        first, second = s.children('objects', a), t.children('objects', b)
        self.equal(what + ' child count', len(first), len(second))
        for c, d in zip(first, second):
            self.object(c, d, sequences, ids)

    def animation(self, what, a, b):
        if (a, b) in self.animations:
            return
        self.animations[a, b] = True
        self.references['animations'] += 1
        s, t = self.source, self.target
        i, j = s.animation_index(a), t.animation_index(b)
        if i is None or j is None:
            raise Difference(f'{what}: animation {a} became {b}, one of them does not exist')
        x, y = s.animations[i], t.animations[j]
        what = f'animation {x[6]!r}'
        if not re.fullmatch(re.escape(x[6]) + r'(_\d+)?', self.renamed.get(y[6], y[6])):
            raise Difference(f'{what} became {y[6]!r}')
        self.equal(what + ' counts', x[1:5], y[1:5])
        self.equal(what + ' sequences', s.sequences_of(i), t.sequences_of(j))
        self.equal(what + ' root name', y[6], t.objects[y[5]][5])
        saved, self.renamed = self.renamed, {y[6]: x[6]}
        self.object(x[5], y[5])
        self.renamed = saved

    def instance(self, a, b, parent, ids, unresolved):
        """`ids`: all new instances, old -> new. References to others are added to `unresolved`"""
        s, t = self.source, self.target
        x, y = s.instances[a], t.instances[b]
        what = f'instance {a} {x[5]!r} -> {b}'
        self.equal(what + ' name', x[5], self.renamed.get(y[5], y[5]))
        self.equal(what + ' type', (x[1], x[6]), (y[1], y[6]))
        params = {p[2]: p[3] for p in s.init_params[x[7]:x[7] + x[4]]}
        resource = params.get('ResourceId', NONE)
        self.init_params(what, x[7], x[4], y[7], y[4], resource, skip=lambda name: INSTANCE_PARAM.match(name) or name in MESSAGE_OBJECT_PARAMS)
        for p, q in zip(s.init_params[x[7]:x[7] + x[4]], t.init_params[y[7]:y[7] + y[4]]):
            if INSTANCE_PARAM.match(p[2]) and p[3] != NONE:
                self.references['instances'] += 1
                if p[3] in ids:
                    self.equal(f'{what} {p[2]}', ids[p[3]], q[3])
                else:
                    unresolved.append((what, p[2], p[3], q[3]))
            elif INSTANCE_PARAM.match(p[2]):
                self.equal(f'{what} {p[2]}', NONE, q[3])
            elif p[2] in MESSAGE_OBJECT_PARAMS and p[3] != q[3]:
                # The instance with the name of the old one plays something else
                if params['MsgInstID'] in ids:
                    raise Difference(f'{what} {p[2]}: {p[3]} became {q[3]}')
                unresolved.append((what, p[2], p[3], q[3]))

        runs, old_runs = t.execution(b), s.execution(a)
        params, old_params = t.flow_params(b), s.flow_params(a)
        for flow, value in runs.items():
            above = t.execution(parent)[flow] if parent is not None else 1
            self.equal(f'{what} runs in {flow}', above and old_runs.get(flow, 1), value)
            expected = old_params.get(flow, []) if value else []
            self.equal(f'{what} params in {flow}', len(expected), len(params[flow]))
            for p, q in zip(expected, params[flow]):
                self.param(f'{what} in {flow}', p, q)

        first, second = s.children('instances', a), t.children('instances', b)
        self.equal(what + ' child count', len(first), len(second))
        for c, d in zip(first, second):
            self.instance(c, d, b, ids, unresolved)


def check_file(g, copies=1):
    """What holds for every file of the game"""
    problems = []

    def check(ok, message):
        if not ok:
            problems.append(message)

    for table in ('animations', 'instances', 'textures', 'flows', 'resources', 'general_resources', 'font_filters'):
        ids = [e[0] for e in getattr(g, table)]
        check(len(set(ids)) == len(ids) and NONE not in ids, f'IDs of {table} are not unique')
    check([i[0] for i in g.instances] == sorted(i[0] for i in g.instances), 'instances are not sorted')
    check(all(i[0] < g.next_instance_id for i in g.instances), 'header.instanceID')
    check(all(f[0] < g.next_flow_id for f in g.flows), 'header.flowID')
    check(g.start_instance == NONE if not g.instances else g.start_instance < len(g.instances), 'startInstanceIndex')
    for rows, column, what in ((g.animations, 6, 'animation'), (g.instances, 5, 'instance'), (g.textures, 2, 'texture')):
        check(len({r[column] for r in rows}) == len(rows), f'{what} names are not unique')

    unsorted = sum(ids != sorted(ids) for ids in ([s[0] for s in g.sequences_of(i)] for i in range(len(g.animations))))
    check(unsorted <= copies, 'sequences are not sorted')  # one animation of the game, as often as it was copied

    # Every object, object sequence, init param, param and key has one owner
    expected = 0
    for i, a in enumerate(g.animations):
        members = g.tree('objects', a[5])
        check(members == list(range(a[5], a[5] + a[1])), f'objects of animation {a[6]!r}')
        check(a[4] == sum(g.objects[m][2] for m in members) & 0xFFFF, f'AnimateParamNum of animation {a[6]!r}')
        check(len({g.objects[m][0] for m in members}) == len(members), f'object IDs of animation {a[6]!r}')
        for m in members:
            o = g.objects[m]
            sequences = g.object_sequences[o[8]:o[8] + a[2]]
            expected += a[2]
            check(o[2] == sum(s[2] for s in sequences), f'AnimateParamNum of object {m}')
            names = {p[2] for s in sequences for p in g.init_params[s[5]:s[5] + s[1]]} | {p.name for s in sequences for p in g.params[s[6]:s[6] + s[2]]}
            check(all(p[1] == (p[2] in names) for p in g.init_params[o[7]:o[7] + o[1]]), f'Use flags of object {m}')
    check(expected == len(g.object_sequences), 'object sequences')

    def covers(ranges, size):
        at = 0
        for first, count in sorted(r for r in ranges if r[1]):
            if first != at:
                return False
            at += count
        return at == size

    check(covers([(o[7], o[1]) for o in g.objects] + [(i[7], i[4]) for i in g.instances] + [(s[5], s[1]) for s in g.object_sequences], len(g.init_params)), 'init params')
    executions = len(g.instances)
    check(covers([(s[6], s[2]) for s in g.object_sequences] + [(p[3], p[2]) for p in g.processes] + [(g.execution_start, executions)], len(g.params)), 'params')
    check(covers([(p[4] & NONE, p[1]) for p in g.param_rows], len(g.keys)), 'keys')
    check(not executions or g.execution_start + executions == len(g.params), 'execution params are not the last ones')

    process_ids = sorted(f[0] for f in g.flows if f[1] == 2)
    for p in g.params[g.execution_start:] if executions else []:
        check([k[0] for k in p.keys] == process_ids, 'keys of an execution param')
    check(sorted(p.parent for p in g.params[g.execution_start:]) == [i[0] for i in g.instances] if executions else True, 'execution param per instance')
    positions = {i[0]: n for n, i in enumerate(g.instances)}
    for p in g.processes:
        order = [(positions[q.parent], q.name) for q in g.params[p[3]:p[3] + p[2]] if q.parent in positions]
        check(order == sorted(order), 'params of a flow process are not sorted')
        check(p[1] == max([k[0] for q in g.params[p[3]:p[3] + p[2]] for k in q.keys], default=0), 'TotalFrameCount')
    return problems


# ---------------------------------------------------------------------------------------------------------------------
# Test cases
# ---------------------------------------------------------------------------------------------------------------------

def run(cli, *args, **kwargs):
    result = subprocess.run([str(cli), *map(str, args)], capture_output=True, text=True, encoding='utf-8', errors='replace')
    return result.returncode, result.stdout, result.stderr


@functools.lru_cache(maxsize=24)
def load(path):
    return Gui(path)


def copy(cli, source, parts, target, output, *options):
    code, out, err = run(cli, 'copy', source, *parts, '--into', target, '-o', output, '--compact', *options)
    if code != 0:
        raise Difference(f'copy failed with {code}: {err.strip()}')
    return json.loads(out)


VALIDATION = {}  # path -> number of problems per code and severity, in every process


def set_validation(results):
    VALIDATION.update(results)


def validate(cli, chunk, *paths):
    code, out, err = run(cli, 'validate', *paths, '--chunk', chunk, '--limit', 0, '--compact')
    if code not in (0, 4):
        raise Difference(f'validate failed with {code}: {err.strip()}')
    return {str(pathlib.Path(f['file'])): f for f in json.loads(out)['files']}


def check_validation(cli, chunk, output, source, target, copies):
    """Everything validate finds has to be in the target or come from the source, every part has it once at most"""
    result = validate(cli, chunk, output)[str(pathlib.Path(output))]
    severities = {p['code']: p for p in result['problems'] if p['severity'] != 'info'}
    for code, problem in severities.items():
        allowed = VALIDATION[target]['codes'].get(code, 0) + copies * VALIDATION[source]['codes'].get(code, 0)
        if problem['severity'] == 'error' or result['codes'][code] > allowed:
            found = [p for p in result['problems'] if p['code'] == code]
            raise Difference(f"validate: {result['codes'][code]} x {code}, expected at most {allowed}: {found[-1]['place']}: {found[-1]['message']}")


def check_unchanged(before, after, inserted_into=None):
    """The target still has everything it had. `inserted_into`: names of animations that got new objects (compared by the caller)"""
    c = Comparison(before, after)
    c.animations.update({(a[0], a[0]): True for a in before.animations if a[6] == inserted_into})
    for name in ('textures', 'resources', 'general_resources', 'font_filters'):
        c.equal(name, getattr(before, name), getattr(after, name)[:len(getattr(before, name))])
    for i, a in enumerate(before.animations):
        c.equal('animation', (a[0], a[6]), (after.animations[i][0], after.animations[i][6]))
        if a[6] != inserted_into:
            c.animation('', a[0], a[0])
    for i, x in enumerate(before.instances):
        y = after.instances[i]
        c.equal(f'instance {i}', (x[0], x[1], x[5], x[6]), (y[0], y[1], y[5], y[6]))
        params = {p[2]: p[3] for p in before.init_params[x[7]:x[7] + x[4]]}
        c.init_params(f'instance {i}', x[7], x[4], y[7], y[4], params.get('ResourceId', NONE))
        names = before.process_flows()
        runs = after.execution(i)
        c.equal(f'execution of instance {i}', before.execution(i), {n: v for n, v in runs.items() if n in names})
        old, new = before.flow_params(i), after.flow_params(i)
        for name in names:
            c.equal(f'flow {name} of instance {i}', len(old[name]), len(new[name]))
            for p, q in zip(old[name], new[name]):
                c.param(f'flow {name} of instance {i}', p, q)


def compare_part(source, target, part, before, index, parent, unresolved, comparison_references, all_ids):
    """`part`: entry of "parts" in the result, `index`: position of what it was in the source"""
    kind = part['kind']
    renamed = {r['name']: r['oldName'] for r in part.get('renamed', [])}
    if 'oldName' in part:
        renamed[part['name']] = part['oldName']
    c = Comparison(source, target, renamed)
    if kind == 'animation':
        c.animation('', source.animations[index][0], part['id'])
        c.equal('index', target.animations[part['index']][0], part['id'])
    elif kind == 'object':
        c.equal('index', target.objects[part['index']][0], part['id'])
        names = [s[2] for s in source.sequences_of(source.animation_of(index))]
        sequences = [names.index(s[2]) if s[2] in names else None for s in target.sequences_of(target.animation_of(part['index']))]
        c.object(index, part['index'], sequences, ids=False)
        dropped = {d['name']: d['animatedObjects'] for d in part['sequences']['dropped']}
        kept = {s[2] for s in target.sequences_of(target.animation_of(part['index']))}
        c.equal('dropped sequences', {n for n in names if n not in kept}, set(dropped))
    else:
        c.equal('index', target.instances[part['index']][0], part['id'])
        c.instance(index, part['index'], parent, all_ids, unresolved)
    comparison_references.update(c.references)


def one_copy(cli, chunk, source_path, target_path, seed, output):
    rng = random.Random(seed)
    source, before = load(source_path), load(target_path)
    kinds = [k for k, ok in (('animation', source.animations), ('object', len(source.objects) > len(source.animations) and before.animations),
                             ('instance', source.instances and before.instances)) if ok]
    if not kinds:
        return None, {}
    kind = rng.choice(kinds)
    options, parent, into = [], None, None
    references = collections.Counter()

    def pick(rows, count):
        return rng.sample(rows, min(len(rows), count))

    if kind == 'animation':
        indices = pick(range(len(source.animations)), rng.choice((1, 1, 2)))
        parts = [f'animation:{source.animations[i][0]}' for i in indices]
    elif kind == 'object':
        # Small trees more often than whole animations would be by chance, and texture sets which are rare
        candidates = [i for i, o in enumerate(source.objects) if o[6] != ROOT]
        sets = [i for i in candidates if source.objects[i][6] == TEXTURE_SET]
        indices = pick(sets if sets and rng.random() < 0.3 else candidates, rng.choice((1, 1, 2, 3)))
        parts = [f'object:{i}' for i in indices]
        parent = rng.randrange(len(before.objects))
        into = before.animations[before.animation_of(parent)][6]
        children = before.children('objects', parent)
        if children and rng.random() < 0.5:
            options = ['--before', rng.choice(children)]
        else:
            options = ['--parent', parent]
        if rng.random() < 0.5:
            options.append('--add-sequences')
    else:
        indices = pick(range(len(source.instances)), rng.choice((1, 1, 2)))
        parts = [f'instance:{i}' for i in indices]
        if rng.random() < 0.8:
            parent = rng.randrange(len(before.instances))
            children = before.children('instances', parent)
            options = ['--before', rng.choice(children)] if children and rng.random() < 0.5 else ['--parent', parent]
        if rng.random() < 0.5:
            options.append('--add-flows')

    command = f'copy {source_path} {" ".join(parts)} --into {target_path} {" ".join(map(str, options))}'
    try:
        try:
            result = copy(cli, source_path, parts, target_path, output, *options)
        except Difference as e:
            if source_path == target_path and "they can't be part of it" in str(e):
                return None, {'self containing refused': 1}
            raise
        after = Gui(output)
        for problem in check_file(after):
            raise Difference(problem)

        if into is not None:
            changed = Comparison(before, after)
            a = before.animations[before.animation_index(next(x[0] for x in before.animations if x[6] == into))]
            old_objects = before.tree('objects', a[5])
            new = after.animations[after.animation_index(a[0])]
            copied = {i for p in result['parts'] for i in range(p['index'], p['index'] + p['objects'])}
            kept = [i for i in range(new[5], new[5] + new[1]) if i not in copied]
            changed.equal('objects that were there', [before.objects[i][0] for i in old_objects], [after.objects[i][0] for i in kept])
            old_sequences = before.sequences_of(before.animation_index(a[0]))
            new_sequences = after.sequences_of(after.animation_index(a[0]))
            added = [s for s in new_sequences if s not in old_sequences]
            changed.equal('sequences that were there', old_sequences, [s for s in new_sequences if s not in added])
            changed.equal('added sequences', sorted(x['name'] for p in result['parts'] for x in p['sequences'].get('added', [])), sorted(s[2] for s in added))
            for i, j in zip(old_objects, kept):
                for s, sequence in enumerate(new_sequences):
                    if sequence in added:
                        changed.equal(f'object {j} added sequence', (0, 0, 0, 0, 0), after.object_sequences[after.objects[j][8] + s][:5])
                    else:
                        changed.object_sequence(f'object {i}', before.objects[i][8] + old_sequences.index(sequence), after.objects[j][8] + s)
                changed.init_params(f'object {i}', before.objects[i][7], before.objects[i][1], after.objects[j][7], after.objects[j][1])
        check_unchanged(before, after, into)

        ids = {}
        if kind == 'instance':
            for index, part in zip(indices, result['parts']):
                for i, j in zip(source.tree('instances', index), after.tree('instances', part['index'])):
                    ids[source.instances[i][0]] = after.instances[j][0]
        unresolved = []
        for index, part in zip(indices, result['parts']):
            compare_part(source, after, part, before, index, parent, unresolved, references, ids)

        for what, name, old, new in unresolved:
            if source_path == target_path:
                expected = old
            else:
                other = source.by_id('instances', old) if name not in MESSAGE_OBJECT_PARAMS else None
                match = [i[0] for i in after.instances if other and (i[5], i[6]) == (other[5], other[6])]
                expected = match[0] if match else NONE
                if not match and not any(name in w and str(old) in w for w in result['warnings']):
                    raise Difference(f'{what} {name}: no warning')
            if new != expected:
                raise Difference(f'{what} {name}: {old} became {new} instead of {expected}')

        check_validation(cli, chunk, output, source_path, target_path, len(parts))

        # Again: everything that came along is there already
        if kind != 'object' or '--parent' in options:
            again = copy(cli, source_path, parts, output, output, *options)
            twice = Gui(output)
            if again['created']:
                raise Difference(f'the second copy created {again["created"][:3]}')
            for name in ('textures', 'resources', 'general_resources', 'font_filters'):
                if len(getattr(twice, name)) != len(getattr(after, name)):
                    raise Difference(f'the second copy added {name}')
            for problem in check_file(twice, copies=2):
                raise Difference('second copy: ' + problem)
            check_validation(cli, chunk, output, source_path, target_path, 2 * len(parts))

        code, out, err = run(cli, 'roundtrip', output, '--compact')
        if code != 0:
            raise Difference(f'roundtrip: {out[:300]} {err[:300]}')
    except Exception as e:  # also a crash of the parser: the file is broken
        return f'{type(e).__name__}: {e}\n    {command}', references

    references[kind + ' parts'] += len(parts)
    references['warnings'] += len(result['warnings'])
    references['renamed textures'] += sum(c['kind'] == 'texture' and 'oldName' in c for c in result['created'])
    references['references set to none'] += sum('set to -1' in w for w in result['warnings'])
    return None, references


def one_render(cli, chunk, source_path, target_path, seed, output):
    """An animation has to look the same in another file"""
    rng = random.Random(seed)
    source = load(source_path)
    if not source.animations:
        return None, {}  # a list of font filters
    animation = rng.choice(source.animations)
    try:
        part = copy(cli, source_path, [f'animation:{animation[0]}'], target_path, output)['parts'][0]
        check_validation(cli, chunk, output, source_path, target_path, 1)
        sequences = source.sequences_of(source.animation_index(animation[0]))
        motion = ['--sequence', rng.choice(sequences)[0], '--frame', rng.randrange(40)] if sequences else []
        images = []
        for options in ([], motion):  # at rest and in motion
            for path, id_ in ((source_path, animation[0]), (output, part['id'])):
                image = pathlib.Path(output).with_suffix(f'.{len(images)}.png')
                code, out, err = run(cli, 'render', path, '--animation', id_, *options, '--size', '640x360', '--fit', '--software', '--chunk', chunk, '-o', image, '--compact')
                if code != 0:
                    raise Difference(f'render failed: {err.strip()}')
                stats = json.loads(out)['stats']
                stats['missingTextures'] = sorted(m['path'] for m in stats['missingTextures'])  # (with their IDs, in any order)
                images.append((image.read_bytes(), stats))
        if images[0] != images[1] or images[2] != images[3]:
            raise Difference('the copy looks different')
        return None, {'rendered': 1, 'renders with quads': int(images[0][1]['quads'] > 0), 'renders that differ in motion': int(images[0][0] != images[2][0])}
    except Exception as e:
        return f'{type(e).__name__}: {e}\n    render of animation {animation[0]} of {source_path} in {target_path}', {}


def special_cases(cli, chunk, out):
    """Options and errors, with files that are known to have what is needed"""
    ui = pathlib.Path(chunk) / 'ui'
    title, condition, note = ui / 'title/title.gui', ui / 'quest/quest_condition.gui', ui / 'note/left_page.gui'
    problems = []
    checks = 0

    def check(ok, message):
        nonlocal checks
        checks += 1
        if not ok:
            problems.append(message)

    g = load(str(title))
    animation = g.animations[g.animation_index(2)]
    child = next(i for i, o in enumerate(g.objects) if o[6] != ROOT)
    target = load(str(condition))
    output = out / 'special.gui'

    def fails(message, *args, output=out / 'must_not_exist.gui'):
        code, stdout, stderr = run(cli, 'copy', *args, '-o', output)
        check(code == 1 and message in stderr and not stdout.strip(), f'{args}: expected an error with {message!r}, got {code} {stderr!r}')
        check(not output.exists(), f'{args}: wrote a file')

    fails('Say where the objects go', title, f'object:{child}', '--into', condition)
    fails('there is no object', title, 'object:99999', '--into', condition, '--parent', 0)
    fails('there is no object', title, f'object:{child}', '--into', condition, '--parent', 99999)
    fails('Invalid part', title, 'texture:1', '--into', condition)
    fails('Invalid part', title, 'title', '--into', condition)
    fails('is not an index', title, 'object:x', '--into', condition, '--parent', 0)
    fails('No animation with', title, 'animation:nothing', '--into', condition)
    fails('No instance with', title, 'instance:nothing', '--into', condition)
    fails('is the root of an animation', title, f'object:{animation[5]}', '--into', condition, '--parent', 0)
    fails('given twice', title, 'animation:2', 'animation:title', '--into', condition)
    fails("can't be copied in the same call", title, f'object:{child}', 'instance:0', '--into', condition, '--parent', 0)
    fails('animations have no parent', title, 'animation:2', '--into', condition, '--parent', 0)
    fails('exactly one part', title, 'instance:0', 'instance:1', '--into', condition, '--name', 'x')
    fails('already', title, 'animation:2', '--into', condition, '--name', target.animations[0][6])
    fails('is not a child of', title, f'object:{child}', '--into', condition, '--parent', 1, '--before', 0)
    fails('No such file', title, 'animation:2', '--into', out / 'nothing.gui')
    fails('3D', note, 'animation:' + str(load(str(note)).animations[0][0]), '--into', condition)
    code, _, stderr = run(cli, 'copy', title, 'animation:2', '--into', condition)
    check(code == 1 and '--output' in stderr, 'no output: ' + stderr)
    code, _, _ = run(cli, 'copy', title, 'animation:2', '-o', output)
    check(code == 2, 'no --into')

    # An animation can't contain itself: something that plays another animation of the file goes into that one
    for g2 in (g, target, load(str(ui / 'hud/hud_gauge.gui')), load(str(ui / 'common_menu/window_main.gui'))):
        playing = [(i, struct.unpack_from('<iI', g2.data, g2.extend + o[9])) for i, o in enumerate(g2.objects) if o[6] == CHILD_ANIMATION_ROOT]
        playing = [(i, x[1]) for i, x in playing if x[0] == -1]
        if playing:
            i, played = playing[0]
            root = g2.animations[g2.animation_index(played)][5]
            fails("they can't be part of it", g2.path, f'object:{i}', '--into', g2.path, '--parent', root)
            break
    else:
        check(False, 'no file for the nesting test')

    # --dry-run says the same and writes nothing, --in-place overwrites the target only
    working = out / 'in_place.gui'
    working.write_bytes(condition.read_bytes())
    code, stdout, _ = run(cli, 'copy', title, 'animation:2', '--into', working, '--dry-run')
    dry = json.loads(stdout)
    check(code == 0 and 'output' not in dry and working.read_bytes() == condition.read_bytes(), '--dry-run changed the file')
    code, stdout, _ = run(cli, 'copy', title, 'animation:2', '--into', working, '--in-place')
    wet = json.loads(stdout)
    check(code == 0 and pathlib.Path(wet.pop('output')) == working.resolve() and wet == dry, '--in-place differs from --dry-run')
    check(Gui(working).animations[wet['parts'][0]['index']][0] == wet['parts'][0]['id'], '--in-place did not write')

    # --name
    named = copy(cli, title, ['animation:2'], condition, output, '--name', 'my_title')['parts'][0]
    h = Gui(output)
    check(named['name'] == 'my_title' == h.animations[named['index']][6] == h.objects[h.animations[named['index']][5]][5], '--name of an animation')
    named = copy(cli, title, [f'object:{child}'], condition, output, '--parent', 0, '--name', 'my_object')['parts'][0]
    check(Gui(output).objects[named['index']][5] == 'my_object', '--name of an object')

    # --no-animations / flows / sequences
    playing = next(i for i, x in enumerate(g.instances) if {p[2]: p[3] for p in g.init_params[x[7]:x[7] + x[4]]}.get('AnimationId') == 2)
    result = copy(cli, title, [f'instance:{playing}'], condition, output, '--parent', 0, '--no-animations')
    check(not any(c['kind'] == 'animation' for c in result['created']) and any('--no-animations' in w for w in result['warnings']), '--no-animations')
    check(len(Gui(output).animations) == len(target.animations), '--no-animations copied one')

    dropped = copy(cli, title, [f'instance:{playing}'], condition, output, '--parent', 0)
    check(dropped['parts'][0]['flows']['droppedParams'], 'no dropped flow params')
    added = copy(cli, title, [f'instance:{playing}'], condition, output, '--parent', 0, '--add-flows')
    h = Gui(output)
    flows = {c['name'] for c in added['created'] if c['kind'] == 'flow'}
    check(flows == set(dropped['parts'][0]['flows']['droppedParams']) and not added['parts'][0]['flows']['droppedParams'], '--add-flows')
    check(set(h.process_flows()) == set(target.process_flows()) | flows, '--add-flows added other ones')
    for name in flows:
        check(all(h.execution(i)[name] for i in range(len(target.instances))), '--add-flows: the other instances have to run in it')

    # Saving with shared values turns 0 into -0 here, that doesn't make it another animation
    log = ui / 'hud/hud_itemLog.gui'
    copy(cli, log, ['instance:1'], log, output)
    check(not copy(cli, log, ['instance:1'], output, out / 'special_2.gui')['created'], 'an animation with -0 instead of 0 was copied again')

    # The second object needs a sequence in which the first one only has a flag, that has to be there already
    hud, mission = ui / 'start_menu/customize_hud.gui', ui / 'leaders/l_mission.gui'
    result = copy(cli, hud, ['object:80', 'object:107'], mission, output, '--before', 44, '--add-sequences')
    h, first = Gui(output), result['parts'][0]
    names = [s[2] for s in h.sequences_of(h.animation_of(first['index']))]
    source = load(str(hud))
    old_names = [s[2] for s in source.sequences_of(source.animation_of(80))]
    for sequence in result['parts'][1]['sequences']['added']:
        old = source.object_sequences[source.objects[80][8] + old_names.index(sequence['name'])]
        check(h.object_sequences[h.objects[first['index']][8] + names.index(sequence['name'])][0] == old[0], 'flag in the sequence of another part')

    def errors():
        return validate(cli, chunk, output)[str(output)]['errors']

    # Another texture has the name already
    result = copy(cli, ui / 'barter/barter_get.gui', ['animation:1'], ui / 'common/buySellWindow.gui', output)
    renamed = [c for c in result['created'] if c['kind'] == 'texture' and c.get('oldName') == 'icon']
    names = [x[2] for x in Gui(output).textures]
    check(len(renamed) == 1 and len(set(names)) == len(names) and errors() == 0, 'a texture with a name that is taken')

    def instance_params(g, i):
        x = g.instances[i]
        return {p[2]: p[3] for p in g.init_params[x[7]:x[7] + x[4]]}

    # Instances that aren't copied and that the target doesn't have
    result = copy(cli, ui / 'chara_make/chara_make.gui', ['instance:26'], condition, output)
    params = instance_params(Gui(output), result['parts'][0]['index'])
    check(params['PrevArrowInstID'] == params['NextArrowInstID'] == NONE and errors() == 0, 'reference to an instance that is not there')
    check(sum('set to -1' in w for w in result['warnings']) == 2, 'no warning about an instance that is not there')

    # The target has the instance, but there it plays an animation without the object that MsgNumObjID is about. In the game's files
    # the instance MsgInstID is always below the one that refers to it (and is copied along), so this makes one that isn't
    path = ui / 'common/buySellWindow.gui'
    original = Gui(path)
    user = next(i for i, x in enumerate(original.instances) if x[5] == 'num_input_select')
    wanted = instance_params(original, user)['MsgNumObjID']
    result = copy(cli, path, [f'instance:{user}'], path, out / 'message_1.gui')
    message = Gui(out / 'message_1.gui').instances[result['parts'][0]['index'] + 1:]
    message = next(x for x in message if x[5].startswith('a_numSelect'))
    index = next(i for i, x in enumerate(Gui(out / 'message_1.gui').instances) if x[0] == message[0])
    other = next(a[0] for a in original.animations if wanted not in {x[0] for x in original.objects[a[5]:a[5] + a[1]]})
    for source, target_file, assignment in (('message_1.gui', 'message_2.gui', f'instance:{user}.MsgInstID={message[0]}'),
                                            ('message_2.gui', 'message_3.gui', f'instance:{index}.AnimationId={other}')):
        code, _, stderr = run(cli, 'set', out / source, assignment, '-o', out / target_file)
        check(code == 0, stderr)
    result = copy(cli, out / 'message_2.gui', [f'instance:{user}'], out / 'message_3.gui', output)
    params = instance_params(Gui(output), result['parts'][0]['index'])
    check((params['MsgInstID'], params['MsgNumObjID']) == (message[0], NONE), 'MsgNumObjID of an instance that plays something else')
    check(any('MsgNumObjID' in w and 'set to -1' in w for w in result['warnings']), 'no warning about MsgNumObjID')
    result = copy(cli, out / 'message_2.gui', [f'instance:{user}'], out / 'message_2.gui', output)
    check(instance_params(Gui(output), result['parts'][0]['index'])['MsgNumObjID'] == wanted, 'MsgNumObjID in the same file')
    return problems, checks


def call(job):
    function, args = job
    return function(*args)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--cli', required=True)
    parser.add_argument('--chunk', required=True)
    parser.add_argument('--out', help='directory for the written files (default: a temporary one)')
    parser.add_argument('--jobs', type=int, default=8)
    parser.add_argument('--count', type=int, default=240, help='random copies')
    parser.add_argument('--renders', type=int, default=40, help='animations that are rendered in both files')
    parser.add_argument('--seed', type=int, default=1)
    args = parser.parse_args()
    args.cli = str(pathlib.Path(args.cli).resolve())

    with tempfile.TemporaryDirectory() as temporary:
        out = pathlib.Path(args.out or temporary).resolve()
        out.mkdir(parents=True, exist_ok=True)

        groups = collections.defaultdict(list)  # 2D / 3D
        for path in sorted((pathlib.Path(args.chunk) / 'ui').rglob('*.gui')):
            head = path.open('rb').read(16)
            if head[:4] == b'GUI\0' and struct.unpack_from('<I', head, 4)[0] == 144150:
                groups[struct.unpack_from('<I', head, 12)[0] & 2].append(str(path))

        rng = random.Random(args.seed)
        jobs = []
        for i in range(args.count + args.renders):
            files = groups[2 if rng.random() < 0.15 else 0]
            source = rng.choice(files)
            target = source if i < args.count and rng.random() < 0.15 else rng.choice(files)
            if i < args.count:
                jobs.append((one_copy, (args.cli, args.chunk, source, target, rng.random(), str(out / f'copy_{i}.gui'))))
            else:
                jobs.append((one_render, (args.cli, args.chunk, source, target, rng.random(), str(out / f'render_{i}.gui'))))

        problems, checks = special_cases(args.cli, args.chunk, out)
        totals = collections.Counter({'option / error checks': checks})
        validation = validate(args.cli, args.chunk, pathlib.Path(args.chunk) / 'ui')
        with concurrent.futures.ProcessPoolExecutor(args.jobs, initializer=set_validation, initargs=(validation,)) as pool:
            for problem, counts in pool.map(call, jobs):
                totals.update(counts)
                if problem:
                    problems.append(problem)

    print(', '.join(f'{v} {k}' for k, v in sorted(totals.items())))
    for problem in problems[:20]:
        print('FAILED:', problem)
    print(f'{len(problems)} of {len(jobs)} random copies / renders and {checks} other checks failed' if problems else 'ok')
    return 1 if problems else 0


if __name__ == '__main__':
    sys.exit(main())
