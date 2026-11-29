/*
 * jvm_core.c -- allocation, dispatch (vtable search, default methods,
 * itables), type checks, arrays, exceptions (the pending slot), and the
 * arithmetic helpers with JVM-defined semantics.
 *
 * GC: none yet. We allocate and never free; a collector is M1 work.
 */
#include "jvm/runtime.h"
#include <stdio.h>
#include <math.h>
#ifdef _WIN32
#include <windows.h>
#endif

J_TLS jthread_state j_thr;

void (*j_on_idle)(int ms);
void (*j_on_fatal)(const char *msg);
jref (*j_on_resource)(const char *name);
jref (*j_on_property)(const char *key);

void j_fatal(const char *msg) {
    fprintf(stderr, "jvmrecomp: %s\n", msg);
    fflush(stderr);
    if (j_on_fatal) j_on_fatal(msg);
    abort();
}

/* ---- allocation -----------------------------------------------------------
 * A single contiguous bump arena. Keeping every object in one block at a
 * fixed base is what makes emulator-style savestates possible for small
 * programs (doomrpgrecomp): snapshot/restore is a memcpy of [0, used). */
#define J_ARENA_CAP (256u * 1024u * 1024u)
static unsigned char *g_arena;
static size_t g_arena_used;

static void arena_init(void) {
#ifdef _WIN32
    g_arena = (unsigned char *)VirtualAlloc((void *)0x0000040000000000ull,
        J_ARENA_CAP, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!g_arena)
        g_arena = (unsigned char *)VirtualAlloc(NULL, J_ARENA_CAP,
            MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
#endif
    if (!g_arena) g_arena = (unsigned char *)calloc(1, J_ARENA_CAP);
    if (!g_arena) j_fatal("j_alloc: arena reserve failed");
}

void *j_alloc(size_t n) {
    if (!g_arena) arena_init();
    if (n == 0) n = 1;
    n = (n + 7u) & ~(size_t)7u;                 /* 8-byte align */
    if (g_arena_used + n > J_ARENA_CAP) {
        char msg[96]; snprintf(msg, sizeof msg, "j_alloc out of memory (%zu bytes)", n);
        j_fatal(msg);
    }
    void *p = g_arena + g_arena_used;
    g_arena_used += n;
    memset(p, 0, n);                            /* callers rely on zero-init */
    return p;
}

/* arena accessors for a profile's savestate layer */
unsigned char *j_arena_base(void) { return g_arena; }
size_t j_arena_used(void)         { return g_arena_used; }
void   j_arena_set_used(size_t u) { g_arena_used = u; }

jref j_new(const jclass *cls) {
    jref o = (jref)j_alloc(cls->instance_size);
    o->cls = cls;
    return o;
}

/* ---- type checks ---------------------------------------------------------- */
int j_is_subclass(const jclass *c, const jclass *type) {
    /* ponytail: array assignability is approximate (any array is-a any array
     * type); track element types when a program depends on it. */
    if (type->name && type->name[0] == '[')
        return c && c->name && c->name[0] == '[';
    if (type == &CLASS_java_lang_Object) return c != NULL;
    for (; c; c = c->super) {
        if (c == type) return 1;
        for (uint32_t i = 0; i < c->num_interfaces; i++)
            if (j_is_subclass(c->interfaces[i], type)) return 1;
    }
    return 0;
}

jint j_instanceof(jref obj, const jclass *type) {
    if (!obj) return 0;
    return j_is_subclass(obj->cls, type) ? 1 : 0;
}

jref j_checkcast(jref obj, const jclass *type) {
    if (obj && !j_is_subclass(obj->cls, type)) {
        char msg[256];
        snprintf(msg, sizeof msg, "class %s cannot be cast to class %s",
                 obj->cls->name, type->name);
        for (char *p = msg; *p; p++) if (*p == '/') *p = '.';
        j_throw_class(&CLASS_java_lang_ClassCastException, msg);
    }
    return obj;
}

/* ---- dispatch ------------------------------------------------------------- */
static const jmethod *find_declared(const jclass *c, const char *name, const char *desc) {
    for (uint32_t i = 0; i < c->num_methods; i++) {
        const jmethod *m = &c->methods[i];
        if (m->name && strcmp(m->name, name) == 0 && strcmp(m->desc, desc) == 0)
            return m;
    }
    return NULL;
}

/* Default-method candidates in iface and its superinterfaces. Keeps the most
 * specific one (JVMS 5.4.3.3): a candidate loses to one declared in a
 * subinterface of its own interface. */
static void find_default(const jclass *iface, const char *name, const char *desc,
                         const jclass **best_if, void **best_fn) {
    const jmethod *m = find_declared(iface, name, desc);
    if (m && m->fn) {
        if (!*best_if || j_is_subclass(iface, *best_if)) { *best_if = iface; *best_fn = m->fn; }
        return;     /* an interface's own method hides its supers' */
    }
    for (uint32_t i = 0; i < iface->num_interfaces; i++)
        find_default(iface->interfaces[i], name, desc, best_if, best_fn);
}

/* Walk the super chain, then the interfaces' default methods. Simple and
 * correct; per-call-site caches or vtables come when profiling asks. */
void *j_vfind_opt(const jclass *cls, const char *name, const char *desc) {
    for (const jclass *c = cls; c; c = c->super) {
        const jmethod *m = find_declared(c, name, desc);
        if (m) return m->fn;
    }
    const jclass *best_if = NULL; void *best_fn = NULL;
    for (const jclass *c = cls; c; c = c->super)
        for (uint32_t i = 0; i < c->num_interfaces; i++)
            find_default(c->interfaces[i], name, desc, &best_if, &best_fn);
    return best_fn;
}

void *j_vfind(const jclass *cls, const char *name, const char *desc) {
    void *fn = j_vfind_opt(cls, name, desc);
    if (!fn) {
        char msg[256];
        snprintf(msg, sizeof msg, "j_vfind: %s.%s%s not found (unimplemented runtime method)",
                 cls ? cls->name : "(null)", name, desc);
        j_fatal(msg);
    }
    return fn;
}

void *j_vfind_o(jref obj, const char *name, const char *desc) {
    if (J_UNLIKELY(!obj)) { j_throw_npe(); return NULL; }
    return j_vfind(obj->cls, name, desc);
}

/* An interface method no class provides: AbstractMethodError, pending. The
 * caller's arguments are ignored (fine in the C calling conventions we use). */
static jlong itable_missing(void) {
    j_throw_class(&CLASS_java_lang_AbstractMethodError, "interface method not implemented");
    return 0;
}

/* itables: built on first use per (class, interface) and cached in an
 * open-addressed table. ponytail: no lock; threads (M1) need one, or
 * per-class tables emitted by the lifter. */
typedef struct { const jclass *cls, *iface; void **table; } itab_ent;
static itab_ent *g_itabs;
static size_t g_itab_cap, g_itab_n;

static size_t itab_hash(const jclass *c, const jclass *i) {
    uintptr_t h = (uintptr_t)c * 31u ^ (uintptr_t)i;
    h ^= h >> 17; h *= 0x9E3779B1u;
    return (size_t)h;
}

static void itab_insert(const jclass *c, const jclass *i, void **t) {
    size_t k = itab_hash(c, i) & (g_itab_cap - 1);
    while (g_itabs[k].cls) k = (k + 1) & (g_itab_cap - 1);
    g_itabs[k].cls = c; g_itabs[k].iface = i; g_itabs[k].table = t;
    g_itab_n++;
}

void **j_itable(jref obj, const jclass *iface) {
    if (J_UNLIKELY(!obj)) { j_throw_npe(); return NULL; }
    const jclass *c = obj->cls;
    if (g_itab_cap) {
        size_t k = itab_hash(c, iface) & (g_itab_cap - 1);
        while (g_itabs[k].cls) {
            if (g_itabs[k].cls == c && g_itabs[k].iface == iface) return g_itabs[k].table;
            k = (k + 1) & (g_itab_cap - 1);
        }
    }
    if ((g_itab_n + 1) * 2 > g_itab_cap) {          /* grow, rehash */
        itab_ent *old = g_itabs; size_t oc = g_itab_cap;
        g_itab_cap = oc ? oc * 2 : 256;
        g_itabs = (itab_ent *)calloc(g_itab_cap, sizeof *g_itabs);
        if (!g_itabs) j_fatal("j_itable: out of memory");
        g_itab_n = 0;
        for (size_t k = 0; k < oc; k++)
            if (old[k].cls) itab_insert(old[k].cls, old[k].iface, old[k].table);
        free(old);
    }
    void **t = (void **)calloc(iface->num_imethods ? iface->num_imethods : 1, sizeof(void *));
    if (!t) j_fatal("j_itable: out of memory");
    for (uint32_t s = 0; s < iface->num_imethods; s++) {
        void *fn = j_vfind_opt(c, iface->imethods[s].name, iface->imethods[s].desc);
        t[s] = fn ? fn : (void *)&itable_missing;
    }
    itab_insert(c, iface, t);
    return t;
}

/* ---- arrays --------------------------------------------------------------- */
static uint8_t atype_elem_size(uint8_t atype) {
    switch (atype) {
        case J_AT_Z: case J_AT_B: return 1;
        case J_AT_C: case J_AT_S: return 2;
        case J_AT_I: case J_AT_F: return 4;
        case J_AT_J: case J_AT_D: return 8;
        default:                  return (uint8_t)sizeof(jref);
    }
}

static const jclass *array_class_for(uint8_t atype) {
    switch (atype) {
        case J_AT_Z: return &CLASS_array_boolean;
        case J_AT_B: return &CLASS_array_byte;
        case J_AT_C: return &CLASS_array_char;
        case J_AT_S: return &CLASS_array_short;
        case J_AT_I: return &CLASS_array_int;
        case J_AT_J: return &CLASS_array_long;
        case J_AT_F: return &CLASS_array_float;
        case J_AT_D: return &CLASS_array_double;
        default:     return &CLASS_array_ref;
    }
}

jref j_newarray(uint8_t atype, jint len) {
    if (len < 0) {
        char msg[32]; snprintf(msg, sizeof msg, "%d", len);
        j_throw_class(&CLASS_java_lang_NegativeArraySizeException, msg);
        return 0;
    }
    uint8_t es = atype_elem_size(atype);
    ArrayObj *a = (ArrayObj *)j_alloc(sizeof(ArrayObj) + (size_t)len * es);
    a->hdr.cls = array_class_for(atype);
    a->length = len;
    a->atype = atype;
    a->elem_size = es;
    return (jref)a;
}

jref j_anewarray(const jclass *elem, jint len) {
    (void)elem;     /* ponytail: element class not tracked, see j_is_subclass */
    return j_newarray(J_AT_REF, len);
}

static uint8_t atype_of_desc(const char *d) {
    switch (d[0]) {
        case 'Z': return J_AT_Z; case 'B': return J_AT_B; case 'C': return J_AT_C;
        case 'S': return J_AT_S; case 'I': return J_AT_I; case 'J': return J_AT_J;
        case 'F': return J_AT_F; case 'D': return J_AT_D; default: return J_AT_REF;
    }
}

/* cls->name is the array descriptor ("[[I"); the innermost level gets the
 * primitive element type. */
static jref multi(const char *desc, jint dims, const jint *counts) {
    if (dims == 1) return j_newarray(atype_of_desc(desc + 1), counts[0]);
    jref outer = j_newarray(J_AT_REF, counts[0]);
    if (!outer) return 0;
    jref *slots = (jref *)J_ARRDATA(outer);
    for (jint i = 0; i < counts[0]; i++)
        if (!(slots[i] = multi(desc + 1, dims - 1, counts + 1))) return 0;
    return outer;
}

jref j_multianewarray(const jclass *cls, jint dims, const jint *counts) {
    for (jint d = 0; d < dims; d++)
        if (counts[d] < 0) { return j_newarray(J_AT_REF, counts[d]); }
    return multi(cls && cls->name ? cls->name : "[[L", dims, counts);
}

jint j_arraylength(jref a) {
    if (!a) { J_NPE(); return 0; }
    return ((ArrayObj *)a)->length;
}

static void *elem_ptr(jref a, jint i) {
    if (J_UNLIKELY(!a)) { J_NPE(); return 0; }
    ArrayObj *arr = (ArrayObj *)a;
    if (J_UNLIKELY((uint32_t)i >= (uint32_t)arr->length)) {
        char msg[80];
        snprintf(msg, sizeof msg, "Index %d out of bounds for length %d", i, arr->length);
        j_throw_class(&CLASS_java_lang_ArrayIndexOutOfBoundsException, msg);
        return 0;
    }
    return (char *)J_ARRDATA(arr) + (size_t)i * arr->elem_size;
}

jref   *j_aref(jref a, jint i)  { return (jref   *)elem_ptr(a, i); }
jint   *j_iarr(jref a, jint i)  { return (jint   *)elem_ptr(a, i); }
jlong  *j_jarr(jref a, jint i)  { return (jlong  *)elem_ptr(a, i); }
jbyte  *j_barr(jref a, jint i)  { return (jbyte  *)elem_ptr(a, i); }
jchar  *j_carr(jref a, jint i)  { return (jchar  *)elem_ptr(a, i); }
jshort *j_sarr(jref a, jint i)  { return (jshort *)elem_ptr(a, i); }
jfloat *j_farr(jref a, jint i)  { return (jfloat *)elem_ptr(a, i); }
jdouble*j_darr(jref a, jint i)  { return (jdouble*)elem_ptr(a, i); }

/* ---- exceptions ----------------------------------------------------------- */
void j_throw(jref ex) {
    if (!ex) { j_throw_npe(); return; }
    J_EXC = ex;
}

void j_throw_class(const jclass *cls, const char *msg) {
    j_throw(j_new_exception(cls, msg));
}

void j_throw_npe(void) {
    j_throw(j_new_exception(&CLASS_java_lang_NullPointerException, NULL));
}

jref j_new_exception(const jclass *cls, const char *msg) {
    ThrowableObj *t = (ThrowableObj *)j_new(cls);
    t->message = msg ? j_string_from_utf8(msg, -1) : NULL;
    return (jref)t;
}

/* An exception reached the top of a thread: report it like the JVM does
 * (stderr). ponytail: no stack trace; frames aren't recorded. */
static void uncaught_message(char *msg, size_t n) {
    jref ex = J_EXC;
    J_EXC = NULL;
    char *s = j_string_to_cstr(j_to_string(ex));
    J_EXC = NULL;
    snprintf(msg, n, "Exception in thread \"main\" %s", s);
    free(s);
}
void j_uncaught_report(void) {
    char msg[400];
    uncaught_message(msg, sizeof msg);
    fflush(stdout);
    fprintf(stderr, "%s\n", msg);
}
void j_uncaught(void) {
    char msg[400];
    uncaught_message(msg, sizeof msg);
    fflush(stdout);
    j_fatal(msg);
}

/* ---- arithmetic with JVM semantics ---------------------------------------- */
static void div0(void) { j_throw_class(&CLASS_java_lang_ArithmeticException, "/ by zero"); }

jint j_idiv(jint a, jint b) {
    if (b == 0) { div0(); return 0; }
    if (b == -1) return (jint)(0u - (uint32_t)a);   /* avoid INT_MIN/-1 UB */
    return a / b;
}
jint j_irem(jint a, jint b) {
    if (b == 0) { div0(); return 0; }
    if (b == -1) return 0;
    return a % b;
}
jlong j_ldiv(jlong a, jlong b) {
    if (b == 0) { div0(); return 0; }
    if (b == -1) return (jlong)(0ull - (uint64_t)a);
    return a / b;
}
jlong j_lrem(jlong a, jlong b) {
    if (b == 0) { div0(); return 0; }
    if (b == -1) return 0;
    return a % b;
}
jint j_lcmp(jlong a, jlong b)   { return a < b ? -1 : (a > b ? 1 : 0); }
jint j_fcmpl(jfloat a, jfloat b){ if (a < b) return -1; if (a > b) return 1; if (a == b) return 0; return -1; }
jint j_fcmpg(jfloat a, jfloat b){ if (a < b) return -1; if (a > b) return 1; if (a == b) return 0; return 1; }
jint j_dcmpl(jdouble a, jdouble b){ if (a < b) return -1; if (a > b) return 1; if (a == b) return 0; return -1; }
jint j_dcmpg(jdouble a, jdouble b){ if (a < b) return -1; if (a > b) return 1; if (a == b) return 0; return 1; }

/* float -> integer conversions saturate and map NaN to 0 (JVMS d2i etc.) */
jint j_d2i(jdouble v) {
    if (v != v) return 0;
    if (v >= 2147483647.0) return INT32_MAX;
    if (v <= -2147483648.0) return INT32_MIN;
    return (jint)v;
}
jlong j_d2l(jdouble v) {
    if (v != v) return 0;
    if (v >= 9223372036854775807.0) return INT64_MAX;
    if (v <= -9223372036854775808.0) return INT64_MIN;
    return (jlong)v;
}
jint  j_f2i(jfloat v) { return j_d2i((jdouble)v); }
jlong j_f2l(jfloat v) { return j_d2l((jdouble)v); }
jdouble j_drem(jdouble a, jdouble b) { return fmod(a, b); }
