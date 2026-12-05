#ifndef TAK_RULES_DIALOG_H
#define TAK_RULES_DIALOG_H

#include <stdint.h>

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

/* The lobby row's caption for a mask: "Enhancements: Classic". */
void RulesDialog_RowCaption(uint32_t mask, char *out, int cap);
#define TAK_RULES_ROW_TOOLTIP "Choose the enhancements to the original's rules"

#endif /* TAK_RULES_DIALOG_H */
