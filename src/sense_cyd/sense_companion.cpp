// SquachWatch -- HUMAN SENSING COMPANION MODE: the board's side.
// See include/sense_companion.h for the protocol and companion/ for the helper firmware.
//
// The board does no sensing in companion mode. It collects the helpers'
// $C reports and hands them to the screen (include/sense_companion.h:
// senseCompNode()), which draws the heat map.
//   - No saved network (or one that cannot be joined): the board sits on the
//     shared channel SENSE_COMP_CHANNEL and listens for ESP-NOW broadcasts.
//     Nothing but the helpers' own radios is needed.
//   - A saved network joined: the board listens on UDP 42123 for the helpers'
//     broadcasts on the same network (the helpers sense the router's traffic
//     there, which is the extra frames that strengthen the detection).
// Every SENSE_COMP_HELLO_MS the board broadcasts a $Q hello; a helper answers
// at once, so the list fills in without waiting for the next report.
#if defined(SENSE_CYD_APP) && !defined(TAB5)
#include <Arduino.h>
#include <WiFi.h>
#include <esp_wifi.h>
#include <esp_now.h>
#include <lwip/sockets.h>
#include <lwip/inet.h>
#include <string.h>
#include "sense_companion.h"
#include "detection.h"

static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

struct RxLine { char s[64]; uint8_t mac[6]; };
static RxLine           s_rx[8];
static volatile uint8_t s_rxWr = 0, s_rxRd = 0;

static SenseCompNode s_nodes[SENSE_COMP_MAX_NODES];
static uint8_t       s_used = 0;
static uint16_t      s_myId = 1;
static char          s_ssid[33], s_pass[65];
static bool          s_on = false, s_espNow = false, s_joined = false, s_wifiTried = false;
static uint32_t      s_joinAt = 0, s_lastHello = 0, s_retryAt = 0, s_pingAt = 0;
static int           s_udp = -1;
static uint8_t       s_link = 0, s_chan = SENSE_COMP_CHANNEL;
static uint32_t      s_ip[SENSE_COMP_MAX_NODES];   // each helper's UDP address, when known
static uint8_t       s_mac[SENSE_COMP_MAX_NODES][6]; // each helper's radio address (unicast pings)
static uint8_t       s_pingIdx = 0;
static uint16_t      s_blinkId = 0;                // the helper blinking now (0 = none)
static uint32_t      s_blinkUntil = 0, s_blinkAt = 0;
// Per-helper history for the companion list screen (graphs over the last ~30 s).
static uint8_t       s_histScore[SENSE_COMP_MAX_NODES][SENSE_COMP_HIST];
static int8_t        s_histRssi[SENSE_COMP_MAX_NODES][SENSE_COMP_HIST];
static uint8_t       s_histN[SENSE_COMP_MAX_NODES], s_histHead[SENSE_COMP_MAX_NODES];
static uint32_t      s_histAt[SENSE_COMP_MAX_NODES];

static void note(const char* fmt, ...) {
  char b[160];
  va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  Serial.printf("[companion] %s\n", b);
}

// ---- The node table ----------------------------------------------------------
static void histClearAll() {
  memset(s_histN, 0, sizeof s_histN);
  memset(s_histHead, 0, sizeof s_histHead);
  memset(s_histAt, 0, sizeof s_histAt);
}
static void histClear(uint8_t i) {
  if (i >= SENSE_COMP_MAX_NODES) return;
  s_histN[i] = 0; s_histHead[i] = 0; s_histAt[i] = 0;
}
static void histPush(uint8_t i, const SenseCompNode& n, uint32_t now) {
  if (s_histAt[i] && (uint32_t)(now - s_histAt[i]) < 400) return;   // one sample per 0.4 s at most
  s_histAt[i] = now;
  s_histScore[i][s_histHead[i]] = n.score;
  s_histRssi[i][s_histHead[i]] = n.rssi;
  s_histHead[i] = (uint8_t)((s_histHead[i] + 1) % SENSE_COMP_HIST);
  if (s_histN[i] < SENSE_COMP_HIST) s_histN[i]++;
}
// Add a helper to the ESP-NOW peer table so it can be sent unicast frames.
// A broadcast frame gives its radio no CSI; a unicast one does.
static void addHelperPeer(const uint8_t* mac) {
  if (!s_espNow || !mac) return;
  esp_now_peer_info_t p = {};
  memcpy(p.peer_addr, mac, 6);
  p.channel = 0; p.encrypt = false; p.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&p) == ESP_OK) { /* added once; EXIST is fine */ }
}
static void rememberMac(uint8_t i, const uint8_t* mac) {
  if (!mac || i >= SENSE_COMP_MAX_NODES) return;
  if (memcmp(s_mac[i], mac, 6) == 0) return;
  memcpy(s_mac[i], mac, 6);
  addHelperPeer(mac);
}
static void upsert(const SenseCompNode& n, uint32_t now, uint32_t fromIp, const uint8_t* mac) {
  if (!n.id || n.id == s_myId) return;
  int freeAt = -1;
  for (uint8_t i = 0; i < s_used; i++) {
    if (s_nodes[i].id == n.id) {
      s_nodes[i] = n; s_nodes[i].lastSeen = now; s_nodes[i].online = true;
      if (fromIp) s_ip[i] = fromIp;
      rememberMac(i, mac);
      histPush(i, n, now);
      return;
    }
    if (s_nodes[i].lastSeen == 0 && freeAt < 0) freeAt = i;
  }
  if (s_used < SENSE_COMP_MAX_NODES) {
    s_nodes[s_used] = n; s_nodes[s_used].lastSeen = now; s_nodes[s_used].online = true;
    s_ip[s_used] = fromIp;
    memset(s_mac[s_used], 0, 6); rememberMac(s_used, mac);
    histClear(s_used); histPush(s_used, n, now);
    s_used++;
  } else if (freeAt >= 0) {
    s_nodes[freeAt] = n; s_nodes[freeAt].lastSeen = now; s_nodes[freeAt].online = true;
    s_ip[freeAt] = fromIp;
    memset(s_mac[freeAt], 0, 6); rememberMac((uint8_t)freeAt, mac);
    histClear((uint8_t)freeAt); histPush((uint8_t)freeAt, n, now);
  }
}

static void handleLine(const char* line, uint32_t now, uint32_t fromIp, const uint8_t* mac) {
  SenseCompNode n = {};
  if (senseCompParseReport(line, n)) upsert(n, now, fromIp, mac);
  // $Q and $R are for the helpers; a board that overhears them ignores them.
}

// True while at least one helper was heard recently over ESP-NOW.
static bool anyOnline(uint32_t now) {
  for (uint8_t i = 0; i < s_used; i++)
    if (s_nodes[i].lastSeen && (uint32_t)(now - s_nodes[i].lastSeen) <= SENSE_COMP_ONLINE_MS) return true;
  return false;
}

// ---- The two transports ------------------------------------------------------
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
  const uint8_t next = (uint8_t)((s_rxWr + 1) % 8);
  if (next == s_rxRd) return;   // full: drop the newest
  strncpy(s_rx[s_rxWr].s, b, sizeof s_rx[s_rxWr].s - 1);
  s_rx[s_rxWr].s[sizeof s_rx[s_rxWr].s - 1] = 0;
  if (src) memcpy(s_rx[s_rxWr].mac, src, 6); else memset(s_rx[s_rxWr].mac, 0, 6);
  s_rxWr = next;
}

static void stopEspNow() {
  if (!s_espNow) return;
  esp_now_unregister_recv_cb();
  esp_now_del_peer(BCAST);
  esp_now_deinit();
  s_espNow = false;
}

static bool startEspNow() {
  if (!s_joined) {
    WiFi.mode(WIFI_STA);
    WiFi.disconnect(false, false);
    esp_wifi_set_channel(SENSE_COMP_CHANNEL, WIFI_SECOND_CHAN_NONE);
    s_chan = SENSE_COMP_CHANNEL;
    s_link = 0;
  }
  if (s_espNow) return true;
  if (esp_now_init() != ESP_OK) { note("ESP-NOW did not start"); return false; }
  esp_now_register_recv_cb(onEspNow);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0; peer.encrypt = false; peer.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&peer) != ESP_OK) { note("ESP-NOW broadcast peer failed"); stopEspNow(); return false; }
  s_espNow = true;
  if (!s_joined) note("listening on ESP-NOW, channel %u (no WiFi network needed)", (unsigned)SENSE_COMP_CHANNEL);
  return true;
}

static void closeUdp() {
  if (s_udp >= 0) { lwip_close(s_udp); s_udp = -1; }
}

static bool openUdp() {
  closeUdp();
  s_udp = lwip_socket(AF_INET, SOCK_DGRAM, 0);
  if (s_udp < 0) { note("no UDP socket (heap)"); return false; }
  int one = 1;
  setsockopt(s_udp, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
  setsockopt(s_udp, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
  sockaddr_in a = {};
  a.sin_family = AF_INET; a.sin_port = lwip_htons(SENSE_COMP_UDP_PORT); a.sin_addr.s_addr = INADDR_ANY;
  if (lwip_bind(s_udp, (sockaddr*)&a, sizeof a) < 0) { note("UDP port %u busy", (unsigned)SENSE_COMP_UDP_PORT); closeUdp(); return false; }
  int nb = 1;
  lwip_ioctl(s_udp, FIONBIO, (void*)&nb);
  return true;
}

static void onJoined() {
  s_joined = true; s_link = 1;
  s_chan = (uint8_t)WiFi.channel();
  openUdp();
  startEspNow();   // keep ESP-NOW too: helpers that are not on the network still get heard
  note("joined \"%s\": channel %u, UDP port %u (helpers on the same network are stronger)",
       s_ssid, (unsigned)s_chan, (unsigned)SENSE_COMP_UDP_PORT);
}

// One line to every helper: over ESP-NOW when it is up, and over UDP broadcast
// when the board is on the network. A helper on both paths hears it twice; the
// lines are idempotent.
static void sendLine(const char* line, int len) {
  if (len <= 0) return;
  if (s_espNow) esp_now_send(BCAST, (const uint8_t*)line, (size_t)len);
  if (s_joined && s_udp >= 0) {
    sockaddr_in to = {};
    to.sin_family = AF_INET; to.sin_port = lwip_htons(SENSE_COMP_UDP_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    lwip_sendto(s_udp, line, (size_t)len, 0, (sockaddr*)&to, sizeof to);
  }
}

// The blink line: broadcast as above, and unicast to every helper whose UDP
// address the board knows, so broadcast loss does not hide the blink.
static void sendBlinkOnce(uint16_t id) {
  char b[24]; const int n = senseCompFormatBlink(b, sizeof b, id);
  sendLine(b, n);
  // Also straight to each helper's radio (unicast): a sniffer-mode helper can
  // drop the broadcast copy.
  if (s_espNow) {
    for (uint8_t i = 0; i < s_used; i++) {
      if (id && s_nodes[i].id != id) continue;
      if (!s_mac[i][0] && !s_mac[i][1] && !s_mac[i][2]) continue;
      esp_now_send(s_mac[i], (const uint8_t*)b, (size_t)n);
    }
  }
  if (s_joined && s_udp >= 0) {
    for (uint8_t i = 0; i < s_used; i++) {
      if (id && s_nodes[i].id != id) continue;
      if (!s_ip[i]) continue;
      sockaddr_in to = {};
      to.sin_family = AF_INET; to.sin_port = lwip_htons(SENSE_COMP_UDP_PORT);
      to.sin_addr.s_addr = s_ip[i];
      lwip_sendto(s_udp, b, (size_t)n, 0, (sockaddr*)&to, sizeof to);
    }
  }
}

// ---- The app's API (include/sense_companion.h) --------------------------------
bool senseCompSupported() { return true; }
bool senseCompRunning() { return s_on; }
uint8_t senseCompLink() { return s_link; }
uint16_t senseCompChannel() { return s_chan; }
uint8_t senseCompNodeCount() { return s_used; }

bool senseCompNode(uint8_t i, SenseCompNode& out) {
  if (i >= s_used) return false;
  out = s_nodes[i];
  out.online = s_nodes[i].lastSeen && (uint32_t)(millis() - s_nodes[i].lastSeen) <= SENSE_COMP_ONLINE_MS;
  return true;
}

uint8_t senseCompNodeHistory(uint8_t i, uint8_t* scoreOut, int8_t* rssiOut, uint8_t cap) {
  if (i >= s_used) return 0;
  uint8_t n = s_histN[i];
  if (n > cap) n = cap;
  if (n > SENSE_COMP_HIST) n = SENSE_COMP_HIST;
  const uint8_t head = s_histHead[i];
  for (uint8_t k = 0; k < n; k++) {
    const uint8_t at = (uint8_t)((head + SENSE_COMP_HIST - n + k) % SENSE_COMP_HIST);
    scoreOut[k] = s_histScore[i][at];
    if (rssiOut) rssiOut[k] = s_histRssi[i][at];
  }
  return n;
}

void senseCompCommand(const char* cmd) {
  if (!s_on || !cmd) return;
  if (!strcasecmp(cmd, "cal")) {
    char b[24]; const int n = senseCompFormatRecal(b, sizeof b, s_myId);
    sendLine(b, n);
    note("asked every helper to recalibrate");
  }
}

void senseCompBlink(uint16_t id) {
  if (!s_on || !id) return;
  s_blinkId = id; s_blinkAt = millis(); s_blinkUntil = s_blinkAt + 1500;
  sendBlinkOnce(id);
  note("asked helper %04X to blink", (unsigned)id);
}

void senseCompStart(const char* ssid, const char* pass) {
  if (s_on) return;
  strncpy(s_ssid, ssid ? ssid : "", sizeof s_ssid - 1); s_ssid[sizeof s_ssid - 1] = 0;
  strncpy(s_pass, pass ? pass : "", sizeof s_pass - 1); s_pass[sizeof s_pass - 1] = 0;
  memset(s_nodes, 0, sizeof s_nodes); s_used = 0;
  memset(s_ip, 0, sizeof s_ip); memset(s_mac, 0, sizeof s_mac); s_pingIdx = 0; histClearAll();
  s_blinkId = 0; s_blinkUntil = s_blinkAt = 0;
  s_on = true; s_joined = false; s_wifiTried = false; s_link = 0;
  s_lastHello = 0; s_pingAt = 0; s_retryAt = 0;
  uint8_t m[6] = {};
  esp_wifi_get_mac(WIFI_IF_STA, m);
  s_myId = (uint16_t)((m[4] << 8) | m[5]); if (!s_myId) s_myId = 1;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  WiFi.setAutoReconnect(false);   // tick() drives the join and its retries itself
  // No modem sleep only without Bluetooth: with Bluetooth on, ESP-IDF aborts
  // ("should enable WiFi modem sleep when both WiFi and Bluetooth are enabled").
  if (!DetectionEngine::bleUp()) esp_wifi_set_ps(WIFI_PS_NONE);
  // Listen on ESP-NOW first, on the shared channel. With a saved network,
  // tick() joins it after 15 s only if no helper is heard here: a helper
  // that is heard over ESP-NOW keeps its link and the channel stays put.
  startEspNow();
  if (s_ssid[0]) {
    s_retryAt = millis() + 15000;
    note("saved network \"%s\": ESP-NOW first, join tried in 15 s if no helper is heard", s_ssid);
  }
}

void senseCompStop() {
  if (!s_on) return;
  closeUdp();
  stopEspNow();
  WiFi.disconnect(false, false);
  memset(s_pass, 0, sizeof s_pass);
  s_on = false; s_joined = false; s_link = 0; s_used = 0;
  s_blinkId = 0; s_blinkUntil = s_blinkAt = s_pingAt = 0;
  memset(s_nodes, 0, sizeof s_nodes);
  memset(s_ip, 0, sizeof s_ip); memset(s_mac, 0, sizeof s_mac); s_pingIdx = 0; histClearAll();
  note("stopped");
}

void senseCompTick() {
  if (!s_on) return;
  const uint32_t now = millis();
  if (s_wifiTried && !s_joined) {
    if (WiFi.status() == WL_CONNECTED) onJoined();
    else if ((uint32_t)(now - s_joinAt) > 10000) {
      s_wifiTried = false;
      WiFi.disconnect(false, false);
      note("the network did not answer; back to ESP-NOW");
      startEspNow();   // sets the shared channel again
      s_retryAt = now + 15000;
    }
  } else if (s_joined && WiFi.status() != WL_CONNECTED) {
    note("WiFi link lost; back to ESP-NOW");
    s_joined = false; closeUdp();
    startEspNow();
    s_retryAt = now + 15000;
  } else if (!s_joined && !s_wifiTried && s_ssid[0] && s_retryAt &&
             (int32_t)(now - s_retryAt) >= 0) {
    // Try the saved network only when no helper is heard on ESP-NOW: a join
    // moves the radio off the shared channel and breaks a working link.
    if (anyOnline(now)) {
      s_retryAt = now + 5000;
    } else {
      s_retryAt = 0; s_wifiTried = true; s_joinAt = now;
      WiFi.begin(s_ssid, s_pass);
      note("joining \"%s\"", s_ssid);
    }
  }
  // A tiny broadcast ping every 20 ms, the same as the helpers send: a lone
  // helper has no other helper's frames to measure, so the board gives it a
  // steady stream (50 frames a second) to calibrate and score.
  if (s_espNow && (!s_pingAt || (uint32_t)(now - s_pingAt) >= 20)) {
    s_pingAt = now;
    static const uint8_t ping = 'P';
    // Unicast to each helper heard recently (a broadcast frame gives its
    // radio no CSI). One helper gets every ping; with many, take turns.
    uint8_t sent = 0;
    for (uint8_t k = 0; k < s_used && sent < 4; k++) {
      const uint8_t i = (uint8_t)((s_pingIdx + k) % s_used);
      if (!s_mac[i][0] && !s_mac[i][1] && !s_mac[i][2]) continue;
      if (!s_nodes[i].lastSeen || (uint32_t)(now - s_nodes[i].lastSeen) > SENSE_COMP_ONLINE_MS) continue;
      esp_now_send(s_mac[i], &ping, 1);
      sent++;
    }
    if (s_used) s_pingIdx = (uint8_t)((s_pingIdx + (sent ? sent : 1)) % s_used);
  }
  // ESP-NOW reports (queued by the callback) and UDP reports (read here).
  while (s_rxRd != s_rxWr) {
    handleLine(s_rx[s_rxRd].s, now, 0, s_rx[s_rxRd].mac);
    s_rxRd = (uint8_t)((s_rxRd + 1) % 8);
  }
  if (s_joined && s_udp >= 0) {
    char buf[96];
    for (int k = 0; k < 8; k++) {
      sockaddr_in from = {}; socklen_t fl = sizeof from;
      const int n = lwip_recvfrom(s_udp, buf, sizeof buf - 1, 0, (sockaddr*)&from, &fl);
      if (n <= 0) break;
      buf[n] = 0;
      char* nl = strpbrk(buf, "\r\n"); if (nl) *nl = 0;
      handleLine(buf, now, (uint32_t)from.sin_addr.s_addr, nullptr);
    }
  }
  // The blink request repeats for 1.5 s: a lost broadcast does not matter.
  if (s_blinkId) {
    if ((int32_t)(now - s_blinkUntil) >= 0) s_blinkId = 0;
    else if ((int32_t)(now - s_blinkAt) >= 0) {
      sendBlinkOnce(s_blinkId);
      s_blinkAt = now + 250;
    }
  }
  if (!s_lastHello || (uint32_t)(now - s_lastHello) >= SENSE_COMP_HELLO_MS) {
    s_lastHello = now;
    char b[24]; const int n = senseCompFormatHello(b, sizeof b, s_myId);
    sendLine(b, n);
  }
}
#endif
