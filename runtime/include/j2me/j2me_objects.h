/*
 * j2me_objects.h -- the J2ME profile's base-class object layouts.
 *
 * Game classes extend a few J2ME runtime classes (the MIDlet, Canvas,
 * GameCanvas). Their generated instance fields begin right after the base
 * object struct, so the lifter needs each base's size as a compile-time
 * constant: the J_BASE_* macros below, keyed by the mangled class name. The
 * lifter's --profile hook (tools/j2me_profile.py) includes this header in
 * the generated doomrpg.h, after jvmrecomp's jvm/jvm.h.
 *
 * The runtime owns everything inside these structs; generated code never reads
 * or writes base-class fields directly (it only calls base methods), so the
 * exact field set here can evolve without touching generated code.
 */
#ifndef DOOMRPG_J2ME_OBJECTS_H
#define DOOMRPG_J2ME_OBJECTS_H

#include <stdint.h>

#include "jvm/jvm.h"

/* javax.microedition.midlet.MIDlet */
typedef struct MIDletObj {
    struct jobject hdr;
    int            requested_destroy;
} MIDletObj;

/* javax.microedition.lcdui.Displayable -> Canvas -> game.GameCanvas */
typedef struct DisplayableObj {
    struct jobject hdr;
    int            width, height;
} DisplayableObj;

typedef struct CanvasObj {
    DisplayableObj base;
    int            full_screen;
    /* Plain-Canvas paint() path (Doom RPG II et al. -- not GameCanvas): the
     * runtime owns a framebuffer + a Graphics bound to it; repaint() calls the
     * subclass's paint(g) then presents. GameCanvas keeps its own pair below. */
    void          *offscreen;
    struct jobject *graphics;
} CanvasObj;

typedef struct GameCanvasObj {
    CanvasObj      base;
    void          *offscreen;    /* backing framebuffer (runtime-owned) */
    struct jobject *graphics;    /* cached Graphics object bound to offscreen */
    int            key_state;    /* GameCanvas.getKeyStates() bitmask */
} GameCanvasObj;

/* javax.microedition.lcdui.Font -- the runtime renders all system text with one
 * built-in 8x8 bitmap font, so a Font just remembers its requested attributes. */
typedef struct FontObj {
    struct jobject hdr;
    int            face, style, size;
} FontObj;

/* com.nokia.mid.ui.DirectGraphics -- a thin wrapper over a Graphics (used by
 * the Nokia-targeted ports, e.g. Doom RPG II, for 16-bit drawPixels blits). */
typedef struct DirectGraphicsObj {
    struct jobject hdr;
    struct jobject *graphics;    /* the wrapped Graphics object */
} DirectGraphicsObj;

#define J_BASE_javax_microedition_midlet_MIDlet \
    ((uint32_t)sizeof(MIDletObj))
#define J_BASE_javax_microedition_lcdui_Displayable \
    ((uint32_t)sizeof(DisplayableObj))
#define J_BASE_javax_microedition_lcdui_Canvas \
    ((uint32_t)sizeof(CanvasObj))
#define J_BASE_javax_microedition_lcdui_game_GameCanvas \
    ((uint32_t)sizeof(GameCanvasObj))

#endif /* DOOMRPG_J2ME_OBJECTS_H */
