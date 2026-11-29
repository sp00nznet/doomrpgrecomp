# runtime TODO

Present: object model, dispatch (plus default methods and itables), type
checks, arrays, pending-slot exceptions, JVM arithmetic semantics, strings,
boxes, enums, records, the Throwable family, PrintStream, class metadata.

Stubs to write:
- **GC** — today a bump arena that never frees (`jvm_core.c`). Plan: conservative mark-sweep, then precise.
- **threads** — `monitorenter/exit` are no-ops; single thread. Need real monitors, wait/notify, per-thread state.
- **exceptions** — no implicit NullPointerException on getfield/putfield; no stack traces.
- **virtual calls** — still a search per call (j_vfind); vtables or call-site caches when profiling asks.
- **itables** — built on first use, no lock; threads need one.
- **savestates** (doomrpgrecomp) — the runtime's lazily made objects (box caches, Class objects) aren't in a profile's snapshot yet.
- **reflection** — none; needs metadata tables emitted by the lifter.
- **JNI** — none; needs a `JNIEnv` function table and a loader for lifted natives.
