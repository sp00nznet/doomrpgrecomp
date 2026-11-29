#!/usr/bin/env python3
"""
jrecomp.py -- the jvmrecomp driver: Java class files to C.

Usage:
    jrecomp.py info  <jar>                 # parse every class and report
    jrecomp.py info  <jar> --opcodes       # histogram of opcodes used
    jrecomp.py info  <jar> --api           # external classes referenced
    jrecomp.py scan  <jar> [--json F]      # versions, attributes, indy bootstraps
    jrecomp.py translate <jar|dir>... -o <dir> [--main CLASS] [--header NAME]
                         [--profile PY] [--baseline JSON] [profile options]
    jrecomp.py baseline -o <json> <jar>... # union of several programs' runtime references

translate lifts every class of the inputs (a closed world) into one .c per
class plus a header, the lazy class initializers, weak fallbacks for every
runtime class, method and static the code references (a missing runtime
method aborts with its name when reached, instead of failing the link), and,
with --main, a C main() that runs CLASS.main(String[]).

A profile (--profile file.py) adapts the output to a platform the runtime
doesn't cover, e.g. doomrpgrecomp's J2ME: it may define
    HEADER_INCLUDES = ["j2me/j2me_objects.h"]   # added to the generated header
    add_arguments(parser)                        # its own command-line options
    emit(out_dir, prog, cg, args, write)         # extra generated files
"""

from __future__ import annotations

import argparse
import os
import sys
import zipfile
from collections import Counter

import classfile
from classfile import (CONSTANT_Class, CONSTANT_Methodref,
                       CONSTANT_InterfaceMethodref)
import opcodes


def _load_classes(jar_path: str) -> dict:
    classes = {}
    with zipfile.ZipFile(jar_path) as z:
        for name in z.namelist():
            if not name.endswith(".class") or name.endswith("module-info.class"):
                continue
            cf = classfile.parse(z.read(name))
            classes[cf.this_class] = cf
    return classes


def cmd_info(args) -> int:
    classes = _load_classes(args.jar)
    total_methods = total_fields = total_code = 0
    op_hist: Counter = Counter()
    api_classes: set = set()
    api_methods: set = set()
    unknown_ops: Counter = Counter()
    own_names = set(classes.keys())

    print("=" * 70)
    print("  %s :: class inventory" % os.path.basename(args.jar))
    print("=" * 70)
    for name in sorted(classes):
        cf = classes[name]
        ver = "%d.%d" % (cf.major_version, cf.minor_version)
        nm = len(cf.methods)
        nf = len(cf.fields)
        total_methods += nm
        total_fields += nf
        sup = cf.super_class or "-"
        kind = "interface" if cf.is_interface else "class"
        print(f"  {name:<14} {kind:<9} v{ver:<6} super={sup:<24} "
              f"methods={nm:<3} fields={nf}")
        for m in cf.methods:
            if m.code is None:
                continue
            total_code += 1
            for op, _operands, _length in opcodes.iterate(m.code.code):
                mn = opcodes.NAME.get(op)
                if mn is None:
                    unknown_ops[op] += 1
                else:
                    op_hist[mn] += 1
        cp = cf.constant_pool
        for i, e in enumerate(cp.entries):
            if e is None:
                continue
            if e.tag == CONSTANT_Class:
                cn = cp.utf8(e.name_index)
                if not cn.startswith("[") and cn not in own_names:
                    api_classes.add(cn)
            elif e.tag in (CONSTANT_Methodref, CONSTANT_InterfaceMethodref):
                owner, mname, desc = cp.ref(i)
                if owner not in own_names and not owner.startswith("["):
                    api_methods.add((owner, mname, desc))

    print("-" * 70)
    print(f"  classes={len(classes)}  methods={total_methods}  "
          f"(with code: {total_code})  fields={total_fields}")
    print(f"  distinct opcodes used: {len(op_hist)}")
    if unknown_ops:
        print(f"  !! UNKNOWN opcodes: "
              f"{', '.join('0x%02x x%d' % (k, v) for k, v in unknown_ops.items())}")
    else:
        print("  all opcodes recognized by the translator's opcode table [OK]")
    if args.opcodes:
        print("-" * 70)
        print("  opcode histogram (most frequent first):")
        for mn, c in op_hist.most_common():
            print(f"    {mn:<18} {c}")
    if args.api:
        print("-" * 70)
        print("  external classes referenced (the runtime contract):")
        for cn in sorted(api_classes):
            print(f"    {cn}")
        print("-" * 70)
        print(f"  external methods referenced: {len(api_methods)}")
        for owner, mname, desc in sorted(api_methods):
            print(f"    {owner}.{mname}{desc}")
    return 0 if not unknown_ops else 1


# ---- translate ------------------------------------------------------------------
def _merge_baseline(cg, path: str) -> int:
    """Fold a runtime-surface baseline (the union of several programs'
    runtime references, see `baseline`) into this program's Codegen, so the
    generated header declares everything a profile's C files reference."""
    import json
    with open(path, encoding="utf-8") as f:
        b = json.load(f)
    n = 0
    for owner, name, desc, is_static in b.get("methods", []):
        key = (owner, name, desc, bool(is_static))
        if key not in cg.ext_methods:
            cg.ext_methods.add(key); n += 1
    for cn in b.get("classes", []):
        if cn not in cg.ext_classes:
            cg.ext_classes.add(cn); n += 1
    for owner, name, desc, cstore in b.get("statics", []):
        if (owner, name, desc) not in cg.ext_statics:
            cg.ext_statics[(owner, name, desc)] = cstore; n += 1
    return n


def _translate_all(prog, cg):
    import translate
    bodies, protos, n = {}, [], 0
    for cname in sorted(prog.classes):
        cl = prog.classes[cname]
        bodies[cname] = []
        for ml in cl.methods:
            protos.append("%s;" % ml.c_signature())
            if ml.code is None:
                continue
            bodies[cname].append(translate.translate_method(cg, cl, ml))
            n += 1
    return bodies, protos, n


def _populate_cg(*inputs):
    """Load inputs and translate every method; (prog, cg) with all external
    runtime references accumulated. Bodies are discarded."""
    import layout, translate
    prog = layout.load_program(*inputs)
    cg = translate.Codegen(prog)
    _translate_all(prog, cg)
    return prog, cg


def cmd_baseline(args) -> int:
    import json
    methods, classes, statics = set(), set(), {}
    for jar in args.jars:
        _prog, cg = _populate_cg(jar)
        methods |= cg.ext_methods
        classes |= cg.ext_classes
        statics.update(cg.ext_statics)
        print("  + %s: %d methods, %d classes, %d statics" %
              (jar, len(cg.ext_methods), len(cg.ext_classes), len(cg.ext_statics)))
    b = {
        "_comment": "Union of several programs' runtime references == the runtime "
                    "surface their profile declares. Regenerate with: jrecomp baseline",
        "methods": sorted([list(m) for m in methods]),
        "classes": sorted(classes),
        "statics": sorted([[o, n, d, s] for (o, n, d), s in statics.items()]),
    }
    with open(args.out, "w", encoding="utf-8", newline="\n") as f:
        json.dump(b, f, indent=1)
        f.write("\n")
    print("wrote %s: %d methods, %d classes, %d statics (from %d jars)" %
          (args.out, len(methods), len(classes), len(statics), len(args.jars)))
    return 0


def _load_profile(path):
    if not path:
        return None
    import importlib.util
    spec = importlib.util.spec_from_file_location("jrecomp_profile", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def cmd_translate(args, profile) -> int:
    import layout
    import translate

    prog = layout.load_program(*args.inputs)
    cg = translate.Codegen(prog)
    os.makedirs(args.out, exist_ok=True)
    if args.main and not prog.is_own(args.main):
        print("error: --main class %r is not among the lifted classes" % args.main)
        return 2

    bodies, protos, n_methods = _translate_all(prog, cg)
    if args.baseline:
        _merge_baseline(cg, args.baseline)
    # every external superclass, interface and method owner needs metadata too
    for (o, _n, _d, _st) in list(cg.ext_methods):
        cg.note_class(o)
    for cl in prog.classes.values():
        for c in ([cl.super_internal] if cl.super_internal else []) + list(cl.cf.interfaces):
            cg.note_class(c)

    hdr = args.header
    includes = list(getattr(profile, "HEADER_INCLUDES", [])) if profile else []
    _emit_header(args.out, hdr, prog, cg, protos, includes)
    for cname in sorted(prog.classes):
        _emit_class_c(args.out, hdr, prog, cg, cname, bodies[cname])
    _emit_init_c(args.out, hdr, prog)
    _emit_weak_c(args.out, hdr, prog, cg)
    if args.main:
        _emit_main_c(args.out, hdr, prog, args.main)
    if profile and hasattr(profile, "emit"):
        profile.emit(args.out, prog, cg, args, lambda name, text: _write(args.out, name, text))

    print("translated %d classes, %d methods with code -> %s"
          % (len(prog.classes), n_methods, args.out))
    print("external runtime symbols referenced: %d methods, %d classes, %d statics"
          % (len(cg.ext_methods), len(cg.ext_classes), len(cg.ext_statics)))
    return 0


def _ext_protos(cg):
    import layout, mangle
    from classfile import parse_method_descriptor
    seen, out = set(), []
    for (owner, name, desc, is_static) in sorted(cg.ext_methods):
        params, ret = parse_method_descriptor(desc)
        fn = mangle.method(owner, name, desc)
        if fn in seen:
            continue
        seen.add(fn)
        ps = ([] if is_static else ["jref this_"])
        ps += ["%s a%d" % (layout.comp_ctype(p), i) for i, p in enumerate(params)]
        out.append((fn, layout.comp_ctype(ret), ps or ["void"], "%s.%s%s" % (owner, name, desc),
                    owner, name, desc, is_static))
    return out


def _guard(hdr):
    import re
    return "JGEN_" + re.sub(r"[^A-Za-z0-9]", "_", hdr).upper()


def _emit_header(out, hdr, prog, cg, method_protos, includes):
    import mangle
    L = ["/* GENERATED by jrecomp -- do not edit. */",
         "#ifndef %s" % _guard(hdr), "#define %s" % _guard(hdr),
         '#include "jvm/jvm.h"']
    L += ['#include "%s"' % i for i in includes]
    L += ["", "/* ---- class metadata ---- */"]
    for cname in sorted(prog.classes):
        L.append("extern const jclass %s;" % mangle.class_descriptor(cname))
    for cname in sorted(cg.ext_classes):
        L.append("extern const jclass %s; /* runtime */" % mangle.class_descriptor(cname))

    # J_BASE_<cls>: where a subclass's own fields begin = this class's full
    # instance size. Macros, so declaration order across the chain doesn't
    # matter. A runtime superclass the runtime/profile doesn't size is taken
    # to have no fields of its own beyond the header.
    L.append("")
    L.append("/* ---- instance sizes (own classes) ---- */")
    for cname in sorted(prog.classes):
        L.append("#define J_BASE_%s %s" %
                 (mangle.cls(cname), prog.classes[cname].instance_size_expr))
    ext_supers = sorted({cl.super_internal for cl in prog.classes.values()
                         if cl.super_internal and not prog.is_own(cl.super_internal)})
    for s in ext_supers:
        L.append("#ifndef J_BASE_%s" % mangle.cls(s))
        L.append("#define J_BASE_%s ((uint32_t)sizeof(jobject))  /* runtime class, size unknown */"
                 % mangle.cls(s))
        L.append("#endif")

    L.append("")
    L.append("/* ---- static fields (own) ---- */")
    for cname in sorted(prog.classes):
        for f in prog.classes[cname].static_fields:
            L.append("extern %s %s;" % (f.c_storage, f.member))
    L.append("/* ---- static fields (runtime) ---- */")
    for (owner, name, desc), cstore in sorted(cg.ext_statics.items()):
        L.append("extern %s %s; /* %s.%s */" % (cstore, mangle.static_field(owner, name, desc), owner, name))

    L.append("")
    L.append("/* ---- own method prototypes ---- */")
    L.extend(sorted(set(method_protos)))
    L.append("")
    L.append("/* ---- runtime method prototypes ---- */")
    for fn, rc, ps, what, *_ in _ext_protos(cg):
        L.append("%s %s(%s); /* %s */" % (rc, fn, ", ".join(ps), what))

    L.append("")
    L.append("/* ---- lazy class-init guards ---- */")
    for cname in sorted(prog.classes):
        if prog.classes[cname].has_clinit:
            L.append("void j_clinit_%s(void);" % mangle.cls(cname))
    L.append("")
    L.append("void j_init_all(void);")
    L.append("#endif")
    _write(out, hdr, "\n".join(L) + "\n")


def _emit_class_c(out, hdr, prog, cg, cname, bodies):
    import mangle
    cl = prog.classes[cname]
    L = ['/* GENERATED by jrecomp -- class %s */' % cname,
         '#include "%s"' % hdr, ""]
    for f in cl.static_fields:
        L.append("%s %s;" % (f.c_storage, f.member))
    if cl.static_fields:
        L.append("")
    for lam in cg.lambdas.get(cname, []):
        L.append(lam)
        L.append("")
    for b in bodies:
        L.append(b)
        L.append("")
    m = mangle.cls(cname)
    # Dispatch table: instance methods with a body (abstract ones have no C
    # definition; j_vfind finds the concrete override up the chain). For an
    # interface these are its default (and private) methods.
    table = [ml for ml in cl.methods
             if not ml.is_static and ml.name not in ("<init>", "<clinit>")
             and ml.code is not None]
    L.append("static const jmethod _methods_%s[] = {" % m)
    L.extend(['    { %s, %s, (void*)&%s },' % (_cq(ml.name), _cq(ml.desc), ml.cfn)
              for ml in table] or ["    { 0, 0, 0 },"])
    L.append("};")
    ifaces = list(cl.cf.interfaces)
    if ifaces:
        L.append("static const jclass *const _ifaces_%s[] = { %s };"
                 % (m, ", ".join("&" + mangle.class_descriptor(i) for i in ifaces)))
    im = prog.imethods(cname) if cl.is_interface else []
    if im:
        L.append("static const jimethod _imethods_%s[] = {" % m)
        L.extend("    { %s, %s }," % (_cq(n), _cq(d)) for n, d in im)
        L.append("};")
    sup = None if cl.is_interface else cl.super_internal
    sup_ref = ("&%s" % mangle.class_descriptor(sup)) if sup else "0"
    L.append("const jclass %s = {" % mangle.class_descriptor(cname))
    L.append('    %s, %s, %s,' % (_cq(cname), sup_ref, "0" if cl.is_interface else cl.instance_size_expr))
    L.append("    _methods_%s, %d," % (m, len(table)))
    L.append("    %s, %d," % (("_ifaces_%s" % m) if ifaces else "0", len(ifaces)))
    L.append("    0, 0,        /* element, prim */")
    L.append("    %s, %d" % (("_imethods_%s" % m) if im else "0", len(im)))
    L.append("};")
    _write(out, "%s.c" % m, "\n".join(L) + "\n")


def _emit_init_c(out, hdr, prog):
    import mangle
    # Lazy class init (JVM semantics): each class's <clinit> runs on first
    # active use, guarded by j_clinit_<cls>(); superclass first.
    L = ['/* GENERATED by jrecomp -- lazy static initializers */',
         '#include "%s"' % hdr, ""]
    for cname in sorted(prog.classes):
        cl = prog.classes[cname]
        if not cl.has_clinit:
            continue
        L.append("void j_clinit_%s(void) {" % mangle.cls(cname))
        L.append("    static char done; if (done) return; done = 1;")
        sup = cl.super_internal
        if sup and prog.is_own(sup) and prog.classes[sup].has_clinit and not cl.is_interface:
            L.append("    j_clinit_%s();   /* superclass first */" % mangle.cls(sup))
        L.append("    %s();" % mangle.method(cname, "<clinit>", "()V"))
        L.append("}")
    L.append("")
    L.append("/* Classes initialize lazily; kept for hosts that call it. */")
    L.append("void j_init_all(void) { }")
    _write(out, "_init.c", "\n".join(L) + "\n")


_WEAK_PRELUDE = r"""/* GENERATED by jrecomp -- weak fallbacks for runtime symbols.
 * Each is used only when neither the runtime nor the profile defines the
 * symbol: a class gets empty metadata, a static field starts at zero, and a
 * method aborts with its name when called. */
#include "%s"
#if defined(_MSC_VER)
#  if defined(_M_IX86)
#    define J_WEAK(s) __pragma(comment(linker, "/alternatename:_" #s "=_" #s "__weak"))
#  else
#    define J_WEAK(s) __pragma(comment(linker, "/alternatename:" #s "=" #s "__weak"))
#  endif
#  define J_WEAK_DEF(s) s##__weak
#  define J_WEAK_DEF_NAME(s) s##__weak
#else
#  define J_WEAK(s)
#  define J_WEAK_DEF(s) __attribute__((weak)) s
#  define J_WEAK_DEF_NAME(s) s
#endif
void j_fatal(const char *msg);
void *j_vfind_opt(const jclass *cls, const char *name, const char *desc);
"""


def _emit_weak_c(out, hdr, prog, cg):
    import mangle
    L = [_WEAK_PRELUDE % hdr]
    L.append("/* ---- classes ---- */")
    for cname in sorted(cg.ext_classes):
        sym = mangle.class_descriptor(cname)
        if cname.startswith("["):
            prim = {"[Z": "J_AT_Z", "[B": "J_AT_B", "[C": "J_AT_C", "[S": "J_AT_S",
                    "[I": "J_AT_I", "[J": "J_AT_J", "[F": "J_AT_F", "[D": "J_AT_D"}.get(cname, "J_AT_REF")
            body = "{ %s, &CLASS_java_lang_Object, 0, 0, 0, 0, 0, 0, %s, 0, 0 }" % (_cq(cname), prim)
        else:
            body = "{ %s, &CLASS_java_lang_Object, sizeof(jobject), 0, 0, 0, 0, 0, 0, 0, 0 }" % _cq(cname)
        L.append("J_WEAK(%s) const jclass J_WEAK_DEF(%s) = %s;" % (sym, sym, body))
    L.append("")
    L.append("/* ---- static fields ---- */")
    for (owner, name, desc), cstore in sorted(cg.ext_statics.items()):
        sym = mangle.static_field(owner, name, desc)
        L.append("J_WEAK(%s) %s J_WEAK_DEF(%s);" % (sym, cstore, sym))
    L.append("")
    L.append("/* ---- methods ---- */")
    # A static method aborts. An instance method is looked up from its class's
    # metadata first: super.m() names the class it calls into, and the
    # runtime may define m on a superclass of it.
    for fn, rc, ps, what, owner, name, desc, is_static in _ext_protos(cg):
        ret = "" if rc == "void" else "return "
        msg = what.replace('"', '\\"')
        if is_static:
            L.append('J_WEAK(%s) %s J_WEAK_DEF(%s)(%s) { j_fatal("missing runtime method %s");%s }'
                     % (fn, rc, fn, ", ".join(ps), msg, "" if rc == "void" else " return 0;"))
            continue
        types = ", ".join(p.rsplit(" ", 1)[0] for p in ps)
        names = ", ".join(p.rsplit(" ", 1)[1] for p in ps)
        L.append("J_WEAK(%s) %s J_WEAK_DEF(%s)(%s) {" % (fn, rc, fn, ", ".join(ps)))
        L.append('    void *f = j_vfind_opt(&%s, %s, %s);' % (mangle.class_descriptor(owner), _cq(name), _cq(desc)))
        L.append('    if (!f || f == (void *)&J_WEAK_DEF_NAME(%s)) j_fatal("missing runtime method %s");' % (fn, msg))
        L.append('    %s((%s (*)(%s))f)(%s);' % (ret, rc, types, names))
        L.append("}")
    _write(out, "_weak.c", "\n".join(L) + "\n")


def _emit_main_c(out, hdr, prog, main_cls):
    import mangle
    cl = prog.classes[main_cls]
    guard = ("    j_clinit_%s();\n" % mangle.cls(main_cls)) if cl.has_clinit else ""
    text = """/* GENERATED by jrecomp -- program entry: %(cls)s.main(String[]) */
#include "%(hdr)s"
#include <stdio.h>
void j_runtime_init(void);
jref j_string_from_utf8(const char *utf8, int len);
void j_uncaught_report(void);

int main(int argc, char **argv) {
    j_runtime_init();
    jref args = j_anewarray(&CLASS_java_lang_String, argc > 0 ? argc - 1 : 0);
    for (int i = 1; i < argc; i++) *j_aref(args, i - 1) = j_string_from_utf8(argv[i], -1);
%(guard)s    if (!J_EXC) %(main)s(args);
    fflush(stdout);
    if (J_EXC) { j_uncaught_report(); return 1; }
    return 0;
}
""" % {"cls": main_cls, "hdr": hdr, "guard": guard,
       "main": mangle.method(main_cls, "main", "([Ljava/lang/String;)V")}
    _write(out, "_main.c", text)


def _cq(s):
    from translate import _cstr
    return _cstr(s)


def _write(out, name, text):
    with open(os.path.join(out, name), "w", encoding="utf-8", newline="\n") as f:
        f.write(text)


def main(argv=None) -> int:
    argv = sys.argv[1:] if argv is None else argv
    # the profile may add options, so find it before building the parser
    pre = argparse.ArgumentParser(add_help=False)
    pre.add_argument("--profile")
    known, _ = pre.parse_known_args(argv)
    profile = _load_profile(known.profile)

    p = argparse.ArgumentParser(prog="jrecomp", description="jvmrecomp: Java class files to C")
    sub = p.add_subparsers(dest="cmd", required=True)

    pi = sub.add_parser("info", help="parse all classes and report")
    pi.add_argument("jar")
    pi.add_argument("--opcodes", action="store_true", help="show opcode histogram")
    pi.add_argument("--api", action="store_true", help="show external API references")
    pi.set_defaults(func=cmd_info)

    ps = sub.add_parser("scan", help="parse every class of a jar; report versions, "
                        "attributes and invokedynamic bootstraps (read-only)")
    ps.add_argument("jar")
    ps.add_argument("--json", help="also write the report as JSON here")
    ps.add_argument("--prefix", help="only classes whose name starts with this")
    ps.set_defaults(func=lambda a: __import__("scan").cmd_scan(a))

    pt = sub.add_parser("translate", help="emit C")
    pt.add_argument("inputs", nargs="+", help="jars and/or directories of .class files")
    pt.add_argument("-o", "--out", required=True)
    pt.add_argument("--main", help="emit a C main() running this class's main(String[])")
    pt.add_argument("--header", default="jgen.h", help="generated header name (default jgen.h)")
    pt.add_argument("--profile", help="profile module (see the docstring)")
    pt.add_argument("--baseline", help="runtime-surface JSON to declare in the header")
    if profile and hasattr(profile, "add_arguments"):
        profile.add_arguments(pt)
    pt.set_defaults(func=lambda a: cmd_translate(a, profile))

    pb = sub.add_parser("baseline",
                        help="write the union of several programs' runtime references")
    pb.add_argument("-o", "--out", required=True)
    pb.add_argument("jars", nargs="+")
    pb.set_defaults(func=cmd_baseline)

    try:
        sys.stdout.reconfigure(encoding="utf-8")
    except (AttributeError, ValueError):
        pass

    args = p.parse_args(argv)
    return args.func(args)


if __name__ == "__main__":
    raise SystemExit(main())
