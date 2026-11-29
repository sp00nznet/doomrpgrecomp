/*
 * strings.c -- java.lang.String, StringBuffer and StringBuilder, the lowered
 * string concatenation (StringConcatFactory), Double/Float.toString, and the
 * UTF-8 <-> jchar[] bridges the rest of the runtime uses. Strings are
 * immutable arrays of UTF-16 code units (jchar); builders are growable.
 */
#include "jvm/runtime.h"
#include <stdio.h>
#include <math.h>

/* ---- construction helpers ------------------------------------------------- */
jref j_string_from_chars(const jchar *chars, jint len) {
    StringObj *s = (StringObj *)j_new(&CLASS_java_lang_String);
    s->length = len;
    s->chars = (jchar *)j_alloc((size_t)len * sizeof(jchar));
    if (chars) memcpy(s->chars, chars, (size_t)len * sizeof(jchar));
    return (jref)s;
}

/* decode UTF-8 (with the modified-UTF-8 NUL form tolerated) into jchars;
 * 4-byte sequences become surrogate pairs */
jref j_string_from_utf8(const char *u, int len) {
    if (len < 0) len = (int)strlen(u);
    jchar *tmp = (jchar *)malloc((size_t)(len + 1) * 2 * sizeof(jchar));
    jint n = 0;
    const unsigned char *p = (const unsigned char *)u, *end = p + len;
    while (p < end) {
        unsigned c = *p++;
        if (c < 0x80) {
            tmp[n++] = (jchar)c;
        } else if ((c & 0xE0) == 0xC0 && p < end) {
            tmp[n++] = (jchar)(((c & 0x1F) << 6) | (*p++ & 0x3F));
        } else if ((c & 0xF0) == 0xE0 && p + 1 < end) {
            jchar v = (jchar)(((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F));
            p += 2; tmp[n++] = v;
        } else if ((c & 0xF8) == 0xF0 && p + 2 < end) {
            unsigned cp = ((c & 0x07) << 18) | ((p[0] & 0x3F) << 12) |
                          ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
            p += 3; cp -= 0x10000;
            tmp[n++] = (jchar)(0xD800 | (cp >> 10));
            tmp[n++] = (jchar)(0xDC00 | (cp & 0x3FF));
        } else {
            tmp[n++] = (jchar)c;   /* lenient */
        }
    }
    jref s = j_string_from_chars(tmp, n);
    free(tmp);
    return s;
}

char *j_string_to_cstr(jref so) {
    StringObj *s = (StringObj *)so;
    if (!s) { char *e = (char *)malloc(1); e[0] = 0; return e; }
    char *out = (char *)malloc((size_t)s->length * 3 + 1);
    int o = 0;
    for (jint i = 0; i < s->length; i++) {
        unsigned c = s->chars[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < s->length &&
            s->chars[i + 1] >= 0xDC00 && s->chars[i + 1] < 0xE000) {
            unsigned cp = 0x10000 + ((c - 0xD800) << 10) + (s->chars[++i] - 0xDC00);
            out[o++] = (char)(0xF0 | (cp >> 18)); out[o++] = (char)(0x80 | ((cp >> 12) & 0x3F));
            out[o++] = (char)(0x80 | ((cp >> 6) & 0x3F)); out[o++] = (char)(0x80 | (cp & 0x3F));
        } else if (c < 0x80) out[o++] = (char)c;
        else if (c < 0x800) { out[o++] = (char)(0xC0 | (c >> 6)); out[o++] = (char)(0x80 | (c & 0x3F)); }
        else { out[o++] = (char)(0xE0 | (c >> 12)); out[o++] = (char)(0x80 | ((c >> 6) & 0x3F)); out[o++] = (char)(0x80 | (c & 0x3F)); }
    }
    out[o] = 0;
    return out;
}

jint j_string_length(jref s) { return s ? ((StringObj *)s)->length : 0; }

jref j_class_name_string(const jclass *c) {
    jref s = j_string_from_utf8(c && c->name ? c->name : "null", -1);
    StringObj *so = (StringObj *)s;
    for (jint i = 0; i < so->length; i++) if (so->chars[i] == '/') so->chars[i] = '.';
    return s;
}

/* ---- interning of string literals ----------------------------------------- */
/* ldc "..." must return a stable reference per distinct literal. The literal's
 * C-string pointer is stable, so we cache keyed on that pointer. */
struct intern { const char *key; jref val; struct intern *next; };
static struct intern *g_intern = NULL;

/* The intern list nodes live in the arena, but this head pointer is a runtime
 * static -- a savestate layer must snapshot it too. Exposed as a void* slot. */
void **j_intern_head_slot(void) { return (void **)&g_intern; }

jref j_strlit(const char *utf8) {
    for (struct intern *it = g_intern; it; it = it->next)
        if (it->key == utf8) return it->val;
    jref s = j_string_from_utf8(utf8, -1);
    struct intern *it = (struct intern *)j_alloc(sizeof *it);
    it->key = utf8; it->val = s; it->next = g_intern; g_intern = it;
    return s;
}

/* ---- String.valueOf(Object) ------------------------------------------------ */
jref j_to_string(jref obj) {
    if (!obj) return j_strlit("null");
    if (obj->cls == &CLASS_java_lang_String) return obj;
    typedef jref (*tsfn)(jref);
    tsfn fn = (tsfn)j_vfind_opt(obj->cls, "toString", "()Ljava/lang/String;");
    jref r = fn ? fn(obj) : j_class_name_string(obj->cls);
    return r ? r : j_strlit("null");
}

/* ---- Double.toString / Float.toString --------------------------------------
 * The shortest decimal that reads back as the same value (at least two
 * significant digits, as Java 19+ specifies), laid out the Java way: plain
 * for 1e-3 <= |v| < 1e7, else d.dddE<n>. */
static void java_layout(char *out, size_t n, int neg, const char *digits, int exp10) {
    char d[40]; size_t k = strlen(digits);
    memcpy(d, digits, k + 1);
    while (k > 1 && d[k - 1] == '0') d[--k] = 0;      /* trailing zeros */
    char *o = out; size_t room = n;
#define PUT(c) do { if (room > 1) { *o++ = (c); room--; } } while (0)
    if (neg) PUT('-');
    if (exp10 >= -3 && exp10 < 7) {
        if (exp10 >= 0) {
            for (int i = 0; i <= exp10; i++) PUT(i < (int)k ? d[i] : '0');
            PUT('.');
            if ((int)k > exp10 + 1) for (size_t i = exp10 + 1; i < k; i++) PUT(d[i]);
            else PUT('0');
        } else {
            PUT('0'); PUT('.');
            for (int i = 0; i < -exp10 - 1; i++) PUT('0');
            for (size_t i = 0; i < k; i++) PUT(d[i]);
        }
        *o = 0;
    } else {
        PUT(d[0]); PUT('.');
        if (k > 1) for (size_t i = 1; i < k; i++) PUT(d[i]); else PUT('0');
        *o = 0;
        snprintf(o, room, "E%d", exp10);
    }
#undef PUT
}

static int special(char *out, size_t n, jdouble v) {
    if (v != v) { snprintf(out, n, "NaN"); return 1; }
    if (isinf(v)) { snprintf(out, n, v > 0 ? "Infinity" : "-Infinity"); return 1; }
    if (v == 0) { snprintf(out, n, signbit(v) ? "-0.0" : "0.0"); return 1; }
    return 0;
}

/* "%.*e" -> digits without the point, and the decimal exponent */
static void split_e(const char *buf, char *digits, int *exp10) {
    const char *p = buf;
    if (*p == '-') p++;
    int k = 0;
    for (; *p && *p != 'e' && *p != 'E'; p++) if (*p != '.') digits[k++] = *p;
    digits[k] = 0;
    *exp10 = atoi(p + 1);
}

void j_format_double(char *out, size_t n, jdouble v) {
    if (special(out, n, v)) return;
    char buf[48], digits[40]; int prec, e;
    for (prec = 1; prec < 17; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec - 1, v);
        if (strtod(buf, NULL) == v) break;
    }
    if (prec == 1) snprintf(buf, sizeof buf, "%.1e", v);
    else snprintf(buf, sizeof buf, "%.*e", prec - 1, v);
    split_e(buf, digits, &e);
    java_layout(out, n, v < 0, digits, e);
}

void j_format_float(char *out, size_t n, jfloat f) {
    if (special(out, n, (jdouble)f)) return;
    char buf[48], digits[40]; int prec, e;
    for (prec = 1; prec < 9; prec++) {
        snprintf(buf, sizeof buf, "%.*e", prec - 1, (jdouble)f);
        if (strtof(buf, NULL) == f) break;
    }
    if (prec == 1) snprintf(buf, sizeof buf, "%.1e", (jdouble)f);
    else snprintf(buf, sizeof buf, "%.*e", prec - 1, (jdouble)f);
    split_e(buf, digits, &e);
    java_layout(out, n, f < 0, digits, e);
}

/* ---- builders (StringBuffer, StringBuilder, concat) ----------------------- */
static void sb_ensure(StringBufferObj *b, jint need) {
    if (need <= b->cap) return;
    jint cap = b->cap ? b->cap : 16;
    while (cap < need) cap *= 2;
    jchar *nc = (jchar *)j_alloc((size_t)cap * sizeof(jchar));
    if (b->chars) memcpy(nc, b->chars, (size_t)b->length * sizeof(jchar));
    b->chars = nc; b->cap = cap;
}
static void sb_append_chars(StringBufferObj *b, const jchar *c, jint n) {
    sb_ensure(b, b->length + n);
    memcpy(b->chars + b->length, c, (size_t)n * sizeof(jchar));
    b->length += n;
}
static void sb_append_ascii(StringBufferObj *b, const char *s) {
    jint n = (jint)strlen(s);
    sb_ensure(b, b->length + n);
    for (jint i = 0; i < n; i++) b->chars[b->length + i] = (jchar)(unsigned char)s[i];
    b->length += n;
}
static void sb_append_str(StringBufferObj *b, jref s) {
    StringObj *so = (StringObj *)s;
    if (!so) { sb_append_ascii(b, "null"); return; }
    sb_append_chars(b, so->chars, so->length);
}

static const jclass CLASS_j_concat = { "jvmrecomp/Concat", &CLASS_java_lang_Object,
                                       sizeof(StringBufferObj), 0, 0, 0, 0, 0, 0, 0, 0 };
jref j_cat_begin(void) { return j_new(&CLASS_j_concat); }
void j_cat_utf8(jref sb, const char *u) {
    for (const unsigned char *p = (const unsigned char *)u; *p; p++)
        if (*p >= 0x80) { sb_append_str((StringBufferObj *)sb, j_string_from_utf8(u, -1)); return; }
    sb_append_ascii((StringBufferObj *)sb, u);
}
void j_cat_str(jref sb, jref s) { sb_append_str((StringBufferObj *)sb, s); }
void j_cat_obj(jref sb, jref o) {
    if (J_EXC) return;          /* an earlier toString() threw: stop calling */
    jref s = j_to_string(o);
    if (!J_EXC) sb_append_str((StringBufferObj *)sb, s);
}
void j_cat_I(jref sb, jint v) { char b[16]; snprintf(b, sizeof b, "%d", v); sb_append_ascii((StringBufferObj *)sb, b); }
void j_cat_J(jref sb, jlong v) { char b[24]; snprintf(b, sizeof b, "%lld", (long long)v); sb_append_ascii((StringBufferObj *)sb, b); }
void j_cat_Z(jref sb, jint v) { sb_append_ascii((StringBufferObj *)sb, v ? "true" : "false"); }
void j_cat_C(jref sb, jint v) { jchar c = (jchar)v; sb_append_chars((StringBufferObj *)sb, &c, 1); }
void j_cat_F(jref sb, jfloat v) { char b[48]; j_format_float(b, sizeof b, v); sb_append_ascii((StringBufferObj *)sb, b); }
void j_cat_D(jref sb, jdouble v) { char b[48]; j_format_double(b, sizeof b, v); sb_append_ascii((StringBufferObj *)sb, b); }
jref j_cat_end(jref sb) {
    StringBufferObj *b = (StringBufferObj *)sb;
    return J_EXC ? 0 : j_string_from_chars(b->chars, b->length);
}

/* ===========================================================================
 * java.lang.String
 * =========================================================================== */
void m_java_lang_String___init_____V(jref this_) {
    StringObj *s = (StringObj *)this_; s->length = 0; s->chars = (jchar *)j_alloc(sizeof(jchar));
}
void m_java_lang_String___init___aCII__V(jref this_, jref a0, jint off, jint len) {
    StringObj *s = (StringObj *)this_;
    s->length = len;
    s->chars = (jchar *)j_alloc((size_t)len * sizeof(jchar));
    jchar *src = (jchar *)J_ARRDATA(a0);
    memcpy(s->chars, src + off, (size_t)len * sizeof(jchar));
}
/* new String(byte[], off, len) -- decode the byte range as (modified) UTF-8 */
void m_java_lang_String___init___aBII__V(jref this_, jref a0, jint off, jint len) {
    StringObj *s = (StringObj *)this_;
    const char *src = (const char *)J_ARRDATA(a0) + off;
    StringObj *t = (StringObj *)j_string_from_utf8(src, len);
    s->length = t->length;
    s->chars = t->chars;     /* arena-allocated; safe to alias */
}
/* new String(byte[], off, len, charset) -- we always treat bytes as UTF-8. */
void m_java_lang_String___init___aBIILjava_lang_String__V(jref this_, jref a0, jint off, jint len, jref charset) {
    (void)charset;
    m_java_lang_String___init___aBII__V(this_, a0, off, len);
}
void m_java_lang_String___init___aC__V(jref this_, jref a0) {
    StringObj *s = (StringObj *)this_;
    ArrayObj *a = (ArrayObj *)a0;
    jint n = a ? a->length : 0;
    s->length = n;
    s->chars = (jchar *)j_alloc((size_t)(n > 0 ? n : 1) * sizeof(jchar));
    if (n) memcpy(s->chars, J_ARRDATA(a0), (size_t)n * sizeof(jchar));
}
static void string_from_builder(jref this_, jref sb) {
    StringObj *s = (StringObj *)this_;
    StringBufferObj *b = (StringBufferObj *)sb;
    jint n = b ? b->length : 0;
    s->length = n;
    s->chars = (jchar *)j_alloc((size_t)(n > 0 ? n : 1) * sizeof(jchar));
    if (n) memcpy(s->chars, b->chars, (size_t)n * sizeof(jchar));
}
void m_java_lang_String___init___Ljava_lang_StringBuffer__V(jref this_, jref sb) { string_from_builder(this_, sb); }
void m_java_lang_String___init___Ljava_lang_StringBuilder__V(jref this_, jref sb) { string_from_builder(this_, sb); }

jref m_java_lang_String__valueOf__I__Ljava_lang_String(jint v) {
    char b[16]; snprintf(b, sizeof b, "%d", v); return j_string_from_utf8(b, -1);
}
jref m_java_lang_String__valueOf__J__Ljava_lang_String(jlong v) {
    char b[24]; snprintf(b, sizeof b, "%lld", (long long)v); return j_string_from_utf8(b, -1);
}
jref m_java_lang_String__valueOf__Z__Ljava_lang_String(jint v) { return j_strlit(v ? "true" : "false"); }
jref m_java_lang_String__valueOf__F__Ljava_lang_String(jfloat v) {
    char b[48]; j_format_float(b, sizeof b, v); return j_string_from_utf8(b, -1);
}
jref m_java_lang_String__valueOf__D__Ljava_lang_String(jdouble v) {
    char b[48]; j_format_double(b, sizeof b, v); return j_string_from_utf8(b, -1);
}
jref m_java_lang_String__valueOf__Ljava_lang_Object__Ljava_lang_String(jref o) { return j_to_string(o); }
jref m_java_lang_String__valueOf__C__Ljava_lang_String(jint c) {
    jchar ch = (jchar)c;
    return j_string_from_chars(&ch, 1);
}
jref m_java_lang_String__toString____Ljava_lang_String(jref this_) { return this_; }

jint m_java_lang_String__indexOf__II__I(jref this_, jint ch, jint from) {
    StringObj *s = (StringObj *)this_;
    if (from < 0) from = 0;
    for (jint i = from; i < s->length; i++) if (s->chars[i] == (jchar)ch) return i;
    return -1;
}
jint m_java_lang_String__indexOf__I__I(jref this_, jint ch) {
    return m_java_lang_String__indexOf__II__I(this_, ch, 0);
}

jint m_java_lang_String__charAt__I__C(jref this_, jint i) {
    StringObj *s = (StringObj *)this_;
    if ((uint32_t)i >= (uint32_t)s->length) {
        char msg[64]; snprintf(msg, sizeof msg, "Index %d out of bounds for length %d", i, s->length);
        j_throw_class(&CLASS_java_lang_StringIndexOutOfBoundsException, msg);
        return 0;
    }
    return s->chars[i];
}

jint m_java_lang_String__length____I(jref this_) { return ((StringObj *)this_)->length; }
jint m_java_lang_String__isEmpty____Z(jref this_) { return ((StringObj *)this_)->length == 0; }

jint m_java_lang_String__hashCode____I(jref this_) {
    StringObj *s = (StringObj *)this_;
    if (!s->hash) {
        uint32_t h = 0;
        for (jint i = 0; i < s->length; i++) h = 31u * h + s->chars[i];
        s->hash = (jint)h;
    }
    return s->hash;
}

jint m_java_lang_String__equals__Ljava_lang_Object__Z(jref this_, jref a0) {
    if (this_ == a0) return 1;
    if (!a0 || a0->cls != &CLASS_java_lang_String) return 0;
    StringObj *x = (StringObj *)this_, *y = (StringObj *)a0;
    if (x->length != y->length) return 0;
    return memcmp(x->chars, y->chars, (size_t)x->length * sizeof(jchar)) == 0;
}

jint m_java_lang_String__compareTo__Ljava_lang_String__I(jref this_, jref a0) {
    StringObj *x = (StringObj *)this_, *y = (StringObj *)a0;
    jint n = x->length < y->length ? x->length : y->length;
    for (jint i = 0; i < n; i++)
        if (x->chars[i] != y->chars[i]) return (jint)x->chars[i] - (jint)y->chars[i];
    return x->length - y->length;
}

jint m_java_lang_String__lastIndexOf__I__I(jref this_, jint ch) {
    StringObj *s = (StringObj *)this_;
    for (jint i = s->length - 1; i >= 0; i--) if (s->chars[i] == (jchar)ch) return i;
    return -1;
}

jint m_java_lang_String__startsWith__Ljava_lang_String__Z(jref this_, jref a0) {
    StringObj *s = (StringObj *)this_, *p = (StringObj *)a0;
    if (p->length > s->length) return 0;
    return memcmp(s->chars, p->chars, (size_t)p->length * sizeof(jchar)) == 0;
}

jref m_java_lang_String__substring__II__Ljava_lang_String(jref this_, jint b, jint e) {
    StringObj *s = (StringObj *)this_;
    if (b < 0 || e > s->length || b > e) {
        char msg[80]; snprintf(msg, sizeof msg, "begin %d, end %d, length %d", b, e, s->length);
        j_throw_class(&CLASS_java_lang_StringIndexOutOfBoundsException, msg);
        return 0;
    }
    return j_string_from_chars(s->chars + b, e - b);
}

jref m_java_lang_String__substring__I__Ljava_lang_String(jref this_, jint b) {
    return m_java_lang_String__substring__II__Ljava_lang_String(
        this_, b, ((StringObj *)this_)->length);
}

jref m_java_lang_String__concat__Ljava_lang_String__Ljava_lang_String(jref this_, jref o) {
    jref sb = j_cat_begin(); j_cat_str(sb, this_); j_cat_str(sb, o); return j_cat_end(sb);
}

jref m_java_lang_String__replace__CC__Ljava_lang_String(jref this_, jint oldc, jint newc) {
    StringObj *s = (StringObj *)this_;
    jref r = j_string_from_chars(s->chars, s->length);
    StringObj *o = (StringObj *)r;
    for (jint i = 0; i < o->length; i++) if (o->chars[i] == (jchar)oldc) o->chars[i] = (jchar)newc;
    return r;
}

jref m_java_lang_String__toLowerCase____Ljava_lang_String(jref this_) {
    StringObj *s = (StringObj *)this_;
    jref r = j_string_from_chars(s->chars, s->length);
    StringObj *o = (StringObj *)r;
    for (jint i = 0; i < o->length; i++) { jchar c = o->chars[i]; if (c >= 'A' && c <= 'Z') o->chars[i] = c + 32; }
    return r;
}
jref m_java_lang_String__toUpperCase____Ljava_lang_String(jref this_) {
    StringObj *s = (StringObj *)this_;
    jref r = j_string_from_chars(s->chars, s->length);
    StringObj *o = (StringObj *)r;
    for (jint i = 0; i < o->length; i++) { jchar c = o->chars[i]; if (c >= 'a' && c <= 'z') o->chars[i] = c - 32; }
    return r;
}
jref m_java_lang_String__trim____Ljava_lang_String(jref this_) {
    StringObj *s = (StringObj *)this_;
    jint b = 0, e = s->length;
    while (b < e && s->chars[b] <= ' ') b++;
    while (e > b && s->chars[e - 1] <= ' ') e--;
    return j_string_from_chars(s->chars + b, e - b);
}

/* ===========================================================================
 * java.lang.StringBuffer / StringBuilder: one implementation, two names
 * =========================================================================== */
static void sb_init(jref this_, jint cap) {
    StringBufferObj *b = (StringBufferObj *)this_; b->length = 0; b->cap = 0; b->chars = 0;
    sb_ensure(b, cap > 0 ? cap : 16);
}
static jref sb_insert_chars(jref this_, jint idx, const jchar *c, jint n) {
    StringBufferObj *b = (StringBufferObj *)this_;
    if (idx < 0) idx = 0;
    if (idx > b->length) idx = b->length;
    sb_ensure(b, b->length + n);
    memmove(b->chars + idx + n, b->chars + idx, (size_t)(b->length - idx) * sizeof(jchar));
    memcpy(b->chars + idx, c, (size_t)n * sizeof(jchar));
    b->length += n;
    return this_;
}
static jref sb_insert_str(jref this_, jint i, jref s) {
    StringObj *so = (StringObj *)j_to_string(s);
    return sb_insert_chars(this_, i, so->chars, so->length);
}
static jref sb_delete_char_at(jref this_, jint i) {
    StringBufferObj *b = (StringBufferObj *)this_;
    if (i >= 0 && i < b->length) {
        memmove(b->chars + i, b->chars + i + 1, (size_t)(b->length - i - 1) * sizeof(jchar));
        b->length--;
    }
    return this_;
}
static jint sb_char_at(jref this_, jint i) {
    StringBufferObj *b = (StringBufferObj *)this_;
    if ((uint32_t)i >= (uint32_t)b->length) {
        j_throw_class(&CLASS_java_lang_StringIndexOutOfBoundsException, "index out of range");
        return 0;
    }
    return b->chars[i];
}
static void sb_set_length(jref this_, jint n) {
    StringBufferObj *b = (StringBufferObj *)this_;
    sb_ensure(b, n);
    if (n > b->length) memset(b->chars + b->length, 0, (size_t)(n - b->length) * sizeof(jchar));
    b->length = n;
}

#define SB_API(C, T)                                                                         \
void m_java_lang_##C##___init_____V(jref this_) { sb_init(this_, 16); }                      \
void m_java_lang_##C##___init___I__V(jref this_, jint cap) { sb_init(this_, cap); }          \
void m_java_lang_##C##___init___Ljava_lang_String__V(jref this_, jref s) {                   \
    sb_init(this_, 16); sb_append_str((StringBufferObj *)this_, s); }                          \
jref m_java_lang_##C##__append__Ljava_lang_String__Ljava_lang_##C(jref this_, jref s) {      \
    sb_append_str((StringBufferObj *)this_, s); return this_; }                                \
jref m_java_lang_##C##__append__Ljava_lang_Object__Ljava_lang_##C(jref this_, jref o) {      \
    jref s = j_to_string(o); if (!J_EXC) sb_append_str((StringBufferObj *)this_, s); return this_; } \
jref m_java_lang_##C##__append__C__Ljava_lang_##C(jref this_, jint c) { j_cat_C(this_, c); return this_; } \
jref m_java_lang_##C##__append__I__Ljava_lang_##C(jref this_, jint v) { j_cat_I(this_, v); return this_; } \
jref m_java_lang_##C##__append__J__Ljava_lang_##C(jref this_, jlong v) { j_cat_J(this_, v); return this_; } \
jref m_java_lang_##C##__append__Z__Ljava_lang_##C(jref this_, jint v) { j_cat_Z(this_, v); return this_; } \
jref m_java_lang_##C##__append__F__Ljava_lang_##C(jref this_, jfloat v) { j_cat_F(this_, v); return this_; } \
jref m_java_lang_##C##__append__D__Ljava_lang_##C(jref this_, jdouble v) { j_cat_D(this_, v); return this_; } \
jref m_java_lang_##C##__append__aC__Ljava_lang_##C(jref this_, jref arr) {                   \
    ArrayObj *a = (ArrayObj *)arr;                                                           \
    if (a) sb_append_chars((StringBufferObj *)this_, (jchar *)J_ARRDATA(arr), a->length);    \
    return this_; }                                                                          \
jref m_java_lang_##C##__deleteCharAt__I__Ljava_lang_##C(jref this_, jint i) { return sb_delete_char_at(this_, i); } \
jint m_java_lang_##C##__charAt__I__C(jref this_, jint i) { return sb_char_at(this_, i); }   \
jint m_java_lang_##C##__length____I(jref this_) { return ((StringBufferObj *)this_)->length; } \
void m_java_lang_##C##__setCharAt__IC__V(jref this_, jint i, jint c) {                       \
    StringBufferObj *b = (StringBufferObj *)this_;                                          \
    if ((uint32_t)i < (uint32_t)b->length) b->chars[i] = (jchar)c; }                         \
void m_java_lang_##C##__setLength__I__V(jref this_, jint n) { sb_set_length(this_, n); }    \
jref m_java_lang_##C##__toString____Ljava_lang_String(jref this_) {                          \
    StringBufferObj *b = (StringBufferObj *)this_;                                           \
    return j_string_from_chars(b->chars, b->length); }                                       \
jref m_java_lang_##C##__insert__IC__Ljava_lang_##C(jref this_, jint i, jint c) {             \
    jchar ch = (jchar)c; return sb_insert_chars(this_, i, &ch, 1); }                          \
jref m_java_lang_##C##__insert__ILjava_lang_String__Ljava_lang_##C(jref this_, jint i, jref s) { \
    return sb_insert_str(this_, i, s); }                                                     \
jref m_java_lang_##C##__insert__ILjava_lang_Object__Ljava_lang_##C(jref this_, jint i, jref o) { \
    return sb_insert_str(this_, i, o); }

SB_API(StringBuffer, StringBufferObj)
SB_API(StringBuilder, StringBufferObj)
