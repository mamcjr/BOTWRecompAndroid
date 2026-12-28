// Settings pages (runtime/ui/option_rows.mm) in the BOTW Mobile UI v2.1 look (design/mobile-menu-v2, ui_theme.h): one
// column of panels; each row its name, its description under it, and its control on the right (a switch, a choice that
// opens a list, a slider with its value, a text field, a button). Narrow screens put the control under the text.
// Controller: Up / Down between rows, A changes (a switch flips, a choice opens its list), Left / Right step choices and
// sliders. A finger taps the row or its control; a drag scrolls (never activates).
//
//   opt_begin("##gameplay", scale);
//   opt_page("Gameplay", "How the game plays.");
//   opt_section("Difficulty");
//   if (opt_toggle("One-hit KO", &g_settings.diff_ohko, false, "Any hit defeats Link.")) settings_save();
//   opt_end();
#pragma once
#include <stddef.h>

void opt_begin(const char *id, float scale);
// The page's title (25) and its line of context (14); tag: a badge on the right (e.g. "Experimental")
void opt_page(const char *title, const char *subtitle, const char *tag = NULL);
// A section: its title in small gold capitals, then a panel its rows go in (until the next section or opt_end)
void opt_section(const char *title);
// Closes the panel the rows were going in (before free content: notices, buttons, room lists)
void opt_group_end(void);
bool opt_toggle(const char *label, bool *v, bool def, const char *desc);
// A switch row in an ordered list (the Mods page): its place `pos` (from 1, of `count`) in a small box before the name,
// and up / down arrow buttons before the switch (up dimmed on the first, down on the last). Controller: Left / Right on
// the focused row move it up / down. *move: -1 up, +1 down, 0 neither. True when the switch flipped. count < 2: a plain
// opt_toggle (no place, no arrows).
bool opt_toggle_ordered(const char *label, bool *v, const char *desc, int pos, int count, int *move);
// A choice: its value and a chevron; A / a tap opens the list of all its values (the current one checked) with Cancel.
// Left / right step it (wrap: past the last back to the first; false: stops at the ends).
bool opt_choice(const char *label, int *v, const char *const *names, int n, int def, const char *desc, bool wrap = true);
// steps of `step` between lo and hi; fmt formats the value (e.g. "%gx")
bool opt_slider(const char *label, float *v, float lo, float hi, float step, float def, const char *fmt, const char *desc);
// whole numbers lo..hi in steps of `step` (holding left / right speeds up); fmt formats it (e.g. "%d rupees"), lo_name
// (if given) is shown for lo instead (e.g. "Any")
bool opt_int(const char *label, int *v, int lo, int hi, int step, int def, const char *fmt, const char *desc,
             const char *lo_name = NULL);
// An action: the row and a button on the right labelled `button` (a concrete verb: "Import", "Edit"; NULL: "Open").
// True when activated.
// sheikah: an approved Sheikah icon (ui::SheikahIcon) before the button's label instead of the arrow after it (-1 none)
bool opt_button(const char *label, const char *desc, const char *button = NULL, int sheikah = -1);
// one of a set of choices (a check on the right when it is the one); true when chosen
bool opt_radio(const char *label, bool selected, const char *desc, bool focus = false);
// an action / item row with a value on the right and an arrow (upper: unused, kept for the callers); true when activated.
// The value is shown as given - tr() a menu word first: key names, addresses and codes stay as they are (in Portuguese,
// the Enter key, SDL's "Return", came out as the Quit page's button "Voltar")
bool opt_action(const char *label, const char *value, const char *desc, bool upper = true);
// A row that only shows something: its name and a value / state on the right (no arrow, no tap)
void opt_info(const char *label, const char *value, const char *desc = NULL);
// A text field (50 tall) on the right of its name (under it on narrow screens). True when Enter / the keyboard confirmed
// a change. flags: OPT_TEXT_*
enum { OPT_TEXT_PASSWORD = 1, OPT_TEXT_NUMBER = 2 };
bool opt_text(const char *label, char *buf, size_t cap, const char *hint, const char *desc, int flags = 0);
// that text row is being edited (its buffer is the user's: don't overwrite it)
bool opt_text_editing(const char *label);
// A room in a list (.room): an avatar box with an icon (ui::Icon; 100 + a ui::SheikahIcon: that one, without the box), the name and a detail line under it; on the right
// a count (e.g. "2 / 8", hidden on narrow screens) and an action word with an arrow. True when tapped / A.
bool opt_card(const char *name, const char *detail, int icon, const char *count, const char *action);
// An empty list's explanation, centred in its panel: a line and a smaller one under it (NULL: none)
void opt_empty(const char *line, const char *small_line);
// the next row is shown dimmed (0.4) and can't be changed
void opt_disable_next(void);
// rows after this sit in a sub-group (+1: a gold line on their left, options that belong to the row above) or back out (-1)
void opt_indent(int step);
void opt_end(void);
// the next page's first row takes the controller's cursor. Cleared by the next opt_begin / call.
void opt_focus_first(bool on);

// Android: call inside each scrollable child before drawing its controls (a finger drags it; a flick glides).
void ui_touch_scroll();
// a choice list or a confirmation of the option rows is open (B / back closes it first)
bool opt_modal_open(void);
// A section title on its own (small gold capitals, no panel after it): pages drawn without option rows
void ui_sheikah_heading(const char *title, float scale);
