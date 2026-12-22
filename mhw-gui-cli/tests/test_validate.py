"""Tests `mhw-gui-cli validate` with the files of the game.

usage: python test_validate.py --cli <mhw-gui-cli.exe> --chunk <chunk dir> [--out DIR] [--jobs 8] [--fuzz 800] [--seed 1]

 - calibration: no file of the game has an error, warnings are as rare as they were when the checks were made
 - every check of `validate --list-checks` finds a file that was broken for it (by changing bytes of a real file), at the right place
   and without other errors
 - truncated and randomly damaged files are reported (or found to be fine), never a crash or a hang, also in the other commands
 - exit codes, --strict, --limit, directories, errors of the command line

Exit code 0 if everything passed, 1 otherwise.
"""

import argparse
import collections
import json
import pathlib
import random
import re
import struct
import subprocess
import sys
import tempfile
import time
from concurrent.futures import ThreadPoolExecutor

COUNTS = ("instanceID flowID variableID startInstance animation sequence object objseq initparam param key instance flow flowprocess flowInput flowSwitch "
          "flowFunction action inputCondition switchCondition switchOperator variable texture font fontfilter message resource generalresource "
          "cameraSetting instExeParam vertexSize optionBits width height").split()
OFFSETS = ("startFlow animation sequence object objseq initparam param instance flow flowprocess flowInput flowSwitch flowFunction action inputCondition "
           "switchOperator switchCondition variable texture font fontfilter message resource generalresource cameraSetting string key kv8 kv32 kv128 "
           "extend exeStart vertex").split()
SIZES = {"animation": 32, "sequence": 16, "object": 56, "objseq": 24, "initparam": 32, "param": 48, "instance": 56, "flow": 32, "flowprocess": 48,
         "texture": 64, "resource": 24, "generalresource": 24, "key": 16}

# (offset, struct format) of the members that are used here
MEMBERS = {
    "animation": {"id": (0, "I"), "objects": (4, "H"), "sequences": (6, "H"), "drawable": (8, "H"), "animated": (10, "H"), "root": (12, "I"), "name": (16, "I"), "sequence": (24, "I")},
    "sequence": {"id": (0, "I"), "name": (8, "I")},
    "object": {"id": (0, "I"), "initnum": (4, "B"), "animated": (5, "B"), "next": (8, "i"), "child": (12, "i"), "name": (16, "I"), "type": (24, "I"),
               "init": (32, "I"), "objseq": (40, "I"), "extend": (48, "i")},
    "objseq": {"initnum": (2, "B"), "paramnum": (3, "B"), "loop": (4, "h"), "frames": (6, "h"), "init": (8, "I"), "param": (16, "I")},
    "initparam": {"type": (0, "B"), "use": (1, "B"), "name": (16, "I"), "value": (24, "I")},
    "param": {"type": (0, "B"), "count": (1, "B"), "parent": (16, "I"), "name": (24, "I"), "key": (32, "I"), "value": (40, "I")},
    "key": {"data": (0, "I"), "curve": (8, "I")},
    "instance": {"id": (0, "I"), "next": (8, "i"), "child": (12, "i"), "initnum": (16, "I"), "name": (24, "I"), "type": (32, "I"), "init": (40, "I"), "extend": (48, "i")},
    "flow": {"id": (0, "I"), "type": (4, "I"), "name": (16, "I"), "process": (24, "I")},
    "flowprocess": {"loop": (0, "I"), "frames": (4, "I"), "paramnum": (8, "I"), "param": (12, "I"), "actions": (16, "I"), "end": (20, "I"), "endparam": (24, "I"), "flow": (32, "I")},
    "texture": {"id": (0, "I"), "meta": (4, "I"), "width": (12, "H"), "invx": (32, "f"), "path": (48, "I"), "name": (56, "I")},
    "resource": {"id": (0, "I"), "path": (16, "I")},
    "generalresource": {"id": (0, "I"), "type": (4, "I"), "path": (16, "I")},
}

INT, FLOAT, BOOL, VECTOR, TEXTURE, ANIMATION, GUIRESOURCE, FONT_FILTER, SEQUENCE, INIT_BOOL, INIT_INT, GENERALRESOURCE = 1, 2, 3, 4, 7, 11, 13, 14, 16, 17, 18, 19
TRIGGER, HERMITE2 = 2, 8
TYPES = {"Root": 473969240, "Null": 796866380, "Texture": 459477923, "TextureSet": 1332881660, "Child": 663214884, "BaseModel": 2129076721}
INST_NULL, INST_ROOT = 1100687399, 1923362099
NAN = float("nan")


class Gui:
    """The bytes of a .gui file with just enough knowledge to break something on purpose."""

    def __init__(self, path):
        self.path = path
        self.b = bytearray(path.read_bytes())

    def copy(self):
        other = Gui.__new__(Gui)
        other.path, other.b = self.path, bytearray(self.b)
        return other

    def read(self, position, fmt):
        return struct.unpack_from("<" + fmt, self.b, position)[0]

    def write(self, position, fmt, value):
        struct.pack_into("<" + fmt, self.b, position, value)

    @staticmethod
    def count_at(name):
        return 24 + 4 * COUNTS.index(name)

    @staticmethod
    def offset_at(name):
        return 160 + 8 * OFFSETS.index(name)

    def num(self, table):
        return self.read(self.count_at(table), "I")

    def offset(self, table):
        return self.read(self.offset_at(table), "Q")

    def at(self, table, index, member):
        offset, fmt = MEMBERS[table][member]
        return self.offset(table) + SIZES[table] * index + offset, fmt

    def get(self, table, index, member):
        return self.read(*self.at(table, index, member))

    def set(self, table, index, member, value):
        self.write(*self.at(table, index, member), value)

    def string(self, offset):
        start = self.offset("string") + offset
        return self.b[start:self.b.index(0, start)].decode("latin-1")

    def name(self, table, index, member="name"):
        return self.string(self.get(table, index, member))

    def all(self, table):
        return range(self.num(table))

    def init_params(self, table, index):
        """name -> index of the init params of an object / object sequence / instance"""
        first = self.get(table, index, "init")
        return {self.name("initparam", i): i for i in range(first, first + self.get(table, index, "initnum"))}

    def params(self, table, index):
        first = self.get(table, index, "param")
        return range(first, first + self.get(table, index, "paramnum"))

    def animation_of(self, obj):
        return next(a for a in self.all("animation") if 0 <= obj - self.get("animation", a, "root") < self.get("animation", a, "objects"))

    def value32(self, initparam, fmt="i"):
        return self.read(self.offset("kv32") + self.get("initparam", initparam, "value"), fmt)

    def append(self, data):
        """Adds bytes to the end of the file, returns where they are"""
        while len(self.b) % 16:
            self.b.append(0)
        position = len(self.b)
        self.b += data
        self.write(8, "I", len(self.b))
        return position

    def new_value(self, table, index, *values, fmt="i"):
        """Gives an init param / param values of its own, the ones in the file are shared. Causes a value-out-of-table warning."""
        area = {VECTOR: "kv128", BOOL: "kv8"}.get(self.get(table, index, "type"), "kv32")
        position = self.append(struct.pack(f"<{len(values)}{fmt}", *values))
        self.set(table, index, "value", position - self.offset(area))

    def extend(self, obj):
        return self.offset("extend") + self.get("object", obj, "extend")


# ----------------------------------------------------------------------------------------------------------------------
# One way to provoke every check. A case gets a function that finds things in the files of the game, changes a copy and returns it
# together with the place where the problem has to be reported
# ----------------------------------------------------------------------------------------------------------------------

CASES = []


def case(code, also=(), chunk=True):
    """`also`: errors that come along inevitably"""

    def register(function):
        CASES.append((code, function, set(also), chunk))
        return function

    return register


class Files:
    def __init__(self, paths):
        self.paths = paths
        self.loaded = {}

    def __iter__(self):
        for path in self.paths:
            if path not in self.loaded:
                self.loaded[path] = Gui(path)
            yield self.loaded[path]

    def find(self, table, condition):
        """A copy of the first file with an entry that fits, and the index of the entry"""
        for gui in self:
            for index in gui.all(table):
                if condition(gui, index):
                    return gui.copy(), index
        raise LookupError(f"no file has a {table} like that")

    def find_init_param(self, table, name, condition=lambda g, p: True):
        gui, owner = self.find(table, lambda g, i: name in g.init_params(table, i) and condition(g, g.init_params(table, i)[name]))
        return gui, owner, gui.init_params(table, owner)[name]


def simple(code, table, member, value, condition=lambda g, i: True, place=None, also=()):
    """Sets one member of the first entry that fits. The value may be a function of (gui, index)"""

    @case(code, also)
    def run(files):
        gui, index = files.find(table, condition)
        gui.set(table, index, member, value(gui, index) if callable(value) else value)
        return gui, place(gui, index) if callable(place) else place or f"{table}:{index}"


def init_value(code, table, name, *values, fmt="i", also=(), condition=lambda g, p: True):
    """Another value for an init param"""

    @case(code, also)
    def run(files):
        gui, owner, param = files.find_init_param(table, name, condition)
        if gui.get("initparam", param, "type") == INIT_INT:
            gui.set("initparam", param, "value", values[0])
        else:
            gui.new_value("initparam", param, *values, fmt=fmt)
        return gui, f"{table}:{owner}.{name}"


def header(code, field, value, place="header", also=()):
    @case(code, also)
    def run(files):
        gui, _ = files.find("instance", lambda g, i: g.num("animation") > 1)
        position, fmt = (Gui.offset_at(field[1:]), "Q") if field[0] == "@" else (Gui.count_at(field), "I")
        gui.write(position, fmt, value(gui) if callable(value) else value)
        return gui, place


# --- bytes

@case("not-a-gui-file")
def _(files):
    gui = next(iter(files)).copy()
    gui.b[0:3] = b"XUI"
    return gui, "file"


@case("unsupported-version")
def _(files):
    gui = next(iter(files)).copy()
    gui.write(4, "I", 0x22715)
    return gui, "header"


@case("file-truncated", also={"table-out-of-file"})
def _(files):
    gui = next(iter(files)).copy()
    del gui.b[-100:]
    return gui, "file"


@case("file-size")
def _(files):
    gui = next(iter(files)).copy()
    gui.b += bytes(32)
    return gui, "header"


header("table-out-of-file", "@object", 1 << 40)
header("table-out-of-file", "param", 0x7FFFFFFF)
header("table-overlap", "@object", lambda g: g.offset("animation"))
header("table-overlap", "@kv32", lambda g: g.offset("param") + 16)
header("unsupported-table", "flowInput", 1)
header("execution-params", "instExeParam", 0)


@case("table-misaligned")
def _(files):
    gui, _ = files.find("animation", lambda g, i: g.num("animation") == 1)
    gui.write(Gui.offset_at("animation"), "Q", gui.append(bytes(8) + gui.b[gui.offset("animation"):gui.offset("animation") + 32]) + 8)
    return gui, "header"


simple("string-out-of-file", "object", "name", 0x7FFFFFF0)
simple("string-out-of-file", "texture", "path", 0x7FFFFFF0)
simple("param-type-invalid", "initparam", "type", 0)
simple("param-type-invalid", "param", "type", 21)
simple("value-out-of-file", "param", "value", 0x7FFFFFF0, lambda g, i: g.get("param", i, "count") > 0)
simple("value-out-of-file", "object", "extend", 0x7FFFFFF0, lambda g, i: g.get("object", i, "extend") != -1)
simple("value-out-of-file", "key", "curve", 0x7FFFFFF0, lambda g, i: g.get("key", i, "curve") != 0)
simple("value-count", "param", "value", 0xFFFFFFFF, lambda g, i: g.get("param", i, "count") > 0)


@case("string-characters")
def _(files):
    gui, index = files.find("object", lambda g, i: len(g.name("object", i)) > 2)
    gui.b[gui.offset("string") + gui.get("object", index, "name")] = 0xE9
    return gui, f"object:{index}"


@case("value-out-of-table")
def _(files):
    gui, owner, param = files.find_init_param("object", "PosX")
    gui.new_value("initparam", param, 1.0, fmt="f")
    return gui, f"initparam:{param}"


@case("font-filter-type")
def _(files):
    gui = next(g for g in files if g.num("fontfilter")).copy()
    gui.write(gui.offset("fontfilter"), "I", 0x12345678)
    return gui, "fontfilter:0"


@case("not-checked", chunk=False)
def _(files):
    gui, _ = files.find("texture", lambda g, i: True)
    return gui, "file"


# --- structure

def first_with_previous(table):
    """Copies the ID of the entry in front of it"""
    return lambda g, i: g.get(table, i - 1, "id")


simple("id-duplicate", "object", "id", first_with_previous("object"), lambda g, i: i == 1 and g.get("animation", 0, "objects") > 1 and not g.get("object", i, "animated"))
simple("id-duplicate", "texture", "id", first_with_previous("texture"), lambda g, i: i == 1 and not any(g.value32(p) == g.get("texture", 1, "id") for p in g.all("initparam") if g.get("initparam", p, "type") == TEXTURE),
       also={"texture-missing"})
simple("id-reserved", "animation", "id", 0, lambda g, i: g.num("instance") == 0 and not any(g.get("object", o, "type") == TYPES["Child"] for o in g.all("object")))
simple("name-duplicate", "instance", "name", lambda g, i: g.get("instance", i - 1, "name"), lambda g, i: i == 1)
simple("name-duplicate", "animation", "name", lambda g, i: g.get("animation", i - 1, "name"), lambda g, i: i == 1)
header("next-id", "instanceID", 1)
header("next-id", "flowID", 1)
header("view-size", "width", 0)

simple("index-out-of-range", "object", "init", 0x7FFFFFF0, lambda g, i: g.get("object", i, "initnum") > 0, also={"entry-orphaned"})
simple("index-out-of-range", "param", "key", 0x7FFFFFF0, lambda g, i: g.get("param", i, "count") > 0 and i < g.offset("exeStart"), also={"entry-orphaned"})
simple("index-out-of-range", "instance", "next", 100000, lambda g, i: g.get("instance", i, "next") == -1)
simple("index-out-of-range", "flow", "process", 1000, lambda g, i: g.get("flow", i, "type") == 2, also={"flows"})
simple("index-out-of-range", "flowprocess", "flow", 1000)
simple("index-out-of-range", "animation", "objects", 65535, lambda g, i: g.num("animation") == 1 and g.num("object") < 65535, also={"object-tree", "animation-counts"})
simple("entry-orphaned", "object", "initnum", lambda g, i: g.get("object", i, "initnum") - 1, lambda g, i: g.get("object", i, "initnum") > 0,
       place=lambda g, i: f"initparam:{g.get('object', i, 'init') + g.get('object', i, 'initnum')}")
simple("entry-shared", "object", "init", lambda g, i: g.get("object", i, "init") - 1, lambda g, i: i > 1 and g.get("object", i, "initnum") > 0 and g.get("object", i - 1, "initnum") > 0,
       place=lambda g, i: f"initparam:{g.get('object', i, 'init')}", also={"entry-orphaned", "param-duplicate"})
simple("animation-layout", "animation", "sequence", 1, lambda g, i: i == 0 and g.num("sequence") > g.get("animation", 0, "sequences") and g.num("animation") > 1, also={"sequence-missing"})
simple("animation-layout", "object", "objseq", 0, lambda g, i: i == g.get("animation", 0, "objects") - 1 and i > 1 and not g.get("object", i, "animated") and not g.get("object", 0, "animated")
       and not any(g.get("objseq", s, "initnum") for s in range(g.get("animation", 0, "sequences"))))
simple("animation-root", "object", "type", TYPES["Null"], lambda g, i: i == 0)
simple("animation-counts", "animation", "drawable", 0, lambda g, i: g.get("animation", i, "drawable") > 0)
simple("animation-counts", "animation", "animated", 60000)
simple("object-tree", "object", "child", lambda g, i: i, lambda g, i: g.get("object", i, "child") == -1 and g.get("object", i, "type") != TYPES["Root"])
simple("object-tree", "object", "next", 0, lambda g, i: g.get("object", i, "next") == -1 and i > 0 and g.animation_of(i) == 0, place="object:0")
simple("object-tree", "object", "child", -1, lambda g, i: g.get("object", i, "child") != -1, place=lambda g, i: f"object:{i + 1}")
simple("object-type", "object", "type", 0x12345678, lambda g, i: i > 0 and g.get("object", i, "type") == TYPES["Texture"])
simple("object-type", "instance", "type", TYPES["Null"])
simple("object-type-unused", "object", "type", TYPES["BaseModel"], lambda g, i: g.get("object", i, "type") == TYPES["Texture"])
simple("object-type-unused", "instance", "type", INST_ROOT)
simple("extend-data", "object", "extend", -1, lambda g, i: g.get("object", i, "type") == TYPES["Child"])
simple("extend-data-unused", "object", "extend", 0, lambda g, i: g.get("object", i, "extend") == -1 and any(g.get("object", o, "extend") != -1 for o in g.all("object")))
simple("extend-data-unused", "instance", "extend", 0, lambda g, i: any(g.get("object", o, "extend") != -1 for o in g.all("object")))
simple("animated-param-count", "object", "animated", lambda g, i: g.get("object", i, "animated") + 1, also={"animation-counts"})


@case("object-order")
def _(files):
    # Two siblings without children, the parent goes to the second one first
    def fits(g, i):
        child = g.get("object", i, "child")
        after = g.get("object", child, "next") if child != -1 else -1
        return after != -1 and g.get("object", child, "child") == -1 and g.get("object", after, "child") == -1

    gui, parent = files.find("object", fits)
    a = gui.get("object", parent, "child")
    b = gui.get("object", a, "next")
    gui.set("object", a, "next", gui.get("object", b, "next"))
    gui.set("object", b, "next", a)
    gui.set("object", parent, "child", b)
    return gui, f"animation:{gui.animation_of(parent)}"


@case("use-flag")
def _(files):
    gui, owner, param = files.find_init_param("object", "PosX", lambda g, p: not g.get("initparam", p, "use"))
    gui.set("initparam", param, "use", 1)
    return gui, f"object:{owner}.PosX"


@case("use-flag")
def _(files):
    gui, owner, param = files.find_init_param("instance", "PosX")
    gui.set("initparam", param, "use", 1)
    return gui, f"instance:{owner}.PosX"


def with_quads(g, i):
    return g.get("object", i, "type") == TYPES["TextureSet"] and g.read(g.extend(i), "I") > 0


@case("vertices")
def _(files):
    gui, index = files.find("object", with_quads)
    gui.write(Gui.count_at("vertexSize"), "I", gui.num("vertexSize") + 32)
    gui.append(bytes(64))
    return gui, "file"


@case("texture-set-rect")
def _(files):
    gui, index = files.find("object", with_quads)
    gui.write(gui.extend(index) + 8, "f", -4000.0)
    return gui, f"object:{index}"


simple("param-parent", "param", "parent", 54321)
simple("param-parent", "param", "parent", 54321, lambda g, i: g.num("instance") and i == g.offset("exeStart"), also={"execution-params"})
simple("instance-tree", "instance", "child", lambda g, i: i, lambda g, i: i == 1 and g.get("instance", 0, "next") != 1 and g.get("instance", 0, "child") != 1 and g.get("instance", 1, "child") == -1
       and g.num("startInstance") != 1)
simple("instance-tree", "instance", "next", lambda g, i: g.get("instance", i, "child"), lambda g, i: g.get("instance", i, "next") == -1 and g.get("instance", i, "child") != -1,
       place=lambda g, i: f"instance:{g.get('instance', i, 'child')}")
header("start-instance", "startInstance", 100000)


@case("start-instance")
def _(files):
    gui, index = files.find("instance", lambda g, i: g.get("instance", i, "child") != -1)
    gui.write(Gui.count_at("startInstance"), "I", gui.get("instance", index, "child"))
    return gui, "header"


simple("execution-params", "key", "data", 9999, lambda g, i: g.num("instance") and g.num("flowprocess") and i == g.get("param", g.offset("exeStart"), "key"),
       place=lambda g, i: f"param:{g.offset('exeStart')}")
simple("flows", "flow", "type", 0, lambda g, i: g.get("flow", i, "type") == 1, place="file")
simple("flows", "flow", "type", 3, lambda g, i: g.get("flow", i, "type") == 1)
header("flows", "@startFlow", lambda g: next(f for f in g.all("flow") if g.get("flow", f, "type") == 1))


def execution_param(g, process):
    """(param, number of the key) that says whether an instance the flow process animates runs"""
    flow = next(f for f in g.all("flow") if g.get("flow", f, "type") == 2 and g.get("flow", f, "process") == process)
    instance = g.get("param", g.params("flowprocess", process)[0], "parent")
    param = next(p for p in range(g.offset("exeStart"), g.num("param")) if g.get("param", p, "parent") == instance)
    first = g.get("param", param, "key")
    return param, next(k for k in range(g.get("param", param, "count")) if g.get("key", first + k, "data") & 0xFFFFFF == g.get("flow", flow, "id"))


@case("flow-not-running")
def _(files):
    gui, process = files.find("flowprocess", lambda g, i: g.get("flowprocess", i, "paramnum") > 0 and g.get("param", g.params("flowprocess", i)[0], "parent") != 1)
    param, key = execution_param(gui, process)
    first = gui.offset("kv8") + gui.get("param", param, "value")
    values = list(gui.b[first:first + gui.get("param", param, "count")])
    values[key] = 0
    gui.new_value("param", param, *values, fmt="B")
    return gui, f"param:{param}"


simple("flow-frame-count", "flowprocess", "frames", lambda g, i: g.get("flowprocess", i, "frames") + 5)
simple("loop-start", "objseq", "loop", 30000)
simple("loop-start", "flowprocess", "loop", 30000 << 8 | 1)


# --- keys

def animated(*types, keys=2, condition=lambda g, i: True):
    return lambda g, i: i < g.offset("exeStart") and g.get("param", i, "type") in types and g.get("param", i, "count") >= keys and condition(g, i)


def change_key(code, number, change, types=(FLOAT,), also=(), condition=lambda g, i: True):
    @case(code, also)
    def run(files):
        gui, param = files.find("param", animated(*types, condition=condition))
        key = gui.get("param", param, "key") + number
        gui.set("key", key, "data", change(gui.get("key", key, "data")))
        return gui, f"param:{param}"


def in_object(g, i):
    return any(i in g.params("objseq", s) for s in g.all("objseq"))


change_key("key-order", 0, lambda d: d + 0xFFFF00)
change_key("key-first-frame", 0, lambda d: d + 1, condition=lambda g, i: g.get("key", g.get("param", i, "key"), "data") & 0xFFFFFF == 0)
change_key("key-mode", 0, lambda d: d & 0xFFFFFF | 99 << 24)
change_key("key-mode-type", 0, lambda d: d & 0xFFFFFF | TRIGGER << 24)
change_key("key-mode-type", 0, lambda d: d & 0xFFFFFF | 3 << 24, types=(BOOL,))
change_key("key-curve", 0, lambda d: d & 0xFFFFFF | HERMITE2 << 24, condition=lambda g, i: g.get("key", g.get("param", i, "key"), "curve") == 0)


@case("key-same-frame")
def _(files):
    gui, param = files.find("param", animated(FLOAT))
    key = gui.get("param", param, "key")
    gui.set("key", key + 1, "data", gui.get("key", key, "data"))
    return gui, f"param:{param}"


@case("key-after-end")
def _(files):
    gui, param = files.find("param", animated(FLOAT, condition=in_object))
    key = gui.get("param", param, "key") + gui.get("param", param, "count") - 1
    gui.set("key", key, "data", gui.get("key", key, "data") + 5000)
    return gui, f"param:{param}"


@case("key-curve")
def _(files):
    gui, param = files.find("param", animated(FLOAT, VECTOR, keys=1, condition=lambda g, i: g.get("key", g.get("param", i, "key"), "data") >> 24 == HERMITE2 and g.get("key", g.get("param", i, "key"), "curve")))
    gui.write(gui.offset("extend") + gui.get("key", gui.get("param", param, "key"), "curve"), "f", 0.75)
    return gui, f"param:{param}"


# --- params

@case("param-missing", also={"param-duplicate"})
def _(files):
    # Removing it would move everything behind it, so it gets the name of another one
    gui, owner, param = files.find_init_param("instance", "PosX")
    gui.set("initparam", param, "name", gui.get("initparam", gui.init_params("instance", owner)["PosY"], "name"))
    return gui, f"instance:{owner}"


@case("param-duplicate")
def _(files):
    gui, owner, param = files.find_init_param("object", "PosX")
    gui.set("initparam", param, "name", gui.get("initparam", gui.init_params("object", owner)["PosY"], "name"))
    return gui, f"object:{owner}.PosY"


@case("param-unexpected")
def _(files):
    # ColorControl 1 has Saturation instead of ColorScale + AmbientColor
    gui, owner, param = files.find_init_param("instance", "ColorControl", lambda g, p: g.get("initparam", p, "value") == 0)
    gui.set("initparam", param, "value", 1)
    return gui, f"instance:{owner}.ColorScale"


@case("param-unknown")
def _(files):
    gui, owner, param = files.find_init_param("object", "PosX")
    gui.set("initparam", param, "name", gui.get("initparam", param, "name") + 1)
    return gui, f"object:{owner}.osX"


@case("param-unknown")
def _(files):
    gui, param = files.find("param", animated(FLOAT))
    gui.set("param", param, "name", gui.get("param", param, "name") + 1)
    return gui, f"param:{param}"


@case("param-type")
def _(files):
    gui, owner, param = files.find_init_param("object", "PosX")
    gui.set("initparam", param, "type", INT)
    return gui, f"object:{owner}.PosX"


@case("param-not-on-owner")
def _(files):
    # Animates "SclX" of something that has no scale
    for source in files:
        scale = next((source.get("initparam", p, "name") for p in source.all("initparam") if source.name("initparam", p) == "SclX"), None)
        if scale is None:
            continue
        for animation in source.all("animation"):
            root, count = source.get("animation", animation, "root"), source.get("animation", animation, "sequences")
            for obj in range(root, root + source.get("animation", animation, "objects")):
                if "SclX" in source.init_params("object", obj):
                    continue
                for s in range(source.get("object", obj, "objseq"), source.get("object", obj, "objseq") + count):
                    for param in source.params("objseq", s):
                        if source.name("param", param) == "PosX":
                            gui = source.copy()
                            gui.set("param", param, "name", scale)
                            return gui, f"param:{param}"
    raise LookupError("no object without SclX animates PosX")


init_value("enum-invalid", "object", "BlendState", 200)
init_value("enum-invalid", "object", "ControlPoint", 3)
init_value("enum-invalid", "instance", "Alignment", 77)
simple("enum-invalid", "flowprocess", "end", 9)
init_value("enum-unused", "object", "Font", 50)
init_value("not-finite", "object", "PosX", NAN, fmt="f")
init_value("not-finite", "object", "Size", 1.0, float("inf"), 0.0, 0.0, fmt="f")
simple("not-finite", "texture", "invx", NAN)
init_value("huge-value", "object", "PosX", 5e7, fmt="f")
init_value("color-range", "object", "VertexColor", 255.0, 255.0, 999.0, 255.0, fmt="f")
init_value("color-range", "object", "VertexAlpha", 300)


@case("not-finite")
def _(files):
    gui, index = files.find("object", with_quads)
    gui.write(gui.offset("vertex") + 16, "f", NAN)
    return gui, "vertex:0"


@case("value-count")
def _(files):
    # A param without a value for its second key
    gui, param = files.find("param", animated(FLOAT))
    gui.set("param", param, "value", 0xFFFFFFFF)
    return gui, f"param:{param}"


# --- references

init_value("texture-missing", "object", "Texture", 54321)
init_value("font-filter-missing", "object", "FontFilter0", 54321)
init_value("font-filter-missing", "object", "FontFilter1", 0x01000007)
init_value("resource-missing", "instance", "ResourceId", 54321)
init_value("general-resource-missing", "object", "Resource", 54321)
init_value("instance-missing", "instance", "NextArrowInstID", 54321)
init_value("object-missing", "instance", "ChildAnimCursorEffectID", 54321, condition=lambda g, p: g.value32(p) != -1)
init_value("reference-dangling", "instance", "CursorID", 54321)


def plays_own_animation(g, i):
    params = g.init_params("instance", i)
    return "AnimationId" in params and g.value32(params["ResourceId"]) == -1 and g.value32(params["AnimationId"]) != -1


@case("animation-missing")
def _(files):
    gui, index = files.find("instance", plays_own_animation)
    gui.new_value("initparam", gui.init_params("instance", index)["AnimationId"], 54321)
    return gui, f"instance:{index}.AnimationId"


@case("reference-dangling")
def _(files):
    gui, index = files.find("instance", plays_own_animation)
    gui.new_value("initparam", gui.init_params("instance", index)["SequenceId"], 54321)
    return gui, f"instance:{index}.SequenceId"


def own_child(g, i):
    """A child animation root with an animation of the same file"""
    return g.get("object", i, "type") == TYPES["Child"] and g.read(g.extend(i), "i") == -1 and g.read(g.extend(i) + 4, "i") != -1


@case("sequence-missing")
def _(files):
    gui, index = files.find("object", own_child)
    gui.new_value("initparam", gui.init_params("object", index)["ChildSequenceId"], 54321)
    return gui, f"object:{index}.ChildSequenceId"


@case("animation-missing")
def _(files):
    gui, index = files.find("object", own_child)
    gui.write(gui.extend(index) + 4, "i", 54321)
    return gui, f"object:{index}"


@case("animation-cycle", also={"sequence-missing"})
def _(files):
    gui, index = files.find("object", own_child)
    gui.write(gui.extend(index) + 4, "I", gui.get("animation", gui.animation_of(index), "id"))
    return gui, f"object:{index}"


# --- files

def real_texture(g, i):
    path = g.name("texture", i, "path") if g.get("texture", i, "path") != 0xFFFFFFFF else ""
    return path.startswith("ui\\") and g.get("texture", i, "meta") & 3 == 0 and "ps4" not in path


simple("texture-file-missing", "texture", "path", lambda g, i: g.get("texture", i, "path") + 1, real_texture)
simple("texture-no-path", "texture", "path", 0xFFFFFFFF)
simple("texture-size", "texture", "invx", 1 / 300, real_texture)
simple("texture-header-size", "texture", "width", 300, real_texture)
simple("resource-file-missing", "resource", "path", lambda g, i: g.get("resource", i, "path") + 1)
simple("effect-file-missing", "generalresource", "path", lambda g, i: g.get("generalresource", i, "path") + 1,
       lambda g, i: g.get("generalresource", i, "type") == 795748986)
init_value("texture-rect", "object", "mTextureRect", 0.0, 0.0, 9999.0, 10.0, fmt="f")


@case("path-slash")
def _(files):
    gui, index = files.find("texture", real_texture)
    position = gui.b.index(b"\\", gui.offset("string") + gui.get("texture", index, "path"))
    gui.b[position] = ord("/")
    return gui, f"texture:{index}"


@case("external-animation-missing")
def _(files):
    def fits(g, i):
        params = g.init_params("instance", i)
        return "AnimationId" in params and g.value32(params["ResourceId"]) != -1 and g.value32(params["AnimationId"]) != -1

    gui, index = files.find("instance", fits)
    gui.new_value("initparam", gui.init_params("instance", index)["AnimationId"], 54321)
    return gui, f"instance:{index}.AnimationId"


# ----------------------------------------------------------------------------------------------------------------------

class Tests:
    def __init__(self, args, out):
        self.cli, self.chunk, self.out, self.args = args.cli, pathlib.Path(args.chunk), out, args
        self.failures = []
        self.passed = 0
        self.paths = sorted((self.chunk / "ui").rglob("*.gui"))

    def check(self, condition, message):
        if condition:
            self.passed += 1
        else:
            self.failures.append(message)
            print("FAILED:", message)

    def run(self, *arguments, timeout=60):
        try:
            result = subprocess.run([self.cli, *map(str, arguments)], capture_output=True, timeout=timeout)
        except subprocess.TimeoutExpired:
            return "timeout", None, ""
        try:
            output = json.loads(result.stdout) if result.stdout else None
        except ValueError:
            output = None
        return result.returncode, output, result.stderr.decode("utf-8", "replace")

    def map(self, function, items):
        with ThreadPoolExecutor(self.args.jobs) as pool:
            return list(pool.map(function, items))

    def calibration(self):
        code, result, _ = self.run("validate", self.chunk, "--chunk", self.chunk, "--compact")
        self.check(code == 0 and result["ok"] and result["errors"] == 0, "files of the game have errors: " + str(
            [(f["file"], [p for p in f["problems"] if p["severity"] == "error"][:2]) for f in result["files"] if f["errors"]][:5]))
        self.check(result["warnings"] <= 0.5 * len(result["files"]), f"{result['warnings']} warnings in {len(result['files'])} files")
        code, result, _ = self.run("validate", self.chunk, "--compact")
        self.check(code == 0 and result["errors"] == 0, "files of the game have errors without --chunk")

    def broken_files(self):
        files = Files(self.paths)
        directories = {True: self.out / "cases", False: self.out / "cases_nochunk"}
        for directory in directories.values():
            directory.mkdir(parents=True, exist_ok=True)

        expected = {}
        for number, (code, function, also, chunk) in enumerate(CASES):
            try:
                gui, place = function(files)
            except (LookupError, StopIteration) as e:
                self.check(False, f"{code} (case {number}): {e!r}")
                continue
            path = directories[chunk] / f"{number:03}_{code}.gui"
            path.write_bytes(gui.b)
            expected[path.name] = (code, place, also, gui.path)

        checks = {c["code"]: c["severity"] for c in self.run("validate", "--list-checks")[1]["checks"]}
        covered = {"resource-file-broken"}  # see other_files()
        for chunk, directory in directories.items():
            code, result, stderr = self.run("validate", directory, "--limit", 0, *(["--chunk", self.chunk] if chunk else []))
            self.check(code in (0, 4) and result, f"validate of the broken files: exit code {code}, {stderr}")
            for file in result["files"]:
                name = pathlib.Path(file["file"]).name
                if name not in expected:
                    continue
                problem, place, also, source = expected[name]
                found = [p for p in file["problems"] if p["code"] == problem]
                self.check(any(p["place"] == place for p in found), f"{name} (from {source.name}): no {problem} at {place}, only {[(p['code'], p['place']) for p in file['problems']][:8]}")
                self.check(all(p["severity"] == checks[problem] and len(p["message"]) > 10 for p in found), f"{name}: severity or message")
                errors = {p["code"] for p in file["problems"] if p["severity"] == "error"} - {problem} - also
                self.check(not errors, f"{name} (from {source.name}): other errors: {[(p['code'], p['place'], p['message']) for p in file['problems'] if p['code'] in errors][:4]}")
                covered.add(problem)
        self.check(covered == set(checks), f"checks without a test: {set(checks) - covered}, tests without a check: {covered - set(checks)}")

    def other_files(self):
        """Problems that need another broken file, it is put into a nativePC directory"""
        files = Files(self.paths)
        gui, resource = files.find("resource", lambda g, i: True)
        native = self.out / "native_broken"
        target = native / (gui.name("resource", resource, "path").replace("\\", "/") + ".gui")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(gui.b[:500])
        code, result, _ = self.run("validate", gui.path, "--chunk", self.chunk, "--native", native)
        self.check(code == 4 and "resource-file-broken" in result["files"][0]["codes"], f"broken resource: {code} {result}")

        # A file that is its own GUI resource: its child animation contains itself by way of the other file
        gui, index = files.find("object", lambda g, i: g.get("object", i, "type") == TYPES["Child"] and g.read(g.extend(i), "i") != -1)
        gui.write(gui.extend(index) + 4, "I", gui.get("animation", gui.animation_of(index), "id"))
        resource = next(r for r in gui.all("resource") if gui.get("resource", r, "id") == gui.read(gui.extend(index), "I"))
        native = self.out / "native_cycle"
        target = native / (gui.name("resource", resource, "path").replace("\\", "/") + ".gui")
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(gui.b)
        code, result, _ = self.run("validate", target, "--chunk", self.chunk, "--native", native)
        self.check(code == 4 and any(p["code"] == "animation-cycle" and p["place"] == f"object:{index}" for p in result["files"][0]["problems"]), f"cycle over two files: {code} {result}")

    def command_line(self):
        warns = self.chunk / "ui/common/slider.gui"
        code, result, _ = self.run("validate", warns)
        self.check(code == 0 and result["warnings"] > 0 and result["files"][0]["codes"].get("reference-dangling", 0) > 0, "slider.gui has warnings")
        code, result, _ = self.run("validate", warns, "--strict")
        self.check(code == 4 and not result["ok"] and not result["files"][0]["ok"], "--strict counts warnings")

        many = self.chunk / "ui/common/page_tab.gui"
        code, result, _ = self.run("validate", many, "--limit", 2)
        file = result["files"][0]
        shown = collections.Counter(p["code"] for p in file["problems"])
        self.check(max(shown.values()) == 2 and file["codes"]["key-after-end"] == 12 and sum(file["codes"].values()) == len(file["problems"]) + file["omitted"], "--limit")

        for arguments in ([self.out / "nothing.gui"], [warns, "--chunk", self.out / "nothing"], [warns, "--limit", -1], []):
            code, result, stderr = self.run("validate", *arguments)
            self.check(code == 1 and result is None and stderr.startswith("error: "), f"validate {arguments}: {code} {stderr}")

        empty = self.out / "empty.gui"
        empty.write_bytes(b"")
        code, result, _ = self.run("validate", empty, warns)
        self.check(code == 4 and [f["ok"] for f in result["files"]] == [False, True], "one broken file next to a good one")
        code, result, _ = self.run("info", empty)
        self.check(code == 1, "info of an empty file")

    def fuzz(self):
        """Damaged files: validate never crashes, and what it lets pass doesn't crash the commands that read a file"""
        rng = random.Random(self.args.seed)
        small = [p for p in self.paths if p.stat().st_size < 400_000]
        directory = self.out / "fuzz"
        directory.mkdir(exist_ok=True)
        jobs = []
        for number in range(self.args.fuzz):
            source = rng.choice(small)
            data = bytearray(source.read_bytes())
            kind = number % 4
            if kind == 0:  # truncated
                del data[rng.randrange(len(data)):]
            elif kind == 1:  # truncated, but the header says that this is right
                del data[max(500, rng.randrange(len(data))):]
                struct.pack_into("<I", data, 8, len(data))
            elif kind == 2:  # flipped bits, half of them in the header
                for _ in range(rng.choice((1, 4, 32))):
                    data[rng.randrange(424 if rng.random() < 0.5 else len(data))] ^= 1 << rng.randrange(8)
            else:  # members with extreme values, in the tables
                start, end = struct.unpack_from("<Q", data, 168)[0], struct.unpack_from("<Q", data, Gui.offset_at("string"))[0]
                for _ in range(rng.choice((1, 4, 32))):
                    struct.pack_into("<I", data, rng.randrange(start, max(start + 4, end - 4), 4), rng.choice((0, 1, 2, 0x7FFFFFFF, 0xFFFFFFFF, 0xFFFF, rng.randrange(1 << 16))))
            path = directory / f"{number:05}.gui"
            path.write_bytes(data)
            jobs.append((path, source, number))

        for start in range(0, len(jobs), 100):  # all of them at once, 100 per process
            code, result, stderr = self.run("validate", *(j[0] for j in jobs[start:start + 100]), "--limit", 3)
            self.check(code in (0, 4) and result and len(result["files"]) == len(jobs[start:start + 100]), f"fuzz {start}: validate crashed or hung, exit code {code}, {stderr[-300:]}")
            for file, (path, source, _) in zip(result["files"] if result else [], jobs[start:start + 100]):
                unreadable = {"file": file["file"], "problems": file["problems"]} if any("can't be read" in p["message"] for p in file["problems"]) else None
                self.check(not unreadable, f"the loader threw although the layout is fine: {unreadable}")

        def others(job):
            path, source, number = job
            command = [("info", path), ("tree", path), ("dump", path), ("roundtrip", path)][number // 4 % 4]
            code, _, stderr = self.run(*command)
            return code in (0, 1, 3), f"{command[0]} {path} (from {source.name}): exit code {code} {stderr[-200:]}"

        for ok, message in self.map(others, jobs):
            self.check(ok, message)


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cli", required=True)
    parser.add_argument("--chunk", required=True)
    parser.add_argument("--out", help="directory for the written files (default: a temporary one)")
    parser.add_argument("--jobs", type=int, default=8)
    parser.add_argument("--fuzz", type=int, default=800, help="damaged files")
    parser.add_argument("--seed", type=int, default=1)
    args = parser.parse_args()

    start = time.time()
    with tempfile.TemporaryDirectory() as temporary:
        out = pathlib.Path(args.out or temporary).resolve()
        out.mkdir(parents=True, exist_ok=True)
        tests = Tests(args, out)
        for test in (tests.calibration, tests.broken_files, tests.other_files, tests.command_line, tests.fuzz):
            began = time.time()
            test()
            print(f"{test.__name__}: {time.time() - began:.1f} s")

    print(f"{tests.passed} checks passed, {len(tests.failures)} failed ({len(CASES)} broken files, {args.fuzz} damaged ones, {time.time() - start:.0f} s)")
    return 1 if tests.failures else 0


if __name__ == "__main__":
    sys.exit(main())
