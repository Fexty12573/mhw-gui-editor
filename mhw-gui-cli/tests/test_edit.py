"""Tests set (names, keys, quads, params), animate and sequence of mhw-gui-cli on the game's files.

    python test_edit.py --cli <mhw-gui-cli.exe> --chunk F:/MHW/chunk [--files N] [--seed S]

Every edit is written to a temporary file and compared as a dump: writing back what is there and adding + removing something
have to give the content of the original file again, everything else may only change what it is supposed to. The validate command
must not find any problem in the written files that the original doesn't have.
"""
import argparse
import copy
import json
import random
import shutil
import subprocess
import sys
import tempfile
from collections import Counter
from concurrent.futures import ProcessPoolExecutor
from pathlib import Path

SECTIONS = ("header animations sequences objects object-sequences instances textures resources general-resources "
            "flows flow-processes font-filters messages vertices").split()


class Failure(Exception):
    pass


class Tester:
    def __init__(self, cli, path, directory, seed):
        self.cli, self.path, self.directory = cli, str(path), directory
        self.random = random.Random(f"{seed} {path}")
        self.counts = Counter()
        self.temp = [Path(directory) / f"{abs(hash(self.path))}_{i}.gui" for i in range(2)]
        self.keys_file = self.temp[0].with_suffix(".json")
        self.base = self.dump(self.path)
        self.written = Path(tempfile.mkdtemp(dir=directory))
        self.edits = {}  # what was done to get the files in there, and the problems it causes on purpose

    def run(self, *arguments):
        return subprocess.run([self.cli, *map(str, arguments)], capture_output=True, text=True, encoding="utf-8")

    def dump(self, path):
        result = self.run("dump", path, "--compact", *[x for s in SECTIONS for x in ("--section", s)])
        if result.returncode != 0:
            raise Failure(f"dump failed: {result.stderr}")
        dump = json.loads(result.stdout)
        del dump["header"]["revisionTime"]
        for f in dump["flowProcesses"]:
            if not f["params"]:
                del f["paramIndex"]  # the position of nothing
        return dump

    def edit(self, command, *arguments, source=None, output=0, causes=()):
        """Runs an editing command, returns its result and the dump of the written file. causes: problems validate may find in it"""
        out = self.temp[output]
        result = self.run(command, source or self.path, *arguments, "-o", out, "--compact")
        if result.returncode != 0:
            raise Failure(f"{command} {arguments}: {result.stderr.strip()}")
        dump = self.dump(out)
        self.check_rules(dump, f"{command} {arguments}")
        name = f"{len(self.edits)}.gui"
        shutil.copyfile(out, self.written / name)
        self.edits[name] = f"{command} {arguments}", causes
        self.counts[command] += 1
        return json.loads(result.stdout), dump

    def validate(self):
        """No file that was written has more errors or warnings of a kind than the original"""
        if not self.edits:
            return
        result = self.run("validate", self.path, self.written, "--compact")
        if result.returncode not in (0, 4):
            raise Failure(f"validate: {result.stderr.strip()}")
        original, *files = json.loads(result.stdout)["files"]
        if len(files) != len(self.edits):
            raise Failure(f"validate checked {len(files)} of {len(self.edits)} files")
        for f in files:
            what, causes = self.edits[Path(f["file"]).name]
            for code, count in f["codes"].items():
                problem = next((p for p in f["problems"] if p["code"] == code), {"severity": "?"})
                if count > original["codes"].get(code, 0) and problem["severity"] != "info" and code not in causes:
                    raise Failure(f"validate after {what}: {code} {count} instead of {original['codes'].get(code, 0)}, {problem}")
            self.counts["validated"] += 1
        shutil.rmtree(self.written)

    def same(self, what, dump, expected=None):
        expected = expected if expected is not None else self.base
        if dump != expected:
            raise Failure(f"{what}: {first_difference(expected, dump)}")
        self.counts[what] += 1

    def fails(self, text, command, *arguments):
        out = self.temp[1].with_suffix(".error.gui")
        result = self.run(command, self.path, *arguments, "-o", out)
        if result.returncode != 1 or text not in result.stderr or out.exists() or result.stdout.strip():
            raise Failure(f"{command} {arguments} should fail with '{text}': {result.returncode} {result.stderr.strip()} {result.stdout[:200]}")
        self.counts["errors"] += 1

    @staticmethod
    def check_rules(dump, what):
        """What is true for all files of the game and has to stay that way"""
        sequences = dump["objectSequences"]
        for anim in dump["animations"]:
            objects = dump["objects"][anim["rootObjectIndex"]:anim["rootObjectIndex"] + anim["objectCount"]]
            animated = 0
            for o in objects:
                own = sequences[o["objectSequenceIndex"]:o["objectSequenceIndex"] + anim["sequenceCount"]]
                if len(own) != anim["sequenceCount"]:
                    raise Failure(f"{what}: object sequences of object {o['index']} are missing")
                changed = set()
                for s in own:
                    names = [p["name"] for p in s["params"]]
                    constants = [p["name"] for p in s["initParams"]]
                    changed |= set(names) | set(constants)
                    animated += len(names)
                    if names != sorted(names) or constants != sorted(constants) or set(names) & set(constants):
                        raise Failure(f"{what}: params of objseq {s['index']} {names} {constants}")
                    if any(p["parentId"] != o["id"] for p in s["params"]):
                        raise Failure(f"{what}: parentId in objseq {s['index']}")
                for p in o["initParams"]:
                    if p.get("use", True) != (p["name"] in changed):
                        raise Failure(f"{what}: use flag of object {o['index']}.{p['name']}")
            if animated != anim["animateParamCount"]:
                raise Failure(f"{what}: animateParamCount of animation {anim['index']}")
        position = {i["id"]: i["index"] for i in dump["instances"]}
        for f in dump["flowProcesses"]:
            frames = [k["frame"] for p in f["params"] for k in p["keys"]]
            order = [(position.get(p["parentId"], -1), p["name"]) for p in f["params"]]
            if f["totalFrameCount"] != max(frames, default=0) or order != sorted(order):
                raise Failure(f"{what}: length or order of flow process {f['flowIndex']}")
        first = 0
        for o in dump["objects"]:
            quads = o.get("extendData", {}).get("quads")
            if quads:
                if o["extendData"]["vertexIndex"] != first:
                    raise Failure(f"{what}: vertexIndex of object {o['index']}")
                for i, quad in enumerate(quads):
                    left_top, right_bottom = dump["vertices"][(first + i * 6) * 2], dump["vertices"][(first + i * 6 + 3) * 2]
                    y = -1 if dump["header"]["attr"] & 2 else 1
                    if quad["position"] != [left_top[0], y * left_top[1], right_bottom[0], y * right_bottom[1]]:
                        raise Failure(f"{what}: position of quad {i} of object {o['index']}")
                first += len(quads) * 6 - 2
        if first * 2 != len(dump["vertices"]):
            raise Failure(f"{what}: number of vertices")

    def pick(self, entries, count=1):
        entries = list(entries)
        return self.random.sample(entries, min(count, len(entries)))

    # ---- lookups ----

    def object_sequences(self):
        """(object, sequence, object sequence) of everything in the file"""
        for anim in self.base["animations"]:
            for o in self.base["objects"][anim["rootObjectIndex"]:anim["rootObjectIndex"] + anim["objectCount"]]:
                for i in range(anim["sequenceCount"]):
                    yield o, self.base["sequences"][anim["sequenceIndex"] + i], self.base["objectSequences"][o["objectSequenceIndex"] + i]

    def animated_params(self):
        """(target, options, param) as the animate command takes them"""
        for o, sequence, own in self.object_sequences():
            for p in own["params"]:
                yield f"object:{o['index']}.{p['name']}", ["--sequence", sequence["id"]], p

    def flow_params(self):
        index = {i["id"]: i["index"] for i in self.base["instances"]}
        for flow in self.base["flows"]:
            if flow["type"].startswith("PROCESS"):
                for p in self.base["flowProcesses"][flow["flowProcessIndex"]]["params"]:
                    if p["parentId"] in index:
                        yield f"instance:{index[p['parentId']]}.{p['name']}", ["--flow", flow["id"]], p

    def write_keys(self, param):
        self.keys_file.write_text(json.dumps(param["keys"]))
        return ["--keys", f"@{self.keys_file}"]

    @staticmethod
    def undo_lengths(dump, changes):
        """Sequences are never shorter than what is animated in them, some of the game's are. A loop start that was behind the
        end while there were no keys doesn't come back."""
        for c in changes:
            index = int(c["target"].split(":")[1])
            if c["param"] == "LoopStart":
                if c["target"].startswith("objseq:"):
                    dump["objectSequences"][index]["loopStart"] = c["old"]
                else:
                    dump["flowProcesses"][index]["loopStart"] = c["old"]
            elif c["target"].startswith("sequence:"):
                dump["sequences"][index]["frameCount"] = c["old"]

    # ---- tests ----

    def test_animate(self):
        curves = [x for x in [*self.animated_params(), *self.flow_params()] if any("curve" in k for k in x[2]["keys"])]
        for target, options, param in [*self.pick(self.animated_params(), 4), *self.pick(self.flow_params(), 2), *self.pick(curves)]:
            _, dump = self.edit("animate", target, *options, *self.write_keys(param))
            self.same("keys written back", dump)

            # Remove it and create it again
            # Without its keys an object can show a texture that mTextureRect doesn't fit
            result, dump = self.edit("animate", target, *options, "--remove", causes=("texture-rect",))
            if result["old"] != param["keys"] or result["new"] is not None or dump["header"]["counts"]["params"] != self.base["header"]["counts"]["params"] - 1:
                raise Failure(f"animate --remove {target}")
            removal = result["changes"]
            result, dump = self.edit("animate", target, *options, *self.write_keys(param), source=self.temp[0], output=1)
            self.undo_lengths(dump, result["changes"] + [c for c in removal if c["param"] == "LoopStart"])
            self.same("param removed and added", dump)

    def test_new_keys(self):
        """Animates params that are not animated yet"""
        for o, sequence, own in self.pick(((o, s, own) for o, s, own in self.object_sequences() if any(p["name"] == "PosX" for p in o["initParams"])), 1):
            keys = "0=1.5, 10=-20:EASEOUT, 20=30:HERMITE2(0/0 0.25/0.75 1/1), 5000=0:CONSTANT"
            result, dump = self.edit("animate", f"object:{o['index']}.PosX", "--sequence", sequence["name"], "--keys", keys)
            param = next(p for p in dump["objectSequences"][own["index"]]["params"] if p["name"] == "PosX")
            found = [(k["frame"], k["value"], k["mode"], k.get("curve")) for k in param["keys"]]
            if found != [(0, 1.5, "LINEAR_0", None), (10, -20, "EASEOUT", None), (20, 30, "HERMITE2", [[0, 0], [0.25, 0.75], [1, 1]]), (5000, 0, "CONSTANT_0", None)]:
                raise Failure(f"new keys: {found}")
            if param["index"] != result["paramIndex"] or dump["objectSequences"][own["index"]]["frameCount"] != max(5000, own["frameCount"]):
                raise Failure("new keys: index or length")
            self.counts["new keys"] += 1

        for flow in self.pick((f for f in self.base["flows"] if f["type"].startswith("PROCESS")), 1):
            for i in self.pick((i for i in self.base["instances"] if any(p["name"] == "ColorScale" for p in i["initParams"]))):
                _, dump = self.edit("animate", f"instance:{i['index']}.ColorScale", "--flow", flow["name"], "--keys", "0=1,1,1,0, 4000=1, 1, 1, 1")
                param = next(p for p in dump["flowProcesses"][flow["flowProcessIndex"]]["params"] if p["parentId"] == i["id"] and p["name"] == "ColorScale")
                if [(k["frame"], k["value"]) for k in param["keys"]] != [(0, [1, 1, 1, 0]), (4000, [1, 1, 1, 1])]:
                    raise Failure(f"new flow keys: {param}")
                self.counts["new flow keys"] += 1

    def test_sequences(self):
        if not self.base["animations"]:  # a few files have none
            return
        anim = self.pick(self.base["animations"])[0]
        select = ["--animation", anim["id"]]
        name = "TEST_SEQUENCE"
        result, dump = self.edit("sequence", *select, "--add", name, "--id", self.random.choice([8, 10007, 2000000]))
        added = result["added"]
        for index in result["objectSequences"]:
            s = dump["objectSequences"][index]
            if s["params"] or s["initParams"] or s["frameCount"]:
                raise Failure(f"new sequence is not empty: {s}")
        ids = [s["id"] for s in dump["sequences"][anim["sequenceIndex"]:anim["sequenceIndex"] + anim["sequenceCount"] + 1]]
        if added["id"] not in ids or dump["sequences"][added["index"]]["name"] != name:
            raise Failure("sequence --add")
        _, dump = self.edit("sequence", *select, "--remove", name, source=self.temp[0], output=1)
        self.same("sequence added and removed", dump)

        copied = self.random.randrange(anim["sequenceCount"])
        source = self.base["sequences"][anim["sequenceIndex"] + copied]
        # What is odd about the keys of the copied sequence is there twice then
        result, dump = self.edit("sequence", *select, "--add", name, "--copy", source["id"],
                                 causes=("key-same-frame", "key-after-end", "key-curve", "loop-start", "huge-value"))
        for o, index in zip(self.base["objects"][anim["rootObjectIndex"]:], result["objectSequences"]):
            if strip(dump["objectSequences"][index]) != strip(self.base["objectSequences"][o["objectSequenceIndex"] + copied]):
                raise Failure(f"copied object sequence {index}")
        _, dump = self.edit("sequence", *select, "--remove", name, source=self.temp[0], output=1)
        self.same("sequence copied and removed", dump)

        if anim["sequenceCount"] == 1:
            self.fails("only sequence", "sequence", *select, "--remove", source["id"])
        self.fails("already has a sequence", "sequence", *select, "--add", source["name"])

    def test_quads(self):
        for o in self.pick((o for o in self.base["objects"] if "quads" in o.get("extendData", {})), 2):
            target, quads = f"object:{o['index']}", o["extendData"]["quads"]
            index = self.random.randrange(len(quads) + 1)
            _, dump = self.edit("set", "--add", f"{target}.quad:{index}=1,2,33,18@64,32,-32,16")
            new = dump["objects"][o["index"]]["extendData"]["quads"]
            if new != quads[:index] + [{"position": [1, 2, 33, 18], "texel": [95.5, 32.5, 64.5, 47.5]}] + quads[index:]:
                raise Failure(f"quad --add: {new}")
            _, dump = self.edit("set", "--remove", f"{target}.quad:{index}", source=self.temp[0], output=1)
            self.same("quad added and removed", dump)
            if not quads:
                continue

            # Remove all, then add them again in one go
            remove = [x for i in range(len(quads)) for x in ("--remove", f"{target}.quad:{i}")]
            _, dump = self.edit("set", *remove)
            if dump["objects"][o["index"]]["extendData"] != {"dataNum": 0, "vertexIndex": 0, "quads": []}:
                raise Failure("quad --remove")
            add, assign = [], []
            for i, q in enumerate(quads):
                add += ["--add", f"{target}.quad=0,0,1,1@0,0,1,1"]
                assign += [f"{target}.quad:{i}.Position={numbers(q['position'])}", f"{target}.quad:{i}.Texel={numbers(q['texel'])}"]
            _, dump = self.edit("set", *assign, *add, source=self.temp[0], output=1)
            self.same("quads removed and added", dump)

            vertex = (o["extendData"]["vertexIndex"] + self.random.randrange(len(quads)) * 6) * 2
            _, dump = self.edit("set", f"vertex:{vertex}.Value=5,6,0,0")
            _, dump = self.edit("set", f"vertex:{vertex}.Value={numbers(self.base['vertices'][vertex])}", source=self.temp[0], output=1)
            self.same("vertex changed and restored", dump)
            self.fails("there is no quad", "set", f"{target}.quad:{len(quads)}.Position=0,0,1,1")

    def test_params(self):
        # Another constant value in a sequence
        def free(own, o):
            used = {p["name"] for p in own["params"] + own["initParams"]}
            return [p for p in o["initParams"] if p["type"] in ("FLOAT", "BOOL", "VECTOR", "INT") and p["name"] not in used]

        for o, _, own in self.pick(((o, s, own) for o, s, own in self.object_sequences() if free(own, o)), 2):
            p = self.random.choice(free(own, o))
            _, dump = self.edit("set", "--add", f"objseq:{own['index']}.{p['name']}={text(p['value'])}")
            if [x["value"] for x in dump["objectSequences"][own["index"]]["initParams"] if x["name"] == p["name"]] != [p["value"]]:
                raise Failure("objseq --add")
            _, dump = self.edit("set", "--remove", f"objseq:{own['index']}.{p['name']}", source=self.temp[0], output=1)
            self.same("constant added and removed", dump)

        # A param of an object / instance
        animated = {o["index"]: set() for o in self.base["objects"]}
        for o, _, own in self.object_sequences():
            animated[o["index"]] |= {p["name"] for p in own["params"] + own["initParams"]}
        for o in self.pick(o for o in self.base["objects"] if usual_order(o) and any(p["name"] == "PosZ" for p in o["initParams"]) and "PosZ" not in animated[o["index"]]):
            value = next(p["value"] for p in o["initParams"] if p["name"] == "PosZ")
            result, _ = self.edit("set", "--remove", f"object:{o['index']}.PosZ", causes=("param-missing",))
            if "warnings" not in result:
                raise Failure("no warning about a missing param")
            _, dump = self.edit("set", "--add", f"object:{o['index']}.PosZ={value}", source=self.temp[0], output=1)
            self.same("init param removed and added", dump)

        # Params that depend on others
        for kind, entries in ("instance", self.base["instances"]), ("object", self.base["objects"]):
            for e in self.pick(e for e in entries if usual_order(e) and any(p["name"] == "ColorControl" and p["value"] == 0 for p in e["initParams"])
                               and not (kind == "object" and animated[e["index"]])):
                target = f"{kind}:{e['index']}"
                old = {p["name"]: p["value"] for p in e["initParams"]}
                if kind == "instance" and any(p["parentId"] == e["id"] and p["name"] in ("ColorScale", "AmbientColor") for f in self.base["flowProcesses"] for p in f["params"]):
                    continue
                result, dump = self.edit("set", f"{target}.ColorControl=1", f"{target}.Saturation=0.5")
                names = [p["name"] for p in dump[kind + "s"][e["index"]]["initParams"]]
                if "ColorScale" in names or "AmbientColor" in names or "Saturation" not in names or "warnings" in result:
                    raise Failure(f"ColorControl: {result}")
                _, dump = self.edit("set", f"{target}.ColorControl=0", *[f"{target}.{n}={text(old[n])}" for n in ("ColorScale", "AmbientColor")],
                                    source=self.temp[0], output=1)
                self.same("ColorControl changed and restored", dump)

        for o in self.pick(o for o in self.base["objects"] if o["type"] == "cGUIObjTexture" and usual_order(o) and any(p["name"] == "VertexColor" for p in o["initParams"])
                           and "VertexColor" not in animated[o["index"]]):
            target = f"object:{o['index']}"
            old = next(p["value"] for p in o["initParams"] if p["name"] == "VertexColor")
            result, dump = self.edit("set", "--add", f"{target}.VertexColorLeft=1,2,3,4")
            new = {p["name"]: p["value"] for p in dump["objects"][o["index"]]["initParams"] if p["name"].startswith("Vertex")}
            if new != {"VertexColorLeft": [1, 2, 3, 4], "VertexColorRight": old}:
                raise Failure(f"VertexColorLeft: {new}")
            _, dump = self.edit("set", "--add", f"{target}.VertexColor={text(old)}", source=self.temp[0], output=1)
            self.same("color params changed and restored", dump)
            self.fails("can't be removed on its own", "set", "--remove", f"{target}.VertexColor")

    def test_fields(self):
        """Names, paths, lengths, keys: exactly the assigned values change"""
        expected = copy.deepcopy(self.base)
        assignments = []

        def change(kind, table, field, name, value):
            for index in self.pick(range(len(expected[table]))):
                expected[table][index][field] = value
                assignments.append(f"{kind}:{index}.{name}={value}")

        change("object", "objects", "name", "Name", "test object")
        change("instance", "instances", "name", "Name", "test instance")
        change("animation", "animations", "name", "Name", "test animation")
        change("sequence", "sequences", "name", "Name", "TEST")
        change("sequence", "sequences", "frameCount", "FrameCount", 1234)
        change("objseq", "objectSequences", "loopStart", "LoopStart", 3)
        change("objseq", "objectSequences", "attr", "Attr", 1)
        change("resource", "resources", "path", "Path", "ui\\test\\resource")
        change("general-resource", "generalResources", "path", "Path", "ui\\test\\general")

        for o in self.pick(o for o in expected["objects"] if o["type"] == "cGUIObjChildAnimationRoot"):
            animation = self.random.choice(expected["animations"])["id"]
            o["extendData"] = {"guiResourceId": -1, "animationId": animation}
            assignments += [f"object:{o['index']}.AnimationId={animation}", f"object:{o['index']}.GUIResourceId=-1"]
            self.fails("no animation with the ID", "set", f"object:{o['index']}.AnimationId=99999", f"object:{o['index']}.GUIResourceId=-1")

        for s in self.pick(s for s in expected["objectSequences"] if any(p["type"] == "FLOAT" for p in s["params"])):
            key = next(p for p in s["params"] if p["type"] == "FLOAT")["keys"][0]
            key["value"] = 12.25
            key["mode"] = "HERMITE2"
            key["curve"] = [[0, 0], [0.5, 0.25], [1, 1]]
            assignments += [f"key:{key['index']}.Value=12.25", f"key:{key['index']}.Mode=HERMITE2", f"key:{key['index']}.Curve=0/0 0.5/0.25 1/1"]

        if not assignments:  # there is a file that only has font filters
            return

        # The values are random, so loops can start behind the end and child animations can be nonsense
        _, dump = self.edit("set", *assignments, causes=("loop-start", "animation-cycle", "sequence-missing", "reference-dangling"))
        self.same("fields", dump, expected)

        # Moving the last key of an object sequence moves its end
        for s in self.pick(s for s in self.base["objectSequences"] if s["params"]):
            key = max((k for p in s["params"] for k in p["keys"]), key=lambda k: (k["frame"], k["index"]))
            result, dump = self.edit("set", f"key:{key['index']}.Frame={key['frame'] + 7}")
            if dump["objectSequences"][s["index"]]["frameCount"] != max(s["frameCount"], key["frame"] + 7):
                raise Failure(f"length after moving a key: {result}")
            _, dump = self.edit("set", f"key:{key['index']}.Frame={key['frame']}", source=self.temp[0], output=1)
            self.undo_lengths(dump, result["changes"])
            if s["frameCount"] > key["frame"] + 7 or s["frameCount"] == key["frame"]:
                self.same("key moved and restored", dump)

    def test_errors(self):
        if not self.base["objects"]:
            return
        count = len(self.base["objects"])
        self.fails("there are only", "set", "object:0.Name=ok", f"object:{count}.Name=x")
        self.fails("Invalid assignment", "set", "nothing:1.Name=x")
        self.fails("is not an index", "set", "object:x.Name=x")
        self.fails("can't be empty", "set", "object:0.Name=")
        self.fails("Say what to change", "set")
        self.fails("no field 'Foo'", "set", "sequence:0.Foo=1")
        self.fails("is not an integer from", "set", "sequence:0.FrameCount=-1")
        self.fails("has no sequence with", "animate", "object:0.Event00", "--sequence", "NOPE", "--keys", "0=1")
        self.fails("use --sequence", "animate", "object:0.Event00", "--flow", "1", "--keys", "0=1")
        self.fails("Say what to do", "animate", "object:0.Event00", "--sequence", "1")
        for o, sequence, _ in self.pick((x for x in self.object_sequences() if any(p["name"] == "PosX" for p in x[0]["initParams"]))):
            animate = lambda param, keys: ["animate", f"object:{o['index']}.{param}", "--sequence", sequence["id"], "--keys", keys]
            self.fails("ascending", *animate("PosX", "10=1, 5=2"))
            self.fails("not a key mode", *animate("PosX", "0=1:TRIGGER"))
            self.fails("not a number", *animate("PosX", "0=abc"))
            self.fails("not a key", *animate("PosX", "abc"))
            self.fails("only keys with the mode HERMITE2", *animate("PosX", "0=1:LINEAR(0/0 1/1)"))
            self.fails("a curve needs", *animate("PosX", "0=1:HERMITE2(0/0 0.5/1)"))
            self.fails("has no init param", *animate("Nope", "0=1"))
            self.fails("can't be animated", *animate("FixFrame", "0=1"))
            self.fails("already has the init param", "set", "--add", f"object:{o['index']}.PosX=1")
            self.fails("in the game's files has a param", "set", "--add", f"object:{o['index']}.Nope=1")

    def run_all(self, errors):
        self.check_rules(self.base, "original")
        self.test_animate()
        self.test_new_keys()
        self.test_sequences()
        self.test_quads()
        self.test_params()
        self.test_fields()
        if errors:
            self.test_errors()
        self.validate()


def numbers(values):
    return ",".join(repr(v) for v in values)


def text(value):
    return numbers(value) if isinstance(value, list) else json.dumps(value) if isinstance(value, bool) else str(value)


def usual_order(entry):
    """Removing and adding an init param only gives the same file if it was where the params of new ones go"""
    names = [p["name"] for p in entry["initParams"]]
    while names and names[-1] in ("ForceVisibleOff", "IgnoreMouseReaction"):  # some files have these at the end
        names.pop()
    return names == sorted(names)


def strip(object_sequence):
    """Without the positions in the tables"""
    result = copy.deepcopy(object_sequence)
    del result["index"]
    for p in result["params"]:
        del p["index"]
        for k in p["keys"]:
            del k["index"]
    return result


def first_difference(a, b, path=""):
    if type(a) is not type(b) and not (isinstance(a, (int, float)) and isinstance(b, (int, float))):
        return f"{path}: {a!r} != {b!r}"
    if isinstance(a, dict):
        for k in {**a, **b}:
            if a.get(k) != b.get(k):
                return first_difference(a.get(k), b.get(k), f"{path}/{k}")
    if isinstance(a, list):
        for i, (x, y) in enumerate(zip(a, b)):
            if x != y:
                return first_difference(x, y, f"{path}/{i}")
        return f"{path}: {len(a)} != {len(b)} entries"
    return f"{path}: {a!r} != {b!r}"


def test_file(cli, path, directory, seed, errors):
    tester = None
    try:
        tester = Tester(cli, path, directory, seed)
        tester.run_all(errors)
        failures = []
    except Exception as e:  # everything is a failure of that file
        failures = [f"{path}: {'FAILED' if isinstance(e, Failure) else type(e).__name__} {e}"]
    return tester.counts if tester else Counter(), failures


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--cli", required=True)
    parser.add_argument("--chunk", required=True)
    parser.add_argument("--files", type=int, default=10, help="how many random files of up to 500 KB (0 = all files of any size, takes a long time)")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--jobs", type=int, default=8)
    args = parser.parse_args()

    files = sorted(Path(args.chunk, "ui").rglob("*.gui"))
    if not files:
        print(f"no .gui files in {args.chunk}/ui")
        return 1
    if args.files:
        files = [f for f in files if f.stat().st_size <= 500_000]  # nearly all the time is spent on loading files
        files = random.Random(args.seed).sample(files, min(args.files, len(files)))

    counts, failures = Counter(), []
    with tempfile.TemporaryDirectory(prefix="mhw-gui-cli-test-") as directory, ProcessPoolExecutor(args.jobs) as pool:
        cli = str(Path(args.cli).resolve())
        tests = [pool.submit(test_file, cli, path, directory, args.seed, number % 10 == 0) for number, path in enumerate(files)]
        for t in tests:
            count, failure = t.result()
            counts += count
            failures += failure

    for name, count in sorted(counts.items()):
        print(f"{count:6} {name}")
    for failure in failures:
        print(failure[:1000])
    print(f"{len(files)} files, {len(failures)} failed")
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
