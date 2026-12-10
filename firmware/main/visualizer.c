#include "visualizer.h"

#include <math.h>

#include "audio.h"

LV_FONT_DECLARE(oc_font_small);

#define POINTS 48
#define PI 3.14159265358979323846f

static struct {
    lv_obj_t *page;
    lv_obj_t *drawing;
    lv_obj_t *status;
    lv_timer_t *timer;
    ui_screen_t screen;
    audio_frame_t frame;
    float x[POINTS + 1];
    float y[POINTS + 1];
} s;

static void line(lv_layer_t *layer, float x1, float y1, float x2, float y2,
                 lv_color_t color, int width, lv_opa_t opacity)
{
    lv_draw_line_dsc_t d;
    lv_draw_line_dsc_init(&d);
    d.p1.x = x1;
    d.p1.y = y1;
    d.p2.x = x2;
    d.p2.y = y2;
    d.color = color;
    d.width = width;
    d.opa = opacity;
    d.round_start = d.round_end = true;
    lv_draw_line(layer, &d);
}

static float band(float position)
{
    const int low = (int)position % AUDIO_BANDS;
    const int high = (low + 1) % AUDIO_BANDS;
    const float fraction = position - floorf(position);
    return s.frame.bands[low] * (1 - fraction) + s.frame.bands[high] * fraction;
}

static void bars(lv_layer_t *layer, float cx, float cy)
{
    for (int i = 0; i < 5; i++) {
        float amplitude = 0;
        for (int j = i * AUDIO_BANDS / 5; j < (i + 1) * AUDIO_BANDS / 5; j++) {
            amplitude = fmaxf(amplitude, s.frame.bands[j]);
        }
        const float x = cx + (i - 2) * 52;
        line(layer, x, cy + 90, x, cy + 90 - 8 - amplitude * 180,
             lv_color_white(), 28, LV_OPA_COVER);
    }
}

static void radial(lv_layer_t *layer, float cx, float cy)
{
    for (int i = 0; i < POINTS; i++) {
        const float amplitude = band((float)i * AUDIO_BANDS / POINTS);
        const float inner = 112, outer = inner + 5 + amplitude * 78;
        const lv_color_t color = lv_color_mix(lv_color_hex(0xF89BCD), lv_color_hex(0x9FE6FF),
                                              (uint8_t)(255 * (0.5f + 0.5f * s.y[i])));
        line(layer, cx + inner * s.x[i], cy + inner * s.y[i],
             cx + outer * s.x[i], cy + outer * s.y[i], lv_color_black(), 8, 100);
        line(layer, cx + inner * s.x[i], cy + inner * s.y[i],
             cx + outer * s.x[i], cy + outer * s.y[i], color, 4, LV_OPA_COVER);
    }
}

static void draw(lv_event_t *event)
{
    lv_area_t area;
    lv_obj_get_coords(s.page, &area);
    lv_layer_t *layer = lv_event_get_layer(event);
    const float cx = area.x1 + OC_SCREEN_SIZE / 2, cy = area.y1 + OC_SCREEN_SIZE / 2;
    if (s.screen == UI_SCREEN_ORBIT) bars(layer, cx, cy);
    else radial(layer, cx, cy);
}

static void tick(lv_timer_t *timer)
{
    const audio_status_t status = audio_snapshot(&s.frame);
    if (status == AUDIO_FAILED) lv_obj_remove_flag(s.status, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(s.status, LV_OBJ_FLAG_HIDDEN);
    lv_obj_invalidate(s.drawing);
}

lv_obj_t *visualizer_create(lv_obj_t *parent)
{
    s.page = lv_obj_create(parent);
    lv_obj_remove_style_all(s.page);
    lv_obj_set_size(s.page, OC_SCREEN_SIZE, OC_SCREEN_SIZE);
    lv_obj_center(s.page);
    lv_obj_set_style_bg_color(s.page, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s.page, LV_OPA_COVER, 0);
    lv_obj_remove_flag(s.page, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(s.page, LV_OBJ_FLAG_HIDDEN);
    s.drawing = lv_obj_create(s.page);
    lv_obj_remove_style_all(s.drawing);
    lv_obj_set_size(s.drawing, OC_SCREEN_SIZE, OC_SCREEN_SIZE);
    lv_obj_remove_flag(s.drawing, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(s.drawing, draw, LV_EVENT_DRAW_MAIN, NULL);
    s.status = lv_label_create(s.page);
    lv_label_set_text(s.status, "Microphone unavailable");
    lv_obj_set_style_text_font(s.status, &oc_font_small, 0);
    lv_obj_set_style_text_align(s.status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s.status, lv_color_hex(0xD5D5E0), 0);
    lv_obj_set_width(s.status, 260);
    lv_obj_align(s.status, LV_ALIGN_TOP_MID, 0, 60);
    lv_obj_remove_flag(s.status, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(s.status, LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i <= POINTS; i++) {
        s.x[i] = cosf(2 * PI * (i % POINTS) / POINTS - PI / 2);
        s.y[i] = sinf(2 * PI * (i % POINTS) / POINTS - PI / 2);
    }
    s.timer = lv_timer_create(tick, 40, NULL);
    lv_timer_pause(s.timer);
    return s.page;
}

void visualizer_show(ui_screen_t screen, bool visible)
{
    s.screen = screen;
    if (screen == UI_SCREEN_RADIAL) {
        /* Invalidate only the animated bars, not the whole display. */
        lv_obj_set_pos(s.drawing, (OC_SCREEN_SIZE - 408) / 2, (OC_SCREEN_SIZE - 408) / 2);
        lv_obj_set_size(s.drawing, 408, 408);
    } else {
        lv_obj_set_pos(s.drawing, 0, 0);
        lv_obj_set_size(s.drawing, OC_SCREEN_SIZE, OC_SCREEN_SIZE);
    }
    if (visible) {
        lv_obj_remove_flag(s.page, LV_OBJ_FLAG_HIDDEN);
        lv_timer_resume(s.timer);
    } else {
        lv_obj_add_flag(s.page, LV_OBJ_FLAG_HIDDEN);
        lv_timer_pause(s.timer);
    }
    audio_set_active(visible);
}
