/*
 * j2me_lang.c -- the J2ME side of the few java.lang calls jvmrecomp's runtime
 * leaves to its host: System.getProperty (the microedition.* keys the games
 * read) and Class.getResourceAsStream (the games' resources are the files
 * packed in their JAR). They reach jvmrecomp through its j_on_property and
 * j_on_resource hooks, set in runtime_init_statics() (j2me_meta.c).
 *
 * Everything else in java.lang (Object, String, Integer, Math, System,
 * Thread, Throwable, ...) is jvmrecomp's (third_party/jvmrecomp/runtime).
 * Threading: the game spins a worker Thread for its loop; jvmrecomp runs it
 * inline, and Thread.sleep() calls runtime_idle() (main.c) through the
 * j_on_idle hook, so the inline loop keeps the window responsive.
 */
#include "j2me/runtime.h"
#include <stdio.h>

jref j2me_resource(const char *name) {
    int len = 0;
    uint8_t *bytes = assets_get(name, &len);
    return bytes ? j_input_stream_from_bytes(bytes, len) : 0;
}

jref j2me_property(const char *k) {
    /* Games read microedition.locale and call .toLowerCase() on it -- return a
     * real value so that (and similar) don't NPE. */
    if (strcmp(k, "microedition.locale") == 0)   return j_strlit("en-US");
    if (strcmp(k, "microedition.platform") == 0) return j_strlit("doomrpgrecomp");
    if (strcmp(k, "microedition.encoding") == 0) return j_strlit("UTF-8");
    return 0;
}
