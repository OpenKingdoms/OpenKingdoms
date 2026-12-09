#ifndef TAK_RULES_DIALOG_H
#define TAK_RULES_DIALOG_H

#include <stdint.h>

#include <SDL.h>

#include "tak_platform.h"

/*
 * The Enhancements dialog: the presets on top and a box for each
 * enhancement of tak_rules.h under its group, on the shipped Diplomacy
 * panel as the key binds dialog uses it. The skirmish screen and the
 * battle room open it from their Enhancements row.
 *
 * It draws over whatever is on the offscreen surface and never presents.
 * Ok keeps what it shows, Cancel and Escape put back what it opened on.
 */

/* `mask` is what it opens on. Without `editable` it only shows, and
 * `why_fixed` is the help line that says why. */
int  RulesDialog_Open(uint32_t mask, int editable, const char *why_fixed);
int  RulesDialog_IsOpen(void);
/* Take the frame's input and draw. Returns 0 once it has closed. */
int  RulesDialog_Tick(TAK_Platform *platform);
void RulesDialog_Close(void);
/* 1 when the last one to close was left by Ok, with what it showed. */
int  RulesDialog_Kept(uint32_t *mask);

/* What it shows now, and presses by name for a test: "Ok", "Cancel", a
 * preset's name, or an enhancement's key. */
uint32_t RulesDialog_Mask(void);
void     RulesDialog_Press(const char *name);

/* A string the last frame drew: which part of the dialog, what it
 * showed, where its ink went, the box it was set in, and whether the box
 * cut it. The about part is the focused row's name, then its
 * description a line at a time. */
enum { RULES_TEXT_PRESET, RULES_TEXT_ROW, RULES_TEXT_ABOUT, RULES_TEXT_HELP };

typedef struct RulesDialogText {
    int      part;
    char     text[160];
    SDL_Rect ink, box;
    int      cut;
} RulesDialogText;

/* Copies up to `cap` of the last frame's strings, returns how many it drew. */
int RulesDialog_DrawnText(RulesDialogText *out, int cap);

/* The lobby row's caption for a mask: "Enhancements: Classic", "All" or
 * "Custom". */
void RulesDialog_RowCaption(uint32_t mask, char *out, int cap);
#define TAK_RULES_ROW_TOOLTIP "Choose Classic or enhanced rules"

#endif /* TAK_RULES_DIALOG_H */
