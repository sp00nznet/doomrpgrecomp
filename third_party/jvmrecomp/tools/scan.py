"""
scan.py -- parse every class in a jar with classfile.py and report what the
lifter will meet: class-file versions, modern attributes (records, sealed,
nest-mates), StackMapTable frames, jsr/ret, and the invokedynamic and
constant-dynamic bootstrap methods in use.

Read-only: the jar is opened in place and nothing is written next to it.

    py -3 tools/jrecomp.py scan <some.jar> [--json out.json] [--prefix zombie/]
"""

from __future__ import annotations

import json
import zipfile
from collections import Counter

import classfile
import opcodes

_INDY = opcodes.OPCODE["invokedynamic"]
_LDC = {opcodes.OPCODE["ldc"], opcodes.OPCODE["ldc_w"], opcodes.OPCODE["ldc2_w"]}
_JSR = {opcodes.OPCODE["jsr"], opcodes.OPCODE["jsr_w"], opcodes.OPCODE["ret"]}


def _bsm_name(cf, bsm_index: int) -> str:
    bm = cf.bootstrap_methods[bsm_index]
    mh = cf.constant_pool.method_handle(bm.method_ref)
    return "%s.%s" % (mh.owner, mh.name)


def _entries(path: str):
    """(name, reader) for every .class in a jar or under a directory."""
    import os
    if os.path.isdir(path):
        for root, _d, files in os.walk(path):
            for f in sorted(files):
                if f.endswith(".class"):
                    full = os.path.join(root, f)
                    rel = os.path.relpath(full, path).replace(os.sep, "/")
                    yield rel, (lambda p=full: open(p, "rb").read())
        return
    z = zipfile.ZipFile(path)
    for name in z.namelist():
        if name.endswith(".class"):
            yield name, (lambda n=name: z.read(n))


def scan(jar_path: str, prefix: str = "") -> dict:
    versions = Counter()
    features = Counter()
    indy_sites = Counter()        # bootstrap -> call sites
    indy_classes = Counter()      # bootstrap -> classes using it
    condy = Counter()
    lambda_kinds = Counter()      # LambdaMetafactory impl handle kinds
    errors = []
    n_classes = n_methods = n_code = n_frames = 0
    for name, read in _entries(jar_path):
        if True:
            entry = name
            if name.startswith("META-INF/versions/"):
                name = name.split("/", 3)[3]
                features["multi-release overlay"] += 1
            if prefix and not name.startswith(prefix):
                continue
            try:
                cf = classfile.parse(read())
                n_classes += 1
                versions[cf.major_version] += 1
                if cf.record is not None:
                    features["record"] += 1
                if cf.permitted_subclasses:
                    features["sealed"] += 1
                if cf.nest_host or cf.nest_members:
                    features["nest-mates"] += 1
                if cf.is_interface and any(m.code for m in cf.methods
                                           if m.name != "<clinit>"):
                    features["interface with method bodies"] += 1
                if cf.bootstrap_methods:
                    features["BootstrapMethods"] += 1
                used = set()
                for m in cf.methods:
                    n_methods += 1
                    if m.code is None:
                        continue
                    n_code += 1
                    starts = set()
                    end = 0
                    for op, ops, length in opcodes.iterate(m.code.code):
                        starts.add(end)
                        if op == _INDY:
                            b, _n, _d = cf.constant_pool.invoke_dynamic(ops[0])
                            bn = _bsm_name(cf, b)
                            indy_sites[bn] += 1
                            used.add(bn)
                            if bn.endswith("LambdaMetafactory.metafactory") or \
                                    bn.endswith("LambdaMetafactory.altMetafactory"):
                                bm = cf.bootstrap_methods[b]
                                impl = cf.constant_pool.method_handle(bm.args[1])
                                lambda_kinds[impl.kind] += 1
                        elif op in _LDC:
                            if cf.constant_pool.get(ops[0]).tag == classfile.CONSTANT_Dynamic:
                                b, _n, _d = cf.constant_pool.dynamic(ops[0])
                                condy[_bsm_name(cf, b)] += 1
                        elif op in _JSR:
                            features["jsr/ret"] += 1
                        end += length
                    if end != len(m.code.code):
                        raise classfile.ClassFormatError(
                            "%s%s: code decodes to %d of %d bytes"
                            % (m.name, m.descriptor, end, len(m.code.code)))
                    if m.code.stack_map is not None:
                        features["StackMapTable"] += 1
                        for fr in m.code.stack_map:
                            n_frames += 1
                            if fr.offset not in starts:
                                raise classfile.ClassFormatError(
                                    "%s%s: stack-map frame at %d is not an instruction"
                                    % (m.name, m.descriptor, fr.offset))
                for bn in used:
                    indy_classes[bn] += 1
            except Exception as e:      # report every failure, keep going
                errors.append("%s: %s: %s" % (entry, type(e).__name__, e))
    kinds = {1: "getField", 2: "getStatic", 3: "putField", 4: "putStatic",
             5: "invokeVirtual", 6: "invokeStatic", 7: "invokeSpecial",
             8: "newInvokeSpecial", 9: "invokeInterface"}
    return {
        "jar": jar_path,
        "classes_parsed": n_classes,
        "errors": errors,
        "methods": n_methods,
        "methods_with_code": n_code,
        "stack_map_frames": n_frames,
        "versions": dict(sorted(versions.items())),
        "features": dict(features.most_common()),
        "indy_bootstraps": {k: {"sites": v, "classes": indy_classes[k]}
                            for k, v in indy_sites.most_common()},
        "condy_bootstraps": dict(condy.most_common()),
        "lambda_impl_kinds": {kinds[k]: v for k, v in lambda_kinds.most_common()},
    }


def print_report(r: dict) -> None:
    print("jar: %s" % r["jar"])
    print("classes parsed: %d, errors: %d" % (r["classes_parsed"], len(r["errors"])))
    for e in r["errors"][:50]:
        print("  !! " + e)
    print("methods: %d (with code %d), stack-map frames: %d"
          % (r["methods"], r["methods_with_code"], r["stack_map_frames"]))
    vs = r["versions"]
    if vs:
        print("class-file versions: %d..%d  %s" % (min(vs), max(vs),
              "  ".join("v%d:%d" % kv for kv in vs.items())))
    print("features:")
    for k, v in r["features"].items():
        print("  %-32s %d" % (k, v))
    print("invokedynamic bootstraps (call sites / classes):")
    for k, v in r["indy_bootstraps"].items():
        print("  %-72s %6d %6d" % (k, v["sites"], v["classes"]))
    if r["condy_bootstraps"]:
        print("constant-dynamic bootstraps:")
        for k, v in r["condy_bootstraps"].items():
            print("  %-72s %6d" % (k, v))
    if r["lambda_impl_kinds"]:
        print("lambda implementation handle kinds:")
        for k, v in r["lambda_impl_kinds"].items():
            print("  %-20s %d" % (k, v))


def cmd_scan(args) -> int:
    r = scan(args.jar, args.prefix or "")
    print_report(r)
    if args.json:
        with open(args.json, "w", encoding="utf-8", newline="\n") as f:
            json.dump(r, f, indent=1)
            f.write("\n")
    return 1 if r["errors"] else 0
