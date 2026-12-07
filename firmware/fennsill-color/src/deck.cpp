#include "deck.h"

#include <stdio.h>

#include "panel.h"
#include "ui.h"

#include <esp_heap_caps.h>
#include <string.h>

namespace {

constexpr int kSlots = 5;
constexpr int kPoints = 24;

struct Card {
  bool used;
  bool oneshot;
  uint8_t kind;
  uint8_t chartType;
  uint8_t count;
  char slot[33];
  char title[81];
  char unit[17];
  char subtitle[81];
  char labels[kPoints][41];
  float values[kPoints];
  char explanations[kPoints][97];
  uint8_t *jpeg;
  size_t jpegLen;
  int pageW;
  int pageH;
  int scrollX;
  int scrollY;
  int hitX[kPoints];
  int hitY[kPoints];
  int hitW[kPoints];
  int hitH[kPoints];
};

Card cards[kSlots];
int order[kSlots];
int orderCount = 0;
int showing = 0;
bool callout = false;
int calloutIndex = -1;
bool finger = false;
int startX = 0;
int startY = 0;
int lastX = 0;
int lastY = 0;
int originScrollX = 0;
int originScrollY = 0;
bool drawn = false;

void copyField(char *dest, size_t destLen, const uint8_t *src, size_t srcLen) {
  size_t n = 0;
  while (n + 1 < destLen && n < srcLen && src[n] != 0) {
    dest[n] = (char)src[n];
    n++;
  }
  dest[n] = 0;
}

void clearCard(Card *card) {
  if (card->jpeg) heap_caps_free(card->jpeg);
  memset(card, 0, sizeof(*card));
}

void rebuildOrder() {
  orderCount = 0;
  for (int i = 0; i < kSlots; i++) {
    if (cards[i].used && cards[i].oneshot) order[orderCount++] = i;
  }
  for (int i = 0; i < kSlots; i++) {
    if (cards[i].used && !cards[i].oneshot) order[orderCount++] = i;
  }
  if (showing >= orderCount) showing = orderCount > 0 ? orderCount - 1 : 0;
}

int findSlot(const char *slot, bool oneshot) {
  for (int i = 0; i < kSlots; i++) {
    if (!cards[i].used) continue;
    if (oneshot && cards[i].oneshot) return i;
    if (!oneshot && strcmp(cards[i].slot, slot) == 0) return i;
  }
  return -1;
}

int emptySlot() {
  for (int i = 0; i < kSlots; i++) {
    if (!cards[i].used) return i;
  }
  return -1;
}

bool readCard(Card *card, const uint8_t *blob, size_t len) {
  if (len < 5 + 32 + 80 || blob[0] != 1) return false;
  uint8_t kind = blob[1];
  if (kind != 1 && kind != 2) return false;
  memset(card, 0, sizeof(*card));
  card->used = true;
  card->kind = kind;
  card->oneshot = blob[2] != 0;
  card->chartType = blob[3];
  card->count = blob[4];
  if (card->count > kPoints) return false;
  const uint8_t *p = blob + 5;
  size_t left = len - 5;
  if (left < 32 + 80) return false;
  copyField(card->slot, sizeof(card->slot), p, 32);
  p += 32;
  left -= 32;
  copyField(card->title, sizeof(card->title), p, 80);
  p += 80;
  left -= 80;
  if (kind == 2) {
    if (left < 4) return false;
    uint32_t jpegLen = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    p += 4;
    left -= 4;
    if (jpegLen == 0 || jpegLen > left || jpegLen > 512 * 1024) return false;
    card->jpeg = (uint8_t *)heap_caps_malloc(jpegLen, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!card->jpeg) return false;
    memcpy(card->jpeg, p, jpegLen);
    card->jpegLen = jpegLen;
    return true;
  }
  if (left < 16 + 80) return false;
  copyField(card->unit, sizeof(card->unit), p, 16);
  p += 16;
  left -= 16;
  copyField(card->subtitle, sizeof(card->subtitle), p, 80);
  p += 80;
  left -= 80;
  size_t pointBytes = (size_t)card->count * (40 + 4 + 96);
  if (left < pointBytes) return false;
  for (uint8_t i = 0; i < card->count; i++) {
    copyField(card->labels[i], sizeof(card->labels[i]), p, 40);
    p += 40;
    memcpy(&card->values[i], p, 4);
    p += 4;
    copyField(card->explanations[i], sizeof(card->explanations[i]), p, 96);
    p += 96;
  }
  return true;
}

void drawCallout(const Card *card) {
  if (!callout || calloutIndex < 0 || calloutIndex >= card->count) return;
  const uint16_t paper = panel_rgb(0xF7, 0xF5, 0xF1);
  const uint16_t ink = panel_rgb(0x0A, 0x0A, 0x0A);
  panel_rect(16, 400, 768, 68, paper);
  panel_rect(16, 400, 768, 2, ink);
  char line[120];
  snprintf(line, sizeof(line), "%s  %.4g%s", card->labels[calloutIndex], (double)card->values[calloutIndex], card->unit);
  panel_text(24, 408, line, ink, 2);
  if (card->explanations[calloutIndex][0]) {
    panel_text(24, 436, card->explanations[calloutIndex], ink, 1);
  }
}

void layoutBars(Card *card, bool horizontal) {
  int areaX = 24;
  int areaY = 96;
  int areaW = 752;
  int areaH = 290;
  float peak = 1.0f;
  for (uint8_t i = 0; i < card->count; i++) {
    float v = card->values[i] < 0 ? -card->values[i] : card->values[i];
    if (v > peak) peak = v;
  }
  int gap = card->count > 0 ? 8 : 0;
  if (!horizontal) {
    int slot = areaW / (card->count > 0 ? card->count : 1);
    int barW = slot - gap;
    if (barW < 4) barW = 4;
    for (uint8_t i = 0; i < card->count; i++) {
      float v = card->values[i] < 0 ? -card->values[i] : card->values[i];
      int h = (int)((v / peak) * (areaH - 28));
      if (h < 4) h = 4;
      int x = areaX + i * slot;
      int y = areaY + areaH - h;
      card->hitX[i] = x;
      card->hitY[i] = y;
      card->hitW[i] = barW;
      card->hitH[i] = h;
    }
  } else {
    int slot = areaH / (card->count > 0 ? card->count : 1);
    int barH = slot - 6;
    if (barH < 8) barH = 8;
    for (uint8_t i = 0; i < card->count; i++) {
      float v = card->values[i] < 0 ? -card->values[i] : card->values[i];
      int w = (int)((v / peak) * (areaW - 160));
      if (w < 4) w = 4;
      int x = areaX + 150;
      int y = areaY + i * slot;
      card->hitX[i] = x;
      card->hitY[i] = y;
      card->hitW[i] = w;
      card->hitH[i] = barH;
    }
  }
}

void drawChart(Card *card) {
  const uint16_t ink = panel_rgb(0x0A, 0x0A, 0x0A);
  const uint16_t accent = panel_rgb(0x1A, 0x4F, 0x8B);
  uint8_t kind = card->chartType;
  if (kind == 0) kind = card->count > 12 ? 2 : 1;
  if (kind == 4) {
    for (uint8_t i = 0; i < card->count; i++) {
      int y = 96 + i * 22;
      card->hitX[i] = 16;
      card->hitY[i] = y;
      card->hitW[i] = 768;
      card->hitH[i] = 20;
      char row[80];
      snprintf(row, sizeof(row), "%s   %.4g%s", card->labels[i], (double)card->values[i], card->unit);
      panel_text(24, y, row, ink, 1);
    }
    return;
  }
  if (kind == 3) layoutBars(card, true);
  else if (kind == 1) layoutBars(card, false);
  else {
    int areaX = 40;
    int areaY = 96;
    int areaW = 720;
    int areaH = 280;
    float peak = 1.0f;
    float floor = 0;
    for (uint8_t i = 0; i < card->count; i++) {
      if (card->values[i] > peak) peak = card->values[i];
      if (card->values[i] < floor) floor = card->values[i];
    }
    float span = peak - floor;
    if (span < 0.0001f) span = 1.0f;
    int prevX = 0;
    int prevY = 0;
    for (uint8_t i = 0; i < card->count; i++) {
      int x = areaX + (card->count <= 1 ? areaW / 2 : (i * areaW) / (card->count - 1));
      int y = areaY + areaH - (int)(((card->values[i] - floor) / span) * areaH);
      card->hitX[i] = x - 16;
      card->hitY[i] = y - 16;
      card->hitW[i] = 32;
      card->hitH[i] = 32;
      if (i > 0) panel_line(prevX, prevY, x, y, accent);
      panel_rect(x - 4, y - 4, 8, 8, accent);
      prevX = x;
      prevY = y;
    }
    return;
  }
  for (uint8_t i = 0; i < card->count; i++) {
    bool hot = callout && calloutIndex == i;
    panel_rect(card->hitX[i], card->hitY[i], card->hitW[i], card->hitH[i], hot ? ink : accent);
    if (kind == 3) panel_text(24, card->hitY[i], card->labels[i], ink, 1);
  }
}

bool pageScrolls(const Card *card) {
  return card->kind == 2 && (card->pageW > PANEL_W || card->pageH > PANEL_H);
}

void clampScroll(Card *card) {
  int maxX = card->pageW > PANEL_W ? card->pageW - PANEL_W : 0;
  int maxY = card->pageH > PANEL_H ? card->pageH - PANEL_H : 0;
  if (card->scrollX < 0) card->scrollX = 0;
  if (card->scrollY < 0) card->scrollY = 0;
  if (card->scrollX > maxX) card->scrollX = maxX;
  if (card->scrollY > maxY) card->scrollY = maxY;
}

bool showScroll(Card *card) {
  clampScroll(card);
  panel_set_page_dots(showing, orderCount);
  return panel_scroll_blit(card->scrollX, card->scrollY);
}

void drawJpeg(Card *card, int slot) {
  int w = 0;
  int h = 0;
  bool known = panel_jpeg_size(card->jpeg, card->jpegLen, &w, &h);
  bool scroll = known && (w > PANEL_W || h > PANEL_H);
  // Stop the scan before the new page is drawn. Starting it again from the
  // first pixel keeps the previous page's leftover pixels off this one.
  bool parked = panel_switch_begin();
  panel_set_page_dots(showing, orderCount);
  if (!scroll) {
    if (panel_scroll_owner() == slot) panel_scroll_invalidate(slot);
    if (!panel_draw_jpeg(card->jpeg, card->jpegLen, parked)) {
      panel_switch_framebuffer();
      ui_show_splash();
      card->pageW = PANEL_W;
      card->pageH = PANEL_H;
      return;
    }
    card->pageW = known ? w : PANEL_W;
    card->pageH = known ? h : PANEL_H;
    card->scrollX = 0;
    card->scrollY = 0;
    panel_page_dots();
    panel_switch_framebuffer();
    return;
  }
  if (!panel_scroll_ready(slot, w, h)) {
    if (!panel_scroll_decode(card->jpeg, card->jpegLen, w, h, slot)) {
      panel_switch_framebuffer();
      ui_show_splash();
      card->pageW = PANEL_W;
      card->pageH = PANEL_H;
      return;
    }
  }
  card->pageW = w;
  card->pageH = h;
  if (!panel_switch_window(card->scrollX, card->scrollY)) {
    panel_switch_framebuffer();
    ui_show_splash();
  }
}

void drawCurrent() {
  if (orderCount <= 0) return;
  Card *card = &cards[order[showing]];
  ui_pause();
  panel_set_page_dots(showing, orderCount);
  if (card->kind == 2 && card->jpeg && card->jpegLen) {
    drawJpeg(card, order[showing]);
    drawn = true;
    return;
  }
  bool parked = panel_switch_begin();
  (void)parked;
  const uint16_t paper = panel_rgb(0xF7, 0xF5, 0xF1);
  const uint16_t ink = panel_rgb(0x0A, 0x0A, 0x0A);
  panel_fill(paper);
  panel_text(16, 16, card->title[0] ? card->title : "Fennsill", ink, 3);
  char mark[16];
  snprintf(mark, sizeof(mark), "%d of %d", showing + 1, orderCount);
  panel_text(640, 24, mark, ink, 2);
  if (card->subtitle[0]) panel_text(16, 58, card->subtitle, ink, 1);
  drawChart(card);
  drawCallout(card);
  panel_page_dots();
  panel_switch_framebuffer();
  drawn = true;
}

int hitTest(const Card *card, int x, int y) {
  for (uint8_t i = 0; i < card->count; i++) {
    if (x >= card->hitX[i] && x < card->hitX[i] + card->hitW[i] && y >= card->hitY[i] && y < card->hitY[i] + card->hitH[i]) {
      return i;
    }
  }
  return -1;
}

}  // namespace

int deck_store(const uint8_t *blob, size_t len) {
  Card incoming;
  memset(&incoming, 0, sizeof(incoming));
  if (!readCard(&incoming, blob, len)) {
    if (incoming.jpeg) heap_caps_free(incoming.jpeg);
    return 0;
  }
  int slot = findSlot(incoming.slot, incoming.oneshot || incoming.slot[0] == 0);
  if (slot < 0) slot = emptySlot();
  if (slot < 0) {
    if (incoming.jpeg) heap_caps_free(incoming.jpeg);
    return -1;
  }
  bool wasNew = !cards[slot].used;
  uint8_t *oldJpeg = cards[slot].jpeg;
  cards[slot] = incoming;
  cards[slot].jpeg = incoming.jpeg;
  if (oldJpeg && oldJpeg != cards[slot].jpeg) heap_caps_free(oldJpeg);
  if (incoming.oneshot || incoming.slot[0] == 0) cards[slot].oneshot = true;
  rebuildOrder();
  for (int i = 0; i < orderCount; i++) {
    if (order[i] == slot) showing = i;
  }
  callout = false;
  calloutIndex = -1;
  drawn = false;
  (void)wasNew;
  panel_scroll_invalidate(slot);
  drawCurrent();
  return 1;
}

bool deck_active() { return orderCount > 0; }

void changeTab(int dir) {
  if (orderCount <= 1) return;
  showing = (showing + dir + orderCount) % orderCount;
  callout = false;
  drawn = false;
  drawCurrent();
}

void deck_poll() {
  if (orderCount <= 0) return;
  if (!drawn) drawCurrent();
  uint16_t x = 0;
  uint16_t y = 0;
  Card *card = &cards[order[showing]];
  if (touch_pressed(&x, &y)) {
    if (!finger) {
      startX = x;
      startY = y;
      originScrollX = card->scrollX;
      originScrollY = card->scrollY;
      finger = true;
    }
    lastX = x;
    lastY = y;
    if (pageScrolls(card)) {
      int prevX = card->scrollX;
      int prevY = card->scrollY;
      card->scrollX = originScrollX - (lastX - startX);
      card->scrollY = originScrollY - (lastY - startY);
      clampScroll(card);
      if (card->scrollX != prevX || card->scrollY != prevY) showScroll(card);
    }
    return;
  }
  if (!finger) return;
  finger = false;
  int dx = lastX - startX;
  int dy = lastY - startY;
  if (dx > -24 && dx < 24 && dy > -24 && dy < 24) {
    if (card->kind == 1) {
      int hit = hitTest(card, lastX, lastY);
      if (hit >= 0) {
        callout = true;
        calloutIndex = hit;
        drawn = false;
        drawCurrent();
      }
    }
    return;
  }
  bool sideways = dx > 48 || dx < -48;
  if (sideways && (dx > dy && dx > -dy || -dx > dy && -dx > -dy) && card->scrollX == originScrollX) {
    changeTab(dx < 0 ? 1 : -1);
    return;
  }
  // A page wider than the glass cannot follow the finger while the scan is
  // running. Park once on release and show the position the drag ended on.
  if (pageScrolls(card) && card->pageW > PANEL_W) {
    panel_scroll_settle(card->scrollX, card->scrollY);
  }
}
