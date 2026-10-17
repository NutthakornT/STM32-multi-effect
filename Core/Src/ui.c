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
#define TEXT_X          8       /* text inset inside a column */
#define TEXT_MAX_X      78      /* keep clear of the next column's divider */
#define BAR_W           64
#define BAR_H           5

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

static const uint16_t accent[NUM_SLOTS] = {
    [SLOT_DISTORTION] = RGB565(255, 90, 54),    /* red/orange */
    [SLOT_CHORUS]     = RGB565(34, 211, 238),   /* cyan */
    [SLOT_DELAY]      = RGB565(251, 191, 36),   /* amber */
    [SLOT_REVERB]     = RGB565(167, 139, 250),  /* violet */
};

/* ---- State ---- */
static uint8_t selected[NUM_SLOTS];           /* selected parameter per column */
static uint8_t dirty_header;                  /* bit per slot: name / ON-OFF */
static uint8_t dirty_param[NUM_SLOTS];        /* bit per parameter */
static bool dirty_clip;

static uint32_t last_redraw;
static uint32_t in_clips_seen, out_clips_seen;
static uint32_t in_clip_until, out_clip_until;
static bool in_clip_lit, out_clip_lit;

static uint16_t slot_colour(slot_t s)
{
    return params_get_enabled(s) ? accent[s] : UI_INACTIVE;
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
static void format_param(slot_t s, uint32_t p, char *value, const char **unit)
{
    const param_def_t *d = &slot_defs[s].param[p];
    float v = params_step_to_value(s, p, params_get_step(s, p));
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

    bool show_plus = d->min < 0.0f;   /* e.g. Level: "+6.0" vs "-6.0" */
    uint16_t room = TEXT_MAX_X - TEXT_X - 2 - text_width(*unit, 1);
    for (;;) {
        format_fixed(value, v, decimals, show_plus);
        if (decimals == 0 || text_width(value, 2) <= room) break;
        decimals--;
    }
}

/* ---- Drawing ---- */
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

    ILI9341_Draw_Text(slot_defs[s].name, x + TEXT_X, NAME_Y, colour, 1, UI_BLACK);
    uint16_t end = ILI9341_Draw_Text(on ? "ON" : "OFF", x + TEXT_X, ONOFF_Y,
                                     on ? colour : UI_LABEL, 1, UI_BLACK);
    ILI9341_Draw_Rectangle(end, ONOFF_Y, x + TEXT_MAX_X - end, LCD_CHAR_H, UI_BLACK);
}

/* Redraws one parameter block without clearing it first: text is drawn
 * with an opaque background and only the leftover area to its right is
 * cleared, so the digits being changed don't flicker. */
static void draw_param(slot_t s, uint32_t p)
{
    const param_def_t *d = &slot_defs[s].param[p];
    uint16_t x = s * COL_W;
    uint16_t y = PARAM_Y0 + p * PARAM_PITCH;
    bool is_selected = (selected[s] == p);
    uint16_t colour = slot_colour(s);

    /* Selection marker and label */
    ILI9341_Draw_Rectangle(x + 2, y, 2, 44, is_selected ? colour : UI_BLACK);
    ILI9341_Draw_Text(d->label, x + TEXT_X, y, is_selected ? colour : UI_LABEL, 1, UI_BLACK);

    /* Value (large) + unit (small), then clear what's left of the line */
    char value[12];
    const char *unit;
    format_param(s, p, value, &unit);
    uint16_t end = ILI9341_Draw_Text(value, x + TEXT_X, y + 11, UI_WHITE, 2, UI_BLACK);
    ILI9341_Draw_Rectangle(end, y + 11, 2, 16, UI_BLACK);
    ILI9341_Draw_Rectangle(end + 2, y + 11, text_width(unit, 1), 7, UI_BLACK);   /* above the unit */
    uint16_t unit_end = ILI9341_Draw_Text(unit, end + 2, y + 18, UI_LABEL, 1, UI_BLACK);
    ILI9341_Draw_Rectangle(end + 2, y + 26, unit_end - end - 2, 1, UI_BLACK); /* below the unit */
    if (unit_end < x + TEXT_MAX_X) {
        ILI9341_Draw_Rectangle(unit_end, y + 11, x + TEXT_MAX_X - unit_end, 16, UI_BLACK);
    }

    /* Bar: filled part + empty part */
    uint16_t fill = (uint16_t)(params_get_step(s, p) * BAR_W / PARAM_STEPS);
    ILI9341_Draw_Rectangle(x + TEXT_X, y + 33, fill, BAR_H, is_selected ? colour : UI_BAR_FILL);
    ILI9341_Draw_Rectangle(x + TEXT_X + fill, y + 33, BAR_W - fill, BAR_H, UI_BAR);
}

static void redraw_dirty(void)
{
    if (dirty_clip) {
        draw_clip();
        dirty_clip = false;
    }
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        if (dirty_header & (1U << s)) {
            draw_header((slot_t)s);
        }
        for (uint32_t p = 0; p < PARAMS_PER_SLOT; p++) {
            if (dirty_param[s] & (1U << p)) {
                draw_param((slot_t)s, p);
            }
        }
        dirty_param[s] = 0;
    }
    dirty_header = 0;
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

/* ---- Public ---- */
void ui_init(void)
{
    ILI9341_Init();
    draw_static();

    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        selected[s] = 0;   /* selection starts on parameter 1 */
        dirty_param[s] = (1U << PARAMS_PER_SLOT) - 1;
    }
    dirty_header = (1U << NUM_SLOTS) - 1;
    dirty_clip = true;
    redraw_dirty();

    in_clips_seen = effects_input_clip_count();
    out_clips_seen = effects_output_clip_count();
    last_redraw = HAL_GetTick();
}

void ui_task(void)
{
    uint32_t now = HAL_GetTick();

    /* Input is read on every pass so nothing feels laggy; only drawing is
     * rate-limited, which merges a fast encoder spin into a few redraws. */
    for (uint32_t s = 0; s < NUM_SLOTS; s++) {
        slot_t slot = (slot_t)s;

        int32_t steps = input_encoder_steps(slot);
        if (steps != 0) {
            uint32_t p = selected[s];
            if (params_set_step(slot, p, (int32_t)params_get_step(slot, p) + steps)) {
                dirty_param[s] |= 1U << p;
            }
        }

        if (input_encoder_pressed(slot)) {
            dirty_param[s] |= 1U << selected[s];
            selected[s] = (uint8_t)((selected[s] + 1) % PARAMS_PER_SLOT);
            dirty_param[s] |= 1U << selected[s];
        }
    }

    update_clip(now);

    if (now - last_redraw >= REDRAW_MS) {
        last_redraw = now;
        redraw_dirty();
    }
}
