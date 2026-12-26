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

static const uint8_t BCAST[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

struct RxLine { char s[64]; };
static RxLine           s_rx[8];
static volatile uint8_t s_rxWr = 0, s_rxRd = 0;

static SenseCompNode s_nodes[SENSE_COMP_MAX_NODES];
static uint8_t       s_used = 0;
static uint16_t      s_myId = 1;
static char          s_ssid[33], s_pass[65];
static bool          s_on = false, s_espNow = false, s_joined = false, s_wifiTried = false;
static uint32_t      s_joinAt = 0, s_lastHello = 0;
static int           s_udp = -1;
static uint8_t       s_link = 0, s_chan = SENSE_COMP_CHANNEL;

static void note(const char* fmt, ...) {
  char b[160];
  va_list ap; va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
  Serial.printf("[companion] %s\n", b);
}

// ---- The node table ----------------------------------------------------------
static void upsert(const SenseCompNode& n, uint32_t now) {
  if (!n.id || n.id == s_myId) return;
  int freeAt = -1;
  for (uint8_t i = 0; i < s_used; i++) {
    if (s_nodes[i].id == n.id) {
      const uint32_t seen = s_nodes[i].lastSeen;
      s_nodes[i] = n; s_nodes[i].lastSeen = now; s_nodes[i].online = true;
      (void)seen;
      return;
    }
    if (s_nodes[i].lastSeen == 0 && freeAt < 0) freeAt = i;
  }
  if (s_used < SENSE_COMP_MAX_NODES) {
    s_nodes[s_used] = n; s_nodes[s_used].lastSeen = now; s_nodes[s_used].online = true;
    s_used++;
  } else if (freeAt >= 0) {
    s_nodes[freeAt] = n; s_nodes[freeAt].lastSeen = now; s_nodes[freeAt].online = true;
  }
}

static void handleLine(const char* line, uint32_t now) {
  SenseCompNode n = {};
  if (senseCompParseReport(line, n)) upsert(n, now);
  // $Q and $R are for the helpers; a board that overhears them ignores them.
}

// ---- The two transports ------------------------------------------------------
#if defined(ESP_ARDUINO_VERSION_MAJOR) && ESP_ARDUINO_VERSION_MAJOR >= 3
static void onEspNow(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
  (void)info;
#else
static void onEspNow(const uint8_t* mac, const uint8_t* data, int len) {
  (void)mac;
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
  if (s_espNow) return true;
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  esp_wifi_set_channel(SENSE_COMP_CHANNEL, WIFI_SECOND_CHAN_NONE);
  s_chan = SENSE_COMP_CHANNEL;
  if (esp_now_init() != ESP_OK) { note("ESP-NOW did not start"); return false; }
  esp_now_register_recv_cb(onEspNow);
  esp_now_peer_info_t peer = {};
  memcpy(peer.peer_addr, BCAST, 6);
  peer.channel = 0; peer.encrypt = false; peer.ifidx = WIFI_IF_STA;
  if (esp_now_add_peer(&peer) != ESP_OK) { note("ESP-NOW broadcast peer failed"); stopEspNow(); return false; }
  s_espNow = true; s_link = 0;
  note("listening on ESP-NOW, channel %u (no WiFi network needed)", (unsigned)SENSE_COMP_CHANNEL);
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
  stopEspNow();
  openUdp();
  note("joined \"%s\": channel %u, UDP port %u (helpers on the same network are stronger)",
       s_ssid, (unsigned)s_chan, (unsigned)SENSE_COMP_UDP_PORT);
}

static void sendLine(const char* line, int len) {
  if (len <= 0) return;
  if (s_joined && s_udp >= 0) {
    sockaddr_in to = {};
    to.sin_family = AF_INET; to.sin_port = lwip_htons(SENSE_COMP_UDP_PORT);
    to.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    lwip_sendto(s_udp, line, (size_t)len, 0, (sockaddr*)&to, sizeof to);
  } else if (s_espNow) {
    esp_now_send(BCAST, (const uint8_t*)line, (size_t)len);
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
  char b[24]; const int n = senseCompFormatBlink(b, sizeof b, id);
  sendLine(b, n);
  note("asked helper %04X to blink", (unsigned)id);
}

void senseCompStart(const char* ssid, const char* pass) {
  if (s_on) return;
  strncpy(s_ssid, ssid ? ssid : "", sizeof s_ssid - 1); s_ssid[sizeof s_ssid - 1] = 0;
  strncpy(s_pass, pass ? pass : "", sizeof s_pass - 1); s_pass[sizeof s_pass - 1] = 0;
  memset(s_nodes, 0, sizeof s_nodes); s_used = 0;
  s_on = true; s_joined = false; s_wifiTried = false; s_link = 0;
  s_lastHello = 0;
  uint8_t m[6] = {};
  esp_wifi_get_mac(WIFI_IF_STA, m);
  s_myId = (uint16_t)((m[4] << 8) | m[5]); if (!s_myId) s_myId = 1;
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, false);
  WiFi.setAutoReconnect(false);
  if (s_ssid[0]) {
    // Try the saved network first; tick() falls back to ESP-NOW after 10 s.
    s_wifiTried = true; s_joinAt = millis();
    WiFi.begin(s_ssid, s_pass);
    note("joining \"%s\" (falls back to ESP-NOW if it does not answer)", s_ssid);
  } else {
    startEspNow();
  }
}

void senseCompStop() {
  if (!s_on) return;
  closeUdp();
  stopEspNow();
  WiFi.disconnect(false, false);
  memset(s_pass, 0, sizeof s_pass);
  s_on = false; s_joined = false; s_link = 0; s_used = 0;
  memset(s_nodes, 0, sizeof s_nodes);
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
      note("the saved network did not answer; using ESP-NOW only");
      startEspNow();
    }
  } else if (s_joined && WiFi.status() != WL_CONNECTED) {
    note("WiFi link lost; back to ESP-NOW");
    s_joined = false; closeUdp();
    startEspNow();
  }
  // ESP-NOW reports (queued by the callback) and UDP reports (read here).
  while (s_rxRd != s_rxWr) {
    handleLine(s_rx[s_rxRd].s, now);
    s_rxRd = (uint8_t)((s_rxRd + 1) % 8);
  }
  if (s_joined && s_udp >= 0) {
    char buf[96];
    for (int k = 0; k < 8; k++) {
      const int n = lwip_recvfrom(s_udp, buf, sizeof buf - 1, 0, nullptr, nullptr);
      if (n <= 0) break;
      buf[n] = 0;
      char* nl = strpbrk(buf, "\r\n"); if (nl) *nl = 0;
      handleLine(buf, now);
    }
  }
  if (!s_lastHello || (uint32_t)(now - s_lastHello) >= SENSE_COMP_HELLO_MS) {
    s_lastHello = now;
    char b[24]; const int n = senseCompFormatHello(b, sizeof b, s_myId);
    sendLine(b, n);
  }
}
#endif
