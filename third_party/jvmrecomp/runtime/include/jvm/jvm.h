/*
 * jvm.h -- the contract between lifted code and the jvmrecomp runtime.
 *
 *  - Every Java object is a heap block beginning with a `jobject` header (a
 *    pointer to its `jclass` metadata). Instance fields live at byte offsets
 *    past the header; field access is offset-based (the J_x accessor macros),
 *    so the runtime and generated code never share a struct layout. A lifted
 *    class's fields start at J_BASE_<superclass>: for a lifted superclass the
 *    generated header defines it, for a runtime class this header (java.*)
 *    or the profile's header (e.g. J2ME's MIDlet) does.
 *
 *  - Virtual calls search the class chain (j_vfind), then the interfaces'
 *    default methods. Calls through a lifted interface use an itable built on
 *    first use per (class, interface) (j_itable).
 *
 *  - Exceptions: one pending-exception slot per thread (J_EXC). A throw sets
 *    it and returns; generated code tests it after every call that can throw
 *    and jumps to the matching handler, or returns with it still pending.
 *    No setjmp: locals survive, and a try costs nothing until a throw.
 *
 * Profiles (platform APIs that aren't java.*, e.g. J2ME) live in the user
 * project; the lifter's --profile hook adds their header to the generated one.
 */
#ifndef JVM_JVM_H
#define JVM_JVM_H

#include <stdint.h>
#include <stddef.h>

/* ---- primitive types (JVM computational types) ---------------------------- */
typedef int32_t  jint;
typedef int64_t  jlong;
typedef float    jfloat;
typedef double   jdouble;
typedef int8_t   jbyte;
typedef uint16_t jchar;
typedef int16_t  jshort;
typedef int32_t  jbool;     /* booleans are ints on the operand stack */

typedef struct jobject jobject;
typedef jobject *jref;      /* a reference is a pointer to an object header */

#if defined(_MSC_VER)
#define J_TLS __declspec(thread)
#else
#define J_TLS _Thread_local
#endif

#if defined(__GNUC__) || defined(__clang__)
#define J_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define J_UNLIKELY(x) (x)
#endif

/* ---- class metadata -------------------------------------------------------- */
typedef struct jmethod {
    const char *name;
    const char *desc;
    void       *fn;         /* cast to the concrete signature at the call site */
} jmethod;

typedef struct jimethod {   /* one itable slot of an interface */
    const char *name;
    const char *desc;
} jimethod;

typedef struct jclass {
    const char            *name;        /* internal name, e.g. "k" or "java/lang/Object" */
    const struct jclass   *super;       /* NULL for java/lang/Object and interfaces */
    uint32_t               instance_size;
    const jmethod         *methods;     /* declared instance methods (and defaults) */
    uint32_t               num_methods;
    const struct jclass *const *interfaces;   /* direct superinterfaces */
    uint32_t               num_interfaces;
    const struct jclass   *element;     /* component class if this is an array type */
    uint8_t                prim;        /* nonzero => primitive-array tag (see J_AT_*) */
    const jimethod        *imethods;    /* interfaces: itable layout (own + inherited) */
    uint32_t               num_imethods;
} jclass;

struct jobject {
    const jclass *cls;
};

/* primitive array element tags (match JVMS newarray atype where convenient) */
enum { J_AT_REF = 0, J_AT_Z = 4, J_AT_C = 5, J_AT_F = 6, J_AT_D = 7,
       J_AT_B = 8, J_AT_S = 9, J_AT_I = 10, J_AT_J = 11 };

/* ---- runtime objects a lifted class may extend ------------------------------ */
typedef struct ThrowableObj {
    jobject hdr;
    jref    message;    /* a String or null */
    jref    cause;
} ThrowableObj;

typedef struct EnumObj {
    jobject hdr;
    jref    name;
    jint    ordinal;
} EnumObj;

typedef struct ThreadObj {
    jobject hdr;
    jref    runnable;
} ThreadObj;

#define J_BASE_java_lang_Object     ((uint32_t)sizeof(jobject))
#define J_BASE_java_lang_Thread     ((uint32_t)sizeof(ThreadObj))
#define J_BASE_java_lang_Record     ((uint32_t)sizeof(jobject))
#define J_BASE_java_lang_Number     ((uint32_t)sizeof(jobject))
#define J_BASE_java_lang_Enum       ((uint32_t)sizeof(EnumObj))
#define J_BASE_java_lang_Throwable  ((uint32_t)sizeof(ThrowableObj))
#define J_BASE_java_lang_Exception  J_BASE_java_lang_Throwable
#define J_BASE_java_lang_Error      J_BASE_java_lang_Throwable
#define J_BASE_java_lang_RuntimeException J_BASE_java_lang_Throwable
#define J_BASE_java_lang_IllegalArgumentException J_BASE_java_lang_Throwable
#define J_BASE_java_lang_IllegalStateException J_BASE_java_lang_Throwable
#define J_BASE_java_lang_UnsupportedOperationException J_BASE_java_lang_Throwable
#define J_BASE_java_io_IOException  J_BASE_java_lang_Throwable

/* ---- allocation ------------------------------------------------------------ */
jref  j_new(const jclass *cls);                 /* zeroed instance */
void *j_alloc(size_t n);                         /* zeroed raw bytes (GC-managed later) */

/* ---- field access (offset-based) ------------------------------------------- */
#define J_REF(o, off)  (*(jref    *)((char *)(o) + (off)))
#define J_I(o, off)    (*(jint    *)((char *)(o) + (off)))
#define J_J(o, off)    (*(jlong   *)((char *)(o) + (off)))
#define J_F(o, off)    (*(jfloat  *)((char *)(o) + (off)))
#define J_D(o, off)    (*(jdouble *)((char *)(o) + (off)))
#define J_B(o, off)    (*(jbyte   *)((char *)(o) + (off)))
#define J_C(o, off)    (*(jchar   *)((char *)(o) + (off)))
#define J_S(o, off)    (*(jshort  *)((char *)(o) + (off)))
#define J_Z(o, off)    (*(jbyte   *)((char *)(o) + (off)))

/* ---- exceptions: the per-thread pending slot ---------------------------------- */
typedef struct jthread_state {
    jref exc;           /* pending exception, or NULL */
} jthread_state;
extern J_TLS jthread_state j_thr;
#define J_EXC (j_thr.exc)

void  j_throw(jref ex);                          /* set pending (null -> NPE) */
void  j_throw_class(const jclass *cls, const char *msg);
jref  j_new_exception(const jclass *cls, const char *msg);
void  j_throw_npe(void);
void  j_uncaught(void);                          /* report J_EXC at a thread's top; aborts */
void  j_uncaught_report(void);                   /* same, without aborting (main returns 1) */

/* ---- dispatch / type checks ------------------------------------------------ */
void *j_vfind(const jclass *cls, const char *name, const char *desc);  /* aborts if missing */
void *j_vfind_o(jref obj, const char *name, const char *desc); /* NULL + NPE pending if obj null */
void **j_itable(jref obj, const jclass *iface);  /* NULL + NPE pending if obj null */
jint  j_instanceof(jref obj, const jclass *type);   /* 0/1, null-safe */
jref  j_checkcast(jref obj, const jclass *type);     /* returns obj; CCE pending on failure */

/* ---- arrays ---------------------------------------------------------------- */
jref  j_newarray(uint8_t atype, jint len);           /* primitive array */
jref  j_anewarray(const jclass *elem, jint len);     /* reference array */
jref  j_multianewarray(const jclass *cls, jint dims, const jint *counts);
jint  j_arraylength(jref a);
/* element accessors: NULL (with NPE/AIOOBE pending) when the access is bad */
jref *j_aref(jref a, jint i);
jint  *j_iarr(jref a, jint i);
jlong *j_jarr(jref a, jint i);
jbyte *j_barr(jref a, jint i);   /* also boolean[] */
jchar *j_carr(jref a, jint i);
jshort*j_sarr(jref a, jint i);
jfloat*j_farr(jref a, jint i);
jdouble*j_darr(jref a, jint i);

/* ---- strings --------------------------------------------------------------- */
jref  j_strlit(const char *utf8);   /* interned by literal pointer identity */
jref  j_class_object(const jclass *cls);   /* ldc Class */

/* string concatenation (lowered StringConcatFactory); j_cat_end may leave an
 * exception pending (a toString() that threw) */
jref  j_cat_begin(void);
void  j_cat_utf8(jref sb, const char *utf8);
void  j_cat_str(jref sb, jref s);          /* String or null */
void  j_cat_obj(jref sb, jref o);          /* String.valueOf(Object) */
void  j_cat_I(jref sb, jint v);
void  j_cat_J(jref sb, jlong v);
void  j_cat_Z(jref sb, jint v);
void  j_cat_C(jref sb, jint v);
void  j_cat_F(jref sb, jfloat v);
void  j_cat_D(jref sb, jdouble v);
jref  j_cat_end(jref sb);

/* ---- boxing (lambda adaptation) -------------------------------------------- */
jref  j_box_I(jint v);  jref j_box_J(jlong v);  jref j_box_F(jfloat v);
jref  j_box_D(jdouble v); jref j_box_Z(jint v); jref j_box_C(jint v);
jref  j_box_S(jint v);  jref j_box_B(jint v);
/* unbox with widening; NPE pending on null, CCE on a non-box */
jint  j_unbox_I(jref o); jlong j_unbox_J(jref o); jfloat j_unbox_F(jref o);
jdouble j_unbox_D(jref o); jint j_unbox_Z(jref o); jint j_unbox_C(jref o);
jint  j_unbox_S(jref o); jint j_unbox_B(jref o);

/* ---- lowered ObjectMethods / SwitchBootstraps helpers ------------------------ */
jint  j_hashcode(jref o);                  /* o == null ? 0 : o.hashCode() */
jint  j_equals(jref a, jref b);            /* Objects.equals(a, b) */
jint  j_hash_J(jlong v);
jint  j_hash_F(jfloat v);
jint  j_hash_D(jdouble v);
jint  j_feq(jfloat a, jfloat b);           /* Float.compare(a, b) == 0 */
jint  j_deq(jdouble a, jdouble b);         /* Double.compare(a, b) == 0 */
jint  j_str_eq_utf8(jref o, const char *utf8);   /* o is a String equal to utf8 */
jint  j_enum_is(jref o, const char *name);       /* o is an enum constant named name */
jint  j_int_label(jref o, jint v);         /* o is an Integer/Character/Short/Byte == v */

/* ---- arithmetic helpers that must trap or have defined semantics ----------- */
jint  j_idiv(jint a, jint b);
jint  j_irem(jint a, jint b);
jlong j_ldiv(jlong a, jlong b);
jlong j_lrem(jlong a, jlong b);
jint  j_lcmp(jlong a, jlong b);
jint  j_fcmpl(jfloat a, jfloat b);
jint  j_fcmpg(jfloat a, jfloat b);
jint  j_dcmpl(jdouble a, jdouble b);
jint  j_dcmpg(jdouble a, jdouble b);
jint  j_f2i(jfloat v);  jlong j_f2l(jfloat v);
jint  j_d2i(jdouble v); jlong j_d2l(jdouble v);
jdouble j_drem(jdouble a, jdouble b);

/* ---- one-time static initialization --------------------------------------- */
void  j_init_all(void);              /* generated */

#endif /* JVM_JVM_H */
