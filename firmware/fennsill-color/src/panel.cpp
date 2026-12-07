#include "panel.h"

#include "splash_frame.h"

#include <string.h>

#include <TJpg_Decoder.h>
#include <esp_heap_caps.h>
#include <soc/gdma_channel.h>
#include <soc/gdma_struct.h>
#include <soc/lcd_cam_struct.h>
#include <esp32s3/rom/cache.h>
#include <Wire.h>
#include <LovyanGFX.hpp>
#include <lgfx/v1/platforms/esp32s3/Bus_RGB.hpp>
#include <lgfx/v1/platforms/esp32s3/Panel_RGB.hpp>

void pause_lcd_dma();
void resume_lcd_dma();

namespace {

// CH422G: the I2C address selects the register. 0x24 sets direction, 0x38 writes the pins.
constexpr uint8_t CH422G_MODE = 0x24;
constexpr uint8_t CH422G_IO = 0x38;
constexpr uint8_t IO_OUTPUT = 0x01;

// Bit map used by the Waveshare 7-inch demo (backlight byte 0x1E).
constexpr uint8_t EXIO_TP_RST = 1 << 1;
constexpr uint8_t EXIO_BL = 1 << 2;
constexpr uint8_t EXIO_LCD_RST = 1 << 3;
constexpr uint8_t EXIO_SD_CS = 1 << 4;
// EXIO5 (bit 5) is the USB/CAN mux. Leave it low or the USB-C port drops off the PC.
constexpr uint8_t EXIO_LCD_VDD = 1 << 6;

constexpr int TOUCH_SDA = 8;
constexpr int TOUCH_SCL = 9;
constexpr int TOUCH_INT = 4;
constexpr uint16_t GT_STATUS = 0x814E;
constexpr uint16_t GT_POINT = 0x814F;

class LGFX : public lgfx::LGFX_Device {
 public:
  lgfx::Bus_RGB bus;
  lgfx::Panel_RGB panel;

  LGFX() {
    {
      auto cfg = panel.config();
      cfg.memory_width = PANEL_W;
      cfg.memory_height = PANEL_H;
      cfg.panel_width = PANEL_W;
      cfg.panel_height = PANEL_H;
      cfg.offset_x = 0;
      cfg.offset_y = 0;
      panel.config(cfg);
      auto detail = panel.config_detail();
      detail.use_psram = 1;
      panel.config_detail(detail);
    }
    {
      auto cfg = bus.config();
      cfg.panel = &panel;
      cfg.pin_d0 = GPIO_NUM_14;
      cfg.pin_d1 = GPIO_NUM_38;
      cfg.pin_d2 = GPIO_NUM_18;
      cfg.pin_d3 = GPIO_NUM_17;
      cfg.pin_d4 = GPIO_NUM_10;
      cfg.pin_d5 = GPIO_NUM_39;
      cfg.pin_d6 = GPIO_NUM_0;
      cfg.pin_d7 = GPIO_NUM_45;
      cfg.pin_d8 = GPIO_NUM_48;
      cfg.pin_d9 = GPIO_NUM_47;
      cfg.pin_d10 = GPIO_NUM_21;
      cfg.pin_d11 = GPIO_NUM_1;
      cfg.pin_d12 = GPIO_NUM_2;
      cfg.pin_d13 = GPIO_NUM_42;
      cfg.pin_d14 = GPIO_NUM_41;
      cfg.pin_d15 = GPIO_NUM_40;
      cfg.pin_henable = GPIO_NUM_5;
      cfg.pin_vsync = GPIO_NUM_3;
      cfg.pin_hsync = GPIO_NUM_46;
      cfg.pin_pclk = GPIO_NUM_7;
      cfg.freq_write = 16000000;
      cfg.hsync_polarity = 0;
      cfg.hsync_front_porch = 8;
      cfg.hsync_pulse_width = 4;
      cfg.hsync_back_porch = 8;
      cfg.vsync_polarity = 0;
      cfg.vsync_front_porch = 8;
      cfg.vsync_pulse_width = 4;
      cfg.vsync_back_porch = 8;
      cfg.pclk_active_neg = 1;
      cfg.de_idle_high = 0;
      cfg.pclk_idle_high = 0;
      bus.config(cfg);
      panel.setBus(&bus);
    }
    setPanel(&panel);
  }
};

LGFX tft;
uint8_t io_shadow = 0;
uint8_t gt_addr = 0x5D;
bool ready = false;

bool ch422g_write(uint8_t addr, uint8_t value) {
  Wire.beginTransmission(addr);
  Wire.write(value);
  return Wire.endTransmission() == 0;
}

void ch422g_apply() {
  ch422g_write(CH422G_IO, io_shadow);
}

void ch422g_set(uint8_t mask, bool high) {
  if (high) io_shadow = (uint8_t)(io_shadow | mask);
  else io_shadow = (uint8_t)(io_shadow & ~mask);
  ch422g_apply();
}

bool gt_write(uint16_t reg, const uint8_t *data, size_t len) {
  Wire.beginTransmission(gt_addr);
  Wire.write((uint8_t)(reg >> 8));
  Wire.write((uint8_t)(reg & 0xFF));
  for (size_t i = 0; i < len; i++) Wire.write(data[i]);
  return Wire.endTransmission() == 0;
}

bool gt_read(uint16_t reg, uint8_t *data, size_t len) {
  Wire.beginTransmission(gt_addr);
  Wire.write((uint8_t)(reg >> 8));
  Wire.write((uint8_t)(reg & 0xFF));
  if (Wire.endTransmission(false) != 0) return false;
  if (Wire.requestFrom((int)gt_addr, (int)len) != (int)len) return false;
  for (size_t i = 0; i < len; i++) data[i] = Wire.read();
  return true;
}

bool probe_gt(uint8_t addr) {
  Wire.beginTransmission(addr);
  return Wire.endTransmission() == 0;
}

void touch_reset() {
  // INT low during reset selects GT911 address 0x5D. USB mux stays low the whole time.
  pinMode(TOUCH_INT, OUTPUT);
  digitalWrite(TOUCH_INT, LOW);
  ch422g_set(EXIO_TP_RST, false);
  delay(20);
  ch422g_set(EXIO_TP_RST, true);
  delay(50);
  pinMode(TOUCH_INT, INPUT);
  if (probe_gt(0x5D)) gt_addr = 0x5D;
  else if (probe_gt(0x14)) gt_addr = 0x14;
  uint8_t zero = 0;
  gt_write(GT_STATUS, &zero, 1);
  Serial.printf("GT911 address 0x%02X\n", gt_addr);
}

constexpr int JPG_BAND = 16;
uint16_t jpgSample = 0;
int jpgBlocks = 0;
bool jpgGot = false;
uint16_t *jpgBand = nullptr;
int jpgBandY = 0;
const uint8_t *scrollJpeg = nullptr;
size_t scrollLen = 0;
int scrollW = 0;
int scrollH = 0;
int scrollStride = 0;
int scrollSlot = -1;
uint16_t *barBackup = nullptr;
int barPaintY = -1;
int barPaintH = 0;
uint8_t *scrollRaw = nullptr;
uint16_t *scrollCanvas = nullptr;
uint16_t *scrollBand = nullptr;
int scrollBandY = 0;
bool switchParked = false;
int pageDotIndex = 0;
int pageDotCount = 0;
// Dots live in their own strip. Copying them into the page while the panel is
// scanning that page steals the memory bus, and the picture wiggles.
constexpr int DOT_BAND = 16;
uint8_t *dotRaw = nullptr;
uint16_t *dotBar = nullptr;
int dotBarIndex = -1;
int dotBarCount = -1;
bool dotBarReady = false;

bool ensure_dot_bar() {
  if (dotBar) return true;
  dotRaw = (uint8_t *)heap_caps_malloc((size_t)DOT_BAND * PANEL_W * sizeof(uint16_t) + 64,
                                      MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!dotRaw) return false;
  dotBar = (uint16_t *)(((uintptr_t)dotRaw + 63) & ~(uintptr_t)63);
  return true;
}

void stamp_dot_bar(int cx, int cy, int radius, uint16_t color) {
  for (int dy = -radius; dy <= radius; dy++) {
    int y = cy + dy;
    if (y < 0 || y >= DOT_BAND) continue;
    for (int dx = -radius; dx <= radius; dx++) {
      if (dx * dx + dy * dy > radius * radius) continue;
      int x = cx + dx;
      if (x < 0 || x >= PANEL_W) continue;
      dotBar[(size_t)y * PANEL_W + x] = color;
    }
  }
}

void writeback_dot_bar() {
  uintptr_t addr = (uintptr_t)dotBar & ~(uintptr_t)63;
  uintptr_t end = (uintptr_t)dotBar + (size_t)DOT_BAND * PANEL_W * sizeof(uint16_t);
  end = (end + 63) & ~(uintptr_t)63;
  while (addr < end) {
    uint32_t n = (uint32_t)((end - addr) > 32768 ? 32768 : (end - addr));
    Cache_WriteBack_Addr((uint32_t)addr, n);
    addr += n;
  }
}

void prepare_dot_bar(bool parked) {
  if (pageDotCount < 2) return;
  if (!ensure_dot_bar()) return;
  if (dotBarReady && dotBarIndex == pageDotIndex && dotBarCount == pageDotCount) return;
  if (!parked && dotBarReady) return;
  uint16_t paper = panel_rgb(244, 241, 234);
  if (parked && scrollCanvas && scrollStride >= PANEL_W && scrollH > 90) {
    paper = scrollCanvas[(size_t)80 * scrollStride + 2];
  }
  int n = DOT_BAND * PANEL_W;
  for (int i = 0; i < n; i++) dotBar[i] = paper;
  int shown = pageDotCount > 5 ? 5 : pageDotCount;
  int gap = 18;
  int x0 = (PANEL_W - shown * gap) / 2 + gap / 2;
  int cy = DOT_BAND / 2;
  uint16_t gold = panel_rgb(196, 165, 116);
  uint16_t dim = panel_rgb(90, 88, 82);
  uint16_t ink = panel_rgb(12, 12, 12);
  for (int i = 0; i < shown; i++) {
    int cx = x0 + i * gap;
    bool on = i == pageDotIndex;
    stamp_dot_bar(cx, cy, on ? 6 : 5, ink);
    stamp_dot_bar(cx, cy, on ? 4 : 3, on ? gold : dim);
  }
  writeback_dot_bar();
  dotBarIndex = pageDotIndex;
  dotBarCount = pageDotCount;
  dotBarReady = true;
}

void jpg_flush(int rows) {
  if (!jpgBand || rows <= 0) return;
  for (int i = 0; i < rows; i++) {
    tft.pushImage(0, jpgBandY + i, PANEL_W, 1, jpgBand + (size_t)i * PANEL_W);
  }
  yield();
}

bool jpg_out(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *bitmap) {
  // Rows stay in internal RAM. A full-frame copy in PSRAM is read back wrong
  // while the LCD is scanning PSRAM, and that is what lands on the glass as snow.
  if (!jpgBand || x < 0 || y < 0 || x >= PANEL_W || y >= PANEL_H || w == 0 || h == 0 || !bitmap) return 1;
  while (y >= jpgBandY + JPG_BAND) {
    jpg_flush(JPG_BAND);
    jpgBandY += JPG_BAND;
    if (jpgBandY >= PANEL_H) return 1;
    memset(jpgBand, 0, (size_t)JPG_BAND * PANEL_W * sizeof(uint16_t));
  }
  if (!jpgGot && x <= 10 && (int)x + w > 10 && y <= 80 && (int)y + h > 80) {
    jpgSample = bitmap[(size_t)(80 - y) * w + (10 - x)];
    jpgGot = true;
  }
  jpgBlocks++;
  uint16_t dw = w;
  uint16_t dh = h;
  if ((int)x + dw > PANEL_W) dw = (uint16_t)(PANEL_W - x);
  if ((int)y + dh > PANEL_H) dh = (uint16_t)(PANEL_H - y);
  if (dw == 0 || dh == 0) return 1;
  int localY = y - jpgBandY;
  for (uint16_t row = 0; row < dh; row++) {
    memcpy(jpgBand + ((size_t)localY + row) * PANEL_W + x,
           bitmap + (size_t)row * w,
           (size_t)dw * sizeof(uint16_t));
  }
  return 1;
}

void canvas_store_band(int rows) {
  if (!scrollCanvas || !scrollBand || rows <= 0 || scrollBandY >= scrollH) return;
  if (scrollBandY + rows > scrollH) rows = scrollH - scrollBandY;
  for (int r = 0; r < rows; r++) {
    memcpy(scrollCanvas + (size_t)(scrollBandY + r) * scrollStride,
           scrollBand + (size_t)r * scrollW,
           (size_t)scrollW * sizeof(uint16_t));
  }
}

bool canvas_out(int16_t x, int16_t y, uint16_t w, uint16_t h, uint16_t *bitmap) {
  if (!scrollBand || x < 0 || y < 0 || x >= scrollW || y >= scrollH || w == 0 || h == 0 || !bitmap) return 1;
  int dw = w;
  if (x + dw > scrollW) dw = scrollW - x;
  if (dw <= 0) return 1;
  for (uint16_t row = 0; row < h; row++) {
    int iy = (int)y + row;
    if (iy < scrollBandY || iy >= scrollH) continue;
    while (iy >= scrollBandY + JPG_BAND) {
      canvas_store_band(JPG_BAND);
      scrollBandY += JPG_BAND;
      if (scrollBandY >= scrollH) return 1;
      memset(scrollBand, 0, (size_t)JPG_BAND * scrollW * sizeof(uint16_t));
    }
    memcpy(scrollBand + ((size_t)(iy - scrollBandY) * scrollW) + x,
           bitmap + (size_t)row * w,
           (size_t)dw * sizeof(uint16_t));
  }
  return 1;
}

}  // namespace

bool panel_begin() {
  Wire.begin(TOUCH_SDA, TOUCH_SCL);
  Wire.setClock(400000);
  if (!ch422g_write(CH422G_MODE, IO_OUTPUT)) {
    Serial.println("ERR display not detected");
    ready = false;
    return false;
  }
  // Panel power on and USB selected before the RGB bus starts. Reset stays held.
  io_shadow = EXIO_SD_CS | EXIO_LCD_VDD;
  ch422g_apply();
  delay(20);
  ch422g_set(EXIO_LCD_RST, true);
  delay(50);

  ready = tft.init();
  if (!ready) {
    Serial.println("ERR display not detected");
    return false;
  }
  touch_reset();
  ch422g_set(EXIO_BL, true);
  tft.fillScreen(tft.color565(0xF7, 0xF5, 0xF1));
  return true;
}

bool panel_ok() { return ready; }

uint16_t panel_rgb(uint8_t r, uint8_t g, uint8_t b) {
  return tft.color565(r, g, b);
}

void panel_fill(uint16_t color) {
  if (!ready) return;
  if (!switchParked) tft.bus.showFrameBuffer();
  tft.fillScreen(color);
}

void panel_rect(int x, int y, int w, int h, uint16_t color) {
  if (!ready || w <= 0 || h <= 0) return;
  tft.fillRect(x, y, w, h, color);
}

void panel_text(int x, int y, const char *text, uint16_t color, uint8_t size) {
  if (!ready || !text) return;
  tft.setTextColor(color);
  tft.setTextSize(size);
  tft.setCursor(x, y);
  tft.print(text);
}

void panel_line(int x0, int y0, int x1, int y1, uint16_t color) {
  if (!ready) return;
  tft.drawLine(x0, y0, x1, y1, color);
}

void panel_splash(const char *device_id) {
  (void)device_id;
  if (!ready) return;
  tft.bus.showFrameBuffer();
  // Same centered FennSill wordmark as the e-ink frame. Paper and ink are the
  // print design-doc colors. The device id stays on the READY line.
  const uint16_t paper = tft.color565(0xF7, 0xF5, 0xF1);
  const uint16_t ink = tft.color565(0x0A, 0x0A, 0x0A);
  uint16_t row[PANEL_W];
  for (int y = 0; y < PANEL_H; y++) {
    const uint8_t *src = SPLASH_FRAME + y * (PANEL_W / 8);
    for (int x = 0; x < PANEL_W; x++) {
      bool white = src[x >> 3] & (0x80 >> (x & 7));
      row[x] = white ? paper : ink;
    }
    tft.pushImage(0, y, PANEL_W, 1, row);
  }
}

void panel_push(int32_t x, int32_t y, int32_t w, int32_t h, const uint16_t *pixels) {
  if (!ready || w <= 0 || h <= 0) return;
  tft.pushImage(x, y, w, h, pixels);
}

bool panel_draw_mono(const uint8_t *frame) {
  if (!ready) return false;
  tft.bus.showFrameBuffer();
  uint16_t line[PANEL_W];
  for (int y = 0; y < PANEL_H; y++) {
    const uint8_t *row = frame + (size_t)y * 100;
    for (int x = 0; x < PANEL_W; x++) {
      bool white = row[x >> 3] & (0x80 >> (x & 7));
      line[x] = white ? 0xFFFF : 0x0000;
    }
    tft.pushImage(0, y, PANEL_W, 1, line);
  }
  return true;
}

void pause_lcd_dma() {
  for (int i = 0; i < SOC_GDMA_PAIRS_PER_GROUP; i++) {
    if (GDMA.channel[i].out.peri_sel.sel == SOC_GDMA_TRIG_PERIPH_LCD0) {
      GDMA.channel[i].out.link.stop = 1;
      // The VSYNC interrupt starts this channel again. A hard wait never ends.
      for (int n = 0; n < 2000 && !GDMA.channel[i].out.link.park; n++) {}
    }
  }
}

void resume_lcd_dma() {
  for (int i = 0; i < SOC_GDMA_PAIRS_PER_GROUP; i++) {
    if (GDMA.channel[i].out.peri_sel.sel == SOC_GDMA_TRIG_PERIPH_LCD0) {
      GDMA.channel[i].out.link.start = 1;
    }
  }
}

bool panel_draw_jpeg(const uint8_t *jpeg, size_t len, bool parked) {
  if (!ready || !jpeg || len < 4) return false;
  if (!parked) tft.bus.showFrameBuffer();
  // The LCD DMA is reading PSRAM at the same time. Copying the photo out of
  // PSRAM while that runs hands the decoder a broken file, which draws as snow.
  // Pixel rows have to live in internal RAM. Reserve them before the file copy.
  jpgBand = (uint16_t *)heap_caps_malloc((size_t)JPG_BAND * PANEL_W * sizeof(uint16_t),
                                        MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!jpgBand) return false;
  uint8_t *local = (uint8_t *)heap_caps_malloc(len, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint8_t *src = jpeg;
  if (local) {
    // The scan is already parked on a tab change. Pausing it again starts the
    // DMA on the wrong descriptor and tears the page.
    if (!parked) pause_lcd_dma();
    memcpy(local, jpeg, len);
    if (!parked) resume_lcd_dma();
    src = local;
  }
  memset(jpgBand, 0, (size_t)JPG_BAND * PANEL_W * sizeof(uint16_t));
  jpgBandY = 0;
  jpgBlocks = 0;
  jpgSample = 0;
  jpgGot = false;
  TJpgDec.setJpgScale(1);
  // pushImage copies these words straight into the panel buffer. That buffer
  // is byte-swapped RGB565. Black and white survive either order; a photo does not.
  TJpgDec.setSwapBytes(true);
  TJpgDec.setCallback(jpg_out);
  JRESULT rc = TJpgDec.drawJpg(0, 0, src, len);
  if (rc == JDR_OK) {
    int rows = PANEL_H - jpgBandY;
    if (rows > JPG_BAND) rows = JPG_BAND;
    jpg_flush(rows);
  }
  uint16_t fb = tft.readPixel(10, 80);
  Serial0.printf("JPEG len=%u mem=%d rc=%d blocks=%d pix=%04x fb=%04x\n",
                 (unsigned)len, local ? 1 : 0, (int)rc, jpgBlocks, jpgSample, fb);
  heap_caps_free(jpgBand);
  jpgBand = nullptr;
  if (local) heap_caps_free(local);
  return rc == JDR_OK;
}

bool panel_jpeg_size(const uint8_t *jpeg, size_t len, int *width, int *height) {
  if (!jpeg || len < 4 || jpeg[0] != 0xFF || jpeg[1] != 0xD8 || !width || !height) return false;
  size_t i = 2;
  while (i + 8 < len) {
    if (jpeg[i] != 0xFF) {
      i++;
      continue;
    }
    while (i < len && jpeg[i] == 0xFF) i++;
    if (i >= len) return false;
    uint8_t marker = jpeg[i++];
    if (marker == 0x01 || marker == 0xD9 || (marker >= 0xD0 && marker <= 0xD7)) continue;
    if (i + 1 >= len) return false;
    uint16_t seglen = ((uint16_t)jpeg[i] << 8) | jpeg[i + 1];
    if (marker == 0xC0) {
      if (i + 6 >= len) return false;
      *height = ((int)jpeg[i + 3] << 8) | jpeg[i + 4];
      *width = ((int)jpeg[i + 5] << 8) | jpeg[i + 6];
      return *width > 0 && *height > 0;
    }
    if (marker == 0xC2) return false;
    if (seglen < 2 || i + seglen > len) return false;
    i += seglen;
  }
  return false;
}

static bool scroll_size_ok(int width, int height) {
  if (width < PANEL_W || height < PANEL_H) return false;
  if (width > 1600 || height > 2880) return false;
  if ((width % 8) || (height % 8)) return false;
  if ((int64_t)width * height > (int64_t)PANEL_W * 2880) return false;
  return width > PANEL_W || height > PANEL_H;
}

int panel_scroll_owner() { return scrollSlot; }

bool panel_scroll_ready(int slot, int width, int height) {
  return scrollCanvas && scrollSlot == slot && scrollW == width && scrollH == height;
}

void canvas_writeback() {
  if (!scrollCanvas || scrollW <= 0 || scrollH <= 0) return;
  uintptr_t addr = (uintptr_t)scrollCanvas & ~(uintptr_t)31;
  uintptr_t end = (uintptr_t)scrollCanvas + (size_t)scrollStride * scrollH * sizeof(uint16_t);
  end = (end + 31) & ~(uintptr_t)31;
  while (addr < end) {
    uint32_t n = (uint32_t)((end - addr) > 32768 ? 32768 : (end - addr));
    Cache_WriteBack_Addr((uint32_t)addr, n);
    addr += n;
  }
}

void panel_scroll_invalidate(int slot) {
  if (slot != scrollSlot && slot != -1) return;
  dotBarReady = false;
  barPaintY = -1;
  barPaintH = 0;
  if (barBackup) heap_caps_free(barBackup);
  barBackup = nullptr;
  bool scanned = scrollCanvas != nullptr;
  if (!switchParked && ready) tft.bus.showFrameBuffer();
  // The scan keeps the old window until the next frame. Wait before freeing it.
  if (!switchParked && scanned) delay(40);
  if (scrollRaw) heap_caps_free(scrollRaw);
  scrollRaw = nullptr;
  scrollCanvas = nullptr;
  scrollJpeg = nullptr;
  scrollLen = 0;
  scrollW = 0;
  scrollH = 0;
  scrollStride = 0;
  scrollSlot = -1;
}

bool panel_scroll_decode(const uint8_t *jpeg, size_t len, int width, int height, int slot) {
  if (!ready || !jpeg || len < 4 || !scroll_size_ok(width, height)) return false;
  // The photo lives in PSRAM. Read it only while the panel is not also reading
  // PSRAM, or the stored page comes out streaked.
  bool own = false;
  if (!switchParked) {
    if (!tft.bus.suspendScan()) return false;
    own = true;
    switchParked = true;
  }
  // The next page samples its own footer color.
  dotBarReady = false;
  if (scrollRaw) heap_caps_free(scrollRaw);
  scrollRaw = nullptr;
  scrollCanvas = nullptr;
  int stride = (width + 31) & ~31;
  size_t bytes = (size_t)stride * (size_t)height * sizeof(uint16_t);
  scrollRaw = (uint8_t *)heap_caps_malloc(bytes + 128, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  scrollBand = (uint16_t *)heap_caps_malloc((size_t)JPG_BAND * width * sizeof(uint16_t),
                                           MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!scrollRaw || !scrollBand) {
    if (scrollRaw) heap_caps_free(scrollRaw);
    if (scrollBand) heap_caps_free(scrollBand);
    scrollRaw = nullptr;
    scrollBand = nullptr;
    tft.bus.resumeScan();
    switchParked = false;
    return false;
  }
  scrollCanvas = (uint16_t *)(((uintptr_t)scrollRaw + 63) & ~(uintptr_t)63);
  memset(scrollCanvas, 0, bytes);
  memset(scrollBand, 0, (size_t)JPG_BAND * width * sizeof(uint16_t));
  scrollJpeg = jpeg;
  scrollLen = len;
  scrollW = width;
  scrollH = height;
  scrollStride = stride;
  scrollSlot = slot;
  scrollBandY = 0;
  TJpgDec.setJpgScale(1);
  TJpgDec.setSwapBytes(true);
  TJpgDec.setCallback(canvas_out);
  JRESULT rc = TJpgDec.drawJpg(0, 0, jpeg, len);
  if (rc == JDR_OK) {
    int rows = scrollH - scrollBandY;
    if (rows > JPG_BAND) rows = JPG_BAND;
    canvas_store_band(rows);
    canvas_writeback();
    if (barBackup) heap_caps_free(barBackup);
    barBackup = nullptr;
    barPaintY = -1;
    barPaintH = 0;
    if (stride == PANEL_W && height > PANEL_H) {
      barBackup = (uint16_t *)heap_caps_malloc((size_t)height * 8 * sizeof(uint16_t),
                                              MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (barBackup) {
        for (int y = 0; y < height; y++) {
          memcpy(barBackup + (size_t)y * 8,
                 scrollCanvas + (size_t)y * stride + (PANEL_W - 8),
                 8 * sizeof(uint16_t));
        }
      }
    }
  }
  heap_caps_free(scrollBand);
  scrollBand = nullptr;
  if (rc != JDR_OK) {
    panel_scroll_invalidate(slot);
    if (own) {
      tft.bus.resumeScan();
      switchParked = false;
    }
    return false;
  }
  // Leave the scan parked. The caller starts it on this canvas, not the
  // framebuffer, so the previous page's pixels are not mixed in.
  (void)own;
  return true;
}

void restore_bar_column() {
  if (!barBackup || barPaintY < 0 || !scrollCanvas || scrollStride <= 0) return;
  int y0 = barPaintY;
  int n = barPaintH;
  if (y0 >= scrollH) {
    barPaintY = -1;
    return;
  }
  if (y0 + n > scrollH) n = scrollH - y0;
  for (int y = 0; y < n; y++) {
    uint16_t *px = scrollCanvas + (size_t)(y0 + y) * scrollStride + (PANEL_W - 8);
    memcpy(px, barBackup + (size_t)(y0 + y) * 8, 8 * sizeof(uint16_t));
    uintptr_t addr = (uintptr_t)px & ~(uintptr_t)63;
    Cache_WriteBack_Addr((uint32_t)addr, 64);
  }
  barPaintY = -1;
  barPaintH = 0;
}

void paint_scroll_bar(int sy) {
  // A tall page that is exactly one screen wide keeps its bar in the last
  // column. That column is always covered, and the scan still reads full
  // 64-byte-aligned lines. The footer dots cover the bottom of the view.
  // Put the page pixels back before covering a new span, or each stop leaves
  // a stripe in the list.
  restore_bar_column();
  if (scrollH <= PANEL_H || scrollStride != PANEL_W || !scrollCanvas) return;
  const uint16_t track = panel_rgb(0x2A, 0x2C, 0x30);
  const uint16_t thumb = panel_rgb(0xC4, 0xA5, 0x74);
  int trackH = PANEL_H;
  if (pageDotCount >= 2 && dotBarReady) trackH -= DOT_BAND;
  if (trackH < 18) return;
  int bar = trackH * PANEL_H / scrollH;
  if (bar < 18) bar = 18;
  if (bar > trackH) bar = trackH;
  int maxY = scrollH - PANEL_H;
  int y0 = maxY > 0 ? (int)(((int64_t)sy * (trackH - bar)) / maxY) : 0;
  for (int y = 0; y < trackH; y++) {
    uint16_t color = (y >= y0 && y < y0 + bar) ? thumb : track;
    uint16_t *px = scrollCanvas + ((size_t)sy + y) * scrollStride + (PANEL_W - 8);
    for (int x = 0; x < 8; x++) px[x] = color;
    uintptr_t addr = (uintptr_t)px & ~(uintptr_t)63;
    Cache_WriteBack_Addr((uint32_t)addr, 64);
  }
  barPaintY = sy;
  barPaintH = trackH;
}

bool panel_scroll_blit(int sx, int sy) {
  if (!ready || !scrollCanvas) return false;
  if (sx < 0) sx = 0;
  if (sy < 0) sy = 0;
  if (sx > scrollW - PANEL_W) sx = scrollW - PANEL_W;
  if (sy > scrollH - PANEL_H) sy = scrollH - PANEL_H;
  sx &= ~31;
  // The thumb is painted only while the scan is parked. Writing it on each
  // step stalls the panel and the picture wiggles.
  const uint16_t *overlay = nullptr;
  int rows = 0;
  if (pageDotCount >= 2 && dotBarReady && dotBar) {
    overlay = dotBar;
    rows = DOT_BAND;
  }
  return tft.bus.showImageWindow(scrollCanvas, sx, sy, scrollStride, false, overlay, rows);
}

static void clamp_scroll_view(int &sx, int &sy) {
  if (sx < 0) sx = 0;
  if (sy < 0) sy = 0;
  if (sx > scrollW - PANEL_W) sx = scrollW - PANEL_W;
  if (sy > scrollH - PANEL_H) sy = scrollH - PANEL_H;
  sx &= ~31;
}

bool panel_switch_begin() {
  switchParked = tft.bus.suspendScan();
  return switchParked;
}

void panel_switch_framebuffer() {
  if (switchParked) {
    tft.bus.resumeScan();
    switchParked = false;
  } else if (ready) {
    tft.bus.showFrameBuffer();
  }
}

bool panel_switch_window(int sx, int sy, bool paintThumb) {
  if (!ready || !scrollCanvas) return false;
  clamp_scroll_view(sx, sy);
  prepare_dot_bar(switchParked);
  if (switchParked && paintThumb) paint_scroll_bar(sy);
  const uint16_t *overlay = nullptr;
  int rows = 0;
  if (pageDotCount >= 2 && dotBarReady && dotBar) {
    overlay = dotBar;
    rows = DOT_BAND;
  }
  bool ok = false;
  if (switchParked) {
    ok = tft.bus.showImageWindow(scrollCanvas, sx, sy, scrollStride, true, overlay, rows);
    if (ok) switchParked = false;
  } else {
    ok = tft.bus.showImageWindow(scrollCanvas, sx, sy, scrollStride, false, overlay, rows);
  }
  return ok;
}

bool panel_scroll_settle(int sx, int sy) {
  if (!ready || !scrollCanvas) return false;
  if (!switchParked) {
    if (!tft.bus.suspendScan()) return false;
    switchParked = true;
  }
  return panel_switch_window(sx, sy, true);
}

void panel_scroll_hide_bar(int sx, int sy) {
  if (barPaintY < 0 || !scrollCanvas) return;
  if (!switchParked) {
    if (!tft.bus.suspendScan()) return;
    switchParked = true;
  }
  restore_bar_column();
  panel_switch_window(sx, sy, false);
}

void panel_set_page_dots(int index, int count) {
  pageDotIndex = index;
  pageDotCount = count;
}

void panel_page_dots() {
  if (!ready || pageDotCount < 2) return;
  int gap = 18;
  int x0 = (PANEL_W - pageDotCount * gap) / 2 + gap / 2;
  int y = PANEL_H - 12;
  uint16_t gold = panel_rgb(196, 165, 116);
  uint16_t dim = panel_rgb(90, 88, 82);
  uint16_t ink = panel_rgb(12, 12, 12);
  for (int i = 0; i < pageDotCount && i < 5; i++) {
    int x = x0 + i * gap;
    bool on = i == pageDotIndex;
    tft.fillCircle(x, y, on ? 6 : 5, ink);
    tft.fillCircle(x, y, on ? 4 : 3, on ? gold : dim);
  }
}

bool touch_pressed(uint16_t *x, uint16_t *y) {
  // A missing 0x80 bit means "no new sample", not "finger up". Keep the last
  // point as well as the down flag, or LVGL sees a press at (0, 0).
  static bool finger = false;
  static uint16_t last_x = 0;
  static uint16_t last_y = 0;
  uint8_t status = 0;
  if (!gt_read(GT_STATUS, &status, 1) || (status & 0x80) == 0) {
    if (finger) {
      *x = last_x;
      *y = last_y;
    }
    return finger;
  }
  uint8_t count = status & 0x0F;
  bool down = count > 0 && count <= 5;
  if (down) {
    uint8_t point[7];
    if (gt_read(GT_POINT, point, sizeof(point))) {
      int raw_x = point[1] | ((int)point[2] << 8);
      int raw_y = point[3] | ((int)point[4] << 8);
      if (raw_x < 0) raw_x = 0;
      if (raw_y < 0) raw_y = 0;
      if (raw_x > PANEL_W - 1) raw_x = PANEL_W - 1;
      if (raw_y > PANEL_H - 1) raw_y = PANEL_H - 1;
      last_x = (uint16_t)raw_x;
      last_y = (uint16_t)raw_y;
    }
  }
  uint8_t zero = 0;
  gt_write(GT_STATUS, &zero, 1);
  finger = down;
  if (finger) {
    *x = last_x;
    *y = last_y;
  }
  return finger;
}
