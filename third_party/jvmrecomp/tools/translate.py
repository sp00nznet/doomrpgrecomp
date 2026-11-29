"""
translate.py -- JVM bytecode -> C for a single method.

Model: the operand stack becomes a flat set of typed C locals. At every program
point the stack height and the type of each slot are fixed (JVM verification
guarantees this), so we:

  1. decode the method's instructions,
  2. run a forward abstract interpretation that records the stack-type state
     (a list of one-char tags i/l/f/d/a) entering each instruction,
  3. emit C using stack variables named  st<index>_<tag>  and locals named
     loc<slot>_<tag>.

long/double are a single stack *entry* (category 2) tagged 'l'/'d'. Control flow
becomes labels + goto.

Exceptions: a throw sets the thread's pending slot (J_EXC) and returns. After
each instruction that can throw, the generated code tests J_EXC and jumps to
the handler chain covering that pc (_EH<k>: test each catch type in table
order) or to _EXC, which returns with the exception still pending. Locals
live in the C frame, so they survive into the handler.

invokedynamic is lowered at lift time (indy.py). External (runtime) symbols
referenced by the code are accumulated on the Codegen so the driver can emit
extern declarations and weak fallbacks.
"""

from __future__ import annotations

import classfile
import mangle
import opcodes
from layout import (Program, comp_ctype, type_tag, parse_method_descriptor)


def cat(tag: str) -> int:
    return 2 if tag in ("l", "d") else 1


_BIN_INT = {"iadd": "+", "isub": "-", "imul": "*",
            "iand": "&", "ior": "|", "ixor": "^"}
_BIN_LONG = {"ladd": "+", "lsub": "-", "lmul": "*",
             "land": "&", "lor": "|", "lxor": "^"}
_BIN_FLOAT = {"fadd": "+", "fsub": "-", "fmul": "*", "fdiv": "/"}
_BIN_DOUBLE = {"dadd": "+", "dsub": "-", "dmul": "*", "ddiv": "/"}

_CONST_I = {"iconst_m1": -1, "iconst_0": 0, "iconst_1": 1, "iconst_2": 2,
            "iconst_3": 3, "iconst_4": 4, "iconst_5": 5}
_LOAD_N = {  # name -> (base_op, fixed_index)
    "iload_0": ("iload", 0), "iload_1": ("iload", 1), "iload_2": ("iload", 2), "iload_3": ("iload", 3),
    "lload_0": ("lload", 0), "lload_1": ("lload", 1), "lload_2": ("lload", 2), "lload_3": ("lload", 3),
    "fload_0": ("fload", 0), "fload_1": ("fload", 1), "fload_2": ("fload", 2), "fload_3": ("fload", 3),
    "dload_0": ("dload", 0), "dload_1": ("dload", 1), "dload_2": ("dload", 2), "dload_3": ("dload", 3),
    "aload_0": ("aload", 0), "aload_1": ("aload", 1), "aload_2": ("aload", 2), "aload_3": ("aload", 3),
}
_STORE_N = {
    "istore_0": ("istore", 0), "istore_1": ("istore", 1), "istore_2": ("istore", 2), "istore_3": ("istore", 3),
    "lstore_0": ("lstore", 0), "lstore_1": ("lstore", 1), "lstore_2": ("lstore", 2), "lstore_3": ("lstore", 3),
    "fstore_0": ("fstore", 0), "fstore_1": ("fstore", 1), "fstore_2": ("fstore", 2), "fstore_3": ("fstore", 3),
    "dstore_0": ("dstore", 0), "dstore_1": ("dstore", 1), "dstore_2": ("dstore", 2), "dstore_3": ("dstore", 3),
    "astore_0": ("astore", 0), "astore_1": ("astore", 1), "astore_2": ("astore", 2), "astore_3": ("astore", 3),
}
_LOAD_TAG = {"iload": "i", "lload": "l", "fload": "f", "dload": "d", "aload": "a"}
_STORE_TAG = {"istore": "i", "lstore": "l", "fstore": "f", "dstore": "d", "astore": "a"}
_ARR_LOAD = {  # name -> (tag, helper, element C type)
    "iaload": ("i", "j_iarr", "jint"), "laload": ("l", "j_jarr", "jlong"),
    "faload": ("f", "j_farr", "jfloat"), "daload": ("d", "j_darr", "jdouble"),
    "aaload": ("a", "j_aref", "jref"), "baload": ("i", "j_barr", "jbyte"),
    "caload": ("i", "j_carr", "jchar"), "saload": ("i", "j_sarr", "jshort"),
}
_ARR_STORE = {
    "iastore": ("i", "j_iarr", "jint"), "lastore": ("l", "j_jarr", "jlong"),
    "fastore": ("f", "j_farr", "jfloat"), "dastore": ("d", "j_darr", "jdouble"),
    "aastore": ("a", "j_aref", "jref"), "bastore": ("i", "j_barr", "jbyte"),
    "castore": ("i", "j_carr", "jchar"), "sastore": ("i", "j_sarr", "jshort"),
}
_CMP = {"lcmp": "j_lcmp", "fcmpl": "j_fcmpl", "fcmpg": "j_fcmpg",
        "dcmpl": "j_dcmpl", "dcmpg": "j_dcmpg"}
_IF_UNARY = {"ifeq": "==", "ifne": "!=", "iflt": "<", "ifge": ">=",
             "ifgt": ">", "ifle": "<="}
_IF_ICMP = {"if_icmpeq": "==", "if_icmpne": "!=", "if_icmplt": "<",
            "if_icmpge": ">=", "if_icmpgt": ">", "if_icmple": "<="}
_IF_ACMP = {"if_acmpeq": "==", "if_acmpne": "!="}
_INVOKES = ("invokevirtual", "invokespecial", "invokeinterface", "invokestatic")

# zero value of each computational C type, for `return` on a pending exception
ZERO = {"void": "", "jint": "0", "jlong": "0", "jfloat": "0", "jdouble": "0", "jref": "0"}


class TranslationError(Exception):
    pass


class Codegen:
    """Accumulates external symbol references across all translated methods,
    and the synthetic classes (lambdas) each lifted class needs."""

    def __init__(self, prog: Program):
        self.prog = prog
        self.ext_methods: set[tuple[str, str, str, bool]] = set()  # owner,name,desc,is_static
        self.ext_classes: set[str] = set()
        self.ext_statics: dict[tuple[str, str, str], str] = {}     # ->c_storage
        self.lambdas: dict[str, list[str]] = {}    # owning class -> C text of its lambda classes
        self.lambda_count: dict[str, int] = {}

    def note_method(self, owner, name, desc, is_static):
        if not self.prog.is_own(owner):
            self.ext_methods.add((owner, name, desc, is_static))

    def note_class(self, internal):
        if not self.prog.is_own(internal):
            self.ext_classes.add(internal)

    def note_static(self, owner, name, desc, cstore):
        if not self.prog.is_own(owner):
            self.ext_statics[(owner, name, desc)] = cstore


def translate_method(cg: Codegen, cl, ml) -> str:
    return _MethodGen(cg, cl, ml).run()


class _MethodGen:
    def __init__(self, cg: Codegen, cl, ml):
        self.cg = cg
        self.prog = cg.prog
        self.cl = cl
        self.ml = ml
        self.code: classfile.CodeAttribute = ml.code
        self.cp = cl.cf.constant_pool
        self.instrs = []                 # list of (pc, opcode, name, operands, length)
        self.pc_index = {}
        self.targets: set[int] = set()
        self.in_state: dict[int, list[str]] = {}
        self.used_stack: set[tuple[int, str]] = set()
        self.used_locals: set[tuple[int, str]] = set()
        self.lines: list[str] = []
        self.chains: dict[tuple, str] = {}       # handler chain -> label
        self.exc_used = False
        self.cur_pc = 0
        self.ret_c = comp_ctype(ml.ret)

    # -- variable name helpers ---------------------------------------------
    def sv(self, idx: int, tag: str) -> str:
        self.used_stack.add((idx, tag))
        return "st%d_%s" % (idx, tag)

    def lv(self, slot: int, tag: str) -> str:
        self.used_locals.add((slot, tag))
        return "loc%d_%s" % (slot, tag)

    # -- exceptions ---------------------------------------------------------
    def handler(self, pc=None) -> str:
        """Label to jump to when an exception is pending at pc."""
        pc = self.cur_pc if pc is None else pc
        chain = tuple(i for i, e in enumerate(self.code.exception_table)
                      if e.start_pc <= pc < e.end_pc)
        if not chain:
            self.exc_used = True
            return "_EXC"
        if chain not in self.chains:
            self.chains[chain] = "_EH%d" % len(self.chains)
        return self.chains[chain]

    def check(self) -> str:
        return "if (J_UNLIKELY(J_EXC)) goto %s;" % self.handler()

    # -- decode -------------------------------------------------------------
    def decode(self):
        code = self.code.code
        pc = 0
        for op, operands, length in opcodes.iterate(code):
            name = opcodes.NAME.get(op, "??0x%02x" % op)
            if name == "wide":
                # iterate() yields ("wide", inner_op, index[, const]). Rewrite to
                # the inner instruction carrying a 16-bit local index.
                op = operands[1]
                name = opcodes.NAME[op]
                operands = tuple(operands[2:])
            self.instrs.append((pc, op, name, operands, length))
            self.pc_index[pc] = len(self.instrs) - 1
            pc += length

    def successors(self, pc, name, operands, length):
        nxt = pc + length
        if name in ("goto", "goto_w"):
            return [pc + operands[0]]
        if name in _IF_UNARY or name in _IF_ICMP or name in _IF_ACMP \
                or name in ("ifnull", "ifnonnull"):
            return [pc + operands[0], nxt]
        if name == "tableswitch":
            _, default, low, high, offs = operands
            return [pc + default] + [pc + o for o in offs]
        if name == "lookupswitch":
            _, default, pairs = operands
            return [pc + default] + [pc + o for (_m, o) in pairs]
        if name in ("ireturn", "lreturn", "freturn", "dreturn", "areturn",
                    "return", "athrow"):
            return []
        if name in ("jsr", "jsr_w", "ret"):
            raise TranslationError("jsr/ret (pre-Java-6 subroutines) not supported in %s.%s%s"
                                   % (self.ml.owner, self.ml.name, self.ml.desc))
        return [nxt]

    # -- abstract interpretation of stack types -----------------------------
    def analyze(self):
        work = [(0, [])]
        for e in self.code.exception_table:
            self.targets.add(e.handler_pc)
            work.append((e.handler_pc, ["a"]))
        # Labels only at jump targets and handler entries.
        for (pc, op, name, operands, length) in self.instrs:
            if name in ("goto", "goto_w"):
                self.targets.add(pc + operands[0])
            elif name in _IF_UNARY or name in _IF_ICMP or name in _IF_ACMP \
                    or name in ("ifnull", "ifnonnull"):
                self.targets.add(pc + operands[0])
            elif name == "tableswitch":
                _, default, low, high, offs = operands
                self.targets.add(pc + default)
                for o in offs:
                    self.targets.add(pc + o)
            elif name == "lookupswitch":
                _, default, pairs = operands
                self.targets.add(pc + default)
                for _m, o in pairs:
                    self.targets.add(pc + o)

        seen = {}
        while work:
            pc, state = work.pop()
            if pc in seen:
                if seen[pc] != state:
                    raise TranslationError(
                        "stack mismatch at pc=%d in %s.%s%s: %r vs %r" %
                        (pc, self.ml.owner, self.ml.name, self.ml.desc,
                         seen[pc], state))
                continue
            seen[pc] = state
            self.in_state[pc] = state
            idx = self.pc_index[pc]
            _pc, op, name, operands, length = self.instrs[idx]
            out = self.transfer(name, operands, state)
            for t in self.successors(pc, name, operands, length):
                work.append((t, out))

    def transfer(self, name, operands, state) -> list[str]:
        """Pure stack-type effect; returns the out-state tag list."""
        s = list(state)

        def pop(n=1):
            for _ in range(n):
                s.pop()

        def push(*tags):
            s.extend(tags)

        if name in _CONST_I or name == "bipush" or name == "sipush":
            push("i")
        elif name == "aconst_null":
            push("a")
        elif name in ("lconst_0", "lconst_1"):
            push("l")
        elif name in ("fconst_0", "fconst_1", "fconst_2"):
            push("f")
        elif name in ("dconst_0", "dconst_1"):
            push("d")
        elif name == "ldc" or name == "ldc_w":
            kind, _ = self.cp.ldc_value(operands[0])
            push("f" if kind == "float" else ("i" if kind == "int" else "a"))
        elif name == "ldc2_w":
            kind, _ = self.cp.ldc_value(operands[0])
            push("l" if kind == "long" else "d")
        elif name in _LOAD_N:
            base, _i = _LOAD_N[name]
            push(_LOAD_TAG[base])
        elif name in ("iload", "lload", "fload", "dload", "aload"):
            push(_LOAD_TAG[name])
        elif name in _STORE_N:
            pop()
        elif name in ("istore", "lstore", "fstore", "dstore", "astore"):
            pop()
        elif name in _ARR_LOAD:
            tag = _ARR_LOAD[name][0]; pop(2); push(tag)
        elif name in _ARR_STORE:
            pop(3)
        elif name == "pop":
            pop()
        elif name == "pop2":
            if cat(s[-1]) == 2: pop()
            else: pop(2)
        elif name == "dup":
            push(s[-1])
        elif name == "dup_x1":
            a = s[-1]; b = s[-2]; s[-2:] = [a, b, a]
        elif name == "dup_x2":
            a = s[-1]
            if cat(s[-2]) == 2: s[-2:] = [a, s[-2], a]
            else: s[-3:] = [a, s[-3], s[-2], a]
        elif name == "dup2":
            if cat(s[-1]) == 2: push(s[-1])
            else: s.extend([s[-2], s[-1]])
        elif name == "dup2_x1":
            if cat(s[-1]) == 2: s[-2:] = [s[-1], s[-2], s[-1]]
            else: s[-3:] = [s[-2], s[-1], s[-3], s[-2], s[-1]]
        elif name == "dup2_x2":
            if cat(s[-1]) == 2 and cat(s[-2]) == 2:
                s[-2:] = [s[-1], s[-2], s[-1]]
            elif cat(s[-1]) == 2:
                s[-3:] = [s[-1], s[-3], s[-2], s[-1]]
            elif cat(s[-3]) == 2:
                s[-3:] = [s[-2], s[-1], s[-3], s[-2], s[-1]]
            else:
                s[-4:] = [s[-2], s[-1], s[-4], s[-3], s[-2], s[-1]]
        elif name == "swap":
            s[-2], s[-1] = s[-1], s[-2]
        elif name in _BIN_INT or name in _BIN_LONG or name in _BIN_FLOAT or name in _BIN_DOUBLE:
            pop()  # binary: pop 2, push 1
        elif name in ("idiv", "irem", "ldiv", "lrem", "frem", "drem"):
            pop()
        elif name in ("ishl", "ishr", "iushr"):
            pop()
        elif name in ("lshl", "lshr", "lushr"):
            pop()  # long, int(shift) -> long ; pop the int
        elif name in ("ineg", "lneg", "fneg", "dneg"):
            pass
        elif name == "iinc":
            pass
        elif name in ("i2l",): pop(); push("l")
        elif name in ("i2f",): pop(); push("f")
        elif name in ("i2d",): pop(); push("d")
        elif name in ("l2i",): pop(); push("i")
        elif name in ("l2f",): pop(); push("f")
        elif name in ("l2d",): pop(); push("d")
        elif name in ("f2i",): pop(); push("i")
        elif name in ("f2l",): pop(); push("l")
        elif name in ("f2d",): pop(); push("d")
        elif name in ("d2i",): pop(); push("i")
        elif name in ("d2l",): pop(); push("l")
        elif name in ("d2f",): pop(); push("f")
        elif name in ("i2b", "i2c", "i2s"):
            pass
        elif name in _CMP:
            pop(2); push("i")
        elif name in _IF_UNARY or name in ("ifnull", "ifnonnull"):
            pop()
        elif name in _IF_ICMP or name in _IF_ACMP:
            pop(2)
        elif name == "goto" or name == "goto_w":
            pass
        elif name == "tableswitch" or name == "lookupswitch":
            pop()
        elif name in ("ireturn", "freturn", "areturn", "lreturn", "dreturn"):
            pop()
        elif name == "return" or name == "nop":
            pass
        elif name == "getstatic":
            _o, _n, d = self.cp.ref(operands[0]); push(type_tag(d))
        elif name == "putstatic":
            pop()
        elif name == "getfield":
            _o, _n, d = self.cp.ref(operands[0]); pop(); push(type_tag(d))
        elif name == "putfield":
            pop(2)
        elif name in _INVOKES:
            owner, mname, desc = self.cp.ref(operands[0])
            params, ret = parse_method_descriptor(desc)
            pop(len(params) + (0 if name == "invokestatic" else 1))
            if ret != "V":
                push(type_tag(ret))
        elif name == "invokedynamic":
            _b, _n, desc = self.cp.invoke_dynamic(operands[0])
            params, ret = parse_method_descriptor(desc)
            pop(len(params))
            if ret != "V":
                push(type_tag(ret))
        elif name == "new":
            push("a")
        elif name == "newarray" or name == "anewarray":
            pop(); push("a")
        elif name == "multianewarray":
            _idx, dims = operands; pop(dims); push("a")
        elif name == "arraylength":
            pop(); push("i")
        elif name == "athrow":
            pop()
        elif name == "checkcast":
            pass
        elif name == "instanceof":
            pop(); push("i")
        elif name in ("monitorenter", "monitorexit"):
            pop()
        else:
            raise TranslationError("transfer: unhandled opcode %s" % name)
        return s

    # -- code emission ------------------------------------------------------
    def emit(self, line=""):
        self.lines.append(line)

    def run(self) -> str:
        if self.code is None:
            return ""
        self.decode()
        self.analyze()

        body: list[str] = []
        for (pc, op, name, operands, length) in self.instrs:
            if pc not in self.in_state:
                continue  # unreachable code (dead); skip
            self.lines = []
            self.cur_pc = pc
            if pc in self.targets:
                self.emit("L%d:;" % pc)
            self.gen(pc, name, operands, length)
            body.extend(self.lines)
        self.lines = []
        return self._render(body)

    def _render(self, body) -> str:
        ml = self.ml
        out = [ml.c_signature() + " {"]
        for (slot, tag) in sorted(self.used_locals):
            out.append("    %s loc%d_%s = 0;" % (_ctype_for_tag(tag), slot, tag))
        for (idx, tag) in sorted(self.used_stack):
            out.append("    %s st%d_%s = 0;" % (_ctype_for_tag(tag), idx, tag))
        # bind parameters into local slots
        slot = 0
        if not ml.is_static:
            out.append("    loc0_a = this_;" if (0, "a") in self.used_locals else "    (void)this_;")
            slot = 1
        for i, p in enumerate(ml.params):
            tag = type_tag(p)
            if (slot, tag) in self.used_locals:
                out.append("    loc%d_%s = a%d;" % (slot, tag, i))
            slot += cat(tag)
        out.extend(body)
        # handler chains: each tests its catch types in exception-table order
        for chain, label in sorted(self.chains.items(), key=lambda kv: kv[1]):
            out.append("%s: {" % label)
            out.append("    jref _ex = J_EXC;")
            for i in chain:
                e = self.code.exception_table[i]
                if e.catch_type == 0:
                    cond = "1"
                else:
                    cn = self.cp.class_name(e.catch_type)
                    self.cg.note_class(cn)
                    cond = "j_instanceof(_ex, &%s)" % mangle.class_descriptor(cn)
                out.append("    if (%s) { J_EXC = 0; st0_a = _ex; goto L%d; }"
                           % (cond, e.handler_pc))
                self.used_stack.add((0, "a"))
            out.append("    goto _EXC;")
            out.append("}")
            self.exc_used = True
        if self.exc_used:
            z = ZERO[self.ret_c]
            out.append("_EXC: return%s;" % ((" " + z) if z else ""))
        out.append("}")
        # st0_a may have been added by the chains after the declarations
        if self.chains and not any(l.startswith("    jref st0_a ") for l in out):
            out.insert(1, "    jref st0_a = 0;")
        return "\n".join(out)

    def _clinit_guard(self, owner):
        """`j_clinit_<owner>();` before an active use of a lifted class that
        has a <clinit> (lazy init, JVM semantics); None otherwise."""
        if self.prog.is_own(owner) and self.prog.classes[owner].has_clinit:
            return "j_clinit_%s();" % mangle.cls(owner)
        return None

    # -- the big per-opcode generator --------------------------------------
    def gen(self, pc, name, operands, length):
        st = self.in_state[pc]
        h = len(st)
        S = self.sv
        emit = self.emit

        # constants
        if name in _CONST_I:
            emit("%s = %d;" % (S(h, "i"), _CONST_I[name])); return
        if name == "bipush" or name == "sipush":
            emit("%s = %d;" % (S(h, "i"), operands[0])); return
        if name == "aconst_null":
            emit("%s = (jref)0;" % S(h, "a")); return
        if name in ("lconst_0", "lconst_1"):
            emit("%s = %dLL;" % (S(h, "l"), 0 if name.endswith("0") else 1)); return
        if name in ("fconst_0", "fconst_1", "fconst_2"):
            emit("%s = %s.0f;" % (S(h, "f"), name[-1])); return
        if name in ("dconst_0", "dconst_1"):
            emit("%s = %s.0;" % (S(h, "d"), name[-1])); return
        if name in ("ldc", "ldc_w", "ldc2_w"):
            self._gen_ldc(operands[0], h); return

        # loads / stores
        if name in _LOAD_N:
            base, fi = _LOAD_N[name]; tag = _LOAD_TAG[base]
            emit("%s = %s;" % (S(h, tag), self.lv(fi, tag))); return
        if name in ("iload", "lload", "fload", "dload", "aload"):
            tag = _LOAD_TAG[name]
            emit("%s = %s;" % (S(h, tag), self.lv(operands[0], tag))); return
        if name in _STORE_N:
            base, fi = _STORE_N[name]; tag = _STORE_TAG[base]
            emit("%s = %s;" % (self.lv(fi, tag), S(h - 1, tag))); return
        if name in ("istore", "lstore", "fstore", "dstore", "astore"):
            tag = _STORE_TAG[name]
            emit("%s = %s;" % (self.lv(operands[0], tag), S(h - 1, tag))); return

        # arithmetic
        if name in ("iadd", "isub", "imul"):
            # wrap-around in unsigned arithmetic: signed overflow is UB in C
            op = _BIN_INT[name]
            emit("%s = (jint)((uint32_t)%s %s (uint32_t)%s);" % (S(h - 2, "i"), S(h - 2, "i"), op, S(h - 1, "i"))); return
        if name in _BIN_INT:
            emit("%s = %s %s %s;" % (S(h - 2, "i"), S(h - 2, "i"), _BIN_INT[name], S(h - 1, "i"))); return
        if name in ("ladd", "lsub", "lmul"):
            op = _BIN_LONG[name]
            emit("%s = (jlong)((uint64_t)%s %s (uint64_t)%s);" % (S(h - 2, "l"), S(h - 2, "l"), op, S(h - 1, "l"))); return
        if name in _BIN_LONG:
            emit("%s = %s %s %s;" % (S(h - 2, "l"), S(h - 2, "l"), _BIN_LONG[name], S(h - 1, "l"))); return
        if name in _BIN_FLOAT:
            emit("%s = %s %s %s;" % (S(h - 2, "f"), S(h - 2, "f"), _BIN_FLOAT[name], S(h - 1, "f"))); return
        if name in _BIN_DOUBLE:
            emit("%s = %s %s %s;" % (S(h - 2, "d"), S(h - 2, "d"), _BIN_DOUBLE[name], S(h - 1, "d"))); return
        if name in ("idiv", "irem", "ldiv", "lrem"):
            t = "i" if name[0] == "i" else "l"
            emit("%s = j_%s(%s, %s); %s" % (S(h - 2, t), name, S(h - 2, t), S(h - 1, t), self.check())); return
        if name == "frem":
            emit("%s = (jfloat)j_drem(%s, %s);" % (S(h - 2, "f"), S(h - 2, "f"), S(h - 1, "f"))); return
        if name == "drem":
            emit("%s = j_drem(%s, %s);" % (S(h - 2, "d"), S(h - 2, "d"), S(h - 1, "d"))); return
        if name == "ishl":
            emit("%s = (jint)((uint32_t)%s << (%s & 31));" % (S(h - 2, "i"), S(h - 2, "i"), S(h - 1, "i"))); return
        if name == "ishr":
            emit("%s = %s >> (%s & 31);" % (S(h - 2, "i"), S(h - 2, "i"), S(h - 1, "i"))); return
        if name == "iushr":
            emit("%s = (jint)((uint32_t)%s >> (%s & 31));" % (S(h - 2, "i"), S(h - 2, "i"), S(h - 1, "i"))); return
        if name == "lshl":
            emit("%s = (jlong)((uint64_t)%s << (%s & 63));" % (S(h - 2, "l"), S(h - 2, "l"), S(h - 1, "i"))); return
        if name == "lshr":
            emit("%s = %s >> (%s & 63);" % (S(h - 2, "l"), S(h - 2, "l"), S(h - 1, "i"))); return
        if name == "lushr":
            emit("%s = (jlong)((uint64_t)%s >> (%s & 63));" % (S(h - 2, "l"), S(h - 2, "l"), S(h - 1, "i"))); return
        if name == "ineg":
            emit("%s = (jint)(0u - (uint32_t)%s);" % (S(h - 1, "i"), S(h - 1, "i"))); return
        if name == "lneg":
            emit("%s = (jlong)(0ull - (uint64_t)%s);" % (S(h - 1, "l"), S(h - 1, "l"))); return
        if name == "fneg":
            emit("%s = -%s;" % (S(h - 1, "f"), S(h - 1, "f"))); return
        if name == "dneg":
            emit("%s = -%s;" % (S(h - 1, "d"), S(h - 1, "d"))); return
        if name == "iinc":
            idx, c = operands
            v = self.lv(idx, "i")
            emit("%s = (jint)((uint32_t)%s + (uint32_t)%d);" % (v, v, c)); return

        # conversions
        conv = {"i2l": ("l", "(jlong)"), "i2f": ("f", "(jfloat)"), "i2d": ("d", "(jdouble)"),
                "l2i": ("i", "(jint)"), "l2f": ("f", "(jfloat)"), "l2d": ("d", "(jdouble)"),
                "f2d": ("d", "(jdouble)"), "d2f": ("f", "(jfloat)")}
        if name in conv:
            dtag, cast = conv[name]
            emit("%s = %s%s;" % (S(h - 1, dtag), cast, S(h - 1, name[0]))); return
        if name in ("f2i", "d2i", "f2l", "d2l"):
            dtag = "i" if name[-1] == "i" else "l"
            emit("%s = j_%s(%s);" % (S(h - 1, dtag), name, S(h - 1, name[0]))); return
        if name == "i2b":
            emit("%s = (jint)(jbyte)%s;" % (S(h - 1, "i"), S(h - 1, "i"))); return
        if name == "i2c":
            emit("%s = (jint)(jchar)%s;" % (S(h - 1, "i"), S(h - 1, "i"))); return
        if name == "i2s":
            emit("%s = (jint)(jshort)%s;" % (S(h - 1, "i"), S(h - 1, "i"))); return

        # comparisons producing int
        if name in _CMP:
            t = "l" if name == "lcmp" else ("f" if name.startswith("f") else "d")
            emit("%s = %s(%s, %s);" % (S(h - 2, "i"), _CMP[name], S(h - 2, t), S(h - 1, t))); return

        # branches
        if name in _IF_UNARY:
            emit("if (%s %s 0) goto L%d;" % (S(h - 1, "i"), _IF_UNARY[name], pc + operands[0])); return
        if name == "ifnull":
            emit("if (%s == (jref)0) goto L%d;" % (S(h - 1, "a"), pc + operands[0])); return
        if name == "ifnonnull":
            emit("if (%s != (jref)0) goto L%d;" % (S(h - 1, "a"), pc + operands[0])); return
        if name in _IF_ICMP:
            emit("if (%s %s %s) goto L%d;" % (S(h - 2, "i"), _IF_ICMP[name], S(h - 1, "i"), pc + operands[0])); return
        if name in _IF_ACMP:
            emit("if (%s %s %s) goto L%d;" % (S(h - 2, "a"), _IF_ACMP[name], S(h - 1, "a"), pc + operands[0])); return
        if name in ("goto", "goto_w"):
            emit("goto L%d;" % (pc + operands[0])); return

        if name == "tableswitch":
            _, default, low, high, offs = operands
            emit("switch (%s) {" % S(h - 1, "i"))
            for k, off in enumerate(offs):
                emit("    case %d: goto L%d;" % (low + k, pc + off))
            emit("    default: goto L%d;" % (pc + default))
            emit("}"); return
        if name == "lookupswitch":
            _, default, pairs = operands
            emit("switch (%s) {" % S(h - 1, "i"))
            for m, off in pairs:
                emit("    case %d: goto L%d;" % (m, pc + off))
            emit("    default: goto L%d;" % (pc + default))
            emit("}"); return

        # returns
        if name == "return":
            emit("return;"); return
        if name in ("ireturn", "lreturn", "freturn", "dreturn", "areturn"):
            emit("return %s;" % S(h - 1, name[0])); return

        # fields
        if name == "getstatic":
            owner, fname, desc = self.cp.ref(operands[0])
            g, _own = self.prog.static_field_member(owner, fname, desc)
            owner = self.prog.static_owner(owner, fname, desc)
            self.cg.note_static(owner, fname, desc, _storage_ctype(desc))
            guard = self._clinit_guard(owner)
            if guard: emit(guard)
            emit("%s = %s;" % (S(h, type_tag(desc)), g)); return
        if name == "putstatic":
            owner, fname, desc = self.cp.ref(operands[0])
            g, _own = self.prog.static_field_member(owner, fname, desc)
            owner = self.prog.static_owner(owner, fname, desc)
            self.cg.note_static(owner, fname, desc, _storage_ctype(desc))
            guard = self._clinit_guard(owner)
            if guard: emit(guard)
            emit("%s = %s;" % (g, S(h - 1, type_tag(desc)))); return
        # ponytail: no implicit NullPointerException on field access (a null
        # receiver faults); add a check here when a program catches one.
        if name == "getfield":
            owner, fname, desc = self.cp.ref(operands[0])
            fl = self.prog.resolve_instance_field(owner, fname, desc)
            emit("%s = %s(%s, %s);" % (S(h - 1, type_tag(desc)), fl.access_macro,
                                       S(h - 1, "a"), fl.off_expr)); return
        if name == "putfield":
            owner, fname, desc = self.cp.ref(operands[0])
            fl = self.prog.resolve_instance_field(owner, fname, desc)
            emit("%s(%s, %s) = %s;" % (fl.access_macro, S(h - 2, "a"), fl.off_expr,
                                       S(h - 1, type_tag(desc)))); return

        # method invocation
        if name in _INVOKES:
            self._gen_invoke(name, operands, h); return
        if name == "invokedynamic":
            import indy
            indy.lower(self, operands[0], h); return

        # object / array creation
        if name == "new":
            cn = self.cp.class_name(operands[0]); self.cg.note_class(cn)
            guard = self._clinit_guard(cn)
            if guard: emit(guard)
            emit("%s = j_new(&%s);" % (S(h, "a"), mangle.class_descriptor(cn))); return
        if name == "newarray":
            emit("%s = j_newarray(%d, %s); %s" % (S(h - 1, "a"), operands[0], S(h - 1, "i"), self.check())); return
        if name == "anewarray":
            cn = self.cp.class_name(operands[0]); self.cg.note_class(cn)
            emit("%s = j_anewarray(&%s, %s); %s" % (S(h - 1, "a"),
                 mangle.class_descriptor(cn), S(h - 1, "i"), self.check())); return
        if name == "multianewarray":
            idx, dims = operands
            cn = self.cp.class_name(idx); self.cg.note_class(cn)
            args = ", ".join(S(h - dims + k, "i") for k in range(dims))
            emit("{ jint _d[%d] = { %s };" % (dims, args))
            emit("  %s = j_multianewarray(&%s, %d, _d); }" %
                 (S(h - dims, "a"), mangle.class_descriptor(cn), dims))
            emit(self.check()); return
        if name == "arraylength":
            emit("%s = j_arraylength(%s); %s" % (S(h - 1, "i"), S(h - 1, "a"), self.check())); return

        # array element access: the accessor returns NULL when it threw
        if name in _ARR_LOAD:
            tag, helper, et = _ARR_LOAD[name]
            emit("{ %s *_p = %s(%s, %s); if (!_p) goto %s; %s = *_p; }"
                 % (et, helper, S(h - 2, "a"), S(h - 1, "i"), self.handler(), S(h - 2, tag))); return
        if name in _ARR_STORE:
            tag, helper, et = _ARR_STORE[name]
            emit("{ %s *_p = %s(%s, %s); if (!_p) goto %s; *_p = (%s)%s; }"
                 % (et, helper, S(h - 3, "a"), S(h - 2, "i"), self.handler(), et, S(h - 1, tag))); return

        # type checks
        if name == "checkcast":
            cn = self.cp.class_name(operands[0]); self.cg.note_class(cn)
            emit("j_checkcast(%s, &%s); %s" % (S(h - 1, "a"),
                 mangle.class_descriptor(cn), self.check())); return
        if name == "instanceof":
            cn = self.cp.class_name(operands[0]); self.cg.note_class(cn)
            emit("%s = j_instanceof(%s, &%s);" % (S(h - 1, "i"), S(h - 1, "a"),
                 mangle.class_descriptor(cn))); return

        # exceptions / monitors
        if name == "athrow":
            emit("j_throw(%s); goto %s;" % (S(h - 1, "a"), self.handler())); return
        if name in ("monitorenter", "monitorexit"):
            emit("(void)%s; /* %s: single-threaded, no-op */" % (S(h - 1, "a"), name)); return

        # stack manipulation
        if name in ("pop", "pop2", "dup", "dup_x1", "dup_x2", "dup2",
                    "dup2_x1", "dup2_x2", "swap"):
            self._gen_stackop(name, st, h); return

        if name == "nop":
            emit("/* nop */"); return

        raise TranslationError("gen: unhandled opcode %s at pc=%d in %s.%s%s"
                               % (name, pc, self.ml.owner, self.ml.name, self.ml.desc))

    def _gen_ldc(self, cpidx, h):
        kind, val = self.cp.ldc_value(cpidx)
        S = self.sv
        if kind == "int":
            self.emit("%s = %s;" % (S(h, "i"), _cint(val)))
        elif kind == "float":
            self.emit("%s = %s;" % (S(h, "f"), c_float(val)))
        elif kind == "long":
            self.emit("%s = %s;" % (S(h, "l"), _clong(val)))
        elif kind == "double":
            self.emit("%s = %s;" % (S(h, "d"), c_double(val)))
        elif kind == "String":
            self.emit('%s = j_strlit(%s);' % (S(h, "a"), _cstr(val)))
        elif kind == "Class":
            self.cg.note_class(val)
            self.emit("%s = j_class_object(&%s);" % (S(h, "a"), mangle.class_descriptor(val)))
        else:
            raise TranslationError("ldc of a %s constant is not supported" % kind)

    # -- calls ----------------------------------------------------------------
    def call_expr(self, kind, owner, mname, desc, recv, args, is_interface=False):
        """(prefix_statements, call_expression) for one call. kind is the
        invoke instruction name. The prefix may jump to the handler (NPE)."""
        params, ret = parse_method_descriptor(desc)
        is_static = kind == "invokestatic"
        self.cg.note_method(owner, mname, desc, is_static)
        if not self.prog.is_own(owner):
            self.cg.note_class(owner)
        pre = []
        if is_static:
            guard = self._clinit_guard(owner)
            if guard:
                pre.append(guard)
            return pre, "%s(%s)" % (mangle.method(owner, mname, desc), ", ".join(args))
        cast = _fnptr_cast(ret, params)
        allargs = ", ".join([recv] + args)
        if kind == "invokespecial":
            if mname == "<init>":
                return pre, "%s(%s)" % (mangle.method(owner, mname, desc), allargs)
            ml = self.prog.resolve_method(owner, mname, desc)
            if ml is not None and ml.code is not None:
                return pre, "%s(%s)" % (ml.cfn, allargs)
            # super.m() reaching a runtime class: call it there by name; if
            # the runtime defines it on a superclass instead, the weak
            # fallback looks it up from that class (_weak.c)
            e = owner
            while self.prog.is_own(e) and not self.prog.classes[e].is_interface:
                e = self.prog.classes[e].super_internal
            self.cg.note_method(e, mname, desc, False)
            self.cg.note_class(e)
            return pre, "%s(%s)" % (mangle.method(e, mname, desc), allargs)
        if kind == "invokevirtual" or kind == "invokeinterface":
            ml = self.prog.resolve_method(owner, mname, desc)
            if ml is not None and ml.code is not None and (
                    ml.access & (classfile.ACC_PRIVATE | classfile.ACC_FINAL)
                    or self.prog.classes[ml.owner].cf.access_flags & classfile.ACC_FINAL):
                # private, final method or final class: no override possible
                pre.append("if (!%s) { j_throw_npe(); goto %s; }" % (recv, self.handler()))
                return pre, "%s(%s)" % (ml.cfn, allargs)
            if self.prog.is_own(owner) and self.prog.classes[owner].is_interface:
                slots = self.prog.imethods(owner)
                if (mname, desc) in slots:
                    pre.append("void **_it = j_itable(%s, &%s); if (!_it) goto %s;"
                               % (recv, mangle.class_descriptor(owner), self.handler()))
                    return pre, "((%s)_it[%d])(%s)" % (cast, slots.index((mname, desc)), allargs)
            pre.append("void *_f = j_vfind_o(%s, %s, %s); if (!_f) goto %s;"
                       % (recv, _cstr(mname), _cstr(desc), self.handler()))
            return pre, "((%s)_f)(%s)" % (cast, allargs)
        raise TranslationError("call kind %s" % kind)

    def _gen_invoke(self, name, operands, h):
        owner, mname, desc = self.cp.ref(operands[0])
        params, ret = parse_method_descriptor(desc)
        is_static = (name == "invokestatic")
        npop = len(params) + (0 if is_static else 1)
        base = h - npop
        pbase = base + (0 if is_static else 1)
        args = [self.sv(pbase + i, type_tag(p)) for i, p in enumerate(params)]
        recv = None if is_static else self.sv(base, "a")
        pre, call = self.call_expr(name, owner, mname, desc, recv, args)
        lhs = "" if ret == "V" else "%s = " % self.sv(base, type_tag(ret))
        if pre:
            self.emit("{ %s %s%s; }" % (" ".join(pre), lhs, call))
        else:
            self.emit("%s%s;" % (lhs, call))
        self.emit(self.check())

    def _gen_stackop(self, name, st, h):
        """dup/pop/swap family via a temp snapshot (always correct, incl. equal tags)."""
        def ref(idx):  # symbolic value at stack index idx, with its tag
            return (idx, st[idx])
        if name in ("pop", "pop2"):
            return  # value just discarded; out-state already shorter
        if name == "swap":
            a = ref(h - 1); b = ref(h - 2)
            self._emit_perm([a, b], h - 2); return
        if name == "dup":
            a = ref(h - 1)
            self._emit_perm([a, a], h - 1); return
        if name == "dup_x1":
            a = ref(h - 1); b = ref(h - 2)
            self._emit_perm([a, b, a], h - 2); return
        if name == "dup_x2":
            a = ref(h - 1)
            if cat(st[h - 2]) == 2:
                b = ref(h - 2); self._emit_perm([a, b, a], h - 2)
            else:
                b = ref(h - 2); c = ref(h - 3)
                self._emit_perm([a, c, b, a], h - 3)
            return
        if name == "dup2":
            if cat(st[h - 1]) == 2:
                a = ref(h - 1); self._emit_perm([a, a], h - 1)
            else:
                a = ref(h - 2); b = ref(h - 1)
                self._emit_perm([a, b, a, b], h - 2)
            return
        if name == "dup2_x1":
            if cat(st[h - 1]) == 2:
                a = ref(h - 1); b = ref(h - 2)
                self._emit_perm([a, b, a], h - 2)
            else:
                a = ref(h - 2); b = ref(h - 1); c = ref(h - 3)
                self._emit_perm([a, b, c, a, b], h - 3)
            return
        if name == "dup2_x2":
            c1 = cat(st[h - 1]); c2 = cat(st[h - 2])
            if c1 == 2 and c2 == 2:
                a = ref(h - 1); b = ref(h - 2)
                self._emit_perm([a, b, a], h - 2)
            elif c1 == 2:
                a = ref(h - 1); b = ref(h - 2); c = ref(h - 3)
                self._emit_perm([a, c, b, a], h - 3)
            elif cat(st[h - 3]) == 2:
                a = ref(h - 2); b = ref(h - 1); c = ref(h - 3)
                self._emit_perm([a, b, c, a, b], h - 3)
            else:
                a = ref(h - 2); b = ref(h - 1); c = ref(h - 4); d = ref(h - 3)
                self._emit_perm([a, b, c, d, a, b], h - 4)
            return

    def _emit_perm(self, out_refs, base):
        """Snapshot involved source values into temps, then write outputs in
        order. out_refs is a list of (orig_index, tag); outputs are written
        starting at stack index `base`."""
        srcs = []
        seen = set()
        for (idx, tag) in out_refs:
            if (idx, tag) not in seen:
                seen.add((idx, tag)); srcs.append((idx, tag))
        self.emit("{")
        tmap = {}
        for k, (idx, tag) in enumerate(srcs):
            tmap[(idx, tag)] = "_t%d" % k
            self.emit("    %s _t%d = %s;" % (_ctype_for_tag(tag), k, self.sv(idx, tag)))
        for j, (idx, tag) in enumerate(out_refs):
            self.emit("    %s = %s;" % (self.sv(base + j, tag), tmap[(idx, tag)]))
        self.emit("}")


# ---- small helpers ---------------------------------------------------------
def _ctype_for_tag(tag: str) -> str:
    return {"i": "jint", "l": "jlong", "f": "jfloat", "d": "jdouble", "a": "jref"}[tag]


def _fnptr_cast(ret, params) -> str:
    ps = ["jref"] + [comp_ctype(p) for p in params]
    return "%s (*)(%s)" % (comp_ctype(ret), ", ".join(ps))


def _storage_ctype(desc: str) -> str:
    from layout import storage
    return storage(desc)[0]


def _cint(v: int) -> str:
    # INT_MIN as a literal is "-2147483647 - 1" (2147483648 doesn't fit an int)
    return "(-2147483647 - 1)" if v == -2147483648 else "%d" % v


def _clong(v: int) -> str:
    return "(-9223372036854775807LL - 1)" if v == -9223372036854775808 else "%dLL" % v


def c_double(v: float) -> str:
    import math
    if math.isnan(v):
        return "(0.0/0.0)"
    if math.isinf(v):
        return "(1.0/0.0)" if v > 0 else "(-1.0/0.0)"
    return repr(float(v)) if ("e" in repr(v) or "." in repr(v)) else repr(v) + ".0"


def c_float(v: float) -> str:
    import math, struct
    if math.isnan(v):
        return "((jfloat)(0.0/0.0))"
    if math.isinf(v):
        return "((jfloat)(1.0/0.0))" if v > 0 else "((jfloat)(-1.0/0.0))"
    # the float's exact value, so the C compiler rounds it back to the same float
    return "((jfloat)%s)" % repr(struct.unpack(">f", struct.pack(">f", v))[0])


def _cstr(s: str) -> str:
    """Render a Python str as a C UTF-8 string literal."""
    out = ['"']
    for ch in s:
        o = ord(ch)
        if ch == '"':
            out.append('\\"')
        elif ch == "\\":
            out.append("\\\\")
        elif ch == "\n":
            out.append("\\n")
        elif ch == "\r":
            out.append("\\r")
        elif ch == "\t":
            out.append("\\t")
        elif ch == "?":
            out.append("\\?")          # no trigraphs
        elif 0x20 <= o < 0x7F:
            out.append(ch)
        else:
            # Octal, not \xNN: C hex escapes are greedy, so "\x99" + 'a' would be
            # read as one (out-of-range) escape \x99a. Octal is capped at 3 digits.
            # Modified UTF-8: U+0000 as C0 80, surrogates (lone or paired) as
            # their 3-byte forms, which strings.c decodes back to the jchars.
            if o == 0:
                bs = b"\xc0\x80"
            else:
                bs = ch.encode("utf-8", "surrogatepass")
            for b in bs:
                out.append("\\%03o" % b)
    out.append('"')
    return "".join(out)
