/*
  Fennsill color firmware for the Waveshare ESP32-S3-Touch-LCD-7.

  Same USB trust boundary as the e-ink sketch: frames only, Wi-Fi stays in NVS,
  and the device key is never printed. 1-bit pages still use AFC1/AFS1.
  Color pages are JPEG, AFC2/AFS2, so an e-ink panel ignores them.

  The default update manifest is the color path. The e-ink manifest would
  install a binary that cannot drive this glass.
*/

#include <WiFi.h>
#include <HTTPClient.h>
#include <Update.h>
#include <Preferences.h>
#include <stdio.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <mbedtls/base64.h>
#include "update_key.h"
#include "panel.h"
#include "ui.h"
#include "deck.h"

static const char *FW_VERSION = "1.3.0";
static const char *DEFAULT_MANIFEST = "https://updates.fennsill.com/color/manifest.json";
static uint32_t bootId = 1;
static const int FRAME_BYTES = 48000;
static const int CHUNK_SIZE = 1024;
static const int MONO_CHUNKS = 64;
static const int JPEG_CHUNKS = 513;

static Print* cmdOut = &Serial;
static Print* binOut = &Serial;
static const size_t JPEG_MAX = (size_t)JPEG_CHUNKS * CHUNK_SIZE;

static Preferences prefs;
static char deviceId[20];
static uint8_t *frameStore = nullptr;
static uint8_t *jpegStore = nullptr;
static bool chunkGot[JPEG_CHUNKS];
static uint16_t chunkTotal = 0;
static uint16_t jpegLastLen = 0;
enum class PageKind { None, Mono, Jpeg, Deck };
static PageKind pageKind = PageKind::None;
static bool readySent = false;

static bool asking = false;
static String offerVersion;
static String offerUrl;
static String offerSha;

enum class RxPhase { Line, Magic, Header, Body };
static RxPhase rxPhase = RxPhase::Line;
static uint8_t magic[4];
static uint8_t header[10];
static uint8_t body[CHUNK_SIZE];
static size_t got = 0;
static size_t headerNeed = 0;
static uint16_t chunkIndex = 0;
static uint16_t chunkLength = 0;
static uint32_t chunkCrc = 0;
static bool headerIsShow = false;
static bool headerIsColor = false;
static bool headerIsDeck = false;
static char lineBuf[280];
static size_t lineLen = 0;

static uint16_t read16(const uint8_t *bytes) {
  return (uint16_t)bytes[0] | ((uint16_t)bytes[1] << 8);
}

static uint32_t read32(const uint8_t *bytes) {
  return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint32_t crc32Bytes(const uint8_t *data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; i++) {
    crc ^= data[i];
    for (int bit = 0; bit < 8; bit++) {
      uint32_t mask = -(crc & 1u);
      crc = (crc >> 1) ^ (0xEDB88320u & mask);
    }
  }
  return ~crc;
}

static void initDeviceId() {
  uint64_t mac = ESP.getEfuseMac();
  snprintf(deviceId, sizeof(deviceId), "FS%02X%02X%02X%02X%02X%02X",
           (unsigned)(mac & 0xFF),
           (unsigned)((mac >> 8) & 0xFF),
           (unsigned)((mac >> 16) & 0xFF),
           (unsigned)((mac >> 24) & 0xFF),
           (unsigned)((mac >> 32) & 0xFF),
           (unsigned)((mac >> 40) & 0xFF));
}

static const char *panelSerial() {
  static char buf[40];
  String saved = prefs.getString("serial", "");
  if (saved.length() > 0) {
    saved.toCharArray(buf, sizeof(buf));
    return buf;
  }
  return deviceId;
}

static const char *panelModel() {
  static char buf[40];
  String saved = prefs.getString("model", "");
  if (saved.length() > 0) {
    saved.toCharArray(buf, sizeof(buf));
    return buf;
  }
  return "FS-EK7";
}

static bool serialAllowed(const char *text) {
  size_t n = strlen(text);
  if (n < 4 || n > 32) return false;
  for (size_t i = 0; i < n; i++) {
    char c = text[i];
    bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-';
    if (!ok) return false;
  }
  return true;
}

static bool hex64Ok(const char *text) {
  if (strlen(text) != 64) return false;
  for (int i = 0; i < 64; i++) {
    char c = text[i];
    bool ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
    if (!ok) return false;
  }
  return true;
}

static void printReady() {
  char line[180];
  snprintf(
      line,
      sizeof(line),
      "READY %s id=%s serial=%s panel=color touch=1 model=%s boot=%lu",
      FW_VERSION,
      deviceId,
      panelSerial(),
      panelModel(),
      (unsigned long)bootId);
  Serial.println(line);
  Serial0.println(line);
}

static int versionPart(const String &version, int index) {
  int start = 0;
  int current = 0;
  for (int i = 0; i <= version.length(); i++) {
    if (i == version.length() || version[i] == '.') {
      if (current == index) return version.substring(start, i).toInt();
      current++;
      start = i + 1;
    }
  }
  return 0;
}

static bool isNewer(const String &offer) {
  for (int i = 0; i < 3; i++) {
    int left = versionPart(offer, i);
    int right = versionPart(String(FW_VERSION), i);
    if (left != right) return left > right;
  }
  return false;
}

static String toHex(const uint8_t *bytes, size_t len) {
  String out;
  out.reserve(len * 2);
  for (size_t i = 0; i < len; i++) {
    char cell[3];
    sprintf(cell, "%02x", bytes[i]);
    out += cell;
  }
  return out;
}

static bool hexEqual(const String &hex, const uint8_t *bytes, size_t len) {
  return hex.equalsIgnoreCase(toHex(bytes, len));
}

static bool signatureOk(const String &version, const String &sha, const String &signature) {
  String message = version + "\n" + sha;
  uint8_t out[32];
  if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), UPDATE_KEY, sizeof(UPDATE_KEY),
                      (const unsigned char *)message.c_str(), message.length(), out) != 0) {
    return false;
  }
  return hexEqual(signature, out, sizeof(out));
}

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static bool parseHexKey(const String &hex, uint8_t out[32]) {
  if (hex.length() != 64) return false;
  for (int i = 0; i < 32; i++) {
    int hi = hexNibble(hex[i * 2]);
    int lo = hexNibble(hex[i * 2 + 1]);
    if (hi < 0 || lo < 0) return false;
    out[i] = (uint8_t)((hi << 4) | lo);
  }
  return true;
}

static void answerChallenge(const char *nonce) {
  size_t n = strlen(nonce);
  if (n < 8 || n > 128) {
    cmdOut->println("NAK 0");
    return;
  }
  String hexKey = prefs.getString("dkey", "");
  uint8_t key[32];
  if (!parseHexKey(hexKey, key)) {
    cmdOut->println("ERR key missing");
    return;
  }
  uint8_t out[32];
  if (mbedtls_md_hmac(mbedtls_md_info_from_type(MBEDTLS_MD_SHA256), key, sizeof(key),
                      (const unsigned char *)nonce, n, out) != 0) {
    cmdOut->println("ERR challenge");
    return;
  }
  cmdOut->print("PROOF ");
  cmdOut->println(toHex(out, sizeof(out)));
}

static String jsonString(const String &body, const char *key) {
  String pattern = String("\"") + key + "\"";
  int at = body.indexOf(pattern);
  if (at < 0) return "";
  int colon = body.indexOf(':', at + pattern.length());
  int first = body.indexOf('"', colon + 1);
  if (colon < 0 || first < 0) return "";
  String value;
  for (int i = first + 1; i < body.length(); i++) {
    if (body[i] == '\\' && i + 1 < body.length()) {
      value += body[i + 1];
      i++;
      continue;
    }
    if (body[i] == '"') break;
    value += body[i];
  }
  return value;
}

static bool decodeB64(const String &text, String &out) {
  size_t olen = 0;
  unsigned char buffer[128];
  int rc = mbedtls_base64_decode(buffer, sizeof(buffer), &olen, (const unsigned char *)text.c_str(), text.length());
  if (rc != 0 || olen >= sizeof(buffer)) return false;
  buffer[olen] = 0;
  out = String((char *)buffer);
  return true;
}

static void clearPage() {
  memset(chunkGot, 0, sizeof(chunkGot));
  chunkTotal = 0;
  jpegLastLen = 0;
  pageKind = PageKind::None;
}

static void showStored(bool color) {
  // A page must not cover the update buttons or freeze them if the blit fails.
  if (asking) {
    cmdOut->println("NAK 0");
    return;
  }
  if (!panel_ok()) {
    cmdOut->println("ERR display not detected");
    return;
  }
  bool ok = false;
  if (color) {
    size_t n = (size_t)(chunkTotal - 1) * CHUNK_SIZE + jpegLastLen;
    ok = panel_draw_jpeg(jpegStore, n);
  } else {
    ok = panel_draw_mono(frameStore);
  }
  if (!ok) {
    cmdOut->println(color ? "ERR jpeg" : "ERR display not detected");
    ui_show_splash();
    return;
  }
  ui_pause();
  cmdOut->println("OK");
  clearPage();
}

static void declineUpdate() {
  asking = false;
  offerVersion = "";
  offerUrl = "";
  offerSha = "";
  WiFi.disconnect(true);
  WiFi.mode(WIFI_OFF);
  ui_show_splash();
  cmdOut->println("OK");
}

static bool installOffer() {
  if (!asking) return false;
  asking = false;
  if (!offerUrl.startsWith("https://")) {
    cmdOut->println("ERR ota url");
    ui_show_splash();
    return false;
  }
  HTTPClient http;
  http.setTimeout(30000);
  http.begin(offerUrl);
  int status = http.GET();
  int size = http.getSize();
  if (status != 200 || size <= 0) {
    http.end();
    cmdOut->println("ERR ota http");
    ui_show_splash();
    return false;
  }
  if (!Update.begin(size)) {
    http.end();
    cmdOut->println("ERR ota begin");
    ui_show_splash();
    return false;
  }
  WiFiClient *stream = http.getStreamPtr();
  mbedtls_sha256_context ctx;
  mbedtls_sha256_init(&ctx);
#if defined(MBEDTLS_VERSION_NUMBER) && MBEDTLS_VERSION_NUMBER >= 0x03000000
  mbedtls_sha256_starts(&ctx, 0);
#else
  mbedtls_sha256_starts_ret(&ctx, 0);
#endif
  uint8_t buffer[1024];
  int remaining = size;
  bool writeFail = false;
  while (remaining > 0) {
    int n = stream->readBytes(buffer, remaining > (int)sizeof(buffer) ? sizeof(buffer) : remaining);
    if (n <= 0) break;
    if (Update.write(buffer, n) != (size_t)n) {
      writeFail = true;
      break;
    }
#if defined(MBEDTLS_VERSION_NUMBER) && MBEDTLS_VERSION_NUMBER >= 0x03000000
    mbedtls_sha256_update(&ctx, buffer, n);
#else
    mbedtls_sha256_update_ret(&ctx, buffer, n);
#endif
    remaining -= n;
  }
  uint8_t hash[32];
#if defined(MBEDTLS_VERSION_NUMBER) && MBEDTLS_VERSION_NUMBER >= 0x03000000
  mbedtls_sha256_finish(&ctx, hash);
#else
  mbedtls_sha256_finish_ret(&ctx, hash);
#endif
  mbedtls_sha256_free(&ctx);
  http.end();
  if (writeFail) {
    Update.abort();
    cmdOut->println("ERR ota write");
    ui_show_splash();
    return false;
  }
  if (remaining != 0 || !hexEqual(offerSha, hash, sizeof(hash))) {
    Update.abort();
    cmdOut->println("ERR ota sha");
    ui_show_splash();
    return false;
  }
  if (!Update.end(true)) {
    cmdOut->println("ERR ota end");
    ui_show_splash();
    return false;
  }
  cmdOut->println("OK");
  delay(100);
  ESP.restart();
  return true;
}

static void drawQuestion() {
  cmdOut->print("UPDATE ");
  cmdOut->println(offerVersion);
  ui_show_update(offerVersion.c_str());
}

static void checkForUpdate() {
  String ssid = prefs.getString("ssid", "");
  if (ssid.length() == 0) return;
  String psk = prefs.getString("psk", "");
  WiFi.mode(WIFI_STA);
  WiFi.begin(ssid.c_str(), psk.c_str());
  psk = "";
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 20000) delay(200);
  if (WiFi.status() != WL_CONNECTED) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    return;
  }

  String manifestUrl = prefs.getString("updates", DEFAULT_MANIFEST);
  if (!manifestUrl.startsWith("https://updates.fennsill.com/color/")) {
    manifestUrl = DEFAULT_MANIFEST;
  }
  if (!manifestUrl.startsWith("https://")) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    cmdOut->println("ERR ota url");
    return;
  }
  HTTPClient http;
  http.setTimeout(15000);
  http.begin(manifestUrl);
  if (http.GET() != 200) {
    http.end();
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    return;
  }
  String body = http.getString();
  http.end();
  String version = jsonString(body, "version");
  String url = jsonString(body, "url");
  String sha = jsonString(body, "sha256");
  String signature = jsonString(body, "signature");
  if (version.length() == 0 || url.length() == 0 || sha.length() == 0 || signature.length() == 0 ||
      !signatureOk(version, sha, signature)) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    cmdOut->println("ERR bad signature");
    return;
  }
  if (!url.startsWith("https://")) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    cmdOut->println("ERR ota url");
    return;
  }
  if (!isNewer(version)) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
    return;
  }
  offerVersion = version;
  offerUrl = url;
  offerSha = sha;
  asking = true;
  drawQuestion();
}

static void handleLine(char *line) {
  if (strcmp(line, "HELLO") == 0 || strcmp(line, "READY?") == 0) {
    printReady();
    readySent = true;
    return;
  }
  if (strcmp(line, "ID?") == 0 || strcmp(line, "WHOAMI") == 0) {
    cmdOut->print("ID ");
    cmdOut->println(deviceId);
    return;
  }
  if (strcmp(line, "SERIAL?") == 0) {
    cmdOut->print("SERIAL ");
    cmdOut->println(panelSerial());
    return;
  }
  if (strncmp(line, "SERIALSET ", 10) == 0) {
    if (prefs.getString("serial", "").length() > 0) {
      cmdOut->println("ERR serial locked");
      return;
    }
    const char *value = line + 10;
    if (!serialAllowed(value)) {
      cmdOut->println("NAK 0");
      return;
    }
    prefs.putString("serial", value);
    cmdOut->println("OK");
    return;
  }
  if (strncmp(line, "MODELSET ", 9) == 0) {
    if (prefs.getString("model", "").length() > 0) {
      cmdOut->println("ERR model locked");
      return;
    }
    const char *value = line + 9;
    if (!serialAllowed(value)) {
      cmdOut->println("NAK 0");
      return;
    }
    prefs.putString("model", value);
    cmdOut->println("OK");
    return;
  }
  if (strcmp(line, "KEY?") == 0) {
    cmdOut->print("KEY ");
    cmdOut->println(prefs.getString("dkey", "").length() == 64 ? "locked" : "missing");
    return;
  }
  if (strncmp(line, "KEYSET ", 7) == 0) {
    if (prefs.getString("dkey", "").length() == 64) {
      cmdOut->println("ERR key locked");
      return;
    }
    const char *value = line + 7;
    if (!hex64Ok(value)) {
      cmdOut->println("NAK 0");
      return;
    }
    prefs.putString("dkey", value);
    cmdOut->println("OK");
    return;
  }
  if (strncmp(line, "CHALLENGE ", 10) == 0) {
    answerChallenge(line + 10);
    return;
  }
  if (asking && strcmp(line, "YES") == 0) {
    installOffer();
    return;
  }
  if (asking && strcmp(line, "NO") == 0) {
    declineUpdate();
    return;
  }
  if (strcmp(line, "FORGET") == 0) {
    prefs.remove("ssid");
    prefs.remove("psk");
    cmdOut->println("OK");
    return;
  }
  if (strcmp(line, "STATUS") == 0) {
    cmdOut->print("STATUS version=");
    cmdOut->print(FW_VERSION);
    cmdOut->print(" id=");
    cmdOut->print(deviceId);
    cmdOut->print(" serial=");
    cmdOut->print(panelSerial());
    cmdOut->print(" key=");
    cmdOut->print(prefs.getString("dkey", "").length() == 64 ? "1" : "0");
    cmdOut->print(" wifi=");
    cmdOut->print(prefs.getString("ssid", "").length() ? "1" : "0");
    cmdOut->print(" panel=color touch=1 model=");
    cmdOut->print(panelModel());
    cmdOut->print(" boot=");
    cmdOut->println(bootId);
    return;
  }
  if (strncmp(line, "WIFI ", 5) == 0) {
    char *ssidB64 = line + 5;
    char *split = strchr(ssidB64, ' ');
    if (!split) {
      cmdOut->println("NAK 0");
      return;
    }
    *split = 0;
    String ssid;
    String pass;
    if (!decodeB64(ssidB64, ssid) || !decodeB64(split + 1, pass)) {
      cmdOut->println("NAK 0");
      return;
    }
    prefs.putString("ssid", ssid);
    prefs.putString("psk", pass);
    cmdOut->println("OK");
    return;
  }
  if (strncmp(line, "UPDATES ", 8) == 0) {
    String url = String(line + 8);
    url.trim();
    if (!url.startsWith("https://updates.fennsill.com/color/")) {
      cmdOut->println("NAK 0");
      return;
    }
    prefs.putString("updates", url);
    cmdOut->println("OK");
    return;
  }
  cmdOut->println("NAK 0");
}

static void handleChunk(PageKind incoming) {
  bool wide = incoming != PageKind::Mono;
  int limit = wide ? JPEG_CHUNKS : MONO_CHUNKS;
  size_t cap = wide ? JPEG_MAX : (size_t)FRAME_BYTES;
  bool bad = chunkLength == 0 || chunkLength > CHUNK_SIZE || chunkIndex >= limit || chunkTotal == 0 || chunkTotal > limit;
  bad = bad || crc32Bytes(body, chunkLength) != chunkCrc;
  bad = bad || (size_t)chunkIndex * CHUNK_SIZE + chunkLength > cap;
  bool last = chunkIndex + 1 == chunkTotal;
  if (incoming == PageKind::Mono && !last && (size_t)chunkIndex * CHUNK_SIZE + chunkLength > (size_t)FRAME_BYTES) bad = true;
  if (!last && chunkLength != CHUNK_SIZE) bad = true;
  if (!frameStore || !jpegStore) bad = true;
  if (bad) {
    binOut->print("NAK ");
    binOut->println(chunkIndex);
    return;
  }
  if (incoming != pageKind || chunkIndex == 0) {
    memset(chunkGot, 0, sizeof(chunkGot));
    jpegLastLen = 0;
    pageKind = incoming;
  }
  uint8_t *dest = wide ? jpegStore : frameStore;
  memcpy(dest + (size_t)chunkIndex * CHUNK_SIZE, body, chunkLength);
  chunkGot[chunkIndex] = true;
  if (last) jpegLastLen = chunkLength;
  binOut->print("ACK ");
  binOut->println(chunkIndex);
}

static void handleShow(uint32_t expected, PageKind want) {
  bool color = want != PageKind::Mono;
  int limit = color ? JPEG_CHUNKS : MONO_CHUNKS;
  bool complete = pageKind == want && chunkTotal > 0 && chunkTotal <= limit;
  for (uint16_t i = 0; complete && i < chunkTotal; i++) {
    if (!chunkGot[i]) complete = false;
  }
  size_t n = 0;
  if (complete) {
    if (color) n = (size_t)(chunkTotal - 1) * CHUNK_SIZE + jpegLastLen;
    else n = FRAME_BYTES;
  }
  const uint8_t *data = color ? jpegStore : frameStore;
  if (!complete || !data || crc32Bytes(data, n) != expected) {
    binOut->println("NAK 0");
    return;
  }
  if (want == PageKind::Deck) {
    if (asking) {
      binOut->println("NAK 0");
      return;
    }
    int stored = deck_store(jpegStore, n);
    if (stored < 0) {
      binOut->println("ERR deck full");
      return;
    }
    if (stored != 1) {
      binOut->println("NAK 0");
      return;
    }
    binOut->println("OK");
    return;
  }
  showStored(color);
}

static bool magicIs(const char *tag) { return memcmp(magic, tag, 4) == 0; }

static void onByteFrom(uint8_t byte, Print* port) {
  if (rxPhase == RxPhase::Line) {
    if (lineLen == 0 && byte == 'A') {
      binOut = port;
      magic[0] = byte;
      got = 1;
      rxPhase = RxPhase::Magic;
      return;
    }
    if (byte == '\n') {
      lineBuf[lineLen] = 0;
      lineLen = 0;
      cmdOut = port;
      handleLine(lineBuf);
      cmdOut = &Serial;
      return;
    }
    if (lineLen < sizeof(lineBuf) - 1) lineBuf[lineLen++] = (char)byte;
    return;
  }
  if (rxPhase == RxPhase::Magic) {
    magic[got++] = byte;
    if (got < 4) return;
    headerIsShow = magicIs("AFS1") || magicIs("AFS2") || magicIs("AFS3");
    bool isChunk = magicIs("AFC1") || magicIs("AFC2") || magicIs("AFD1");
    headerIsColor = magicIs("AFC2") || magicIs("AFS2");
    headerIsDeck = magicIs("AFD1") || magicIs("AFS3");
    if (!headerIsShow && !isChunk) {
      rxPhase = RxPhase::Line;
      lineLen = 0;
      return;
    }
    headerNeed = headerIsShow ? 4 : 10;
    got = 0;
    rxPhase = RxPhase::Header;
    return;
  }
  if (rxPhase == RxPhase::Header) {
    header[got++] = byte;
    if (got < headerNeed) return;
    if (headerIsShow) {
      uint32_t expected = read32(header);
      PageKind want = headerIsDeck ? PageKind::Deck : (headerIsColor ? PageKind::Jpeg : PageKind::Mono);
      rxPhase = RxPhase::Line;
      handleShow(expected, want);
      return;
    }
    chunkIndex = read16(header);
    chunkTotal = read16(header + 2);
    chunkLength = read16(header + 4);
    chunkCrc = read32(header + 6);
    if (chunkLength == 0 || chunkLength > CHUNK_SIZE) {
      binOut->print("NAK ");
      binOut->println(chunkIndex);
      rxPhase = RxPhase::Line;
      return;
    }
    got = 0;
    rxPhase = RxPhase::Body;
    return;
  }
  body[got++] = byte;
  if (got < chunkLength) return;
  PageKind incoming = headerIsDeck ? PageKind::Deck : (headerIsColor ? PageKind::Jpeg : PageKind::Mono);
  rxPhase = RxPhase::Line;
  handleChunk(incoming);
}

static void pollUart() {
  // Same text and deck bytes as USB. The CH343 socket is the one on the desk.
  while (Serial0.available()) {
    uint8_t b = (uint8_t)Serial0.read();
    if (rxPhase == RxPhase::Line && b == '\r') continue;
    onByteFrom(b, &Serial0);
  }
}

static void pollUsb() {
  if (!readySent) {
    printReady();
    readySent = true;
  }
  while (Serial.available()) onByteFrom((uint8_t)Serial.read(), &Serial);
}

static void yesPressed() { installOffer(); }

static void noPressed() { declineUpdate(); }

void setup() {
  Serial.setRxBufferSize(65536);
  Serial.begin(115200);
  Serial0.setRxBufferSize(8192);
  Serial0.begin(115200);
  delay(200);

  prefs.begin("fennsill", false);
  initDeviceId();
  bootId = esp_random();
  if (bootId == 0) bootId = 1;
  frameStore = (uint8_t *)heap_caps_malloc(FRAME_BYTES, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  jpegStore = (uint8_t *)heap_caps_malloc(JPEG_MAX, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!frameStore || !jpegStore) Serial.println("ERR display not detected");

  panel_begin();
  panel_splash(deviceId);
  ui_begin(yesPressed, noPressed);
  ui_set_id(deviceId);
  ui_show_splash();
  ui_poll();
  checkForUpdate();
  printReady();
  readySent = true;
}

void loop() {
  pollUsb();
  pollUart();
  if (asking || !deck_active()) ui_poll();
  else deck_poll();
}
