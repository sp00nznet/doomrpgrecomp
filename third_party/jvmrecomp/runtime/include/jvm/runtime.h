/*
 * runtime.h -- internal declarations shared by the jvmrecomp runtime and the
 * profiles built on it (e.g. doomrpgrecomp's J2ME). Generated code never sees
 * this; it sees jvm.h plus its generated header. Runtime objects (String,
 * arrays, boxes, ...) use real C structs here because only runtime code
 * touches their fields.
 */
#ifndef JVM_RUNTIME_H
#define JVM_RUNTIME_H

#include "jvm/jvm.h"
#include <stdlib.h>
#include <string.h>

/* ---- runtime object layouts ----------------------------------------------- */
typedef struct ArrayObj {
    jobject  hdr;
    jint     length;
    uint8_t  atype;     /* J_AT_* */
    uint8_t  elem_size; /* bytes per element */
    /* element storage immediately follows (allocated inline) */
} ArrayObj;

#define J_ARRDATA(a) ((void *)((ArrayObj *)(a) + 1))

typedef struct StringObj {
    jobject hdr;
    jint    length;
    jchar  *chars;      /* not NUL-terminated */
    jint    hash;       /* 0 = not computed yet */
} StringObj;

/* StringBuffer, StringBuilder and the concat builder share this layout */
typedef struct StringBufferObj {
    jobject hdr;
    jint    length;
    jint    cap;
    jchar  *chars;
} StringBufferObj;

typedef struct VectorObj {
    jobject hdr;
    jint    size;
    jint    cap;
    jref   *elems;
} VectorObj;

/* every primitive box (Integer, Long, Float, Double, Boolean, Character,
 * Short, Byte); the class says which member is live */
typedef struct BoxObj {
    jobject hdr;
    union { jint i; jlong j; jfloat f; jdouble d; } v;
} BoxObj;
typedef BoxObj IntegerObj;      /* old name, used by profiles */
#define J_BOX_INT(o) (((BoxObj *)(o))->v.i)

typedef struct RandomObj {
    jobject hdr;
    uint64_t seed;
} RandomObj;


/* a java.lang.Class instance wraps the jclass it represents */
typedef struct ClassObj { jobject hdr; const jclass *target; } ClassObj;

/* ---- core classes the runtime itself refers to ------------------------------ */
extern const jclass CLASS_java_lang_Object, CLASS_java_lang_Class,
    CLASS_java_lang_String, CLASS_java_lang_StringBuffer, CLASS_java_lang_StringBuilder,
    CLASS_java_lang_Integer, CLASS_java_lang_Long, CLASS_java_lang_Float,
    CLASS_java_lang_Double, CLASS_java_lang_Boolean, CLASS_java_lang_Character,
    CLASS_java_lang_Short, CLASS_java_lang_Byte, CLASS_java_lang_Enum,
    CLASS_java_lang_Thread, CLASS_java_lang_Runtime, CLASS_java_io_PrintStream,
    CLASS_java_lang_Throwable, CLASS_java_lang_Exception, CLASS_java_lang_RuntimeException,
    CLASS_java_lang_NullPointerException, CLASS_java_lang_ArithmeticException,
    CLASS_java_lang_ArrayIndexOutOfBoundsException, CLASS_java_lang_StringIndexOutOfBoundsException,
    CLASS_java_lang_ClassCastException, CLASS_java_lang_NegativeArraySizeException,
    CLASS_java_lang_ArrayStoreException, CLASS_java_lang_AbstractMethodError,
    CLASS_java_lang_IllegalArgumentException, CLASS_java_lang_CloneNotSupportedException,
    CLASS_java_lang_NumberFormatException, CLASS_java_io_IOException;
extern const jclass CLASS_array_boolean, CLASS_array_byte, CLASS_array_char,
    CLASS_array_short, CLASS_array_int, CLASS_array_long, CLASS_array_float,
    CLASS_array_double, CLASS_array_ref;

void  *j_vfind_opt(const jclass *cls, const char *name, const char *desc);
jref   j_to_string(jref obj);             /* String.valueOf(obj); may leave an exception */
int    j_is_subclass(const jclass *c, const jclass *type);

/* ---- string helpers -------------------------------------------------------- */
jref   j_string_from_chars(const jchar *chars, jint len);
jref   j_string_from_utf8(const char *utf8, int len /* -1 = strlen */);
char  *j_string_to_cstr(jref s);          /* malloc'd UTF-8, caller frees */
jint   j_string_length(jref s);
jref   j_class_name_string(const jclass *c);   /* Class.getName(): dots, not slashes */
void   j_format_double(char *out, size_t n, jdouble v);   /* Double.toString */
void   j_format_float(char *out, size_t n, jfloat v);     /* Float.toString */

/* ---- exception throwing shortcuts ----------------------------------------- */
#define J_NPE()     j_throw_npe()
#define J_AIOOBE(i) j_throw_class(&CLASS_java_lang_ArrayIndexOutOfBoundsException, "Index out of bounds")

/* ---- host hooks: set by the profile/host, all optional -------------------- */
extern void (*j_on_idle)(int ms);           /* Thread.sleep/yield, Object.wait */
extern void (*j_on_fatal)(const char *msg); /* last words before abort() */
extern jref (*j_on_resource)(const char *name);     /* Class.getResourceAsStream: an InputStream or 0 */
extern jref (*j_on_property)(const char *key);      /* System.getProperty: a String or 0 */
void   j_fatal(const char *msg);            /* print, call j_on_fatal, abort */

/* ---- startup -------------------------------------------------------------- */
void   j_runtime_init(void);                /* System.out/err; call before lifted code */
jref   j_make_class_object(const jclass *target);   /* java.lang.Class */

#endif /* JVM_RUNTIME_H */
