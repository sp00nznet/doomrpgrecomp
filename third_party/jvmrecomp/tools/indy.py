"""
indy.py -- invokedynamic lowered to plain C at lift time.

The bootstrap methods Project Zomboid 42.22 uses (jrecomp scan), all handled:

  StringConcatFactory.makeConcatWithConstants / makeConcat
      -> j_cat_* calls per recipe piece (runtime/src/strings.c)
  LambdaMetafactory.metafactory / altMetafactory
      -> a synthetic class per call site: captured values in fields, the
         interface method (and any bridges) adapting arguments (boxing,
         unboxing, widening) and calling the implementation method
  ObjectMethods.bootstrap (records' toString / hashCode / equals)
      -> inline C over the record's fields
  SwitchBootstraps.typeSwitch / enumSwitch (pattern switch)
      -> an if-chain over the labels (Class, String, Integer, enum names)

Anything else raises TranslationError naming the bootstrap.
"""

from __future__ import annotations

import classfile
import mangle
from layout import comp_ctype, type_tag, parse_method_descriptor
from translate import TranslationError, ZERO, _cstr, _ctype_for_tag, c_float, c_double, _cint, _clong

FLAG_SERIALIZABLE = 1
FLAG_MARKERS = 2
FLAG_BRIDGES = 4


def lower(mg, cpidx: int, h: int) -> None:
    cp = mg.cp
    bsm_i, name, desc = cp.invoke_dynamic(cpidx)
    bm = mg.cl.cf.bootstrap_methods[bsm_i]
    mh = cp.method_handle(bm.method_ref)
    args = [cp.ldc_value(a) for a in bm.args]
    key = (mh.owner, mh.name)
    if key == ("java/lang/invoke/StringConcatFactory", "makeConcatWithConstants"):
        return _concat(mg, desc, h, args[0][1], args[1:])
    if key == ("java/lang/invoke/StringConcatFactory", "makeConcat"):
        params, _ = parse_method_descriptor(desc)
        return _concat(mg, desc, h, "\u0001" * len(params), [])
    if key[0] == "java/lang/invoke/LambdaMetafactory" and key[1] in ("metafactory", "altMetafactory"):
        return _lambda(mg, name, desc, h, args, key[1] == "altMetafactory")
    if key == ("java/lang/runtime/ObjectMethods", "bootstrap"):
        return _object_methods(mg, name, desc, h, args)
    if key[0] == "java/lang/runtime/SwitchBootstraps" and key[1] in ("typeSwitch", "enumSwitch"):
        return _switch(mg, desc, h, args, key[1] == "enumSwitch")
    raise TranslationError("invokedynamic bootstrap %s.%s is not lowered (in %s.%s%s)"
                           % (mh.owner, mh.name, mg.ml.owner, mg.ml.name, mg.ml.desc))


# ---- string concatenation ----------------------------------------------------
def _cat_call(t: str, expr: str) -> str:
    if t in ("I", "S", "B"):
        return "j_cat_I(_sb, %s);" % expr
    if t == "Ljava/lang/String;":
        return "j_cat_str(_sb, %s);" % expr
    if t[0] in "L[":
        return "j_cat_obj(_sb, %s);" % expr
    return "j_cat_%s(_sb, %s);" % (t, expr)       # J Z C F D


def _const_cat(kind, val) -> str:
    if kind == "String":
        return "j_cat_utf8(_sb, %s);" % _cstr(val)
    if kind == "int":
        return "j_cat_I(_sb, %s);" % _cint(val)
    if kind == "long":
        return "j_cat_J(_sb, %s);" % _clong(val)
    if kind == "float":
        return "j_cat_F(_sb, %s);" % c_float(val)
    if kind == "double":
        return "j_cat_D(_sb, %s);" % c_double(val)
    raise TranslationError("string concat constant of kind %s" % kind)


def _concat(mg, desc, h, recipe, consts):
    params, _ret = parse_method_descriptor(desc)
    base = h - len(params)
    out = ["{ jref _sb = j_cat_begin();"]
    lit = []
    ai = ci = 0

    def flush():
        if lit:
            out.append("  j_cat_utf8(_sb, %s);" % _cstr("".join(lit)))
            lit.clear()
    for ch in recipe:
        if ch == "\u0001":
            flush()
            t = params[ai]
            out.append("  " + _cat_call(t, mg.sv(base + ai, type_tag(t))))
            ai += 1
        elif ch == "\u0002":
            flush()
            out.append("  " + _const_cat(*consts[ci]))
            ci += 1
        else:
            lit.append(ch)
    flush()
    out.append("  %s = j_cat_end(_sb); }" % mg.sv(base, "a"))
    out.append(mg.check())
    for l in out:
        mg.emit(l)


# ---- lambdas --------------------------------------------------------------------
def _adapt(expr: str, frm: str, to: str) -> str:
    """Convert a value of JVM type frm to JVM type to, the way
    LambdaMetafactory's asType does: box, unbox (with widening), widen."""
    fref, tref = frm[0] in "L[", to[0] in "L["
    if fref and tref:
        return expr
    if fref:
        return "j_unbox_%s(%s)" % (to, expr)
    if tref:
        return "j_box_%s(%s)" % (frm, expr)
    if comp_ctype(frm) == comp_ctype(to):
        return expr
    return "(%s)%s" % (comp_ctype(to), expr)


class _Ctx:
    """Enough of a method generator for translate.call_expr inside a lambda
    body: a pending exception returns from the lambda method."""

    def __init__(self, mg):
        self.cg, self.prog = mg.cg, mg.prog

    def handler(self, pc=None):
        return "_LEXC"


def _bind_ctx():
    import translate
    _Ctx._clinit_guard = translate._MethodGen._clinit_guard
    _Ctx.call_expr = translate._MethodGen.call_expr


def _lambda(mg, sam_name, desc, h, args, alt):
    _bind_ctx()
    cg, cl = mg.cg, mg.cl
    captured, iface_t = parse_method_descriptor(desc)
    iface = iface_t[1:-1]
    sam_mt = args[0][1]
    impl = args[1][1]
    descs = [sam_mt]
    markers = []
    if alt:
        flags = args[3][1]
        i = 4
        if flags & FLAG_MARKERS:
            n = args[i][1]
            markers = [a[1] for a in args[i + 1:i + 1 + n]]
            i += 1 + n
        if flags & FLAG_BRIDGES:
            n = args[i][1]
            descs += [a[1] for a in args[i + 1:i + 1 + n] if a[1] != sam_mt]
        if flags & FLAG_SERIALIZABLE:
            # the object implements Serializable (nothing is ever serialized)
            markers.append("java/io/Serializable")

    k = cg.lambda_count.get(cl.name, 0)
    cg.lambda_count[cl.name] = k + 1
    tag = "lam_%s_%d" % (mangle.cls(cl.name), k)
    ifaces = [iface] + [m for m in markers if m != iface]
    for c in ifaces:
        cg.note_class(c)

    L = ["/* lambda %d: %s.%s%s -> %s.%s%s */" % (k, iface, sam_name, sam_mt,
                                                impl.owner, impl.name, impl.desc)]
    fields = "".join(" %s c%d;" % (comp_ctype(t), i) for i, t in enumerate(captured))
    L.append("typedef struct { jobject hdr;%s } %s_t;" % (fields, tag))
    fns = []
    for di, d in enumerate(descs):
        ps, rt = parse_method_descriptor(d)
        sig = "static %s %s_m%d(%s)" % (
            comp_ctype(rt), tag, di,
            ", ".join(["jref this_"] + ["%s a%d" % (comp_ctype(p), i) for i, p in enumerate(ps)]))
        fns.append((d, sig))
        L.append(sig + ";")
    L.append("static const jmethod %s_methods[] = {" % tag)
    for d, _sig in fns:
        L.append("    { %s, %s, (void *)&%s_m%d }," % (_cstr(sam_name), _cstr(d), tag, descs.index(d)))
    L.append("};")
    L.append("static const jclass *const %s_ifaces[] = { %s };"
             % (tag, ", ".join("&" + mangle.class_descriptor(c) for c in ifaces)))
    L.append("static const jclass %s_class = { %s, &CLASS_java_lang_Object, sizeof(%s_t),"
             % (tag, _cstr("%s$$Lambda$%d" % (cl.name, k)), tag))
    L.append("    %s_methods, %d, %s_ifaces, %d, 0, 0, 0, 0 };" % (tag, len(fns), tag, len(ifaces)))
    newp = ", ".join("%s a%d" % (comp_ctype(t), i) for i, t in enumerate(captured)) or "void"
    L.append("static jref %s_new(%s) {" % (tag, newp))
    L.append("    %s_t *o = (%s_t *)j_new(&%s_class);" % (tag, tag, tag))
    for i in range(len(captured)):
        L.append("    o->c%d = a%d;" % (i, i))
    L.append("    return (jref)o;")
    L.append("}")
    ctx = _Ctx(mg)
    for d, sig in fns:
        L.extend(_lambda_body(ctx, tag, sig, d, captured, impl))
    cg.lambdas.setdefault(cl.name, []).append("\n".join(L))

    base = h - len(captured)
    call_args = ", ".join(mg.sv(base + i, type_tag(t)) for i, t in enumerate(captured))
    mg.emit("%s = %s_new(%s);" % (mg.sv(base, "a"), tag, call_args))


def _lambda_body(ctx, tag, sig, d, captured, impl):
    ps, sam_ret = parse_method_descriptor(d)
    srcs = [("self->c%d" % i, t) for i, t in enumerate(captured)] + \
           [("a%d" % i, p) for i, p in enumerate(ps)]
    kind = impl.kind
    iparams, iret = parse_method_descriptor(impl.desc)
    B = [sig + " {", "    %s_t *self = (%s_t *)this_; (void)self;" % (tag, tag)]
    if kind in (classfile.REF_invokeVirtual, classfile.REF_invokeInterface,
                classfile.REF_invokeSpecial):
        targets = ["L%s;" % impl.owner] + iparams
    elif kind in (classfile.REF_invokeStatic, classfile.REF_newInvokeSpecial):
        targets = list(iparams)
    else:
        raise TranslationError("lambda implementation handle kind %d" % kind)
    if len(targets) != len(srcs):
        raise TranslationError("lambda arity mismatch: %s vs %s" % (d, impl.desc))
    exprs = []
    for i, ((e, frm), to) in enumerate(zip(srcs, targets)):
        v = "_v%d" % i
        B.append("    %s %s = %s;" % (comp_ctype(to), v, _adapt(e, frm, to)))
        if frm[0] in "L[" and to[0] not in "L[":
            B.append("    if (J_EXC) goto _LEXC;")
        exprs.append(v)
    if kind == classfile.REF_newInvokeSpecial:
        guard = ctx._clinit_guard(impl.owner)
        ctx.cg.note_class(impl.owner)
        ctx.cg.note_method(impl.owner, "<init>", impl.desc, False)
        if guard:
            B.append("    " + guard)
        B.append("    jref _r = j_new(&%s);" % mangle.class_descriptor(impl.owner))
        B.append("    %s(%s);" % (mangle.method(impl.owner, "<init>", impl.desc),
                                  ", ".join(["_r"] + exprs)))
        iret = "L%s;" % impl.owner
    else:
        ikind = {classfile.REF_invokeVirtual: "invokevirtual",
                 classfile.REF_invokeInterface: "invokeinterface",
                 classfile.REF_invokeSpecial: "invokespecial",
                 classfile.REF_invokeStatic: "invokestatic"}[kind]
        recv = None if kind == classfile.REF_invokeStatic else exprs[0]
        rest = exprs if recv is None else exprs[1:]
        pre, call = ctx.call_expr(ikind, impl.owner, impl.name, impl.desc, recv, rest)
        lhs = "" if iret == "V" else "%s _r = " % comp_ctype(iret)
        B.append("    %s %s%s;" % (" ".join(pre), lhs, call) if pre else "    %s%s;" % (lhs, call))
    B.append("    if (J_EXC) goto _LEXC;")
    if sam_ret == "V":
        B.append("    return;")
    elif iret == "V":
        B.append("    return 0;")
    else:
        B.append("    return %s;" % _adapt("_r", iret, sam_ret))
    z = ZERO[comp_ctype(sam_ret)]
    B.append("_LEXC: return%s;" % ((" " + z) if z else ""))
    B.append("}")
    return B


# ---- records: ObjectMethods ---------------------------------------------------------
def _hash_expr(t, v):
    if t in ("I", "S", "B", "C"):
        return v
    if t == "Z":
        return "(%s ? 1231 : 1237)" % v
    if t in ("J", "F", "D"):
        return "j_hash_%s(%s)" % (t, v)
    return "j_hashcode(%s)" % v


def _eq_expr(t, a, b):
    if t in ("F", "D"):
        return "j_%seq(%s, %s)" % ("f" if t == "F" else "d", a, b)
    if t[0] in "L[":
        return "j_equals(%s, %s)" % (a, b)
    return "(%s == %s)" % (a, b)


def _object_methods(mg, name, desc, h, args):
    rec = args[0][1]
    names = args[1][1].split(";") if args[1][1] else []
    getters = [a[1] for a in args[2:]]
    fields = []
    for g in getters:
        if g.kind != classfile.REF_getField:
            raise TranslationError("ObjectMethods getter kind %d" % g.kind)
        fl = mg.prog.resolve_instance_field(g.owner, g.name, g.desc)
        fields.append((g.desc, fl))

    def get(obj, fl):
        return "%s(%s, %s)" % (fl.access_macro, obj, fl.off_expr)
    if name == "toString":
        o = mg.sv(h - 1, "a")
        out = ["{ jref _sb = j_cat_begin();",
               "  j_cat_utf8(_sb, %s);" % _cstr(mg.prog.classes[rec].simple_name + "[")
               if mg.prog.is_own(rec) else
               "  j_cat_utf8(_sb, %s);" % _cstr(rec.rsplit("/", 1)[-1] + "[")]
        for i, (n, (t, fl)) in enumerate(zip(names, fields)):
            out.append("  j_cat_utf8(_sb, %s);" % _cstr(("" if i == 0 else ", ") + n + "="))
            out.append("  " + _cat_call(t, get(o, fl)))
        out.append("  j_cat_utf8(_sb, \"]\");")
        out.append("  %s = j_cat_end(_sb); }" % mg.sv(h - 1, "a"))
    elif name == "hashCode":
        o = mg.sv(h - 1, "a")
        out = ["{ jint _h = 0;"]
        for t, fl in fields:
            out.append("  _h = (jint)((uint32_t)_h * 31u + (uint32_t)%s);" % _hash_expr(t, get(o, fl)))
        out.append("  %s = _h; }" % mg.sv(h - 1, "i"))
    elif name == "equals":
        a, b = mg.sv(h - 2, "a"), mg.sv(h - 1, "a")
        mg.cg.note_class(rec)
        conds = [_eq_expr(t, get(a, fl), get(b, fl)) for t, fl in fields] or ["1"]
        out = ["%s = j_instanceof(%s, &%s) && %s;" % (mg.sv(h - 2, "i"), b,
               mangle.class_descriptor(rec), " && ".join(conds))]
    else:
        raise TranslationError("ObjectMethods.%s" % name)
    out.append(mg.check())
    for l in out:
        mg.emit(l)


# ---- pattern switch: SwitchBootstraps --------------------------------------------------
def _switch(mg, desc, h, labels, enum):
    o, r = mg.sv(h - 2, "a"), mg.sv(h - 1, "i")
    res = mg.sv(h - 2, "i")
    out = ["if (!%s) %s = -1;" % (o, res)]
    for i, (kind, val) in enumerate(labels):
        if kind == "Class":
            mg.cg.note_class(val)
            test = "j_instanceof(%s, &%s)" % (o, mangle.class_descriptor(val))
        elif kind == "String":
            # enumSwitch: an enum constant's name; typeSwitch: a String
            test = "%s(%s, %s)" % ("j_enum_is" if enum else "j_str_eq_utf8", o, _cstr(val))
        elif kind == "int":
            test = "j_int_label(%s, %s)" % (o, _cint(val))
        else:
            raise TranslationError("switch label of kind %s" % kind)
        out.append("else if (%s <= %d && %s) %s = %d;" % (r, i, test, res, i))
    out.append("else %s = %d;" % (res, len(labels)))
    for l in out:
        mg.emit(l)
