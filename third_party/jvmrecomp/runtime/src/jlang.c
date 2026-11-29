/*
 * jlang.c -- java.lang (Object, Class, the boxes, Math, System, Runtime,
 * Thread, Throwable and its family, Enum, Record, Objects), java.io's
 * PrintStream for System.out/err, java.util's Vector and Random, and the
 * helpers the lowered invokedynamic forms call (boxing, record hashing and
 * equality, switch labels).
 *
 * Threading model: single thread. Thread.start() runs run() inline, and
 * sleep/yield/wait call the host's j_on_idle hook (a game pumps its window
 * there). Real threads are M1 work.
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L     /* clock_gettime */
#endif
#include "jvm/runtime.h"
#include <stdio.h>
#include <time.h>
#include <math.h>

jint m_java_lang_String__equals__Ljava_lang_Object__Z(jref this_, jref o);   /* strings.c */

/* ===== Object ============================================================== */
void m_java_lang_Object___init_____V(jref this_) { (void)this_; }

jref m_java_lang_Object__getClass____Ljava_lang_Class(jref this_) {
    return j_make_class_object(this_ ? this_->cls : 0);
}
jint m_java_lang_Object__equals__Ljava_lang_Object__Z(jref this_, jref o) { return this_ == o; }
/* identity hash: objects never move (no compacting GC), so the address works */
jint m_java_lang_Object__hashCode____I(jref this_) {
    return (jint)(uint32_t)((uintptr_t)this_ >> 3);
}
jref m_java_lang_Object__toString____Ljava_lang_String(jref this_) {
    char *n = j_string_to_cstr(j_class_name_string(this_->cls));
    char buf[300];
    snprintf(buf, sizeof buf, "%s@%x", n, (unsigned)j_hashcode(this_));
    free(n);
    return j_string_from_utf8(buf, -1);
}
/* ponytail: shallow copy for every object; Cloneable isn't checked. */
jref m_java_lang_Object__clone____Ljava_lang_Object(jref this_) {
    size_t n;
    if (this_->cls->name[0] == '[') {
        ArrayObj *a = (ArrayObj *)this_;
        n = sizeof(ArrayObj) + (size_t)a->length * a->elem_size;
    } else {
        n = this_->cls->instance_size;
    }
    jref c = (jref)j_alloc(n);
    memcpy(c, this_, n);
    return c;
}
/* Single thread: there is no other thread to wait for or notify. */
void m_java_lang_Object__wait____V(jref this_) { (void)this_; if (j_on_idle) j_on_idle(0); }
void m_java_lang_Object__wait__J__V(jref this_, jlong ms) { (void)this_; if (j_on_idle) j_on_idle((int)ms); }
void m_java_lang_Object__notify____V(jref this_) { (void)this_; }
void m_java_lang_Object__notifyAll____V(jref this_) { (void)this_; }

jint j_hashcode(jref o) {
    if (!o) return 0;
    typedef jint (*hfn)(jref);
    hfn fn = (hfn)j_vfind_opt(o->cls, "hashCode", "()I");
    return fn ? fn(o) : m_java_lang_Object__hashCode____I(o);
}
jint j_equals(jref a, jref b) {
    if (a == b) return 1;
    if (!a) return 0;
    typedef jint (*efn)(jref, jref);
    efn fn = (efn)j_vfind_opt(a->cls, "equals", "(Ljava/lang/Object;)Z");
    return fn ? fn(a, b) : 0;
}

/* ===== Class =============================================================== */
jref j_make_class_object(const jclass *target) {
    ClassObj *c = (ClassObj *)j_new(&CLASS_java_lang_Class);
    c->target = target;
    return (jref)c;
}
/* ldc Foo.class: one Class object per class, so == works */
struct classobj { const jclass *cls; jref obj; struct classobj *next; };
static struct classobj *g_classobjs;
jref j_class_object(const jclass *cls) {
    for (struct classobj *c = g_classobjs; c; c = c->next) if (c->cls == cls) return c->obj;
    struct classobj *c = (struct classobj *)j_alloc(sizeof *c);
    c->cls = cls; c->obj = j_make_class_object(cls); c->next = g_classobjs; g_classobjs = c;
    return c->obj;
}
jref m_java_lang_Class__getName____Ljava_lang_String(jref this_) {
    return j_class_name_string(((ClassObj *)this_)->target);
}
jref m_java_lang_Class__getSimpleName____Ljava_lang_String(jref this_) {
    const jclass *t = ((ClassObj *)this_)->target;
    const char *n = t && t->name ? t->name : "";
    const char *s = n;
    for (const char *p = n; *p; p++) if (*p == '/' || *p == '$') s = p + 1;
    return j_string_from_utf8(s, -1);
}
jint m_java_lang_Class__isInstance__Ljava_lang_Object__Z(jref this_, jref o) {
    return j_instanceof(o, ((ClassObj *)this_)->target);
}
jint m_java_lang_Class__desiredAssertionStatus____Z(jref this_) { (void)this_; return 0; }
/* ponytail: no closed-world class table yet (M1, with reflection); a Class
 * that names no class, which is all the J2ME games use it for */
jref m_java_lang_Class__forName__Ljava_lang_String__Ljava_lang_Class(jref name) {
    (void)name;
    return j_make_class_object(0);
}
/* resources are the host's: a game's files, a jar's entries (j_on_resource) */
jref m_java_lang_Class__getResourceAsStream__Ljava_lang_String__Ljava_io_InputStream(jref this_, jref name) {
    (void)this_;
    if (!name) { j_throw_npe(); return 0; }
    if (!j_on_resource) return 0;
    char *n = j_string_to_cstr(name);
    jref r = j_on_resource(n[0] == '/' ? n + 1 : n);    /* "/foo" is relative to the root */
    free(n);
    return r;
}
jref m_java_lang_Class__toString____Ljava_lang_String(jref this_) {
    jref sb = j_cat_begin();
    j_cat_utf8(sb, "class ");
    j_cat_str(sb, m_java_lang_Class__getName____Ljava_lang_String(this_));
    return j_cat_end(sb);
}

/* ===== boxes =============================================================== */
static jref box_new(const jclass *c) { return j_new(c); }

#define BOX_CACHE(T, CLS, LO, HI, FIELD)                                       \
    static jref cache_##T[(HI) - (LO) + 1];                                    \
    jref j_box_##T(jint v) {                                                   \
        if (v >= (LO) && v <= (HI)) {                                          \
            jref *slot = &cache_##T[v - (LO)];                                 \
            if (!*slot) { *slot = box_new(&CLS); ((BoxObj *)*slot)->v.FIELD = v; } \
            return *slot;                                                      \
        }                                                                      \
        jref b = box_new(&CLS); ((BoxObj *)b)->v.FIELD = v; return b;          \
    }
BOX_CACHE(I, CLASS_java_lang_Integer, -128, 127, i)
BOX_CACHE(S, CLASS_java_lang_Short, -128, 127, i)
BOX_CACHE(B, CLASS_java_lang_Byte, -128, 127, i)
BOX_CACHE(C, CLASS_java_lang_Character, 0, 127, i)
BOX_CACHE(Z, CLASS_java_lang_Boolean, 0, 1, i)
jref j_box_J(jlong v) {
    static jref cache[256];
    if (v >= -128 && v <= 127) {
        jref *slot = &cache[v + 128];
        if (!*slot) { *slot = box_new(&CLASS_java_lang_Long); ((BoxObj *)*slot)->v.j = v; }
        return *slot;
    }
    jref b = box_new(&CLASS_java_lang_Long); ((BoxObj *)b)->v.j = v; return b;
}
jref j_box_F(jfloat v) { jref b = box_new(&CLASS_java_lang_Float); ((BoxObj *)b)->v.f = v; return b; }
jref j_box_D(jdouble v) { jref b = box_new(&CLASS_java_lang_Double); ((BoxObj *)b)->v.d = v; return b; }

/* the value of any numeric box as a double/long, or -1 if o isn't one */
static int box_kind(jref o) {      /* 0 int-like, 1 long, 2 float, 3 double, 4 bool, 5 char */
    const jclass *c = o->cls;
    if (c == &CLASS_java_lang_Integer || c == &CLASS_java_lang_Short || c == &CLASS_java_lang_Byte) return 0;
    if (c == &CLASS_java_lang_Long) return 1;
    if (c == &CLASS_java_lang_Float) return 2;
    if (c == &CLASS_java_lang_Double) return 3;
    if (c == &CLASS_java_lang_Boolean) return 4;
    if (c == &CLASS_java_lang_Character) return 5;
    return -1;
}
static int unbox_check(jref o, const jclass *want) {
    if (!o) { j_throw_npe(); return 0; }
    if (want && o->cls != want) { j_checkcast(o, want); return 0; }
    return 1;
}
jint j_unbox_Z(jref o) { return unbox_check(o, &CLASS_java_lang_Boolean) ? ((BoxObj *)o)->v.i : 0; }
jint j_unbox_C(jref o) { return unbox_check(o, &CLASS_java_lang_Character) ? ((BoxObj *)o)->v.i : 0; }
jint j_unbox_B(jref o) { return unbox_check(o, &CLASS_java_lang_Byte) ? ((BoxObj *)o)->v.i : 0; }
jint j_unbox_S(jref o) {
    if (o && o->cls == &CLASS_java_lang_Byte) return ((BoxObj *)o)->v.i;
    return unbox_check(o, &CLASS_java_lang_Short) ? ((BoxObj *)o)->v.i : 0;
}
jint j_unbox_I(jref o) {
    if (!unbox_check(o, NULL)) return 0;
    int k = box_kind(o);
    if (k == 0 || k == 5) return ((BoxObj *)o)->v.i;
    j_checkcast(o, &CLASS_java_lang_Integer); return 0;
}
jlong j_unbox_J(jref o) {
    if (!unbox_check(o, NULL)) return 0;
    int k = box_kind(o);
    if (k == 0 || k == 5) return ((BoxObj *)o)->v.i;
    if (k == 1) return ((BoxObj *)o)->v.j;
    j_checkcast(o, &CLASS_java_lang_Long); return 0;
}
jfloat j_unbox_F(jref o) {
    if (!unbox_check(o, NULL)) return 0;
    int k = box_kind(o);
    if (k == 0 || k == 5) return (jfloat)((BoxObj *)o)->v.i;
    if (k == 1) return (jfloat)((BoxObj *)o)->v.j;
    if (k == 2) return ((BoxObj *)o)->v.f;
    j_checkcast(o, &CLASS_java_lang_Float); return 0;
}
jdouble j_unbox_D(jref o) {
    if (!unbox_check(o, NULL)) return 0;
    int k = box_kind(o);
    if (k == 0 || k == 5) return (jdouble)((BoxObj *)o)->v.i;
    if (k == 1) return (jdouble)((BoxObj *)o)->v.j;
    if (k == 2) return (jdouble)((BoxObj *)o)->v.f;
    if (k == 3) return ((BoxObj *)o)->v.d;
    j_checkcast(o, &CLASS_java_lang_Double); return 0;
}

jint j_hash_J(jlong v) { return (jint)(v ^ (jlong)((uint64_t)v >> 32)); }
static uint32_t fbits(jfloat v) {
    if (v != v) return 0x7fc00000u;
    uint32_t b; memcpy(&b, &v, 4); return b;
}
static uint64_t dbits(jdouble v) {
    if (v != v) return 0x7ff8000000000000ull;
    uint64_t b; memcpy(&b, &v, 8); return b;
}
jint j_hash_F(jfloat v) { return (jint)fbits(v); }
jint j_hash_D(jdouble v) { return j_hash_J((jlong)dbits(v)); }
jint j_feq(jfloat a, jfloat b) { return fbits(a) == fbits(b); }
jint j_deq(jdouble a, jdouble b) { return dbits(a) == dbits(b); }

/* Number / box instance methods: one set serves every box class */
jint    m_java_lang_Number__intValue____I(jref t)    { return (jint)j_unbox_J(t); }
jint    m_java_lang_Integer__intValue____I(jref t)   { return ((BoxObj *)t)->v.i; }
jlong   m_java_lang_Long__longValue____J(jref t)     { return ((BoxObj *)t)->v.j; }
jfloat  m_java_lang_Float__floatValue____F(jref t)   { return ((BoxObj *)t)->v.f; }
jdouble m_java_lang_Double__doubleValue____D(jref t) { return ((BoxObj *)t)->v.d; }
jint    m_java_lang_Boolean__booleanValue____Z(jref t) { return ((BoxObj *)t)->v.i; }
jint    m_java_lang_Character__charValue____C(jref t)  { return ((BoxObj *)t)->v.i; }
jint    m_java_lang_Short__shortValue____S(jref t)   { return ((BoxObj *)t)->v.i; }
jint    m_java_lang_Byte__byteValue____B(jref t)     { return ((BoxObj *)t)->v.i; }
jlong   m_java_lang_Number__longValue____J(jref t)   { return j_unbox_J(t); }
jdouble m_java_lang_Number__doubleValue____D(jref t) { return j_unbox_D(t); }
jfloat  m_java_lang_Number__floatValue____F(jref t)  { return j_unbox_F(t); }

jref m_java_lang_Integer__valueOf__I__Ljava_lang_Integer(jint v)   { return j_box_I(v); }
jref m_java_lang_Long__valueOf__J__Ljava_lang_Long(jlong v)        { return j_box_J(v); }
jref m_java_lang_Float__valueOf__F__Ljava_lang_Float(jfloat v)     { return j_box_F(v); }
jref m_java_lang_Double__valueOf__D__Ljava_lang_Double(jdouble v)  { return j_box_D(v); }
jref m_java_lang_Boolean__valueOf__Z__Ljava_lang_Boolean(jint v)   { return j_box_Z(v ? 1 : 0); }
jref m_java_lang_Character__valueOf__C__Ljava_lang_Character(jint v) { return j_box_C(v); }
jref m_java_lang_Short__valueOf__S__Ljava_lang_Short(jint v)       { return j_box_S(v); }
jref m_java_lang_Byte__valueOf__B__Ljava_lang_Byte(jint v)         { return j_box_B(v); }
void m_java_lang_Integer___init___I__V(jref this_, jint v) { ((BoxObj *)this_)->v.i = v; }

static jint box_hash(jref t) {
    switch (box_kind(t)) {
        case 1: return j_hash_J(((BoxObj *)t)->v.j);
        case 2: return j_hash_F(((BoxObj *)t)->v.f);
        case 3: return j_hash_D(((BoxObj *)t)->v.d);
        case 4: return ((BoxObj *)t)->v.i ? 1231 : 1237;
        default: return ((BoxObj *)t)->v.i;
    }
}
static jint box_equals(jref t, jref o) {
    if (!o || o->cls != t->cls) return 0;
    switch (box_kind(t)) {
        case 1: return ((BoxObj *)t)->v.j == ((BoxObj *)o)->v.j;
        case 2: return j_feq(((BoxObj *)t)->v.f, ((BoxObj *)o)->v.f);
        case 3: return j_deq(((BoxObj *)t)->v.d, ((BoxObj *)o)->v.d);
        default: return ((BoxObj *)t)->v.i == ((BoxObj *)o)->v.i;
    }
}
static jref box_to_string(jref t) {
    jref sb = j_cat_begin();
    BoxObj *b = (BoxObj *)t;
    switch (box_kind(t)) {
        case 1: j_cat_J(sb, b->v.j); break;
        case 2: j_cat_F(sb, b->v.f); break;
        case 3: j_cat_D(sb, b->v.d); break;
        case 4: j_cat_Z(sb, b->v.i); break;
        case 5: j_cat_C(sb, b->v.i); break;
        default: j_cat_I(sb, b->v.i); break;
    }
    return j_cat_end(sb);
}
jint m_java_lang_Number__hashCode____I(jref t) { return box_hash(t); }
jint m_java_lang_Number__equals__Ljava_lang_Object__Z(jref t, jref o) { return box_equals(t, o); }
jref m_java_lang_Number__toString____Ljava_lang_String(jref t) { return box_to_string(t); }

jref m_java_lang_Integer__toString__I__Ljava_lang_String(jint v) {
    char b[16]; snprintf(b, sizeof b, "%d", v); return j_string_from_utf8(b, -1);
}
jref m_java_lang_Integer__toHexString__I__Ljava_lang_String(jint v) {
    char b[16]; snprintf(b, sizeof b, "%x", (unsigned)v); return j_string_from_utf8(b, -1);
}
jref m_java_lang_Long__toString__J__Ljava_lang_String(jlong v) {
    char b[32]; snprintf(b, sizeof b, "%lld", (long long)v); return j_string_from_utf8(b, -1);
}
jint m_java_lang_Integer__hashCode__I__I(jint v) { return v; }
jint m_java_lang_Long__hashCode__J__I(jlong v) { return j_hash_J(v); }
jint m_java_lang_Float__floatToIntBits__F__I(jfloat v) { return (jint)fbits(v); }
jlong m_java_lang_Double__doubleToLongBits__D__J(jdouble v) { return (jlong)dbits(v); }
jint m_java_lang_Float__compare__FF__I(jfloat a, jfloat b) {
    if (a < b) return -1; if (a > b) return 1;
    uint32_t x = fbits(a), y = fbits(b);
    return x == y ? 0 : ((jint)x < (jint)y ? -1 : 1);
}
jint m_java_lang_Double__compare__DD__I(jdouble a, jdouble b) {
    if (a < b) return -1; if (a > b) return 1;
    int64_t x = (int64_t)dbits(a), y = (int64_t)dbits(b);
    return x == y ? 0 : (x < y ? -1 : 1);
}
jint m_java_lang_Integer__compare__II__I(jint a, jint b) { return a < b ? -1 : (a > b ? 1 : 0); }

static int parse_long(jref s, jlong lo, jlong hi, jlong *out) {
    StringObj *so = (StringObj *)s;
    if (!so || so->length == 0) return 0;
    jint i = 0; int neg = 0;
    if (so->chars[0] == '-' || so->chars[0] == '+') { neg = so->chars[0] == '-'; i = 1; }
    if (i == so->length) return 0;
    uint64_t v = 0;
    for (; i < so->length; i++) {
        jchar c = so->chars[i];
        if (c < '0' || c > '9') return 0;
        v = v * 10 + (c - '0');
        if (v > (uint64_t)hi + (neg ? 1u : 0u)) return 0;
    }
    jlong r = neg ? (jlong)(0 - v) : (jlong)v;
    if (r < lo || r > hi) return 0;
    *out = r;
    return 1;
}
static void nfe(jref s) {
    char *c = j_string_to_cstr(s);
    char msg[160];
    snprintf(msg, sizeof msg, s ? "For input string: \"%s\"" : "Cannot parse null string", c);
    free(c);
    j_throw_class(&CLASS_java_lang_NumberFormatException, msg);
}
jint m_java_lang_Integer__parseInt__Ljava_lang_String__I(jref s) {
    jlong v;
    if (!parse_long(s, INT32_MIN, INT32_MAX, &v)) { nfe(s); return 0; }
    return (jint)v;
}
jlong m_java_lang_Long__parseLong__Ljava_lang_String__J(jref s) {
    jlong v;
    if (!parse_long(s, INT64_MIN, INT64_MAX, &v)) { nfe(s); return 0; }
    return v;
}
jref m_java_lang_Integer__valueOf__Ljava_lang_String__Ljava_lang_Integer(jref s) {
    jint v = m_java_lang_Integer__parseInt__Ljava_lang_String__I(s);
    return J_EXC ? 0 : j_box_I(v);
}

/* ===== Math ================================================================ */
jint m_java_lang_Math__abs__I__I(jint a) { return a < 0 ? (jint)(0u - (uint32_t)a) : a; }
jlong m_java_lang_Math__abs__J__J(jlong a) { return a < 0 ? (jlong)(0ull - (uint64_t)a) : a; }
jfloat m_java_lang_Math__abs__F__F(jfloat a) { return fabsf(a); }
jdouble m_java_lang_Math__abs__D__D(jdouble a) { return fabs(a); }
jint m_java_lang_Math__max__II__I(jint a, jint b) { return a > b ? a : b; }
jint m_java_lang_Math__min__II__I(jint a, jint b) { return a < b ? a : b; }
jlong m_java_lang_Math__max__JJ__J(jlong a, jlong b) { return a > b ? a : b; }
jlong m_java_lang_Math__min__JJ__J(jlong a, jlong b) { return a < b ? a : b; }
/* ponytail: float/double max/min ignore Java's NaN and -0.0 ordering */
jfloat m_java_lang_Math__max__FF__F(jfloat a, jfloat b) { return a > b ? a : b; }
jfloat m_java_lang_Math__min__FF__F(jfloat a, jfloat b) { return a < b ? a : b; }
jdouble m_java_lang_Math__max__DD__D(jdouble a, jdouble b) { return a > b ? a : b; }
jdouble m_java_lang_Math__min__DD__D(jdouble a, jdouble b) { return a < b ? a : b; }
jdouble m_java_lang_Math__sqrt__D__D(jdouble a) { return sqrt(a); }
jdouble m_java_lang_Math__pow__DD__D(jdouble a, jdouble b) { return pow(a, b); }
jdouble m_java_lang_Math__floor__D__D(jdouble a) { return floor(a); }
jdouble m_java_lang_Math__ceil__D__D(jdouble a) { return ceil(a); }
jdouble m_java_lang_Math__sin__D__D(jdouble a) { return sin(a); }
jdouble m_java_lang_Math__cos__D__D(jdouble a) { return cos(a); }
jdouble m_java_lang_Math__tan__D__D(jdouble a) { return tan(a); }
jdouble m_java_lang_Math__atan2__DD__D(jdouble a, jdouble b) { return atan2(a, b); }
jint m_java_lang_Math__round__F__I(jfloat a) { return j_f2i(floorf(a + 0.5f)); }
jlong m_java_lang_Math__round__D__J(jdouble a) { return j_d2l(floor(a + 0.5)); }

/* ===== System ============================================================== */
typedef struct PrintStreamObj { jobject hdr; int to_stderr; } PrintStreamObj;
jref S_java_lang_System__out__Ljava_io_PrintStream;
jref S_java_lang_System__err__Ljava_io_PrintStream;

void j_runtime_init(void) {
    if (S_java_lang_System__out__Ljava_io_PrintStream) return;
    S_java_lang_System__out__Ljava_io_PrintStream = j_new(&CLASS_java_io_PrintStream);
    S_java_lang_System__err__Ljava_io_PrintStream = j_new(&CLASS_java_io_PrintStream);
    ((PrintStreamObj *)S_java_lang_System__err__Ljava_io_PrintStream)->to_stderr = 1;
}

void m_java_lang_System__arraycopy__Ljava_lang_ObjectILjava_lang_ObjectII__V(
        jref src, jint sp, jref dst, jint dp, jint n) {
    if (!src || !dst) { J_NPE(); return; }
    ArrayObj *s = (ArrayObj *)src, *d = (ArrayObj *)dst;
    if (sp < 0 || dp < 0 || n < 0 || (int64_t)sp + n > s->length || (int64_t)dp + n > d->length) {
        char msg[96];
        snprintf(msg, sizeof msg, "arraycopy: last source index %lld out of bounds for length %d",
                 (long long)sp + n, s->length);
        j_throw_class(&CLASS_java_lang_ArrayIndexOutOfBoundsException, msg); return;
    }
    memmove((char *)J_ARRDATA(d) + (size_t)dp * d->elem_size,
            (char *)J_ARRDATA(s) + (size_t)sp * s->elem_size,
            (size_t)n * s->elem_size);
}

/* ponytail: milliseconds since the process started (what the games time
 * with), not since the epoch; wall-clock time arrives with the classlib. */
jlong m_java_lang_System__currentTimeMillis____J(void) {
#if defined(_WIN32)
    return (jlong)clock() * (1000 / CLOCKS_PER_SEC);
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (jlong)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
#endif
}
jlong m_java_lang_System__nanoTime____J(void) { return m_java_lang_System__currentTimeMillis____J() * 1000000; }
void m_java_lang_System__gc____V(void) { /* no GC yet */ }
jref m_java_lang_System__getProperty__Ljava_lang_String__Ljava_lang_String(jref key) {
    if (!key) { j_throw_npe(); return 0; }
    if (!j_on_property) return 0;
    char *k = j_string_to_cstr(key);
    jref r = j_on_property(k);
    free(k);
    return r;
}
void m_java_lang_System__exit__I__V(jint code) { fflush(stdout); exit(code); }
jint m_java_lang_System__identityHashCode__Ljava_lang_Object__I(jref o) {
    return o ? m_java_lang_Object__hashCode____I(o) : 0;
}

/* ===== PrintStream ========================================================= */
static FILE *ps_file(jref this_) { return ((PrintStreamObj *)this_)->to_stderr ? stderr : stdout; }
static void ps_str(jref this_, jref s, int nl) {
    char *c = j_string_to_cstr(s ? s : j_strlit("null"));
    fputs(c, ps_file(this_));
    if (nl) fputc('\n', ps_file(this_));
    free(c);
}
#define PS_VAL(D, T, CAT)                                                          \
void m_java_io_PrintStream__print__##D##__V(jref t, T v) {                          \
    jref sb = j_cat_begin(); CAT(sb, v); ps_str(t, j_cat_end(sb), 0); }             \
void m_java_io_PrintStream__println__##D##__V(jref t, T v) {                        \
    jref sb = j_cat_begin(); CAT(sb, v); ps_str(t, j_cat_end(sb), 1); }
PS_VAL(I, jint, j_cat_I)
PS_VAL(J, jlong, j_cat_J)
PS_VAL(Z, jint, j_cat_Z)
PS_VAL(C, jint, j_cat_C)
PS_VAL(F, jfloat, j_cat_F)
PS_VAL(D, jdouble, j_cat_D)
void m_java_io_PrintStream__println__Ljava_lang_String__V(jref t, jref s) { ps_str(t, s, 1); }
void m_java_io_PrintStream__print__Ljava_lang_String__V(jref t, jref s) { ps_str(t, s, 0); }
void m_java_io_PrintStream__println__Ljava_lang_Object__V(jref t, jref o) {
    jref s = j_to_string(o); if (!J_EXC) ps_str(t, s, 1);
}
void m_java_io_PrintStream__print__Ljava_lang_Object__V(jref t, jref o) {
    jref s = j_to_string(o); if (!J_EXC) ps_str(t, s, 0);
}
void m_java_io_PrintStream__println____V(jref t) { fputc('\n', ps_file(t)); }
void m_java_io_PrintStream__flush____V(jref t) { fflush(ps_file(t)); }

/* ===== Runtime ============================================================= */
static jobject g_runtime;   /* singleton */
jref m_java_lang_Runtime__getRuntime____Ljava_lang_Runtime(void) {
    if (!g_runtime.cls) g_runtime.cls = &CLASS_java_lang_Runtime;
    return &g_runtime;
}
jlong m_java_lang_Runtime__freeMemory____J(jref this_)  { (void)this_; return 2 * 1024 * 1024; }
jlong m_java_lang_Runtime__totalMemory____J(jref this_) { (void)this_; return 4 * 1024 * 1024; }

/* ===== Thread ============================================================== */
void m_java_lang_Thread___init_____V(jref this_) { (void)this_; }
void m_java_lang_Thread___init___Ljava_lang_Runnable__V(jref this_, jref runnable) {
    ((ThreadObj *)this_)->runnable = runnable;
}
void m_java_lang_Thread__run____V(jref this_) {
    jref r = ((ThreadObj *)this_)->runnable;
    if (!r) return;
    typedef void (*runfn)(jref);
    ((runfn)j_vfind(r->cls, "run", "()V"))(r);
}
/* single thread: run() inline; an exception escaping it ends the program,
 * as an uncaught exception in the game's only thread would */
void m_java_lang_Thread__start____V(jref this_) {
    typedef void (*runfn)(jref);
    ((runfn)j_vfind(this_->cls, "run", "()V"))(this_);
    if (J_EXC) j_uncaught();
}
void m_java_lang_Thread__sleep__J__V(jlong ms) { if (j_on_idle) j_on_idle((int)ms); }
void m_java_lang_Thread__yield____V(void) { if (j_on_idle) j_on_idle(0); }
void m_java_lang_Thread__setPriority__I__V(jref this_, jint p) { (void)this_; (void)p; }
void m_java_lang_Thread__join____V(jref this_) { (void)this_; /* ran inline; already done */ }
static ThreadObj g_main_thread;
jref m_java_lang_Thread__currentThread____Ljava_lang_Thread(void) {
    if (!g_main_thread.hdr.cls) g_main_thread.hdr.cls = &CLASS_java_lang_Thread;
    return (jref)&g_main_thread;
}

/* ===== Throwable family ===================================================== */
static void thr_init(jref t, jref msg, jref cause) {
    ((ThrowableObj *)t)->message = msg;
    ((ThrowableObj *)t)->cause = cause;
}
/* new X(Throwable cause): message = cause == null ? null : cause.toString() */
static void thr_init_cause(jref t, jref cause) {
    thr_init(t, cause ? j_to_string(cause) : 0, cause);
}
#define THROWABLE_CTORS(C)                                                                   \
void m_##C##___init_____V(jref t) { thr_init(t, 0, 0); }                                     \
void m_##C##___init___Ljava_lang_String__V(jref t, jref m) { thr_init(t, m, 0); }            \
void m_##C##___init___Ljava_lang_StringLjava_lang_Throwable__V(jref t, jref m, jref c) { thr_init(t, m, c); } \
void m_##C##___init___Ljava_lang_Throwable__V(jref t, jref c) { thr_init_cause(t, c); }
THROWABLE_CTORS(java_lang_Throwable)
THROWABLE_CTORS(java_lang_Exception)
THROWABLE_CTORS(java_lang_RuntimeException)
THROWABLE_CTORS(java_lang_Error)
THROWABLE_CTORS(java_lang_IllegalArgumentException)
THROWABLE_CTORS(java_lang_IllegalStateException)
THROWABLE_CTORS(java_lang_UnsupportedOperationException)
THROWABLE_CTORS(java_lang_ArithmeticException)
THROWABLE_CTORS(java_lang_NullPointerException)
THROWABLE_CTORS(java_lang_ClassCastException)
THROWABLE_CTORS(java_lang_IndexOutOfBoundsException)
THROWABLE_CTORS(java_lang_ArrayIndexOutOfBoundsException)
THROWABLE_CTORS(java_lang_StringIndexOutOfBoundsException)
THROWABLE_CTORS(java_lang_NumberFormatException)
THROWABLE_CTORS(java_lang_InterruptedException)
THROWABLE_CTORS(java_lang_SecurityException)
THROWABLE_CTORS(java_lang_CloneNotSupportedException)
THROWABLE_CTORS(java_lang_OutOfMemoryError)
THROWABLE_CTORS(java_lang_AssertionError)
THROWABLE_CTORS(java_lang_IncompatibleClassChangeError)
THROWABLE_CTORS(java_lang_NoSuchFieldError)
THROWABLE_CTORS(java_lang_MatchException)
THROWABLE_CTORS(java_io_IOException)
void m_java_lang_AssertionError___init___Ljava_lang_Object__V(jref t, jref detail) {
    thr_init(t, j_to_string(detail), 0);
}

jref m_java_lang_Throwable__getMessage____Ljava_lang_String(jref t) { return ((ThrowableObj *)t)->message; }
jref m_java_lang_Throwable__getLocalizedMessage____Ljava_lang_String(jref t) { return ((ThrowableObj *)t)->message; }
jref m_java_lang_Throwable__getCause____Ljava_lang_Throwable(jref t) { return ((ThrowableObj *)t)->cause; }
jref m_java_lang_Throwable__initCause__Ljava_lang_Throwable__Ljava_lang_Throwable(jref t, jref c) {
    ((ThrowableObj *)t)->cause = c; return t;
}
jref m_java_lang_Throwable__fillInStackTrace____Ljava_lang_Throwable(jref t) { return t; }
void m_java_lang_Throwable__addSuppressed__Ljava_lang_Throwable__V(jref t, jref s) { (void)t; (void)s; }
/* getClass().getName() + (getLocalizedMessage() != null ? ": " + msg : "") */
jref m_java_lang_Throwable__toString____Ljava_lang_String(jref t) {
    typedef jref (*mfn)(jref);
    mfn gm = (mfn)j_vfind_opt(t->cls, "getLocalizedMessage", "()Ljava/lang/String;");
    jref m = gm ? gm(t) : ((ThrowableObj *)t)->message;
    if (J_EXC) return 0;
    jref sb = j_cat_begin();
    j_cat_str(sb, j_class_name_string(t->cls));
    if (m) { j_cat_utf8(sb, ": "); j_cat_str(sb, m); }
    return j_cat_end(sb);
}
void m_java_lang_Throwable__printStackTrace____V(jref t) {
    char *s = j_string_to_cstr(j_to_string(t));
    fprintf(stderr, "%s\n", s);
    free(s);
}

/* ===== Enum / Record / Objects ============================================== */
void m_java_lang_Enum___init___Ljava_lang_StringI__V(jref t, jref name, jint ord) {
    ((EnumObj *)t)->name = name; ((EnumObj *)t)->ordinal = ord;
}
jref m_java_lang_Enum__name____Ljava_lang_String(jref t) { return ((EnumObj *)t)->name; }
jref m_java_lang_Enum__toString____Ljava_lang_String(jref t) { return ((EnumObj *)t)->name; }
jint m_java_lang_Enum__ordinal____I(jref t) { return ((EnumObj *)t)->ordinal; }
jint m_java_lang_Enum__compareTo__Ljava_lang_Enum__I(jref t, jref o) {
    return ((EnumObj *)t)->ordinal - ((EnumObj *)o)->ordinal;
}
/* ponytail: needs reflection metadata (M1) to find the constants by name */
jref m_java_lang_Enum__valueOf__Ljava_lang_ClassLjava_lang_String__Ljava_lang_Enum(jref c, jref n) {
    (void)c; (void)n;
    j_throw_class(&CLASS_java_lang_IllegalArgumentException, "Enum.valueOf needs reflection (not yet)");
    return 0;
}
jint j_enum_is(jref o, const char *name) {
    if (!o || !j_is_subclass(o->cls, &CLASS_java_lang_Enum)) return 0;
    return j_str_eq_utf8(((EnumObj *)o)->name, name);
}

void m_java_lang_Record___init_____V(jref t) { (void)t; }

jint m_java_util_Objects__equals__Ljava_lang_ObjectLjava_lang_Object__Z(jref a, jref b) { return j_equals(a, b); }
jint m_java_util_Objects__hashCode__Ljava_lang_Object__I(jref o) { return j_hashcode(o); }
jref m_java_util_Objects__toString__Ljava_lang_Object__Ljava_lang_String(jref o) { return j_to_string(o); }
jint m_java_util_Objects__isNull__Ljava_lang_Object__Z(jref o) { return o == 0; }
jint m_java_util_Objects__nonNull__Ljava_lang_Object__Z(jref o) { return o != 0; }
jref m_java_util_Objects__requireNonNull__Ljava_lang_Object__Ljava_lang_Object(jref o) {
    if (!o) j_throw_npe();
    return o;
}
jref m_java_util_Objects__requireNonNull__Ljava_lang_ObjectLjava_lang_String__Ljava_lang_Object(jref o, jref m) {
    if (!o) {
        jref e = j_new_exception(&CLASS_java_lang_NullPointerException, NULL);
        ((ThrowableObj *)e)->message = m;
        j_throw(e);
    }
    return o;
}

/* ===== switch-label helpers ================================================== */
jint j_str_eq_utf8(jref o, const char *utf8) {
    if (!o || o->cls != &CLASS_java_lang_String) return 0;
    return m_java_lang_String__equals__Ljava_lang_Object__Z(o, j_strlit(utf8));
}
jint j_int_label(jref o, jint v) {
    if (!o) return 0;
    const jclass *c = o->cls;
    if (c == &CLASS_java_lang_Integer || c == &CLASS_java_lang_Short ||
        c == &CLASS_java_lang_Byte || c == &CLASS_java_lang_Character)
        return ((BoxObj *)o)->v.i == v;
    return 0;
}

/* ===== java.util.Vector ===================================================== */
void m_java_util_Vector___init_____V(jref this_) {
    VectorObj *v = (VectorObj *)this_;
    v->size = 0; v->cap = 8;
    v->elems = (jref *)j_alloc((size_t)v->cap * sizeof(jref));
}
void m_java_util_Vector__addElement__Ljava_lang_Object__V(jref this_, jref e) {
    VectorObj *v = (VectorObj *)this_;
    if (v->size >= v->cap) {
        jint nc = v->cap * 2;
        jref *ne = (jref *)j_alloc((size_t)nc * sizeof(jref));
        memcpy(ne, v->elems, (size_t)v->size * sizeof(jref));
        v->elems = ne; v->cap = nc;
    }
    v->elems[v->size++] = e;
}
jref m_java_util_Vector__elementAt__I__Ljava_lang_Object(jref this_, jint i) {
    VectorObj *v = (VectorObj *)this_;
    if ((uint32_t)i >= (uint32_t)v->size) { J_AIOOBE(i); return 0; }
    return v->elems[i];
}
jint m_java_util_Vector__size____I(jref this_) { return ((VectorObj *)this_)->size; }

/* ===== java.util.Random ===================================================== */
/* ponytail: the J2ME games' seeding, not java.util.Random's exact sequence */
void m_java_util_Random___init_____V(jref this_) {
    ((RandomObj *)this_)->seed = (uint64_t)m_java_lang_System__currentTimeMillis____J() ^ 0x5DEECE66Dull;
}
jint m_java_util_Random__nextInt____I(jref this_) {
    RandomObj *r = (RandomObj *)this_;
    r->seed = (r->seed * 0x5DEECE66Dull + 0xBull) & ((1ull << 48) - 1);
    return (jint)(r->seed >> 16);
}
