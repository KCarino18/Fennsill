#pragma once

#include <Arduino.h>
#include <stddef.h>
#include <stdint.h>

// Waveshare ESP32-S3-Touch-LCD-7. 800x480, same page size as the e-ink panel.
static const int PANEL_W = 800;
static const int PANEL_H = 480;

bool panel_begin();
bool panel_ok();
void panel_splash(const char *device_id);
uint16_t panel_rgb(uint8_t r, uint8_t g, uint8_t b);
void panel_fill(uint16_t color);
void panel_rect(int x, int y, int w, int h, uint16_t color);
void panel_text(int x, int y, const char *text, uint16_t color, uint8_t size);
void panel_line(int x0, int y0, int x1, int y1, uint16_t color);
void panel_push(int32_t x, int32_t y, int32_t w, int32_t h, const uint16_t *pixels);
bool panel_draw_mono(const uint8_t *frame);
bool panel_draw_jpeg(const uint8_t *jpeg, size_t len, bool parked = false);
bool panel_jpeg_size(const uint8_t *jpeg, size_t len, int *width, int *height);
bool panel_scroll_decode(const uint8_t *jpeg, size_t len, int width, int height, int slot);
bool panel_scroll_ready(int slot, int width, int height);
int panel_scroll_owner();
void panel_scroll_invalidate(int slot);
bool panel_scroll_blit(int sx, int sy);
// Park, paint the thumb, then start the page. Used when the finger lifts.
bool panel_scroll_settle(int sx, int sy);
// Park the scan, draw the next page, then start it from the first pixel.
bool panel_switch_begin();
void panel_switch_framebuffer();
bool panel_switch_window(int sx, int sy, bool paintThumb = false);
void panel_scroll_hide_bar(int sx, int sy);
void panel_set_page_dots(int index, int count);
void panel_page_dots();
bool touch_pressed(uint16_t *x, uint16_t *y);
