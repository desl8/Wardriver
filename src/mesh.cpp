// SquachWatch-CYD — SquachMesh, the half that does not touch a radio.
//
// Who is in range, what their advert said, when they were last heard, and
// where a message frame goes: all of it is bytes in and state out, so it lives
// here where the emulator can compile it too. The radio half -- NimBLE
// advertising and our own address -- is Mesh::radioTick() in detection.cpp on
// the device and in sim/meshsim.cpp in the emulator.
#include "detection.h"

#if SQUACH_MESH
#include "squachmesh.h"
#include "settings.h"
#include "meshmsg.h"
#include "meshtalk.h"
#include <string.h>

namespace Mesh {

// One peer at a time for the legacy visitor slot (kept for the protocol, no
// longer drawn: the firmware no longer shows mascots).
static SquachMesh::Peer s_peer{};
static uint8_t          s_peerMac[6] = {0};
static uint32_t         s_peerSeen   = 0;
static bool             s_havePeer   = false;
// A peer's name from its advert, kept for the message frame that arrives in
// the same scan callback. Written and read only in the BLE task.
static uint8_t          s_nameMac[6] = { 0 };
static char             s_name[13]   = { 0 };

static const uint32_t PEER_STALE_MS = 20000;

// Every SquachWatch heard lately: the squad list behind the SQUAD screen.
// Addresses only, eight of them, RAM only, each gone twenty seconds after it
// stops being heard. Written in the BLE task and read in the loop.
static const uint8_t SQUAD_N = 8;
static uint8_t  s_squadMac[SQUAD_N][6];
static uint32_t s_squadSeen[SQUAD_N];
static bool     s_squadLive[SQUAD_N];
static SquachMesh::Peer s_squadPeer[SQUAD_N];

// The visitor somebody picked on the SQUAD screen, if any. RAM only.
static uint8_t  s_preferMac[6] = { 0 };
static bool     s_preferSet    = false;

// Phones heard lately: the address each one advertises from, and the six
// bytes its frames are sealed under (squachmesh.h, phoneMac). A phone's
// address changes every quarter of an hour; its identity does not, so a
// frame is opened, and replay-checked, by the identity. Four is plenty:
// this is the companion app, not a crowd. Written and read in the BLE task.
static const uint8_t PHONE_N = 4;
static uint8_t  s_phoneAddr[PHONE_N][6];
static uint8_t  s_phoneMac[PHONE_N][6];
static uint32_t s_phoneSeen[PHONE_N];
static bool     s_phoneLive[PHONE_N];

static void phoneNote(const uint8_t* addr, const uint8_t id[SquachMesh::PHONE_ID_LEN], uint32_t now) {
    uint8_t slot = 0;
    bool found = false;
    for (uint8_t i = 0; i < PHONE_N; i++)
        if (s_phoneLive[i] && memcmp(s_phoneAddr[i], addr, 6) == 0) { slot = i; found = true; break; }
    if (!found) {
        for (uint8_t i = 0; i < PHONE_N; i++) {
            if (!s_phoneLive[i]) { slot = i; break; }
            if ((int32_t)(s_phoneSeen[i] - s_phoneSeen[slot]) < 0) slot = i;
        }
        memcpy(s_phoneAddr[slot], addr, 6);
        s_phoneLive[slot] = true;
    }
    SquachMesh::phoneMac(id, s_phoneMac[slot]);
    s_phoneSeen[slot] = now;
}

// The identity a frame from this address is sealed under, if it is a phone's.
static const uint8_t* phoneMacFor(const uint8_t* addr) {
    for (uint8_t i = 0; i < PHONE_N; i++)
        if (s_phoneLive[i] && memcmp(s_phoneAddr[i], addr, 6) == 0) return s_phoneMac[i];
    return nullptr;
}

static void squadNote(const uint8_t* mac, uint32_t now, const SquachMesh::Peer& p) {
    uint8_t slot = SQUAD_N;
    for (uint8_t i = 0; i < SQUAD_N; i++)
        if (s_squadLive[i] && memcmp(s_squadMac[i], mac, 6) == 0) { slot = i; break; }
    if (slot == SQUAD_N) {
        // A free slot, else the one heard from longest ago.
        slot = 0;
        for (uint8_t i = 0; i < SQUAD_N; i++) {
            if (!s_squadLive[i]) { slot = i; break; }
            if ((int32_t)(s_squadSeen[i] - s_squadSeen[slot]) < 0) slot = i;
        }
        memcpy(s_squadMac[slot], mac, 6);
        s_squadLive[slot] = true;
        Serial.printf("[squad] %02x%02x arrived\n", mac[4], mac[5]);
    }
    s_squadPeer[slot] = p;
    s_squadSeen[slot] = now;
}

uint8_t squadList(uint32_t now, SquadMember* out, uint8_t cap) {
    if (!Settings::meshDetect()) return 0;
    uint8_t n = 0;
    for (uint8_t i = 0; i < SQUAD_N && n < cap; i++) {
        if (!s_squadLive[i] || (int32_t)(now - s_squadSeen[i]) > (int32_t)PEER_STALE_MS) continue;
        memcpy(out[n].mac, s_squadMac[i], 6);
        out[n].peer = s_squadPeer[i];
        out[n].seen = s_squadSeen[i];
        n++;
    }
    // Insertion sort by address: eight at most, and a stable order is what
    // keeps the carousel from shuffling as adverts arrive in a new order.
    for (uint8_t i = 1; i < n; i++)
        for (uint8_t j = i; j > 0 && memcmp(out[j - 1].mac, out[j].mac, 6) > 0; j--) {
            SquadMember t = out[j]; out[j] = out[j - 1]; out[j - 1] = t;
        }
    return n;
}

bool peerLook(const uint8_t mac[6], SquachMesh::Peer& out) {
    for (uint8_t i = 0; i < SQUAD_N; i++)
        if (s_squadLive[i] && memcmp(s_squadMac[i], mac, 6) == 0) { out = s_squadPeer[i]; return true; }
    return false;
}

void preferPeer(const uint8_t mac[6]) {
    memcpy(s_preferMac, mac, 6);
    s_preferSet = true;
}

uint8_t squadCount(uint32_t now) {
    if (!Settings::meshDetect()) return 0;
    uint8_t n = 0;
    // Signed: the BLE task's millis() can be a tick ahead of the loop's.
    for (uint8_t i = 0; i < SQUAD_N; i++)
        if (s_squadLive[i] && (int32_t)(now - s_squadSeen[i]) <= (int32_t)PEER_STALE_MS) n++;
    return n;
}

const SquachMesh::Peer* peer() {
    return s_havePeer ? &s_peer : nullptr;
}
const uint8_t* peerMac() { return s_peerMac; }

// Our advert: a fixed, minimal presence. There is no mascot to describe any
// more, so the appearance fields stay at zero and no custom name is sent.
size_t buildSelf(uint8_t* out) {
    SquachMesh::Peer me{};
    return SquachMesh::encode(me, out);
}

void begin() { s_havePeer = false; }

bool onManufacturerData(const uint8_t* d, size_t len, const uint8_t* mac, uint32_t now) {
    // Refused at the door when detection is off, so a peer cannot be latched
    // between the setting changing and the next tick.
    if (!Settings::meshDetect()) return false;
    // Company ID first, little-endian, then the payload.
    if (len < 2 + SquachMesh::LEN_INDEXED) return false;
    const uint16_t cid = (uint16_t)(d[0] | ((uint16_t)d[1] << 8));
    if (cid != SquachMesh::COMPANY_ID) return false;

    // A message frame rather than an advert. Queued raw for the loop task:
    // this runs in the BLE host task and the cipher lives on the loop, so no
    // key is ever used from two tasks at once. Consumed when messages are on,
    // so a message can never reach the signature tables either.
    if (MeshMsg::isFrame(d + 2, len - 2)) {
        if (!Settings::messagesOn()) return false;
        MeshTalk::onFrame(mac, d + 2, len - 2,
                          memcmp(mac, s_nameMac, 6) == 0 ? s_name : "",
                          phoneMacFor(mac));
        return true;
    }

    SquachMesh::Peer p;
    if (!SquachMesh::decode(d + 2, len - 2, p)) return false;
    if (p.phone) phoneNote(mac, p.id, now);
    squadNote(mac, now, p);     // everybody counts

    // Remembered for a message frame later in this same callback.
    {
        memcpy(s_nameMac, mac, 6);
        const char* nm = (p.custom && p.name[0]) ? p.name : "";
        size_t i = 0;
        for (; i < sizeof s_name - 1 && nm[i]; i++) s_name[i] = nm[i];
        s_name[i] = '\0';
    }

    // Keep the one we already have unless this IS the one we already have.
    const bool chosen = s_preferSet && memcmp(mac, s_preferMac, 6) == 0;
    if (s_havePeer && memcmp(mac, s_peerMac, 6) != 0 && !chosen) return true;

    s_peer = p;
    memcpy(s_peerMac, mac, 6);
    s_peerSeen = now;
    s_havePeer = true;
    return true;
}

void tick(uint32_t now) {
    radioTick(now);

    if (!Settings::meshDetect()) { s_havePeer = false; return; }

    // SIGNED: s_peerSeen is stamped in the BLE task with its own millis().
    if (s_havePeer && (int32_t)(now - s_peerSeen) > (int32_t)PEER_STALE_MS) s_havePeer = false;
}

} // namespace Mesh
#endif // SQUACH_MESH
