"""
layout.py -- object layout, symbol resolution, and class metadata.

Builds a Program: the registry of all recompiled classes plus everything the
translator needs to emit correct C:

  * instance field byte offsets (as C expressions: J2ME_BASE_<super> + N)
  * static field C globals (typed by storage type)
  * method C function names + computational signatures
  * per-class method table + jclass metadata for runtime dispatch

A class's fields start at J_BASE_<superclass>: the generated header defines
it for lifted classes (that class's full instance size), the runtime's jvm.h
or a profile's header for runtime classes.
"""

from __future__ import annotations

from dataclasses import dataclass, field as dc_field

import classfile
import mangle
from classfile import (ACC_STATIC, parse_method_descriptor)


# JVM type char -> (C computational type, C storage type, storage size, J-macro)
# computational type is what lives on the operand stack / in params.
_PRIM = {
    "I": ("jint", "jint", 4, "J_I"),
    "Z": ("jint", "jbyte", 1, "J_Z"),
    "B": ("jint", "jbyte", 1, "J_B"),
    "C": ("jint", "jchar", 2, "J_C"),
    "S": ("jint", "jshort", 2, "J_S"),
    "J": ("jlong", "jlong", 8, "J_J"),
    "F": ("jfloat", "jfloat", 4, "J_F"),
    "D": ("jdouble", "jdouble", 8, "J_D"),
    "V": ("void", "void", 0, None),
}


def comp_ctype(desc_type: str) -> str:
    """Computational C type for a field/param/return type string."""
    if desc_type[0] in ("L", "["):
        return "jref"
    return _PRIM[desc_type][0]


def storage(desc_type: str):
    """(c_storage_type, size_bytes, access_macro) for a field's stored form."""
    if desc_type[0] in ("L", "["):
        return ("jref", 8, "J_REF")   # pointer; size used only for offset math
    ct, st, sz, mac = _PRIM[desc_type]
    return (st, sz, mac)


def type_tag(desc_type: str) -> str:
    """One-char operand-stack tag: i/l/f/d/a."""
    if desc_type[0] in ("L", "["):
        return "a"
    return {"I": "i", "Z": "i", "B": "i", "C": "i", "S": "i",
            "J": "l", "F": "f", "D": "d"}[desc_type]


@dataclass
class FieldLayout:
    owner: str
    name: str
    desc: str
    access: int
    member: str             # mangled C identifier
    is_static: bool
    # instance only:
    off_expr: str = ""      # C expression for byte offset
    c_storage: str = ""     # storage C type
    access_macro: str = ""  # J_I / J_REF / ...


@dataclass
class MethodLayout:
    owner: str
    name: str
    desc: str
    access: int
    cfn: str                # mangled C function name
    params: list[str]       # raw JVM param type strings
    ret: str                # raw JVM return type string
    code: object            # classfile.CodeAttribute or None

    @property
    def is_static(self) -> bool:
        return bool(self.access & ACC_STATIC)

    @property
    def is_clinit(self) -> bool:
        return self.name == "<clinit>"

    def c_signature(self, name: str | None = None) -> str:
        """Render the C prototype text (without trailing ';')."""
        ret_c = comp_ctype(self.ret)
        ps = []
        if not self.is_static:
            ps.append("jref this_")
        for i, p in enumerate(self.params):
            ps.append("%s a%d" % (comp_ctype(p), i))
        if not ps:
            ps.append("void")
        return "%s %s(%s)" % (ret_c, name or self.cfn, ", ".join(ps))

    def fnptr_cast(self) -> str:
        """A C cast turning a void* into this method's function-pointer type."""
        ret_c = comp_ctype(self.ret)
        ps = []
        if not self.is_static:
            ps.append("jref")
        for p in self.params:
            ps.append(comp_ctype(p))
        if not ps:
            ps.append("void")
        return "%s (*)(%s)" % (ret_c, ", ".join(ps))


@dataclass
class ClassLayout:
    cf: classfile.ClassFile
    name: str
    super_internal: str | None
    base_macro: str
    instance_fields: list[FieldLayout] = dc_field(default_factory=list)
    static_fields: list[FieldLayout] = dc_field(default_factory=list)
    methods: list[MethodLayout] = dc_field(default_factory=list)
    instance_size_expr: str = ""
    own_field_index: dict = dc_field(default_factory=dict)  # (name,desc)->FieldLayout

    @property
    def has_clinit(self) -> bool:
        return any(m.is_clinit for m in self.methods)

    @property
    def is_interface(self) -> bool:
        return self.cf.is_interface

    @property
    def simple_name(self) -> str:
        """Class.getSimpleName(): the InnerClasses name, else the last segment."""
        for ic in self.cf.inner_classes:
            if ic.inner == self.name and ic.name:
                return ic.name
        return self.name.rsplit("/", 1)[-1]


def _align(off: int, a: int) -> int:
    return (off + a - 1) & ~(a - 1)


class Program:
    def __init__(self):
        self.classes: dict[str, ClassLayout] = {}

    @property
    def own_names(self) -> set[str]:
        return set(self.classes)

    def is_own(self, internal_name: str) -> bool:
        return internal_name in self.classes

    def add(self, cf: classfile.ClassFile) -> ClassLayout:
        sup = cf.super_class
        base_macro = "J_BASE_" + mangle.cls(sup) if sup else "0"
        cl = ClassLayout(cf=cf, name=cf.this_class, super_internal=sup,
                         base_macro=base_macro)

        off = 0  # bytes past the base region
        for f in cf.fields:
            is_static = bool(f.access_flags & ACC_STATIC)
            if is_static:
                cstore, _sz, _mac = storage(f.descriptor)
                fl = FieldLayout(owner=cf.this_class, name=f.name, desc=f.descriptor,
                                 access=f.access_flags,
                                 member=mangle.static_field(cf.this_class, f.name, f.descriptor),
                                 is_static=True, c_storage=cstore)
                cl.static_fields.append(fl)
            else:
                cstore, sz, mac = storage(f.descriptor)
                off = _align(off, sz if sz else 1)
                off_expr = "(%s + %d)" % (base_macro, off)
                fl = FieldLayout(owner=cf.this_class, name=f.name, desc=f.descriptor,
                                 access=f.access_flags,
                                 member=mangle.field_member(cf.this_class, f.name, f.descriptor),
                                 is_static=False, off_expr=off_expr,
                                 c_storage=cstore, access_macro=mac)
                cl.instance_fields.append(fl)
                cl.own_field_index[(f.name, f.descriptor)] = fl
                off += sz

        off = _align(off, 8)
        cl.instance_size_expr = "(%s + %d)" % (base_macro, off)

        for m in cf.methods:
            params, ret = parse_method_descriptor(m.descriptor)
            ml = MethodLayout(owner=cf.this_class, name=m.name, desc=m.descriptor,
                              access=m.access_flags,
                              cfn=mangle.method(cf.this_class, m.name, m.descriptor),
                              params=params, ret=ret, code=m.code)
            cl.methods.append(ml)

        self.classes[cf.this_class] = cl
        return cl

    # -- symbol resolution used by the translator --------------------------
    def resolve_instance_field(self, owner: str, name: str, desc: str) -> FieldLayout:
        """The field the reference names: declared in owner or a lifted
        superclass (javac names the static type, not the declaring class)."""
        c = owner
        while c in self.classes:
            fl = self.classes[c].own_field_index.get((name, desc))
            if fl is not None:
                return fl
            c = self.classes[c].super_internal
        # Lifted code is not expected to touch runtime base fields; surface it
        # loudly if it does.
        raise KeyError("instance field %s.%s:%s not found in recompiled classes"
                       % (owner, name, desc))

    def static_owner(self, owner: str, name: str, desc: str) -> str:
        """The class declaring a static field: owner, a lifted superclass or a
        lifted superinterface (JVMS 5.4.3.2); owner itself if not found."""
        seen = set()
        work = [owner]
        while work:
            c = work.pop(0)
            if c in seen or c not in self.classes:
                continue
            seen.add(c)
            cl = self.classes[c]
            if any(f.name == name and f.desc == desc for f in cl.static_fields):
                return c
            work.extend(cl.cf.interfaces)
            if cl.super_internal:
                work.append(cl.super_internal)
        return owner

    def static_field_member(self, owner: str, name: str, desc: str) -> tuple[str, bool]:
        """Return (c_global_name, is_own). External statics get an extern decl."""
        o = self.static_owner(owner, name, desc)
        return (mangle.static_field(o, name, desc), self.is_own(o))

    def resolve_method(self, owner: str, name: str, desc: str):
        """Lifted method a call names, searching owner's lifted superclasses
        (not interfaces); None if the chain leaves the lifted classes first."""
        c = owner
        while c in self.classes:
            m = self.method_layout(c, name, desc)
            if m is not None:
                return m
            c = self.classes[c].super_internal
        return None

    def interface_closure(self, iface: str) -> list[str]:
        """iface and its lifted superinterfaces, depth-first, no repeats."""
        out, work = [], [iface]
        while work:
            c = work.pop(0)
            if c in out or c not in self.classes:
                continue
            out.append(c)
            work.extend(self.classes[c].cf.interfaces)
        return out

    def imethods(self, iface: str) -> list[tuple[str, str]]:
        """The itable layout of a lifted interface: every public instance
        method of it and its lifted superinterfaces, in a fixed order."""
        cached = getattr(self, "_imethods", None)
        if cached is None:
            cached = self._imethods = {}
        if iface not in cached:
            seen, out = set(), []
            for c in self.interface_closure(iface):
                for m in self.classes[c].methods:
                    key = (m.name, m.desc)
                    if m.is_static or m.name.startswith("<") or                             m.access & classfile.ACC_PRIVATE or key in seen:
                        continue
                    seen.add(key)
                    out.append(key)
            cached[iface] = out
        return cached[iface]

    def method_layout(self, owner: str, name: str, desc: str) -> MethodLayout | None:
        cl = self.classes.get(owner)
        if cl is None:
            return None
        for m in cl.methods:
            if m.name == name and m.desc == desc:
                return m
        return None


def load_program(*inputs: str) -> Program:
    """Every class of the given jars and directories of .class files (a closed
    world). Multi-release overlays (META-INF/versions/N) replace the base
    class of the same name."""
    import os
    import zipfile
    found: dict[str, bytes] = {}
    for path in inputs:
        if os.path.isdir(path):
            for root, _dirs, files in os.walk(path):
                for f in sorted(files):
                    if f.endswith(".class") and f != "module-info.class":
                        with open(os.path.join(root, f), "rb") as fh:
                            data = fh.read()
                        found[classfile.parse(data).this_class] = data
            continue
        with zipfile.ZipFile(path) as z:
            names = sorted(n for n in z.namelist()
                           if n.endswith(".class") and not n.endswith("module-info.class"))
            base = [n for n in names if not n.startswith("META-INF/")]
            overlays = sorted((n for n in names if n.startswith("META-INF/versions/")),
                              key=lambda n: int(n.split("/")[2]))
            for n in base + overlays:
                data = z.read(n)
                found[classfile.parse(data).this_class] = data
    prog = Program()
    for name in sorted(found):
        prog.add(classfile.parse(found[name]))
    return prog
