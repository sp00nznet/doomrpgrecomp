"""
classfile.py -- a JVM .class file parser (JVMS Ch. 4), class versions 45 to 69
(Java 1.1 to Java 25).

Besides the constant pool (every tag, incl. MethodHandle, MethodType, Dynamic,
InvokeDynamic, Module, Package), fields, methods and the Code attribute, it
decodes the attributes the lifter needs for modern class files:

  class   BootstrapMethods, NestHost, NestMembers, Record, PermittedSubclasses,
          InnerClasses, EnclosingMethod, Signature, SourceFile
  method  Exceptions, Signature; Code: StackMapTable (expanded to full frames
          at absolute offsets), LineNumberTable
  field   ConstantValue, Signature

Other attributes (annotations, Module, debug tables) are kept raw in
`attributes`.

A key wrinkle for obfuscated J2ME jars: fields and methods are routinely
overloaded by *descriptor* under a single name (six fields all named "a" with
different types). So callers must key every symbol on (owner, name, descriptor),
never on name alone. This parser preserves descriptors verbatim and never
collapses by name.

No third-party dependencies; standard library only.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import Optional


# ---------------------------------------------------------------------------
# Constant pool tags (JVMS Table 4.4-A)
# ---------------------------------------------------------------------------
CONSTANT_Utf8 = 1
CONSTANT_Integer = 3
CONSTANT_Float = 4
CONSTANT_Long = 5
CONSTANT_Double = 6
CONSTANT_Class = 7
CONSTANT_String = 8
CONSTANT_Fieldref = 9
CONSTANT_Methodref = 10
CONSTANT_InterfaceMethodref = 11
CONSTANT_NameAndType = 12
CONSTANT_MethodHandle = 15
CONSTANT_MethodType = 16
CONSTANT_Dynamic = 17
CONSTANT_InvokeDynamic = 18
CONSTANT_Module = 19
CONSTANT_Package = 20

# Access flags (JVMS Tables 4.1-B, 4.5-A, 4.6-A)
ACC_PUBLIC = 0x0001
ACC_PRIVATE = 0x0002
ACC_PROTECTED = 0x0004
ACC_STATIC = 0x0008
ACC_FINAL = 0x0010
ACC_SUPER = 0x0020          # class
ACC_SYNCHRONIZED = 0x0020   # method
ACC_VOLATILE = 0x0040       # field
ACC_BRIDGE = 0x0040         # method
ACC_TRANSIENT = 0x0080      # field
ACC_VARARGS = 0x0080        # method
ACC_NATIVE = 0x0100
ACC_INTERFACE = 0x0200
ACC_ABSTRACT = 0x0400
ACC_STRICT = 0x0800
ACC_SYNTHETIC = 0x1000
ACC_ANNOTATION = 0x2000
ACC_ENUM = 0x4000

MIN_MAJOR = 45      # Java 1.1
MAX_MAJOR = 69      # Java 25

# MethodHandle reference kinds (JVMS Table 5.4.3.5-A)
REF_getField, REF_getStatic, REF_putField, REF_putStatic = 1, 2, 3, 4
REF_invokeVirtual, REF_invokeStatic, REF_invokeSpecial = 5, 6, 7
REF_newInvokeSpecial, REF_invokeInterface = 8, 9


class ClassFormatError(Exception):
    """Raised when a .class file is malformed or uses an unsupported feature."""


# ---------------------------------------------------------------------------
# Byte reader
# ---------------------------------------------------------------------------
class _Reader:
    __slots__ = ("buf", "pos")

    def __init__(self, buf: bytes):
        self.buf = buf
        self.pos = 0

    def u1(self) -> int:
        v = self.buf[self.pos]
        self.pos += 1
        return v

    def u2(self) -> int:
        v = struct.unpack_from(">H", self.buf, self.pos)[0]
        self.pos += 2
        return v

    def u4(self) -> int:
        v = struct.unpack_from(">I", self.buf, self.pos)[0]
        self.pos += 4
        return v

    def s4(self) -> int:
        v = struct.unpack_from(">i", self.buf, self.pos)[0]
        self.pos += 4
        return v

    def s8(self) -> int:
        v = struct.unpack_from(">q", self.buf, self.pos)[0]
        self.pos += 8
        return v

    def f4(self) -> float:
        v = struct.unpack_from(">f", self.buf, self.pos)[0]
        self.pos += 4
        return v

    def f8(self) -> float:
        v = struct.unpack_from(">d", self.buf, self.pos)[0]
        self.pos += 8
        return v

    def bytes(self, n: int) -> bytes:
        v = self.buf[self.pos:self.pos + n]
        if len(v) != n:
            raise ClassFormatError("unexpected EOF reading %d bytes" % n)
        self.pos += n
        return v


# ---------------------------------------------------------------------------
# Constant pool
# ---------------------------------------------------------------------------
@dataclass
class CpInfo:
    tag: int
    # union of fields, by tag:
    text: Optional[str] = None          # Utf8
    value: object = None                # Integer/Float/Long/Double
    name_index: int = 0                 # Class, Module, Package
    string_index: int = 0               # String, MethodType
    class_index: int = 0                # Fieldref/Methodref/InterfaceMethodref
    name_and_type_index: int = 0        # Fieldref/Methodref/InterfaceMethodref, Dynamic
    descriptor_index: int = 0           # NameAndType
    reference_kind: int = 0             # MethodHandle
    reference_index: int = 0            # MethodHandle


class ConstantPool:
    """1-indexed constant pool. Long/Double occupy two slots (JVMS 4.4.5)."""

    def __init__(self, entries: list[Optional[CpInfo]]):
        self.entries = entries  # index 0 is None; longs/doubles leave a None hole

    def __len__(self) -> int:
        return len(self.entries)

    def get(self, i: int) -> CpInfo:
        e = self.entries[i]
        if e is None:
            raise ClassFormatError("constant pool index %d is invalid/empty" % i)
        return e

    def utf8(self, i: int) -> str:
        e = self.get(i)
        if e.tag != CONSTANT_Utf8:
            raise ClassFormatError("cp[%d] expected Utf8, got tag %d" % (i, e.tag))
        return e.text

    def class_name(self, i: int) -> str:
        e = self.get(i)
        if e.tag != CONSTANT_Class:
            raise ClassFormatError("cp[%d] expected Class, got tag %d" % (i, e.tag))
        return self.utf8(e.name_index)

    def name_and_type(self, i: int) -> tuple[str, str]:
        e = self.get(i)
        if e.tag != CONSTANT_NameAndType:
            raise ClassFormatError("cp[%d] expected NameAndType, got tag %d" % (i, e.tag))
        return self.utf8(e.name_index), self.utf8(e.descriptor_index)

    def ref(self, i: int) -> tuple[str, str, str]:
        """Return (owner_class, name, descriptor) for a Field/Method/InterfaceMethod ref."""
        e = self.get(i)
        if e.tag not in (CONSTANT_Fieldref, CONSTANT_Methodref,
                         CONSTANT_InterfaceMethodref):
            raise ClassFormatError("cp[%d] expected a ref, got tag %d" % (i, e.tag))
        owner = self.class_name(e.class_index)
        name, desc = self.name_and_type(e.name_and_type_index)
        return owner, name, desc

    def string(self, i: int) -> str:
        e = self.get(i)
        if e.tag != CONSTANT_String:
            raise ClassFormatError("cp[%d] expected String, got tag %d" % (i, e.tag))
        return self.utf8(e.string_index)

    def ldc_value(self, i: int):
        """Decode the value an ldc/ldc_w/ldc2_w pushes. Returns (kind, value)."""
        e = self.get(i)
        if e.tag == CONSTANT_Integer:
            return ("int", e.value)
        if e.tag == CONSTANT_Float:
            return ("float", e.value)
        if e.tag == CONSTANT_Long:
            return ("long", e.value)
        if e.tag == CONSTANT_Double:
            return ("double", e.value)
        if e.tag == CONSTANT_String:
            return ("String", self.utf8(e.string_index))
        if e.tag == CONSTANT_Class:
            return ("Class", self.utf8(e.name_index))
        if e.tag == CONSTANT_MethodType:
            return ("MethodType", self.utf8(e.string_index))
        if e.tag == CONSTANT_MethodHandle:
            return ("MethodHandle", self.method_handle(i))
        if e.tag == CONSTANT_Dynamic:
            return ("Dynamic", self.dynamic(i))
        raise ClassFormatError("cp[%d] not a loadable constant (tag %d)" % (i, e.tag))

    def method_handle(self, i: int) -> "MethodHandleInfo":
        e = self.get(i)
        if e.tag != CONSTANT_MethodHandle:
            raise ClassFormatError("cp[%d] expected MethodHandle, got tag %d" % (i, e.tag))
        ref = self.get(e.reference_index)
        owner, name, desc = self.ref(e.reference_index)
        return MethodHandleInfo(e.reference_kind, owner, name, desc,
                                ref.tag == CONSTANT_InterfaceMethodref)

    def invoke_dynamic(self, i: int) -> tuple[int, str, str]:
        """(bootstrap_method_index, name, descriptor) of an InvokeDynamic."""
        e = self.get(i)
        if e.tag != CONSTANT_InvokeDynamic:
            raise ClassFormatError("cp[%d] expected InvokeDynamic, got tag %d" % (i, e.tag))
        name, desc = self.name_and_type(e.name_and_type_index)
        return e.class_index, name, desc

    def dynamic(self, i: int) -> tuple[int, str, str]:
        """(bootstrap_method_index, name, field descriptor) of a Dynamic (condy)."""
        e = self.get(i)
        if e.tag != CONSTANT_Dynamic:
            raise ClassFormatError("cp[%d] expected Dynamic, got tag %d" % (i, e.tag))
        name, desc = self.name_and_type(e.name_and_type_index)
        return e.class_index, name, desc


@dataclass(frozen=True)
class MethodHandleInfo:
    kind: int               # REF_*
    owner: str
    name: str
    desc: str
    is_interface: bool      # the reference is an InterfaceMethodref


def _parse_constant_pool(r: _Reader) -> ConstantPool:
    count = r.u2()
    entries: list[Optional[CpInfo]] = [None] * count
    i = 1
    while i < count:
        tag = r.u1()
        info = CpInfo(tag=tag)
        if tag == CONSTANT_Utf8:
            n = r.u2()
            raw = r.bytes(n)
            info.text = _decode_modified_utf8(raw)
        elif tag == CONSTANT_Integer:
            info.value = r.s4()
        elif tag == CONSTANT_Float:
            info.value = r.f4()
        elif tag == CONSTANT_Long:
            info.value = r.s8()
        elif tag == CONSTANT_Double:
            info.value = r.f8()
        elif tag in (CONSTANT_Class, CONSTANT_Module, CONSTANT_Package):
            info.name_index = r.u2()
        elif tag in (CONSTANT_String, CONSTANT_MethodType):
            info.string_index = r.u2()
        elif tag in (CONSTANT_Fieldref, CONSTANT_Methodref,
                     CONSTANT_InterfaceMethodref, CONSTANT_Dynamic,
                     CONSTANT_InvokeDynamic):
            info.class_index = r.u2()             # or bootstrap idx for (Invoke)Dynamic
            info.name_and_type_index = r.u2()
        elif tag == CONSTANT_NameAndType:
            info.name_index = r.u2()
            info.descriptor_index = r.u2()
        elif tag == CONSTANT_MethodHandle:
            info.reference_kind = r.u1()
            info.reference_index = r.u2()
        else:
            raise ClassFormatError("unknown constant pool tag %d at #%d" % (tag, i))
        entries[i] = info
        # Long and Double take two pool slots.
        if tag in (CONSTANT_Long, CONSTANT_Double):
            i += 2
        else:
            i += 1
    return ConstantPool(entries)


def _decode_modified_utf8(raw: bytes) -> str:
    """Decode JVM 'modified UTF-8' (JVMS 4.4.7): 0x00 is two bytes, plus a
    six-byte form for supplementary chars. CESU-8 covers the surrogate case;
    we handle the embedded-null special case explicitly."""
    try:
        # Python's 'utf-8' rejects the 0xC0 0x80 encoding of NUL and CESU-8
        # surrogate pairs, so go through the dedicated codec when present.
        if b"\xc0\x80" in raw:
            raise UnicodeDecodeError("utf-8", raw, 0, 1, "modified")
        return raw.decode("utf-8")
    except UnicodeDecodeError:
        out = []
        i, n = 0, len(raw)
        while i < n:
            b = raw[i]
            if b == 0xC0 and i + 1 < n and raw[i + 1] == 0x80:
                out.append("\x00")
                i += 2
            elif b < 0x80:
                out.append(chr(b))
                i += 1
            elif (b & 0xE0) == 0xC0:
                c = ((b & 0x1F) << 6) | (raw[i + 1] & 0x3F)
                out.append(chr(c))
                i += 2
            elif (b & 0xF0) == 0xE0:
                c = ((b & 0x0F) << 12) | ((raw[i + 1] & 0x3F) << 6) | (raw[i + 2] & 0x3F)
                out.append(chr(c))
                i += 3
            else:
                out.append(chr(b))
                i += 1
        return "".join(out)


# ---------------------------------------------------------------------------
# Attributes, fields, methods
# ---------------------------------------------------------------------------
@dataclass
class Attribute:
    name: str
    data: bytes


@dataclass
class ExceptionTableEntry:
    start_pc: int
    end_pc: int
    handler_pc: int
    catch_type: int          # cp index of a CONSTANT_Class, or 0 for "any" (finally)


# Verification types (JVMS 4.10.1.2), as tuples: ("top",) ("int",) ("float",)
# ("double",) ("long",) ("null",) ("uninit_this",) ("obj", "<internal name>")
# ("uninit", <offset of the new>).  long/double take one entry here (as in
# the StackMapTable encoding), not two.
_VT_SIMPLE = {0: ("top",), 1: ("int",), 2: ("float",), 3: ("double",),
              4: ("long",), 5: ("null",), 6: ("uninit_this",)}


@dataclass
class Frame:
    offset: int             # absolute bytecode offset
    locals: list
    stack: list


@dataclass
class CodeAttribute:
    max_stack: int
    max_locals: int
    code: bytes
    exception_table: list[ExceptionTableEntry]
    attributes: list[Attribute]
    stack_map: Optional[list] = None            # list[Frame]; None = no StackMapTable
    line_numbers: list = field(default_factory=list)   # (pc, line)


@dataclass
class BootstrapMethod:
    method_ref: int         # cp index of a MethodHandle
    args: list              # cp indices of loadable constants


@dataclass
class InnerClass:
    inner: Optional[str]
    outer: Optional[str]
    name: Optional[str]
    access_flags: int


@dataclass
class RecordComponent:
    name: str
    descriptor: str
    signature: Optional[str] = None


@dataclass
class Member:
    """A field or method."""
    access_flags: int
    name: str
    descriptor: str
    attributes: list[Attribute]
    code: Optional[CodeAttribute] = None      # methods only
    signature: Optional[str] = None
    exceptions: list = field(default_factory=list)   # methods: throws clause
    constant_value: Optional[int] = None      # fields: cp index of ConstantValue

    @property
    def is_static(self) -> bool:
        return bool(self.access_flags & ACC_STATIC)

    @property
    def is_native(self) -> bool:
        return bool(self.access_flags & ACC_NATIVE)

    @property
    def is_abstract(self) -> bool:
        return bool(self.access_flags & ACC_ABSTRACT)


@dataclass
class ClassFile:
    minor_version: int
    major_version: int
    constant_pool: ConstantPool
    access_flags: int
    this_class: str
    super_class: Optional[str]
    interfaces: list[str]
    fields: list[Member]
    methods: list[Member]
    attributes: list[Attribute]
    source_name: Optional[str] = None
    signature: Optional[str] = None
    bootstrap_methods: list = field(default_factory=list)     # BootstrapMethod
    nest_host: Optional[str] = None
    nest_members: list = field(default_factory=list)
    record: Optional[list] = None             # RecordComponent; None = not a record
    permitted_subclasses: list = field(default_factory=list)  # sealed
    inner_classes: list = field(default_factory=list)         # InnerClass
    enclosing_method: Optional[tuple] = None  # (class, name|None, desc|None)

    @property
    def is_interface(self) -> bool:
        return bool(self.access_flags & ACC_INTERFACE)

    @property
    def is_sealed(self) -> bool:
        return bool(self.permitted_subclasses)


def _parse_attributes(r: _Reader, cp: ConstantPool) -> list[Attribute]:
    count = r.u2()
    out = []
    for _ in range(count):
        name = cp.utf8(r.u2())
        length = r.u4()
        data = r.bytes(length)
        out.append(Attribute(name=name, data=data))
    return out


def _parse_code_attribute(data: bytes, cp: ConstantPool, initial_locals=()) -> CodeAttribute:
    r = _Reader(data)
    max_stack = r.u2()
    max_locals = r.u2()
    code_len = r.u4()
    code = r.bytes(code_len)
    n_exc = r.u2()
    exc = []
    for _ in range(n_exc):
        exc.append(ExceptionTableEntry(
            start_pc=r.u2(), end_pc=r.u2(),
            handler_pc=r.u2(), catch_type=r.u2()))
    attrs = _parse_attributes(r, cp)
    ca = CodeAttribute(max_stack, max_locals, code, exc, attrs)
    for a in attrs:
        if a.name == "StackMapTable":
            ca.stack_map = _parse_stack_map(a.data, cp, initial_locals)
        elif a.name == "LineNumberTable":
            ar = _Reader(a.data)
            ca.line_numbers.extend((ar.u2(), ar.u2()) for _ in range(ar.u2()))
    return ca


def _vtype(r: _Reader, cp: ConstantPool) -> tuple:
    t = r.u1()
    if t in _VT_SIMPLE:
        return _VT_SIMPLE[t]
    if t == 7:
        return ("obj", cp.class_name(r.u2()))
    if t == 8:
        return ("uninit", r.u2())
    raise ClassFormatError("bad verification type tag %d" % t)


def _parse_stack_map(data: bytes, cp: ConstantPool, initial_locals) -> list:
    """Expand a StackMapTable (JVMS 4.7.4) into full frames at absolute
    offsets. `initial_locals` is the implicit frame from the descriptor."""
    r = _Reader(data)
    frames = []
    locals_ = list(initial_locals)
    off = -1
    for _ in range(r.u2()):
        ft = r.u1()
        if ft <= 63:                                    # same_frame
            delta, stack = ft, []
        elif ft <= 127:                                 # same_locals_1_stack_item
            delta, stack = ft - 64, [_vtype(r, cp)]
        elif ft < 247:
            raise ClassFormatError("reserved stack-map frame type %d" % ft)
        elif ft == 247:                                 # ..._extended
            delta = r.u2(); stack = [_vtype(r, cp)]
        elif ft <= 250:                                 # chop_frame
            delta = r.u2(); stack = []
            k = 251 - ft
            if k > len(locals_):
                raise ClassFormatError("chop_frame below the method's locals")
            locals_ = locals_[:len(locals_) - k]
        elif ft == 251:                                 # same_frame_extended
            delta = r.u2(); stack = []
        elif ft <= 254:                                 # append_frame
            delta = r.u2(); stack = []
            locals_ = locals_ + [_vtype(r, cp) for _ in range(ft - 251)]
        else:                                           # full_frame
            delta = r.u2()
            locals_ = [_vtype(r, cp) for _ in range(r.u2())]
            stack = [_vtype(r, cp) for _ in range(r.u2())]
        off = off + delta + 1
        frames.append(Frame(off, list(locals_), stack))
    if r.pos != len(data):
        raise ClassFormatError("StackMapTable: %d trailing bytes" % (len(data) - r.pos))
    return frames


def _initial_locals(this_class: str, name: str, desc: str, access: int) -> list:
    """The implicit first frame (JVMS 4.10.1.6), long/double one entry each."""
    out = []
    if not access & ACC_STATIC:
        out.append(("uninit_this",) if name == "<init>" and this_class != "java/lang/Object"
                   else ("obj", this_class))
    params, _ret = parse_method_descriptor(desc)
    for p in params:
        c = p[0]
        if c == "[":
            out.append(("obj", p))
        elif c == "L":
            out.append(("obj", p[1:-1]))
        elif c in "ZBCSI":
            out.append(("int",))
        elif c == "F":
            out.append(("float",))
        elif c == "J":
            out.append(("long",))
        else:
            out.append(("double",))
    return out


def _u2(data: bytes, pos: int = 0) -> int:
    return struct.unpack_from(">H", data, pos)[0]


def _u2_list(data: bytes) -> list:
    n = _u2(data)
    return [_u2(data, 2 + 2 * k) for k in range(n)]


def _parse_members(r: _Reader, cp: ConstantPool, this_class: str, *,
                   is_method: bool) -> list:
    count = r.u2()
    out = []
    for _ in range(count):
        access = r.u2()
        name = cp.utf8(r.u2())
        desc = cp.utf8(r.u2())
        attrs = _parse_attributes(r, cp)
        m = Member(access_flags=access, name=name, descriptor=desc, attributes=attrs)
        for a in attrs:
            if a.name == "Signature":
                m.signature = cp.utf8(_u2(a.data))
            elif is_method and a.name == "Code":
                m.code = _parse_code_attribute(
                    a.data, cp, _initial_locals(this_class, name, desc, access))
            elif is_method and a.name == "Exceptions":
                m.exceptions = [cp.class_name(k) for k in _u2_list(a.data)]
            elif not is_method and a.name == "ConstantValue":
                m.constant_value = _u2(a.data)
        out.append(m)
    return out


def _opt_class(cp: ConstantPool, i: int) -> Optional[str]:
    return cp.class_name(i) if i else None


def _decode_class_attributes(cf) -> None:
    cp = cf.constant_pool
    for a in cf.attributes:
        n, d = a.name, a.data
        if n == "SourceFile":
            cf.source_name = cp.utf8(_u2(d))
        elif n == "Signature":
            cf.signature = cp.utf8(_u2(d))
        elif n == "BootstrapMethods":
            r = _Reader(d)
            for _ in range(r.u2()):
                ref = r.u2()
                cf.bootstrap_methods.append(
                    BootstrapMethod(ref, [r.u2() for _ in range(r.u2())]))
        elif n == "NestHost":
            cf.nest_host = cp.class_name(_u2(d))
        elif n == "NestMembers":
            cf.nest_members = [cp.class_name(k) for k in _u2_list(d)]
        elif n == "PermittedSubclasses":
            cf.permitted_subclasses = [cp.class_name(k) for k in _u2_list(d)]
        elif n == "InnerClasses":
            r = _Reader(d)
            for _ in range(r.u2()):
                inner, outer, nm, acc = r.u2(), r.u2(), r.u2(), r.u2()
                cf.inner_classes.append(InnerClass(
                    _opt_class(cp, inner), _opt_class(cp, outer),
                    cp.utf8(nm) if nm else None, acc))
        elif n == "EnclosingMethod":
            cls_i, nat = _u2(d), _u2(d, 2)
            mname, mdesc = cp.name_and_type(nat) if nat else (None, None)
            cf.enclosing_method = (cp.class_name(cls_i), mname, mdesc)
        elif n == "Record":
            r = _Reader(d)
            comps = []
            for _ in range(r.u2()):
                rc = RecordComponent(cp.utf8(r.u2()), cp.utf8(r.u2()))
                for ra in _parse_attributes(r, cp):
                    if ra.name == "Signature":
                        rc.signature = cp.utf8(_u2(ra.data))
                comps.append(rc)
            cf.record = comps


def parse(buf: bytes) -> ClassFile:
    """Parse a .class file from raw bytes into a ClassFile."""
    r = _Reader(buf)
    magic = r.u4()
    if magic != 0xCAFEBABE:
        raise ClassFormatError("bad magic 0x%08X (not a .class file)" % magic)
    minor = r.u2()
    major = r.u2()
    if not MIN_MAJOR <= major <= MAX_MAJOR:
        raise ClassFormatError("class file version %d.%d is outside %d..%d"
                               % (major, minor, MIN_MAJOR, MAX_MAJOR))
    cp = _parse_constant_pool(r)
    access = r.u2()
    this_class = cp.class_name(r.u2())
    super_idx = r.u2()
    super_class = cp.class_name(super_idx) if super_idx != 0 else None
    n_ifaces = r.u2()
    interfaces = [cp.class_name(r.u2()) for _ in range(n_ifaces)]
    fields = _parse_members(r, cp, this_class, is_method=False)
    methods = _parse_members(r, cp, this_class, is_method=True)
    attrs = _parse_attributes(r, cp)
    if r.pos != len(buf):
        raise ClassFormatError("%d trailing bytes after the class file" % (len(buf) - r.pos))

    cf = ClassFile(
        minor_version=minor, major_version=major, constant_pool=cp,
        access_flags=access, this_class=this_class, super_class=super_class,
        interfaces=interfaces, fields=fields, methods=methods,
        attributes=attrs)
    _decode_class_attributes(cf)
    return cf


def parse_file(path: str) -> ClassFile:
    with open(path, "rb") as f:
        return parse(f.read())


# ---------------------------------------------------------------------------
# Descriptor helpers (JVMS 4.3)
# ---------------------------------------------------------------------------
def parse_field_descriptor(desc: str) -> str:
    """Return a normalized type string for a field descriptor (no parsing of
    parameter lists). e.g. '[Ljava/lang/String;' -> '[Ljava/lang/String;'."""
    return desc


def parse_method_descriptor(desc: str) -> tuple[list[str], str]:
    """Split a method descriptor into (param_types, return_type), each a raw
    JVM type string like 'I', 'J', '[B', 'Ljava/lang/String;'."""
    if not desc.startswith("("):
        raise ClassFormatError("bad method descriptor: %r" % desc)
    i = 1
    params = []
    while desc[i] != ")":
        t, i = _read_one_type(desc, i)
        params.append(t)
    ret, _ = _read_one_type(desc, i + 1)
    return params, ret


def _read_one_type(desc: str, i: int) -> tuple[str, int]:
    start = i
    while desc[i] == "[":
        i += 1
    c = desc[i]
    if c == "L":
        end = desc.index(";", i)
        return desc[start:end + 1], end + 1
    if c in "BCDFIJSZV":
        return desc[start:i + 1], i + 1
    raise ClassFormatError("bad type char %r in %r at %d" % (c, desc, i))


# Sizes in JVM local/stack slots: long/double take two.
def type_slots(t: str) -> int:
    return 2 if t in ("J", "D") else 1
