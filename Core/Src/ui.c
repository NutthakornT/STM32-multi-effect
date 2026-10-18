#include "ui.h"
#include "ili9341.h"
#include "params.h"
#include "input.h"
#include "main.h"
#include <math.h>
#include <string.h>

/* ---- Layout (pixels) ---- */
#define HEADER_H        24
#define COL_W           80
#define NAME_Y          30
#define ONOFF_Y         45
#define PARAM_Y0        60      /* first parameter block */
#define PARAM_PITCH     55      /* distance between parameter blocks */
#define PARAMS_PER_PAGE 3       /* blocks that fit in a column */
#define PARAM_BLOCK_H   44      /* marker height; covers label, value and bar */
#define PAGE_Y          226     /* page indicator ("1 OF 2") */
#define TEXT_X          8       /* text inset inside a column */
#define TEXT_MAX_X      78      /* keep clear of the next column's divider */
#define BAR_W           64
#define BAR_H           5

/* Effect menu */
#define MENU_ITEMS      (NUM_EFFECTS + 1)   /* every effect + CANCEL */
#define MENU_CANCEL     NUM_EFFECTS
#define MENU_Y0         30
#define MENU_PITCH      19
#define MENU_TAG_X      218     /* "CURRENT" / "SWAP SLOT 3" column */

#define REDRAW_MS       33U     /* at most ~30 redraws per second */
#define CLIP_HOLD_MS    300U    /* clip indicator stays lit this long */

/* ---- Colours ---- */
#define UI_BLACK        0x0000
#define UI_WHITE        0xFFFF
#define UI_DIVIDER      RGB565(28, 28, 28)
#define UI_LABEL        0x8C51
#define UI_INACTIVE     0x4A49
#define UI_BAR          0x18E3
#define UI_BAR_FILL     0x39E7
#define UI_CLIP         RGB565(255, 40, 40)
#define UI_HIGHLIGHT    UI_BAR  /* menu cursor row background */

/* Each effect keeps its colour wherever it's placed */
static const uint16_t accent[NUM_EFFECTS] = {
    [FX_DISTORTION] = RGB565(255, 90, 54),    /* red/orange */
    [FX_CHORUS]     = RGB565(34, 211, 238),   /* cyan */
    [FX_DELAY]      = RGB565(251, 191, 36),   /* amber */
    [FX_REVERB]     = RGB565(167, 139, 250),  /* violet */
    [FX_FUZZ]       = RGB565(244, 63, 94),    /* rose */
    [FX_OVERDRIVE]  = RGB565(132, 204, 22),   /* lime */
    [FX_NOISE_GATE] = RGB565(148, 163, 184),  /* slate */
    [FX_PHASER]     = RGB565(52, 211, 153),   /* emerald */
    [FX_FLANGER]    = RGB565(96, 165, 250),   /* blue */
    [FX_TREMOLO]    = RGB565(217, 70, 239),   /* fuchsia */
};

/* ---- State ---- */
static uint8_t selected[NUM_SLOTS];           /* selected parameter per column */
static uint8_t shown_page[NUM_SLOTS];         /* page currently on screen */
static uint8_t dirty_header;                  /* bit per slot: name / ON-OFF */
static uint8_t dirty_page;                    /* bit per slot: whole page + indicator */
static uint8_t dirty_param[NUM_SLOTS];        /* bit per parameter */
static bool dirty_clip;

static bool menu_open;
static slot_t menu_slot;
static uint8_t menu_cursor;

static uint32_t last_redraw;
static uint32_t in_clips_seen, out_clips_seen;
static uint32_t in_clip_until, out_clip_until;
static bool in_clip_lit, out_clip_lit;

static effect_id_t slot_fx(slot_t s)
{
    return params_slot_effect(s);
}

static const effect_def_t *slot_def(slot_t s)
{
    return &effect_defs[slot_fx(s)];
}

/* Parameters are shown 3 per page; the page follows the selection. */
static uint8_t page_count(slot_t s)
{
    return (uint8_t)((slot_def(s)->param_count + PARAMS_PER_PAGE - 1) / PARAMS_PER_PAGE);
}

static uint16_t slot_colour(slot_t s)
{
    return params_get_enabled(s) ? accent[slot_fx(s)] : UI_INACTIVE;
}

/* ---- Number formatting ----
 * newlib-nano's printf has no %f, so values are formatted by hand. */
static char *put_uint(char *p, uint32_t v)
{
    char tmp[10];
    int n = 0;
    do { tmp[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    while (n) *p++ = tmp[--n];
    return p;
}

static void format_fixed(char *out, float v, int decimals, bool show_plus)
{
    static const uint32_t scale[] = { 1, 10, 100 };
    uint32_t scaled = (uint32_t)lroundf(fabsf(v) * scale[decimals]);
    char *p = out;

    if (v < 0.0f && scaled != 0) *p++ = '-';
    else if (show_plus && scaled != 0) *p++ = '+';
    p = put_uint(p, scaled / scale[decimals]);
    if (decimals > 0) {
        uint32_t frac = scaled % scale[decimals];
        *p++ = '.';
        if (decimals == 2 && frac < 10) *p++ = '0';
        p = put_uint(p, frac);
    }
    *p = '\0';
}

static uint16_t text_width(const char *s, uint16_t size)
{
    return (uint16_t)(strlen(s) * LCD_CHAR_W * size);
}

/* Value and unit for display, with about 3 significant digits, dropping
 * decimals until "value unit" fits inside the column. (The demo didn't
 * check, so "-20.0 dB" ran over the column divider.) */
static void format_param(effect_id_t fx, uint32_t p, char *value, const char **unit)
{
    const param_def_t *d = &effect_defs[fx].param[p];
    float v = params_step_to_value(fx, p, params_get_step(fx, p));
    *unit = d->unit;

    if (strcmp(d->unit, "Hz") == 0 && v >= 1000.0f) {
        v /= 1000.0f;
        *unit = "kHz";
    }

    int decimals;
    if (strcmp(d->unit, "%") == 0) {
        decimals = 0;
    } else {
        float a = fabsf(v);
        decimals = (a < 10.0f) ? 2 : (a < 100.0f) ? 1 : 0;
        if (strcmp(d->unit, "dB") == 0 && decimals > 1) decimals = 1;
    }

    bool show_plus = d->min < 0.0f && d->max > 0.0f;   /* e.g. Level: "+6.0" vs "-6.0" */
    uint16_t room = TEXT_MAX_X - TEXT_X - 2 - text_width(*unit, 1);
    for (;;) {
        format_fixed(value, v, decimals, show_plus);
        if (decimals == 0 || text_width(value, 2) <= room) break;
        decimals--;
    }
}

/* =========================== Main screen ================================ */

static void draw_static(void)
{
    ILI9341_Fill_Screen(UI_BLACK);
    ILI9341_Draw_Text("IN", 6, 8, UI_LABEL, 1, UI_BLACK);
    ILI9341_Draw_Text("OUT", 52, 8, UI_LABEL, 1, UI_BLACK);
    ILI9341_Draw_Horizontal_Line(0, HEADER_H, LCD_WIDTH, UI_DIVIDER);
    for (uint16_t i = 1; i < NUM_SLOTS; i++) {
        ILI9341_Draw_Vertical_Line(i * COL_W, HEADER_H + 1, LCD_HEIGHT - HEADER_H - 1, UI_DIVIDER);
    }
}

static void draw_clip(void)
{
    ILI9341_Draw_Rectangle(22, 8, 22, 8, in_clip_lit ? UI_CLIP : UI_INACTIVE);
    ILI9341_Draw_Rectangle(72, 8, 22, 8, out_clip_lit ? UI_CLIP : UI_INACTIVE);
}

static void draw_header(slot_t s)
{
    uint16_t x = s * COL_W;
    uint16_t colour = slot_colour(s);
    bool on = params_get_enabled(s);

    uint16_t end = ILI9341_Draw_Text(slot_def(s)->name, x + TEXT_X, NAME_Y, colour, 1, UI_BLACK);
    ILI9341_Draw_Rectangle(end, NAME_Y, x + TEXT_MAX_X - end, LCD_CHAR_H, UI_BLACK);
    end = ILI9341_Draw_Text(on ? "ON" : "OFF", x + TEXT_X, ONOFF_Y,
                            on ? colour : UI_LABEL, 1, UI_BLACK);
    ILI9341_Draw_Rectangle(end, ONOFF_Y, x + TEXT_MAX_X - end, LCD_CHAR_H, UI_BLACK);
}

/* Redraws one parameter block without clearing it first: text is drawn
 * with an opaque background and only the leftover area to its right is
 * cleared, so the digits being changed don't flicker. */
static void draw_param(slot_t s, uint32_t p)
{
    effect_id_t fx = slot_fx(s);
    const param_def_t *d = &effect_defs[fx].param[p];
    uint16_t x = s * COL_W;
    uint16_t y = PARAM_Y0 + (p % PARAMS_PER_PAGE) * PARAM_PITCH;
    bool is_selected = (selected[s] == p);
    uint16_t colour = slot_colour(s);

    /* Selection marker and label */
    ILI9341_Draw_Rectangle(x + 2, y, 2, PARAM_BLOCK_H, is_selected ? colour : UI_BLACK);
    uint16_t label_end = ILI9341_Draw_Text(d->label, x + TEXT_X, y,
                                           is_selected ? colour : UI_LABEL, 1, UI_BLACK);
    /* Another page or effect can put a longer label in this row: clear the rest */
    ILI9341_Draw_Rectangle(label_end, y, x + TEXT_MAX_X - label_end, LCD_CHAR_H, UI_BLACK);

    /* Value (large) + unit (small), then clear what's left of the line */
    char value[12];
    const char *unit;
    format_param(fx, p, value, &unit);
    uint16_t end = ILI9341_Draw_Text(value, x + TEXT_X, y + 11, UI_WHITE, 2, UI_BLACK);
    ILI9341_Draw_Rectangle(end, y + 11, 2, 16, UI_BLACK);
    ILI9341_Draw_Rectangle(end + 2, y + 11, text_width(unit, 1), 7, UI_BLACK);   /* above the unit */
    uint16_t unit_end = ILI9341_Draw_Text(unit, end + 2, y + 18, UI_LABEL, 1, UI_BLACK);
    ILI9341_Draw_Rectangle(end + 2, y + 26, unit_end - end - 2, 1, UI_BLACK); /* below the unit */
    if (unit_end < x + TEXT_MAX_X) {
        ILI9341_Draw_Rectangle(unit_end, y + 11, x + TEXT_MAX_X - unit_end, 16, UI_BLACK);
    }

    /* Bar: filled part + empty part */
    uint16_t fill = (uint16_t)(params_get_step(fx, p) * BAR_W / PARAM_STEPS);
    ILI9341_Draw_Rectangle(x + TEXT_X, y + 33, fill, BAR_H, is_selected ? colour : UI_BAR_FILL);
    ILI9341_Draw_Rectangle(x + TEXT_X + fill, y + 33, BAR_W - fill, BAR_H, UI_BAR);
}

/* Blank block row, for the unused rows on a last page that isn't full */
static void draw_empty_row(slot_t s, uint32_t row)
{
    ILI9341_Draw_Rectangle(s * COL_W + 2, PARAM_Y0 + row * PARAM_PITCH,
                           TEXT_MAX_X - 2, PARAM_BLOCK_H, UI_BLACK);
}

/* "1 OF 2" at the bottom of the column, only when there's more than one page */
static void draw_page_indicator(slot_t s)
{
    uint16_t x = s * COL_W;
    uint16_t end = x + TEXT_X;
    uint8_t pages = page_count(s);

    if (pages > 1) {
        char text[] = "1 OF 1";
        text[0] = (char)('1' + shown_page[s]);
        text[5] = (char)('0' + pages);
        end = ILI9341_Draw_Text(text, x + TEXT_X, PAGE_Y, UI_LABEL, 1, UI_BLACK);
    }
    ILI9341_Draw_Rectangle(end, PAGE_Y, x + TEXT_MAX_X - end, LCD_CHAR_H, UI_BLACK);
}

static void redraw_dirty(void)
{
    if (dirty_clip) {
        draw_clip();
        dirty_clip = false;
    }
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        slot_t slot = (slot_t)s;
        uint32_t count = slot_def(slot)->param_count;
        uint8_t page = selected[s] / PARAMS_PER_PAGE;
        uint32_t first = page * PARAMS_PER_PAGE;

        if (dirty_header & (1U << s)) {
            draw_header(slot);
        }

        if ((dirty_page & (1U << s)) || page != shown_page[s]) {
            /* Selection moved to another page: redraw all of its rows */
            shown_page[s] = page;
            for (uint32_t row = 0; row < PARAMS_PER_PAGE; row++) {
                if (first + row < count) {
                    draw_param(slot, first + row);
                } else {
                    draw_empty_row(slot, row);
                }
            }
            draw_page_indicator(slot);
        } else {
            for (uint32_t p = first; p < first + PARAMS_PER_PAGE && p < count; p++) {
                if (dirty_param[s] & (1U << p)) {
                    draw_param(slot, p);
                }
            }
        }
        dirty_param[s] = 0;
    }
    dirty_header = 0;
    dirty_page = 0;
}

/* Redraws the whole main screen (at start-up and after the menu closes) */
static void draw_main_screen(void)
{
    draw_static();
    dirty_header = (1U << NUM_SLOTS) - 1;
    dirty_page = (1U << NUM_SLOTS) - 1;
    dirty_clip = true;
    redraw_dirty();
}

/* ---- Clip indicators ---- */
static void update_clip(uint32_t now)
{
    uint32_t in = effects_input_clip_count();
    uint32_t out = effects_output_clip_count();
    if (in != in_clips_seen)   { in_clips_seen = in;   in_clip_until = now + CLIP_HOLD_MS; }
    if (out != out_clips_seen) { out_clips_seen = out; out_clip_until = now + CLIP_HOLD_MS; }

    bool in_lit = (int32_t)(in_clip_until - now) > 0;
    bool out_lit = (int32_t)(out_clip_until - now) > 0;
    if (in_lit != in_clip_lit || out_lit != out_clip_lit) {
        in_clip_lit = in_lit;
        out_clip_lit = out_lit;
        dirty_clip = true;
    }
}

/* ---- On/off buttons ----
 * Flips the slot on or off (the DSP crossfades over 10 ms). The whole
 * column changes colour, so header and page are redrawn. */
static void handle_toggle(slot_t s)
{
    if (input_toggle_pressed(s)) {
        params_set_enabled(s, !params_get_enabled(s));
        dirty_header |= 1U << s;
        dirty_page |= 1U << s;
    }
}

/* ============================= Effect menu ==============================
 * Hold a slot's encoder for 3 s: a full-screen list of every effect opens.
 * Turn to move, push to choose. Choosing an effect that's in another slot
 * swaps the two; choosing the slot's own effect or CANCEL closes the menu
 * without a change. Audio keeps running the whole time. */

static void menu_draw_item(uint8_t i)
{
    uint16_t y = MENU_Y0 + i * MENU_PITCH;
    bool highlighted = (i == menu_cursor);
    uint16_t bg = highlighted ? UI_HIGHLIGHT : UI_BLACK;

    ILI9341_Draw_Rectangle(0, y - 1, LCD_WIDTH, MENU_PITCH - 1, bg);

    if (i == MENU_CANCEL) {
        if (highlighted) ILI9341_Draw_Rectangle(8, y - 1, 4, MENU_PITCH - 1, UI_WHITE);
        ILI9341_Draw_Text("CANCEL", 20, y, highlighted ? UI_WHITE : UI_LABEL, 2, bg);
        return;
    }

    effect_id_t fx = (effect_id_t)i;
    if (highlighted) ILI9341_Draw_Rectangle(8, y - 1, 4, MENU_PITCH - 1, accent[fx]);
    ILI9341_Draw_Text(effect_defs[fx].name, 20, y, highlighted ? accent[fx] : UI_WHITE, 2, bg);

    /* Where the effect is now: this slot, or another slot it would swap with */
    slot_t where = params_effect_slot(fx);
    if (where == menu_slot) {
        ILI9341_Draw_Text("CURRENT", MENU_TAG_X, y + 4, UI_LABEL, 1, bg);
    } else if (where != NUM_SLOTS) {
        char tag[] = "SWAP SLOT 1";
        tag[10] = (char)('1' + where);
        ILI9341_Draw_Text(tag, MENU_TAG_X, y + 4, UI_LABEL, 1, bg);
    }
}

static void menu_open_for(slot_t s)
{
    menu_open = true;
    menu_slot = s;
    menu_cursor = (uint8_t)slot_fx(s);   /* start on the current effect */

    ILI9341_Fill_Screen(UI_BLACK);
    char title[] = "SLOT 1: CHOOSE EFFECT";
    title[5] = (char)('1' + s);
    ILI9341_Draw_Text(title, 8, 8, UI_WHITE, 1, UI_BLACK);
    ILI9341_Draw_Text("TURN + PUSH", LCD_WIDTH - 8 - 11 * LCD_CHAR_W, 8, UI_LABEL, 1, UI_BLACK);
    ILI9341_Draw_Horizontal_Line(0, HEADER_H, LCD_WIDTH, UI_DIVIDER);
    for (uint8_t i = 0; i < MENU_ITEMS; i++) {
        menu_draw_item(i);
    }
}

static void menu_close(void)
{
    menu_open = false;
    draw_main_screen();
}

static void menu_choose(void)
{
    effect_id_t current = slot_fx(menu_slot);

    if (menu_cursor != MENU_CANCEL && menu_cursor != current) {
        effect_id_t chosen = (effect_id_t)menu_cursor;
        slot_t other = params_effect_slot(chosen);

        params_assign(menu_slot, chosen);   /* swaps if it was in another slot */

        /* Columns that got a new effect start again on parameter 1 */
        selected[menu_slot] = 0;
        if (other != NUM_SLOTS) {
            selected[other] = 0;
        }
    }
    menu_close();
}

static void menu_task(void)
{
    /* Other knobs do nothing while the menu is open; read and drop their
     * input so it doesn't all apply at once when the menu closes */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        /* On/off buttons keep working (a footswitch should never be dead);
         * the columns are redrawn when the menu closes anyway */
        handle_toggle((slot_t)s);

        if (s == menu_slot) continue;
        (void)input_encoder_steps((slot_t)s);
        (void)input_encoder_pressed((slot_t)s);
        (void)input_encoder_long_pressed((slot_t)s);
    }
    (void)input_encoder_long_pressed(menu_slot);

    /* One item per click, no acceleration; stops at the ends */
    int32_t clicks = input_encoder_clicks(menu_slot);
    if (clicks != 0) {
        int32_t cursor = (int32_t)menu_cursor + clicks;
        if (cursor < 0) cursor = 0;
        if (cursor > MENU_ITEMS - 1) cursor = MENU_ITEMS - 1;
        if (cursor != menu_cursor) {
            uint8_t old = menu_cursor;
            menu_cursor = (uint8_t)cursor;
            menu_draw_item(old);
            menu_draw_item(menu_cursor);
        }
    }

    if (input_encoder_pressed(menu_slot)) {
        menu_choose();
    }
}

/* ================================ Public ================================ */

void ui_init(void)
{
    ILI9341_Init();
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        selected[s] = 0;   /* selection starts on parameter 1 */
        shown_page[s] = 0;
    }
    draw_main_screen();

    in_clips_seen = effects_input_clip_count();
    out_clips_seen = effects_output_clip_count();
    last_redraw = HAL_GetTick();
}

void ui_task(void)
{
    uint32_t now = HAL_GetTick();

    update_clip(now);

    if (menu_open) {
        menu_task();
        return;
    }

    /* Input is read on every pass so nothing feels laggy; only drawing is
     * rate-limited, which merges a fast encoder spin into a few redraws. */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        slot_t slot = (slot_t)s;
        effect_id_t fx = slot_fx(slot);

        handle_toggle(slot);

        int32_t steps = input_encoder_steps(slot);
        if (steps != 0) {
            uint32_t p = selected[s];
            if (params_set_step(fx, p, (int32_t)params_get_step(fx, p) + steps)) {
                dirty_param[s] |= 1U << p;
            }
        }

        if (input_encoder_pressed(slot)) {
            dirty_param[s] |= 1U << selected[s];
            /* Past the last parameter on screen this moves to the next
             * page; past the very last one it wraps back to page 1. */
            selected[s] = (uint8_t)((selected[s] + 1) % effect_defs[fx].param_count);
            dirty_param[s] |= 1U << selected[s];
        }

        if (input_encoder_long_pressed(slot)) {
            menu_open_for(slot);
            return;
        }
    }

    if (now - last_redraw >= REDRAW_MS) {
        last_redraw = now;
        redraw_dirty();
    }
}
