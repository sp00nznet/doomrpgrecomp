/*
 * class_meta.c -- jclass metadata and method tables for the runtime's own
 * classes (java.lang, java.io.PrintStream, java.util.Vector/Random) and the
 * array classes. Tables list the methods reached by invokevirtual /
 * invokeinterface (j_vfind); static and <init> calls bind directly.
 *
 * Exception classes carry the real super chain so catch dispatch (which
 * tests j_instanceof against the catch type) matches Java.
 *
 * The lifter reads this file (and a profile's runtime sources) to learn
 * which classes and methods the runtime defines: keep one CLASS/CLASS0/
 * IFACE/ARRCLASS per class.
 */
#include "jvm/runtime.h"

/* Functions in jlang.c / strings.c; the tables only take their addresses. */
#define D(f) extern void f(void);
D(m_java_lang_Object__getClass____Ljava_lang_Class)
D(m_java_lang_Object__equals__Ljava_lang_Object__Z)
D(m_java_lang_Object__hashCode____I)
D(m_java_lang_Object__toString____Ljava_lang_String)
D(m_java_lang_Object__clone____Ljava_lang_Object)
D(m_java_lang_Object__wait____V)
D(m_java_lang_Object__wait__J__V)
D(m_java_lang_Object__notify____V)
D(m_java_lang_Object__notifyAll____V)
D(m_java_lang_Class__getName____Ljava_lang_String)
D(m_java_lang_Class__getSimpleName____Ljava_lang_String)
D(m_java_lang_Class__isInstance__Ljava_lang_Object__Z)
D(m_java_lang_Class__desiredAssertionStatus____Z)
D(m_java_lang_Class__toString____Ljava_lang_String)
D(m_java_lang_Class__getResourceAsStream__Ljava_lang_String__Ljava_io_InputStream)
D(m_java_lang_String__charAt__I__C)
D(m_java_lang_String__length____I)
D(m_java_lang_String__isEmpty____Z)
D(m_java_lang_String__hashCode____I)
D(m_java_lang_String__equals__Ljava_lang_Object__Z)
D(m_java_lang_String__compareTo__Ljava_lang_String__I)
D(m_java_lang_String__indexOf__I__I)
D(m_java_lang_String__indexOf__II__I)
D(m_java_lang_String__lastIndexOf__I__I)
D(m_java_lang_String__startsWith__Ljava_lang_String__Z)
D(m_java_lang_String__substring__I__Ljava_lang_String)
D(m_java_lang_String__substring__II__Ljava_lang_String)
D(m_java_lang_String__concat__Ljava_lang_String__Ljava_lang_String)
D(m_java_lang_String__replace__CC__Ljava_lang_String)
D(m_java_lang_String__toLowerCase____Ljava_lang_String)
D(m_java_lang_String__toUpperCase____Ljava_lang_String)
D(m_java_lang_String__trim____Ljava_lang_String)
D(m_java_lang_String__toString____Ljava_lang_String)
D(m_java_lang_Number__intValue____I)
D(m_java_lang_Number__longValue____J)
D(m_java_lang_Number__floatValue____F)
D(m_java_lang_Number__doubleValue____D)
D(m_java_lang_Number__hashCode____I)
D(m_java_lang_Number__equals__Ljava_lang_Object__Z)
D(m_java_lang_Number__toString____Ljava_lang_String)
D(m_java_lang_Short__shortValue____S)
D(m_java_lang_Byte__byteValue____B)
D(m_java_lang_Boolean__booleanValue____Z)
D(m_java_lang_Character__charValue____C)
D(m_java_lang_Runtime__freeMemory____J)
D(m_java_lang_Runtime__totalMemory____J)
D(m_java_lang_Thread__start____V)
D(m_java_lang_Thread__run____V)
D(m_java_lang_Thread__setPriority__I__V)
D(m_java_lang_Thread__join____V)
D(m_java_util_Random__nextInt____I)
D(m_java_util_Vector__addElement__Ljava_lang_Object__V)
D(m_java_util_Vector__elementAt__I__Ljava_lang_Object)
D(m_java_util_Vector__size____I)
D(m_java_lang_Throwable__toString____Ljava_lang_String)
D(m_java_lang_Throwable__getMessage____Ljava_lang_String)
D(m_java_lang_Throwable__getLocalizedMessage____Ljava_lang_String)
D(m_java_lang_Throwable__getCause____Ljava_lang_Throwable)
D(m_java_lang_Throwable__initCause__Ljava_lang_Throwable__Ljava_lang_Throwable)
D(m_java_lang_Throwable__fillInStackTrace____Ljava_lang_Throwable)
D(m_java_lang_Throwable__addSuppressed__Ljava_lang_Throwable__V)
D(m_java_lang_Throwable__printStackTrace____V)
D(m_java_lang_Enum__name____Ljava_lang_String)
D(m_java_lang_Enum__toString____Ljava_lang_String)
D(m_java_lang_Enum__ordinal____I)
D(m_java_lang_Enum__compareTo__Ljava_lang_Enum__I)
D(m_java_io_PrintStream__println__Ljava_lang_String__V)
D(m_java_io_PrintStream__print__Ljava_lang_String__V)
D(m_java_io_PrintStream__println__Ljava_lang_Object__V)
D(m_java_io_PrintStream__print__Ljava_lang_Object__V)
D(m_java_io_PrintStream__println____V)
D(m_java_io_PrintStream__println__I__V)
D(m_java_io_PrintStream__print__I__V)
D(m_java_io_PrintStream__println__J__V)
D(m_java_io_PrintStream__print__J__V)
D(m_java_io_PrintStream__println__Z__V)
D(m_java_io_PrintStream__print__Z__V)
D(m_java_io_PrintStream__println__C__V)
D(m_java_io_PrintStream__print__C__V)
D(m_java_io_PrintStream__println__F__V)
D(m_java_io_PrintStream__print__F__V)
D(m_java_io_PrintStream__println__D__V)
D(m_java_io_PrintStream__print__D__V)
D(m_java_io_PrintStream__flush____V)
#undef D

#define M(n, d, f) { n, d, (void *)&f }
#define CLASS(sym, nm, sup, sz, tbl) \
    const jclass sym = { nm, sup, (uint32_t)(sz), tbl, \
        (uint32_t)(sizeof(tbl) / sizeof((tbl)[0])), 0, 0, 0, 0, 0, 0 }
#define CLASS0(sym, nm, sup, sz) \
    const jclass sym = { nm, sup, (uint32_t)(sz), 0, 0, 0, 0, 0, 0, 0, 0 }
#define IFACE(sym, nm) \
    const jclass sym = { nm, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 }

/* ===== java.lang.Object ==================================================== */
static const jmethod T_Object[] = {
    M("getClass", "()Ljava/lang/Class;", m_java_lang_Object__getClass____Ljava_lang_Class),
    M("equals", "(Ljava/lang/Object;)Z", m_java_lang_Object__equals__Ljava_lang_Object__Z),
    M("hashCode", "()I", m_java_lang_Object__hashCode____I),
    M("toString", "()Ljava/lang/String;", m_java_lang_Object__toString____Ljava_lang_String),
    M("clone", "()Ljava/lang/Object;", m_java_lang_Object__clone____Ljava_lang_Object),
    M("wait", "()V", m_java_lang_Object__wait____V),
    M("wait", "(J)V", m_java_lang_Object__wait__J__V),
    M("notify", "()V", m_java_lang_Object__notify____V),
    M("notifyAll", "()V", m_java_lang_Object__notifyAll____V),
};
CLASS(CLASS_java_lang_Object, "java/lang/Object", 0, sizeof(jobject), T_Object);

/* ===== interfaces the runtime knows ========================================= */
IFACE(CLASS_java_lang_Runnable, "java/lang/Runnable");
IFACE(CLASS_java_lang_Comparable, "java/lang/Comparable");
IFACE(CLASS_java_lang_CharSequence, "java/lang/CharSequence");
IFACE(CLASS_java_lang_Cloneable, "java/lang/Cloneable");
IFACE(CLASS_java_lang_AutoCloseable, "java/lang/AutoCloseable");
IFACE(CLASS_java_io_Serializable, "java/io/Serializable");

/* ===== java.lang.Class ===================================================== */
static const jmethod T_Class[] = {
    M("getName", "()Ljava/lang/String;", m_java_lang_Class__getName____Ljava_lang_String),
    M("getSimpleName", "()Ljava/lang/String;", m_java_lang_Class__getSimpleName____Ljava_lang_String),
    M("isInstance", "(Ljava/lang/Object;)Z", m_java_lang_Class__isInstance__Ljava_lang_Object__Z),
    M("desiredAssertionStatus", "()Z", m_java_lang_Class__desiredAssertionStatus____Z),
    M("toString", "()Ljava/lang/String;", m_java_lang_Class__toString____Ljava_lang_String),
    M("getResourceAsStream", "(Ljava/lang/String;)Ljava/io/InputStream;",
      m_java_lang_Class__getResourceAsStream__Ljava_lang_String__Ljava_io_InputStream),
};
CLASS(CLASS_java_lang_Class, "java/lang/Class", &CLASS_java_lang_Object, sizeof(ClassObj), T_Class);

/* ===== java.lang.String ==================================================== */
static const jmethod T_String[] = {
    M("charAt", "(I)C", m_java_lang_String__charAt__I__C),
    M("length", "()I", m_java_lang_String__length____I),
    M("isEmpty", "()Z", m_java_lang_String__isEmpty____Z),
    M("hashCode", "()I", m_java_lang_String__hashCode____I),
    M("equals", "(Ljava/lang/Object;)Z", m_java_lang_String__equals__Ljava_lang_Object__Z),
    M("compareTo", "(Ljava/lang/String;)I", m_java_lang_String__compareTo__Ljava_lang_String__I),
    M("indexOf", "(I)I", m_java_lang_String__indexOf__I__I),
    M("indexOf", "(II)I", m_java_lang_String__indexOf__II__I),
    M("lastIndexOf", "(I)I", m_java_lang_String__lastIndexOf__I__I),
    M("startsWith", "(Ljava/lang/String;)Z", m_java_lang_String__startsWith__Ljava_lang_String__Z),
    M("substring", "(I)Ljava/lang/String;", m_java_lang_String__substring__I__Ljava_lang_String),
    M("substring", "(II)Ljava/lang/String;", m_java_lang_String__substring__II__Ljava_lang_String),
    M("concat", "(Ljava/lang/String;)Ljava/lang/String;", m_java_lang_String__concat__Ljava_lang_String__Ljava_lang_String),
    M("replace", "(CC)Ljava/lang/String;", m_java_lang_String__replace__CC__Ljava_lang_String),
    M("toLowerCase", "()Ljava/lang/String;", m_java_lang_String__toLowerCase____Ljava_lang_String),
    M("toUpperCase", "()Ljava/lang/String;", m_java_lang_String__toUpperCase____Ljava_lang_String),
    M("trim", "()Ljava/lang/String;", m_java_lang_String__trim____Ljava_lang_String),
    M("toString", "()Ljava/lang/String;", m_java_lang_String__toString____Ljava_lang_String),
};
CLASS(CLASS_java_lang_String, "java/lang/String", &CLASS_java_lang_Object, sizeof(StringObj), T_String);

/* ===== StringBuffer / StringBuilder ========================================= */
#define SB_TABLE(T, C)                                                                         \
D2(C, append__Ljava_lang_String__Ljava_lang_##C) D2(C, append__Ljava_lang_Object__Ljava_lang_##C) \
D2(C, append__C__Ljava_lang_##C) D2(C, append__I__Ljava_lang_##C) D2(C, append__J__Ljava_lang_##C) \
D2(C, append__Z__Ljava_lang_##C) D2(C, append__F__Ljava_lang_##C) D2(C, append__D__Ljava_lang_##C) \
D2(C, append__aC__Ljava_lang_##C) D2(C, deleteCharAt__I__Ljava_lang_##C) D2(C, charAt__I__C)     \
D2(C, length____I) D2(C, setCharAt__IC__V) D2(C, setLength__I__V) D2(C, toString____Ljava_lang_String) \
D2(C, insert__IC__Ljava_lang_##C) D2(C, insert__ILjava_lang_String__Ljava_lang_##C)              \
D2(C, insert__ILjava_lang_Object__Ljava_lang_##C)                                                \
static const jmethod T[] = {                                                                     \
    M("append", "(Ljava/lang/String;)Ljava/lang/" #C ";", m_java_lang_##C##__append__Ljava_lang_String__Ljava_lang_##C), \
    M("append", "(Ljava/lang/Object;)Ljava/lang/" #C ";", m_java_lang_##C##__append__Ljava_lang_Object__Ljava_lang_##C), \
    M("append", "(C)Ljava/lang/" #C ";", m_java_lang_##C##__append__C__Ljava_lang_##C),         \
    M("append", "(I)Ljava/lang/" #C ";", m_java_lang_##C##__append__I__Ljava_lang_##C),         \
    M("append", "(J)Ljava/lang/" #C ";", m_java_lang_##C##__append__J__Ljava_lang_##C),         \
    M("append", "(Z)Ljava/lang/" #C ";", m_java_lang_##C##__append__Z__Ljava_lang_##C),         \
    M("append", "(F)Ljava/lang/" #C ";", m_java_lang_##C##__append__F__Ljava_lang_##C),         \
    M("append", "(D)Ljava/lang/" #C ";", m_java_lang_##C##__append__D__Ljava_lang_##C),         \
    M("append", "([C)Ljava/lang/" #C ";", m_java_lang_##C##__append__aC__Ljava_lang_##C),       \
    M("deleteCharAt", "(I)Ljava/lang/" #C ";", m_java_lang_##C##__deleteCharAt__I__Ljava_lang_##C), \
    M("charAt", "(I)C", m_java_lang_##C##__charAt__I__C),                                       \
    M("length", "()I", m_java_lang_##C##__length____I),                                         \
    M("setCharAt", "(IC)V", m_java_lang_##C##__setCharAt__IC__V),                               \
    M("setLength", "(I)V", m_java_lang_##C##__setLength__I__V),                                 \
    M("toString", "()Ljava/lang/String;", m_java_lang_##C##__toString____Ljava_lang_String),    \
    M("insert", "(IC)Ljava/lang/" #C ";", m_java_lang_##C##__insert__IC__Ljava_lang_##C),       \
    M("insert", "(ILjava/lang/String;)Ljava/lang/" #C ";", m_java_lang_##C##__insert__ILjava_lang_String__Ljava_lang_##C), \
    M("insert", "(ILjava/lang/Object;)Ljava/lang/" #C ";", m_java_lang_##C##__insert__ILjava_lang_Object__Ljava_lang_##C), \
};
#define D2(C, rest) extern void m_java_lang_##C##__##rest(void);
SB_TABLE(T_StringBuffer, StringBuffer)
SB_TABLE(T_StringBuilder, StringBuilder)
#undef D2
CLASS(CLASS_java_lang_StringBuffer, "java/lang/StringBuffer", &CLASS_java_lang_Object, sizeof(StringBufferObj), T_StringBuffer);
CLASS(CLASS_java_lang_StringBuilder, "java/lang/StringBuilder", &CLASS_java_lang_Object, sizeof(StringBufferObj), T_StringBuilder);

/* ===== boxes: one table serves every numeric box ============================ */
static const jmethod T_Box[] = {
    M("intValue", "()I", m_java_lang_Number__intValue____I),
    M("longValue", "()J", m_java_lang_Number__longValue____J),
    M("floatValue", "()F", m_java_lang_Number__floatValue____F),
    M("doubleValue", "()D", m_java_lang_Number__doubleValue____D),
    M("shortValue", "()S", m_java_lang_Short__shortValue____S),
    M("byteValue", "()B", m_java_lang_Byte__byteValue____B),
    M("booleanValue", "()Z", m_java_lang_Boolean__booleanValue____Z),
    M("charValue", "()C", m_java_lang_Character__charValue____C),
    M("hashCode", "()I", m_java_lang_Number__hashCode____I),
    M("equals", "(Ljava/lang/Object;)Z", m_java_lang_Number__equals__Ljava_lang_Object__Z),
    M("toString", "()Ljava/lang/String;", m_java_lang_Number__toString____Ljava_lang_String),
};
CLASS0(CLASS_java_lang_Number, "java/lang/Number", &CLASS_java_lang_Object, sizeof(jobject));
CLASS(CLASS_java_lang_Integer, "java/lang/Integer", &CLASS_java_lang_Number, sizeof(BoxObj), T_Box);
CLASS(CLASS_java_lang_Long, "java/lang/Long", &CLASS_java_lang_Number, sizeof(BoxObj), T_Box);
CLASS(CLASS_java_lang_Float, "java/lang/Float", &CLASS_java_lang_Number, sizeof(BoxObj), T_Box);
CLASS(CLASS_java_lang_Double, "java/lang/Double", &CLASS_java_lang_Number, sizeof(BoxObj), T_Box);
CLASS(CLASS_java_lang_Short, "java/lang/Short", &CLASS_java_lang_Number, sizeof(BoxObj), T_Box);
CLASS(CLASS_java_lang_Byte, "java/lang/Byte", &CLASS_java_lang_Number, sizeof(BoxObj), T_Box);
CLASS(CLASS_java_lang_Boolean, "java/lang/Boolean", &CLASS_java_lang_Object, sizeof(BoxObj), T_Box);
CLASS(CLASS_java_lang_Character, "java/lang/Character", &CLASS_java_lang_Object, sizeof(BoxObj), T_Box);

/* ===== misc java.lang ======================================================= */
static const jmethod T_Runtime[] = {
    M("freeMemory", "()J", m_java_lang_Runtime__freeMemory____J),
    M("totalMemory", "()J", m_java_lang_Runtime__totalMemory____J),
};
CLASS(CLASS_java_lang_Runtime, "java/lang/Runtime", &CLASS_java_lang_Object, sizeof(jobject), T_Runtime);

static const jmethod T_Thread[] = {
    M("start", "()V", m_java_lang_Thread__start____V),
    M("run", "()V", m_java_lang_Thread__run____V),
    M("setPriority", "(I)V", m_java_lang_Thread__setPriority__I__V),
    M("join", "()V", m_java_lang_Thread__join____V),
};
CLASS(CLASS_java_lang_Thread, "java/lang/Thread", &CLASS_java_lang_Object, sizeof(ThreadObj), T_Thread);

static const jmethod T_Enum[] = {
    M("name", "()Ljava/lang/String;", m_java_lang_Enum__name____Ljava_lang_String),
    M("toString", "()Ljava/lang/String;", m_java_lang_Enum__toString____Ljava_lang_String),
    M("ordinal", "()I", m_java_lang_Enum__ordinal____I),
    M("compareTo", "(Ljava/lang/Enum;)I", m_java_lang_Enum__compareTo__Ljava_lang_Enum__I),
    M("compareTo", "(Ljava/lang/Object;)I", m_java_lang_Enum__compareTo__Ljava_lang_Enum__I),
};
CLASS(CLASS_java_lang_Enum, "java/lang/Enum", &CLASS_java_lang_Object, sizeof(EnumObj), T_Enum);
CLASS0(CLASS_java_lang_Record, "java/lang/Record", &CLASS_java_lang_Object, sizeof(jobject));
CLASS0(CLASS_java_util_Objects, "java/util/Objects", &CLASS_java_lang_Object, sizeof(jobject));
CLASS0(CLASS_java_lang_Math, "java/lang/Math", &CLASS_java_lang_Object, sizeof(jobject));
CLASS0(CLASS_java_lang_System, "java/lang/System", &CLASS_java_lang_Object, sizeof(jobject));

/* ===== java.util ============================================================ */
static const jmethod T_Random[] = {
    M("nextInt", "()I", m_java_util_Random__nextInt____I),
};
CLASS(CLASS_java_util_Random, "java/util/Random", &CLASS_java_lang_Object, sizeof(RandomObj), T_Random);

static const jmethod T_Vector[] = {
    M("addElement", "(Ljava/lang/Object;)V", m_java_util_Vector__addElement__Ljava_lang_Object__V),
    M("elementAt", "(I)Ljava/lang/Object;", m_java_util_Vector__elementAt__I__Ljava_lang_Object),
    M("size", "()I", m_java_util_Vector__size____I),
};
CLASS(CLASS_java_util_Vector, "java/util/Vector", &CLASS_java_lang_Object, sizeof(VectorObj), T_Vector);

/* ===== java.io.PrintStream =================================================== */
static const jmethod T_PrintStream[] = {
    M("println", "(Ljava/lang/String;)V", m_java_io_PrintStream__println__Ljava_lang_String__V),
    M("print", "(Ljava/lang/String;)V", m_java_io_PrintStream__print__Ljava_lang_String__V),
    M("println", "(Ljava/lang/Object;)V", m_java_io_PrintStream__println__Ljava_lang_Object__V),
    M("print", "(Ljava/lang/Object;)V", m_java_io_PrintStream__print__Ljava_lang_Object__V),
    M("println", "()V", m_java_io_PrintStream__println____V),
    M("println", "(I)V", m_java_io_PrintStream__println__I__V),
    M("print", "(I)V", m_java_io_PrintStream__print__I__V),
    M("println", "(J)V", m_java_io_PrintStream__println__J__V),
    M("print", "(J)V", m_java_io_PrintStream__print__J__V),
    M("println", "(Z)V", m_java_io_PrintStream__println__Z__V),
    M("print", "(Z)V", m_java_io_PrintStream__print__Z__V),
    M("println", "(C)V", m_java_io_PrintStream__println__C__V),
    M("print", "(C)V", m_java_io_PrintStream__print__C__V),
    M("println", "(F)V", m_java_io_PrintStream__println__F__V),
    M("print", "(F)V", m_java_io_PrintStream__print__F__V),
    M("println", "(D)V", m_java_io_PrintStream__println__D__V),
    M("print", "(D)V", m_java_io_PrintStream__print__D__V),
    M("flush", "()V", m_java_io_PrintStream__flush____V),
};
CLASS(CLASS_java_io_PrintStream, "java/io/PrintStream", &CLASS_java_lang_Object, 2 * sizeof(jref), T_PrintStream);

/* ===== Throwable hierarchy ================================================= */
static const jmethod T_Throwable[] = {
    M("toString", "()Ljava/lang/String;", m_java_lang_Throwable__toString____Ljava_lang_String),
    M("getMessage", "()Ljava/lang/String;", m_java_lang_Throwable__getMessage____Ljava_lang_String),
    M("getLocalizedMessage", "()Ljava/lang/String;", m_java_lang_Throwable__getLocalizedMessage____Ljava_lang_String),
    M("getCause", "()Ljava/lang/Throwable;", m_java_lang_Throwable__getCause____Ljava_lang_Throwable),
    M("initCause", "(Ljava/lang/Throwable;)Ljava/lang/Throwable;", m_java_lang_Throwable__initCause__Ljava_lang_Throwable__Ljava_lang_Throwable),
    M("fillInStackTrace", "()Ljava/lang/Throwable;", m_java_lang_Throwable__fillInStackTrace____Ljava_lang_Throwable),
    M("addSuppressed", "(Ljava/lang/Throwable;)V", m_java_lang_Throwable__addSuppressed__Ljava_lang_Throwable__V),
    M("printStackTrace", "()V", m_java_lang_Throwable__printStackTrace____V),
};
#define EXC(sym, nm, sup) CLASS0(sym, nm, sup, sizeof(ThrowableObj))
CLASS(CLASS_java_lang_Throwable, "java/lang/Throwable", &CLASS_java_lang_Object, sizeof(ThrowableObj), T_Throwable);
EXC(CLASS_java_lang_Exception, "java/lang/Exception", &CLASS_java_lang_Throwable);
EXC(CLASS_java_lang_RuntimeException, "java/lang/RuntimeException", &CLASS_java_lang_Exception);
EXC(CLASS_java_lang_IllegalArgumentException, "java/lang/IllegalArgumentException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_NumberFormatException, "java/lang/NumberFormatException", &CLASS_java_lang_IllegalArgumentException);
EXC(CLASS_java_lang_IllegalStateException, "java/lang/IllegalStateException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_UnsupportedOperationException, "java/lang/UnsupportedOperationException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_ArithmeticException, "java/lang/ArithmeticException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_NullPointerException, "java/lang/NullPointerException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_ClassCastException, "java/lang/ClassCastException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_IndexOutOfBoundsException, "java/lang/IndexOutOfBoundsException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_ArrayIndexOutOfBoundsException, "java/lang/ArrayIndexOutOfBoundsException", &CLASS_java_lang_IndexOutOfBoundsException);
EXC(CLASS_java_lang_StringIndexOutOfBoundsException, "java/lang/StringIndexOutOfBoundsException", &CLASS_java_lang_IndexOutOfBoundsException);
EXC(CLASS_java_lang_NegativeArraySizeException, "java/lang/NegativeArraySizeException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_ArrayStoreException, "java/lang/ArrayStoreException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_SecurityException, "java/lang/SecurityException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_MatchException, "java/lang/MatchException", &CLASS_java_lang_RuntimeException);
EXC(CLASS_java_lang_InterruptedException, "java/lang/InterruptedException", &CLASS_java_lang_Exception);
EXC(CLASS_java_lang_CloneNotSupportedException, "java/lang/CloneNotSupportedException", &CLASS_java_lang_Exception);
EXC(CLASS_java_io_IOException, "java/io/IOException", &CLASS_java_lang_Exception);
EXC(CLASS_java_lang_Error, "java/lang/Error", &CLASS_java_lang_Throwable);
EXC(CLASS_java_lang_OutOfMemoryError, "java/lang/OutOfMemoryError", &CLASS_java_lang_Error);
EXC(CLASS_java_lang_AssertionError, "java/lang/AssertionError", &CLASS_java_lang_Error);
EXC(CLASS_java_lang_LinkageError, "java/lang/LinkageError", &CLASS_java_lang_Error);
EXC(CLASS_java_lang_IncompatibleClassChangeError, "java/lang/IncompatibleClassChangeError", &CLASS_java_lang_LinkageError);
EXC(CLASS_java_lang_NoSuchFieldError, "java/lang/NoSuchFieldError", &CLASS_java_lang_IncompatibleClassChangeError);
EXC(CLASS_java_lang_AbstractMethodError, "java/lang/AbstractMethodError", &CLASS_java_lang_IncompatibleClassChangeError);
EXC(CLASS_java_lang_ExceptionInInitializerError, "java/lang/ExceptionInInitializerError", &CLASS_java_lang_LinkageError);

/* ===== array classes ======================================================= */
#define ARRCLASS(sym, nm, at) \
    const jclass sym = { nm, &CLASS_java_lang_Object, 0, 0, 0, 0, 0, 0, (at), 0, 0 }
ARRCLASS(CLASS_array_boolean, "[Z", J_AT_Z);
ARRCLASS(CLASS_array_byte,    "[B", J_AT_B);
ARRCLASS(CLASS_array_char,    "[C", J_AT_C);
ARRCLASS(CLASS_array_short,   "[S", J_AT_S);
ARRCLASS(CLASS_array_int,     "[I", J_AT_I);
ARRCLASS(CLASS_array_long,    "[J", J_AT_J);
ARRCLASS(CLASS_array_float,   "[F", J_AT_F);
ARRCLASS(CLASS_array_double,  "[D", J_AT_D);
ARRCLASS(CLASS_array_ref,     "[L", J_AT_REF);
