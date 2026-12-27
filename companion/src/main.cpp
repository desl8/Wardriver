// SquachWatch HUMAN SENSING -- companion firmware (see ../README.md).
//
// A helper radio for COMPANION MODE. Every helper runs the same CSI motion
// engine as the main firmware (csi_motion_model.*, a byte-identical copy of
// src/sense_cyd/) on the frames its 2.4 GHz radio hears, and broadcasts a
// one-line report twice a second:
//   $C,<id>,<score>,<state>,<cal>,<rel>,<rssi>,<rate>     (include/sense_companion.h)
//
// Transports:
//   - ESP-NOW broadcast on channel 6 (SENSE_COMP_CHANNEL), always on. Each
//     helper sends a one-byte ping to the broadcast address every 20 ms, so
//     the others' radios have frames to measure. No WiFi network, no router.
//   - With `join <ssid> <pass>` on the serial console: the helper joins that
//     network, the router's traffic adds frames to the model, and the report
//     also goes out as a UDP broadcast (port 42123). If the network cannot
//     be joined the helper stays on ESP-NOW by itself.
//
// The board answers $Q (who is there?) with its report at once, and $R
// (recalibrate) by zeroing its calibration. The board also sends $B,<id> when
// a helper is tapped on its map: that helper blinks its status light for 3 s.
// Helpers always listen for board broadcasts, by ESP-NOW and (when joined) UDP.
//
// Works on a plain ESP32 DevKit and on a Heltec WiFi LoRa 32 V3 (the
// ESP32-S3 board; its OLED shows the same numbers; the LoRa radio is not used).
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <Preferences.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <string.h>
#include "sense_companion.h"
#include "csi_motion_model.h"
#ifdef COMPANION_OLED
#include "oled.h"
#endif

static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };
static const uint32_t kCalMs = 15000, kWindowMs = 1000;

// The status light. -1 = this board has none. Heltec V3 uses GPIO 35.
#ifndef COMPANION_LED
#define COMPANION_LED 2
#endif
#ifndef COMPANION_LED_ACTIVE
#define COMPANION_LED_ACTIVE 1
#endif
static uint32_t s_blinkUntil = 0, s_blinkAt = 0;
static bool     s_blinkOn = false;
static void ledWrite(bool on) {
#if COMPANION_LED >= 0
  const bool hi = (on == (COMPANION_LED_ACTIVE != 0));
  digitalWrite(COMPANION_LED, hi ? HIGH : LOW);
#else
  (void)on;
#endif
}
static void blinkStart(uint32_t now) {
  s_blinkUntil = now + 3000;
  s_blinkAt = now + 100;
  s_blinkOn = true;
  ledWrite(true);
}
static void blinkTick(uint32_t now) {
  if (!s_blinkUntil) return;
  if ((int32_t)(now - s_blinkUntil) >= 0) {
    s_blinkUntil = 0; s_blinkOn = false; ledWrite(false);
  } else if ((int32_t)(now - s_blinkAt) >= 0) {
    s_blinkOn = !s_blinkOn; ledWrite(s_blinkOn);
    s_blinkAt = now + 100;
  }
}

static uint16_t s_myId = 1;
static char     s_ssid[33], s_pass[65];
static bool     s_joining = false, s_joined = false, s_espNow = false;
static uint32_t s_joinAt = 0, s_retryAt = 0;
static int      s_udp = -1;
static uint32_t s_boardIp = 0;   // the board's UDP address, learned from its $Q/$R/$B lines

// ---- The radio's frames -> the motion model -----------------------------------
static const uint8_t QN = 16;
struct Sample { uint16_t len; int8_t rssi; bool fwi; uint32_t at; int8_t iq[128]; };
static Sample s_q[QN];
static volatile uint8_t s_wr = 0, s_rd = 0;
static volatile uint32_t s_accepted = 0, s_dropped = 0;
static CsiMotionModel s_model;
static uint8_t  s_score = 0, s_state = SENSE_STATE_CAL, s_cal = 0, s_rel = 0;
static int8_t   s_rssi = -127;
static uint16_t s_rate = 0;
static uint8_t  s_motionVotes = 0, s_stillVotes = 0;

static void IRAM_ATTR csiCb(void* ctx, wifi_csi_info_t* info) {
  (void)ctx;
  if (!info || !info->buf || info->len < 16) return;
  const uint8_t next = (uint8_t)((s_wr + 1) % QN);
  if (next == s_rd) { s_dropped++; return; }
  Sample& s = s_q[s_wr];
  s.len = info->len > 128 ? 128 : info->len;
  s.rssi = info->rx_ctrl.rssi;
  s.fwi = info->first_word_invalid;
  s.at = millis();
  memcpy(s.iq, info->buf, s.len);
  s_wr = next;
  s_accepted++;
}

static bool csiStart() {
  // Sniff the channel (management + data frames, ESP-NOW included): a station
  // that is not joined to an access point gets no CSI without this.
  wifi_promiscuous_filter_t f = {};
  f.filter_mask = WIFI_PROMIS_FILTER_MASK_MGMT | WIFI_PROMIS_FILTER_MASK_DATA;
  esp_wifi_set_promiscuous_filter(&f);
  if (esp_wifi_set_promiscuous(true) != ESP_OK) return false;
  wifi_csi_config_t c = {};
  c.lltf_en = true;              // legacy long training field: 64 tones every frame
  c.htltf_en = false;
  c.stbc_htltf2_en = false;
  c.ltf_merge_en = false;
  c.channel_filter_en = false;
  c.manu_scale = false;
  c.shift = 0;
  if (esp_wifi_set_csi_rx_cb(csiCb, nullptr) != ESP_OK) return false;
  if (esp_wifi_set_csi_config(&c) != ESP_OK) return false;
  if (esp_wifi_set_csi(true) != ESP_OK) return false;
  return true;
}

static void resetModel() {
  const uint32_t now = millis();
  s_model.reset(now, kCalMs, kWindowMs);
  s_wr = s_rd = 0;
  s_accepted = s_dropped = 0;
  s_score = 0; s_state = SENSE_STATE_CAL; s_cal = 0; s_rel = 0;
  s_motionVotes = s_stillVotes = 0;
}

static void fuse(uint32_t now) {
  CsiMotionModel& m = s_model;
  m.tick(now, s_accepted, s_dropped);
  s_rate = m.samplesPerSecond();
  s_rssi = m.rssi();
  if (!m.calibrated()) {
    s_cal = m.calibrationPercent(now);
    s_state = SENSE_STATE_CAL; s_rel = s_cal / 4; s_score = 0;
    return;
  }
  s_cal = 100;
  if (m.reliability() < 25) { s_state = SENSE_STATE_LOWDATA; s_rel = 0; s_score = 0; return; }
  s_rel = m.reliability();
  s_score = m.motionScore();
  if (s_score >= CsiMotionModel::kMotionThreshold) {
    s_motionVotes = s_motionVotes < 5 ? s_motionVotes + 1 : 5; s_stillVotes = 0;
    s_state = s_motionVotes >= 2 ? SENSE_STATE_MOTION : SENSE_STATE_POSSIBLE;
  } else if (s_score >= CsiMotionModel::kPossibleMotionThreshold) {
    s_motionVotes = s_stillVotes = 0; s_state = SENSE_STATE_POSSIBLE;
  } else {
    s_motionVotes = 0; s_stillVotes = s_stillVotes < 3 ? s_stillVotes + 1 : 3;
    if (s_stillVotes >= 2) s_state = SENSE_STATE_STILL;
  }
}

// ---- Peers heard (for the OLED / console) -------------------------------------
struct Peer { uint16_t id; uint32_t lastAt; uint8_t mac[6]; };
static Peer s_peers[8];

static void notePeer(uint16_t id, uint32_t now, const uint8_t* mac = nullptr) {
  if (!id || id == s_myId) return;
  for (uint8_t i = 0; i < 8; i++) if (s_peers[i].id == id) {
    s_peers[i].lastAt = now; if (mac) memcpy(s_peers[i].mac, mac, 6); return;
  }
  for (uint8_t i = 0; i < 8; i++) if (!s_peers[i].id) {
    s_peers[i].id = id; s_peers[i].lastAt = now;
    if (mac) memcpy(s_peers[i].mac, mac, 6); else memset(s_peers[i].mac, 0, 6);
    return;
  }
}
static uint8_t peersOnline(uint32_t now) {
  uint8_t n = 0;
  for (uint8_t i = 0; i < 8; i++)
    if (s_peers[i].id && (uint32_t)(now - s_peers[i].lastAt) <= SENSE_COMP_ONLINE_MS) n++;
  return n;
}

// ---- The transports ------------------------------------------------------------
static void closeUdp() {
  if (s_udp >= 0) { lwip_close(s_udp); s_udp = -1; }
  s_boardIp = 0;
}
static bool openUdp() {
  closeUdp();
  s_udp = lwip_socket(AF_INET, SOCK_DGRAM, 0);
  if (s_udp < 0) return false;
  int one = 1;
  setsockopt(s_udp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  setsockopt(s_udp, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
  // Bind so the helper always hears the board's broadcast ($Q, $R, $B).
  sockaddr_in a = {};
  a.sin_family = AF_INET; a.sin_port = lwip_htons(SENSE_COMP_UDP_PORT); a.sin_addr.s_addr = INADDR_ANY;
  if (lwip_bind(s_udp, (sockaddr*)&a, sizeof a) < 0) {
    Serial.printf("# UDP port %u busy; cannot listen for the board\n", (unsigned)SENSE_COMP_UDP_PORT);
    closeUdp();
    return false;
  }
  int nb = 1;
  lwip_ioctl(s_udp, FIONBIO, (void*)&nb);
  return true;
}
static void sendUdp(const char* line, int len) {
  if (s_udp < 0 || len <= 0) return;
  sockaddr_in to = {};
  to.sin_family = AF_INET; to.sin_port = lwip_htons(SENSE_COMP_UDP_PORT);
  to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
  lwip_sendto(s_udp, line, (size_t)len, 0, (sockaddr*)&to, sizeof to);
  // Also straight to the board, once it has been heard: broadcast alone can drop.
  if (s_boardIp) {
    to.sin_addr.s_addr = s_boardIp;
    lwip_sendto(s_udp, line, (size_t)len, 0, (sockaddr*)&to, sizeof to);
  }
}

static void sendReport(uint32_t now) {
  char b[64];
  const int n = senseCompFormatReport(b, sizeof b, s_myId, s_score, s_state, s_cal, s_rel, s_rssi, s_rate);
  if (s_espNow) esp_now_send(BCAST, (const uint8_t*)b, (size_t)n);
  if (s_joined) sendUdp(b, n);
  (void)now;
}

// A line heard from another helper or the board.
static void handleLine(const char* line, uint32_t now, const uint8_t* mac) {
  if (senseCompIsHello(line)) {
    const uint16_t id = (uint16_t)strtol(line + 3, nullptr, 16);
    notePeer(id, now, mac);
    sendReport(now);                 // "here I am" at once
    return;
  }
  if (senseCompIsRecal(line)) {
    resetModel();
    Serial.println("# recalibrating: keep the room still");
    return;
  }
  uint16_t blinkId = 0;
  if (senseCompParseBlink(line, blinkId)) {
    if (blinkId == 0 || blinkId == s_myId) {
      blinkStart(now);
      Serial.println("# blink: here I am");
    }
    return;
  }
  SenseCompNode n = {};
  if (senseCompParseReport(line, n)) notePeer(n.id, now, mac);
}

#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
static void onEspNow(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  const uint8_t* src = info ? info->src_addr : nullptr;
#else
static void onEspNow(const uint8_t* mac, const uint8_t* data, int len) {
  const uint8_t* src = mac;
#endif
  if (!data || len <= 0) return;
  char b[64];
  const int n = len < (int)sizeof b - 1 ? len : (int)sizeof b - 1;
  memcpy(b, data, (size_t)n); b[n] = 0;
  char* nl = strpbrk(b, "\r\n"); if (nl) *nl = 0;
  handleLine(b, millis(), src);
}

static bool startEspNow() {
  if (s_espNow) return true;
  if (esp_now_init() != ESP_OK) { Serial.println("# ESP-NOW did not start"); return false; }
  esp_now_register_recv_cb(onEspNow);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0; peer.encrypt = false; peer.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&peer) != ESP_OK) { Serial.println("# ESP-NOW peer failed"); return false; }
  s_espNow = true;
  return true;
}

// The shared channel, only while not joined (an AP's channel is its own).
static void parkChannel() {
  if (s_joined || s_joining) return;
  esp_wifi_set_channel(SENSE_COMP_CHANNEL, WIFI_SECOND_CHAN_NONE);
}

static void beginJoin() {
  if (!s_ssid[0]) return;
  s_joining = true; s_retryAt = 0; s_joinAt = millis();
  WiFi.begin(s_ssid, s_pass);
  Serial.printf("# joining \"%s\" (falls back to ESP-NOW if it does not answer)\n", s_ssid);
}

static void onJoined() {
  s_joining = false; s_joined = true;
  openUdp();
  if (!s_espNow) startEspNow();   // ESP-NOW runs beside a joined network too
  Serial.printf("# joined \"%s\": channel %u, UDP broadcast on %u\n",
                s_ssid, (unsigned)WiFi.channel(), (unsigned)SENSE_COMP_UDP_PORT);
}

static void onLost() {
  s_joined = false; closeUdp();
  Serial.println("# link lost: back to ESP-NOW, rejoining in 5 s");
  parkChannel();
  if (!s_espNow) startEspNow();
  s_retryAt = millis() + 5000;
}

// ---- The serial console --------------------------------------------------------
static char s_cmd[160];
static uint8_t s_cmdLen = 0;

static void consoleCommand(char* line) {
  while (*line == ' ') line++;
  if (!*line) return;
  if (!strncasecmp(line, "join ", 5)) {
    char* p = line + 5;
    char* sp = strchr(p, ' ');
    if (!sp) { Serial.println("# join <ssid> <pass>"); return; }
    *sp = 0;
    strncpy(s_ssid, p, sizeof s_ssid - 1); s_ssid[sizeof s_ssid - 1] = 0;
    strncpy(s_pass, sp + 1, sizeof s_pass - 1); s_pass[sizeof s_pass - 1] = 0;
    Preferences pr; pr.begin("companion", false);
    pr.putString("ssid", s_ssid); pr.putString("pass", s_pass); pr.end();
    if (s_joined) { s_joined = false; closeUdp(); WiFi.disconnect(false, false); }
    beginJoin();
  } else if (!strcasecmp(line, "forget")) {
    s_ssid[0] = s_pass[0] = 0; s_retryAt = 0;
    Preferences pr; pr.begin("companion", false);
    pr.remove("ssid"); pr.remove("pass"); pr.end();
    s_joining = s_joined = false; closeUdp();
    WiFi.disconnect(false, false);
    Serial.println("# network forgotten: ESP-NOW only, channel 6");
  } else if (!strcasecmp(line, "cal")) {
    resetModel();
    Serial.println("# recalibrating: keep the room still");
  } else if (!strcasecmp(line, "info")) {
    uint8_t m[6] = {}; esp_wifi_get_mac(WIFI_IF_STA, m);
    Serial.printf("# companion %04X  %02X:%02X:%02X:%02X:%02X:%02X  link %s  channel %u  peers %u  heap %lu\n",
                  (unsigned)s_myId, m[0], m[1], m[2], m[3], m[4], m[5],
                  s_joined ? "WIFI" : "ESP-NOW", (unsigned)WiFi.channel(), (unsigned)peersOnline(millis()),
                  (unsigned long)ESP.getFreeHeap());
  } else if (!strcasecmp(line, "help") || !strcmp(line, "?")) {
    Serial.println("# commands: join <ssid> <pass> | forget | cal | info | help");
  } else {
    Serial.printf("# unknown: %s\n", line);
  }
}

static void consoleTick() {
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      if (s_cmdLen) { s_cmd[s_cmdLen] = 0; s_cmdLen = 0; consoleCommand(s_cmd); }
    } else if (s_cmdLen < sizeof s_cmd - 1) {
      s_cmd[s_cmdLen++] = c;
    }
  }
}

// ---- The OLED (Heltec LoRa 32 V3) ----------------------------------------------
#ifdef COMPANION_OLED
static Oled s_oled;
static bool s_oledOk = false;
static const char* stateName(uint8_t st) {
  switch (st) {
    case SENSE_STATE_CAL: return "CALIBRATING";
    case SENSE_STATE_LOWDATA: return "LOW DATA";
    case SENSE_STATE_STILL: return "STILL";
    case SENSE_STATE_POSSIBLE: return "POSSIBLE";
    case SENSE_STATE_MOTION: return "MOTION";
  }
  return "?";
}
static void oledDraw(uint32_t now) {
  if (!s_oledOk) return;
  char b[24];
  s_oled.clear();
  snprintf(b, sizeof b, "COMPANION %04X", (unsigned)s_myId);
  s_oled.text(0, 0, b);
  if (s_joined) snprintf(b, sizeof b, "LINK WIFI CH%u", (unsigned)WiFi.channel());
  else snprintf(b, sizeof b, "%s ESP-NOW CH%u", s_joining ? "JOIN..." : "LINK",
                (unsigned)SENSE_COMP_CHANNEL);
  s_oled.text(0, 9, b);
  snprintf(b, sizeof b, "%s", stateName(s_state));
  s_oled.text(0, 18, b);
  snprintf(b, sizeof b, "%3u", (unsigned)s_score);
  s_oled.text(0, 27, "SCORE");
  s_oled.text(34, 27, b);
  s_oled.bar(72, 27, 54, 8, s_state == SENSE_STATE_CAL ? s_cal : s_score);
  snprintf(b, sizeof b, "CAL %3u%% REL %3u%%", (unsigned)s_cal, (unsigned)s_rel);
  s_oled.text(0, 38, b);
  snprintf(b, sizeof b, "%u/s  PEERS %u", (unsigned)s_rate, (unsigned)peersOnline(now));
  s_oled.text(0, 47, b);
  s_oled.text(0, 56, s_joined ? "UDP 42123" : "SERIAL: join ...");
  s_oled.flush();
}
#endif

static void note(const char* fmt, ...) {
  char b[160];
  va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  Serial.printf("# %s\n", b);
}

void setup() {
  Serial.begin(115200);
  delay(200);
  Preferences pr; pr.begin("companion", true);
  String ss = pr.getString("ssid", "");
  String sp = pr.getString("pass", "");
  strncpy(s_ssid, ss.c_str(), sizeof s_ssid - 1);
  strncpy(s_pass, sp.c_str(), sizeof s_pass - 1);
  pr.end();

  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(false);   // loop() rejoins on its own timer
  WiFi.setSleep(false);           // no modem sleep: steady link, UDP and CSI
  uint8_t m[6] = {}; esp_wifi_get_mac(WIFI_IF_STA, m);
  s_myId = (uint16_t)((m[4] << 8) | m[5]); if (!s_myId) s_myId = 1;

#if COMPANION_LED >= 0
  pinMode(COMPANION_LED, OUTPUT);
  ledWrite(false);
#endif
  if (s_ssid[0]) beginJoin();
  else parkChannel();
  startEspNow();   // stays on beside a joined network, so reports never stop
  resetModel();
  if (!csiStart()) note("CSI did not start: this board has no channel-state sensing");
  note("companion %04X up: %s", (unsigned)s_myId,
       s_ssid[0] ? "joining the saved network" : "ESP-NOW on channel 6, no network needed");
  note("commands: join <ssid> <pass> | forget | cal | info | help");

#ifdef COMPANION_OLED
  // Heltec WiFi LoRa 32 V3 (ESP32-S3): OLED on SDA 17, SCL 18, RST 21.
  // Vext (GPIO 36) low powers the OLED.
  pinMode(36, OUTPUT);
  digitalWrite(36, LOW);
  delay(50);
  s_oledOk = s_oled.begin(17, 18, 21);
  if (s_oledOk) oledDraw(millis());
#endif
}

void loop() {
  const uint32_t now = millis();
  consoleTick();

  blinkTick(now);

  // WiFi state: the join attempt, a joined link, or the ESP-NOW fallback.
  if (s_joining) {
    if (WiFi.status() == WL_CONNECTED) onJoined();
    else if ((uint32_t)(now - s_joinAt) > 10000) {
      s_joining = false;
      WiFi.disconnect(false, false);
      note("the network did not answer; ESP-NOW now, another try in 15 s");
      parkChannel();
      if (!s_espNow) startEspNow();
      s_retryAt = now + 15000;
    }
  } else if (s_joined && WiFi.status() != WL_CONNECTED) {
    onLost();
  }
  // Try the saved network again after a lost link or a join that timed out.
  // Sensing and ESP-NOW reports continue while it tries.
  if (!s_joining && !s_joined && s_ssid[0] && s_retryAt && (int32_t)(now - s_retryAt) >= 0) {
    s_retryAt = 0;
    beginJoin();
  }

  // A ping every 20 ms: the peers' radios measure the frames, and the traffic
  // keeps the channel busy with our own path. Unicast to each peer heard
  // recently: the board's own radio gets CSI from it for its heat map; a
  // broadcast frame gives an unjoined station no CSI. Broadcast when alone.
  static uint32_t lastPing = 0;
  static uint8_t pingIdx = 0;
  if (s_espNow && (uint32_t)(now - lastPing) >= 20) {
    lastPing = now;
    static const uint8_t ping = 'P';
    uint8_t sent = 0;
    for (uint8_t k = 0; k < 8 && sent < 4; k++) {
      const uint8_t i = (uint8_t)((pingIdx + k) % 8);
      const Peer& p = s_peers[i];
      if (!p.id || (uint32_t)(now - p.lastAt) > SENSE_COMP_ONLINE_MS) continue;
      if (!p.mac[0] && !p.mac[1] && !p.mac[2]) continue;
      if (!esp_now_is_peer_exist(p.mac)) {
        esp_now_peer_info_t pi = {};
        memcpy(pi.peer_addr, p.mac, 6);
        pi.channel = 0; pi.encrypt = false; pi.ifidx = WIFI_IF_STA;
        if (esp_now_add_peer(&pi) != ESP_OK) continue;
      }
      esp_now_send(p.mac, &ping, 1);
      sent++;
    }
    if (sent) pingIdx = (uint8_t)((pingIdx + sent) % 8);
    else esp_now_send(BCAST, &ping, 1);
  }

  // Always listen for the board's broadcasts on UDP too when joined.
  if (s_joined && s_udp >= 0) {
    char buf[96];
    for (int k = 0; k < 8; k++) {
      sockaddr_in from = {}; socklen_t fl = sizeof from;
      const int n = lwip_recvfrom(s_udp, buf, sizeof buf - 1, 0, (sockaddr*)&from, &fl);
      if (n <= 0) break;
      buf[n] = 0;
      char* nl = strpbrk(buf, "\r\n"); if (nl) *nl = 0;
      // $Q, $R and $B come from the board: remember its address, so reports
      // and blink answers also go straight to it, not only by broadcast.
      if (buf[0] == '$' && (buf[1] == 'Q' || buf[1] == 'R' || buf[1] == 'B') &&
          from.sin_addr.s_addr && from.sin_addr.s_addr != (uint32_t)WiFi.localIP())
        s_boardIp = from.sin_addr.s_addr;
      handleLine(buf, now, nullptr);
    }
  }

  // The radio's frames into the model.
  while (s_rd != s_wr) {
    Sample& s = s_q[s_rd];
    s_model.addSample(s.iq, s.len, s.rssi, s.at, s.fwi, CsiMotionModel::SampleEncoding::SIGNED_8_IMAG_REAL);
    s_rd = (uint8_t)((s_rd + 1) % QN);
  }

  // Score once a second, broadcast the report every 500 ms.
  static uint32_t lastFuse = 0, lastReport = 0, lastOled = 0;
  if ((uint32_t)(now - lastFuse) >= 1000) { lastFuse = now; fuse(now); }
  if ((uint32_t)(now - lastReport) >= SENSE_COMP_REPORT_MS) { lastReport = now; sendReport(now); }
#ifdef COMPANION_OLED
  if ((uint32_t)(now - lastOled) >= 250) { lastOled = now; oledDraw(now); }
#endif

  // Serial console lines of the report, for the bench.
  static uint32_t lastLine = 0;
  if ((uint32_t)(now - lastLine) >= 1000) {
    lastLine = now;
    Serial.printf("$L,%04X,%u,%u,%u,%u,%d,%u,%u\n", (unsigned)s_myId, (unsigned)s_score,
                  (unsigned)s_state, (unsigned)s_cal, (unsigned)s_rel, (int)s_rssi,
                  (unsigned)s_rate, (unsigned)peersOnline(now));
  }
}
