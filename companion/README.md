# companion/ -- HUMAN SENSING companion firmware

A small helper firmware for **COMPANION MODE** in HUMAN SENSING. Flash it on
plain ESP32 boards, Heltec WiFi LoRa 32 V3 boards (ESP32-S3; the OLED shows
the numbers; the LoRa radio is not used), or common ESP32-S2 / ESP32-S3 /
ESP32-C3 boards. Each helper scores movement in its WiFi channel state with
the same CSI motion engine as the main firmware, and broadcasts a one-line
report. The board in companion mode collects the reports and draws a live
heat map on a rough layout you draw on its screen.

## Build and flash

```sh
pio run -e esp32dev            # plain ESP32 (ESP32 DevKit and most clones)
pio run -e esp32dev -t upload
pio run -e heltec              # Heltec WiFi LoRa 32 V3 (ESP32-S3) + OLED
pio run -e heltec -t upload
```

Or flash any helper with the script, which builds on request:

```sh
python tools/flash_companion.py -e lolin_s3 -p COM5 --build
```

### Companion builds

| Env | Board | Chip | Flash | Notes |
|---|---|---|---|---|
| `esp32dev` | Plain ESP32 DevKit | ESP32 | 4 MB | USB-UART bridge |
| `heltec` | Heltec WiFi LoRa 32 V3 | ESP32-S3 | 8 MB | 128x64 OLED on SDA 17 / SCL 18 / RST 21 |
| `lolin_s2_mini` | WEMOS LOLIN S2 Mini | ESP32-S2 | 4 MB | Native USB-C, no PSRAM (some units have 2 MB) |
| `lolin_s2_pico` | WEMOS LOLIN S2 Pico | ESP32-S2 | 4 MB | Native USB-C, 2 MB PSRAM; its OLED is not used |
| `lolin_s3` | WEMOS LOLIN S3 | ESP32-S3 | 16 MB | 8 MB PSRAM; native USB-C and USB-UART port |
| `lolin_s3_mini` | WEMOS LOLIN S3 Mini | ESP32-S3 | 4 MB | 2 MB PSRAM, native USB-C |
| `lolin_c3_mini` | WEMOS LOLIN C3 Mini | ESP32-C3 | 4 MB | RISC-V, native USB-C, no PSRAM |
| `esp32-s2-saola-1` | Espressif ESP32-S2-Saola-1 | ESP32-S2 | 4 MB | 2 MB PSRAM, USB-UART bridge |
| `esp32-s3-devkitc-1` | Espressif ESP32-S3-DevKitC-1 | ESP32-S3 | 8 MB | No PSRAM (N8), USB-UART port |
| `esp32-c3-devkitm-1` | Espressif ESP32-C3-DevKitM-1 | ESP32-C3 | 4 MB | RISC-V, USB-UART bridge |

All builds use the `espressif32` platform at 6.5.0 and need no extra
libraries. CSI is already enabled in the Arduino ESP32 core's SDK config.
The ESP32-S2 and ESP32-C3 have no Bluetooth, but the helper only needs WiFi.
The board definitions set the bootloader offset: 0x1000 on ESP32 and
ESP32-S2, 0x0 on ESP32-S3 and ESP32-C3 (`tools/flash_companion.py` knows
this for each build). On native-USB boards the serial console uses the USB
port (USB CDC on boot).

## Network: not required

- **No network (default):** every helper talks over ESP-NOW broadcast on
  channel 6 (2.4 GHz) and sniffs the channel (promiscuous mode) for CSI.
  Helpers send a tiny broadcast ping every 20 ms so the other helpers' radios
  have frames to measure; the board in companion mode also sends unicast
  pings to each helper it has heard, so a single helper alone has frames to
  measure. The board listens on the same channel, and nothing else is needed.
- **With a WiFi network (stronger):** run `join <ssid> <pass>` on each
  helper's serial console (115200). The helper joins that network, adds the
  router's traffic to its model, and also sends its report by UDP broadcast
  on port 42123. The helper always listens on that UDP port too, so it hears
  the board's `$Q`, `$R` and `$B` broadcasts. The board in companion mode
  joins its own saved network and listens on the same port. If the network
  does not answer within 10 s, the helper falls back to ESP-NOW by itself.

## Serial console (115200)

```
join <ssid> <pass>   join a network (saved, used on every boot)
forget               drop the saved network, ESP-NOW channel 6 only
cal                  recalibrate: keep the room still for 15 s
info                 id, MAC, link, peers, heap
help
```

Every second the helper prints a line for the bench:
`$L,<id>,<score>,<state>,<cal>,<rel>,<rssi>,<rate>,<peers>`.

## Protocol

`include/sense_companion.h` is the single source of truth:

```
$C,<id>,<score>,<state>,<cal>,<rel>,<rssi>,<rate>   helper -> board, twice a second
$Q,<id>                                             board -> helpers: who is there?
$R,<id>                                             board -> helpers: recalibrate
$B,<id>                                             board -> helpers: blink status light (0000 = all)
```

## Bench check

1. Flash two or more helpers (one can be the board itself in companion mode).
2. Open a serial console. Expect `# companion <id> up ...`, then `$L` lines
   with `cal` climbing to 100 over 15 s (keep the room still).
3. Walk near a helper: its `score` climbs and its `state` goes to 4 (MOTION).
4. On the board: open HUMAN SENSING and tap the top-left `[STD]` chip. It
   changes to `[CMP]` and the companion screen appears. Helpers show up as
   `H1`, `H2`, ... Tap a helper to make its status light blink for 3 s, then
   tap where it sits on the room map. You can also place the `CYD` marker, and
   the `ROUTER` marker when the board is on a WiFi network: tap the marker,
   then tap its place. The heat blobs grow near whichever helper sees movement.
5. Tap `[CMP]` to go back to standard mode. The mode is saved across a
   restart.

Blobs are rough estimates from each helper's own score, not measured
positions. A helper sees movement near its radio path; the map shows roughly
where that is.
