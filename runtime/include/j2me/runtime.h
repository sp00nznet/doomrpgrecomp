/*
 * runtime.h -- doomrpgrecomp's J2ME profile on top of jvmrecomp's runtime
 * (third_party/jvmrecomp/runtime). jvmrecomp provides the object model,
 * dispatch, exceptions, strings and java.lang; this header adds the J2ME
 * object layouts (lcdui, media, rms, java.io streams), the host's display,
 * audio and asset functions, and the per-game entry shim. Generated code
 * never sees this; it sees jvm/jvm.h, j2me/j2me_objects.h and doomrpg.h.
 */
#ifndef DOOMRPG_RUNTIME_H
#define DOOMRPG_RUNTIME_H

#include "jvm/runtime.h"
#include "j2me/j2me_objects.h"

/* ---- J2ME runtime object layouts ------------------------------------------ */
typedef struct ImageObj {
    jobject   hdr;
    jint      w, h;
    uint32_t *px;          /* ARGB8888 */
} ImageObj;

typedef struct GraphicsObj {
    jobject   hdr;
    uint32_t *fb;
    jint      w, h;
    uint32_t  color;
    jint      tx, ty;
    jint      cx, cy, cw, ch;
} GraphicsObj;

typedef struct PlayerObj {
    jobject hdr;
    void   *midi;
    jint    loop;
    jint    state;
} PlayerObj;

typedef struct Rec { int id, len; uint8_t *data; } Rec;
typedef struct RecordStoreObj {
    jobject hdr;
    char    name[64];
    Rec    *recs;
    int     num, cap;
    int     next_id;
} RecordStoreObj;
typedef struct RecordEnumObj {
    jobject hdr;
    int    *ids;
    int     n, pos;
} RecordEnumObj;

/* byte/data stream objects */
typedef struct StreamObj {
    jobject hdr;
    uint8_t *buf;       /* owned for output; borrowed for input */
    jint     len;
    jint     pos;
    jint     cap;
    jref     wrapped;   /* DataInput/OutputStream wrap an underlying stream */
    int      owns_buf;
} StreamObj;

/* ---- J2ME class metadata the profile's C refers to (j2me_meta.c) ---------- */
extern const jclass CLASS_javax_microedition_lcdui_Display;
extern const jclass CLASS_javax_microedition_lcdui_Graphics;
extern const jclass CLASS_javax_microedition_lcdui_Image;
extern const jclass CLASS_javax_microedition_rms_RecordStore;
extern const jclass CLASS_javax_microedition_rms_RecordEnumeration;

/* ---- cross-module object factories ---------------------------------------- */
jref   j_input_stream_from_bytes(const uint8_t *data, int len);  /* ByteArrayInputStream */

/* ---- PNG decode (our own inflate; no zlib) --------------------------------- */
uint32_t *png_decode(const uint8_t *data, int len, int *w, int *h);  /* ARGB, malloc'd, or NULL */

/* ---- assets (resources packed in the JAR) --------------------------------- */
int    assets_open(const char *jar_or_dir);
int    assets_probe(const char *dir);                 /* 1 if dir holds extracted assets */
uint8_t *assets_get(const char *name, int *out_len);  /* borrowed bytes, or NULL */

/* ---- per-game entry shim (generated game_entry.c, tools/j2me_profile.py) --- */
extern int g_screen_w, g_screen_h;          /* native Canvas size for this game */
extern const char *g_game_name;             /* window title */
extern const char *g_asset_marker;          /* file assets_probe() looks for */
extern const char *const g_manifest[];      /* MANIFEST.MF k,v pairs, 0-terminated */
void   game_run(void);                       /* new <MIDlet>(); startApp() */

/* ---- display / input (SDL2) ----------------------------------------------- */
int    display_init(int w, int h, int scale);
void   display_present(const uint32_t *argb /* w*h */);
void   display_pump(void);                 /* process events; updates key state */
int    display_should_quit(void);
void   display_request_quit(void);         /* File->Quit / programmatic close */
int    display_key_state(void);            /* GameCanvas bitmask */
int    display_last_keycode(void);
void   display_shutdown(void);
void   display_set_canvas(jref canvas);    /* current Canvas; receives key events */

/* Native game screen size, per game (g_screen_w/g_screen_h from game_entry.c).
 * For the original Doom RPG it is 128x150: the engine renders a 128x128
 * first-person/menu view and reserves a ~22px HUD strip below it. */
#define SCREEN_W (g_screen_w)
#define SCREEN_H (g_screen_h)

/* ---- audio (winmm MIDI) ---------------------------------------------------- */
void   midi_init(void);
void  *midi_load(const uint8_t *smf, int len);   /* opaque player handle */
void   midi_play(void *handle, int loop);
void   midi_stop(void *handle);
void   midi_shutdown(void);

#endif /* DOOMRPG_RUNTIME_H */
