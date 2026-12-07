#include "ui.h"

#include "panel.h"

#include <lvgl.h>
#include <string.h>

namespace {

constexpr int BUF_LINES = 40;

UiAction on_yes = nullptr;
UiAction on_no = nullptr;
bool paused = false;
bool started = false;

lv_color_t *buf1 = nullptr;
lv_disp_draw_buf_t draw_buf;
lv_obj_t *splash = nullptr;
lv_obj_t *update_scr = nullptr;
lv_obj_t *update_version = nullptr;

void flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color) {
  int32_t w = area->x2 - area->x1 + 1;
  int32_t h = area->y2 - area->y1 + 1;
  panel_push(area->x1, area->y1, w, h, (const uint16_t *)color);
  lv_disp_flush_ready(drv);
}

void touch_cb(lv_indev_drv_t *drv, lv_indev_data_t *data) {
  (void)drv;
  uint16_t x = 0;
  uint16_t y = 0;
  if (touch_pressed(&x, &y)) {
    data->state = LV_INDEV_STATE_PR;
    data->point.x = x;
    data->point.y = y;
  } else {
    data->state = LV_INDEV_STATE_REL;
  }
}

void yes_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED && on_yes) on_yes();
}

void no_event(lv_event_t *event) {
  if (lv_event_get_code(event) == LV_EVENT_CLICKED && on_no) on_no();
}

lv_obj_t *make_button(lv_obj_t *parent, const char *text, lv_color_t color, lv_event_cb_t cb) {
  lv_obj_t *button = lv_btn_create(parent);
  lv_obj_set_size(button, 300, 110);
  lv_obj_set_style_bg_color(button, color, 0);
  lv_obj_add_event_cb(button, cb, LV_EVENT_CLICKED, nullptr);
  lv_obj_t *label = lv_label_create(button);
  lv_label_set_text(label, text);
  lv_obj_set_style_text_font(label, &lv_font_montserrat_28, 0);
  lv_obj_center(label);
  return button;
}

}  // namespace

void ui_begin(UiAction yes, UiAction no) {
  on_yes = yes;
  on_no = no;
  lv_init();
  const size_t pixels = (size_t)PANEL_W * BUF_LINES;
  buf1 = (lv_color_t *)heap_caps_malloc(pixels * sizeof(lv_color_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_DMA);
  if (!buf1) buf1 = (lv_color_t *)heap_caps_malloc(pixels * sizeof(lv_color_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf1) {
    Serial.println("ERR display not detected");
    return;
  }
  lv_disp_draw_buf_init(&draw_buf, buf1, nullptr, pixels);

  static lv_disp_drv_t disp_drv;
  lv_disp_drv_init(&disp_drv);
  disp_drv.hor_res = PANEL_W;
  disp_drv.ver_res = PANEL_H;
  disp_drv.flush_cb = flush_cb;
  disp_drv.draw_buf = &draw_buf;
  lv_disp_drv_register(&disp_drv);

  static lv_indev_drv_t indev_drv;
  lv_indev_drv_init(&indev_drv);
  indev_drv.type = LV_INDEV_TYPE_POINTER;
  indev_drv.read_cb = touch_cb;
  lv_indev_drv_register(&indev_drv);

  splash = lv_obj_create(NULL);
  lv_obj_set_style_bg_color(splash, lv_color_hex(0xF7F5F1), 0);

  update_scr = lv_obj_create(NULL);
  lv_obj_set_style_bg_color(update_scr, lv_color_hex(0x0B1F3A), 0);
  lv_obj_t *heading = lv_label_create(update_scr);
  lv_label_set_text(heading, "Software update");
  lv_obj_set_style_text_font(heading, &lv_font_montserrat_28, 0);
  lv_obj_set_style_text_color(heading, lv_color_hex(0xFFFFFF), 0);
  lv_obj_set_pos(heading, 36, 48);
  update_version = lv_label_create(update_scr);
  lv_label_set_text(update_version, "");
  lv_obj_set_style_text_font(update_version, &lv_font_montserrat_20, 0);
  lv_obj_set_style_text_color(update_version, lv_color_hex(0xE8A838), 0);
  lv_obj_set_pos(update_version, 36, 110);
  lv_obj_t *yes_btn = make_button(update_scr, "Yes", lv_color_hex(0x1F7A3A), yes_event);
  lv_obj_set_pos(yes_btn, 48, 250);
  lv_obj_t *no_btn = make_button(update_scr, "No", lv_color_hex(0x8C2F2F), no_event);
  lv_obj_set_pos(no_btn, 440, 250);

  started = true;
  ui_show_splash();
}

void ui_set_id(const char *device_id) {
  (void)device_id;
}

void ui_show_splash() {
  if (!started) return;
  panel_splash(nullptr);
  paused = true;
  lv_scr_load(splash);
}

void ui_show_update(const char *version) {
  if (!started) return;
  paused = false;
  lv_label_set_text(update_version, version ? version : "");
  lv_scr_load(update_scr);
}

void ui_pause() { paused = true; }

void ui_poll() {
  if (!started || paused) return;
  lv_timer_handler();
}
