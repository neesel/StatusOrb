#pragma once

/*
 * OfficeCoin BLE protocol (display = GATT server/peripheral; clients = Android app and/or browser page).
 * Up to OC_MAX_CLIENTS clients may be connected at the same time.
 *
 * Service 4f430001-8d3e-4b6e-9c51-6f6666696365
 *   CTRL  4f430002-...  write            UTF-8 JSON message from a client (max 512 bytes)
 *   IMAGE 4f430003-...  write w/o resp   raw JPEG bytes of the cover announced by an "image" message
 *   EVENT 4f430004-...  notify, read     UTF-8 JSON message from the display
 *
 * Client -> display (CTRL):
 *   {"type":"track","title":s,"artist":s,"album":s,"duration":ms,"position":ms,"playing":b}
 *   {"type":"state","position":ms,"playing":b}
 *   {"type":"image","id":n,"size":bytes}     followed by `size` bytes on IMAGE (same connection)
 *   {"type":"clear"}                          nothing is playing
 *       The client that last sent track/state is the "music source" and receives the "cmd" events;
 *       "clear" from another client is ignored while a music source is connected.
 *   {"type":"border","color":"red|green"}     set the colour; answered with a "border" event (source "remote")
 *   {"type":"settings","pulse":b,"flip":b}    either field may be omitted; answered with a "settings" event
 *       pulse: the current colour pulses (ring opacity / full-screen brightness) instead of being static
 *       flip:  rotate the UI 180 degrees from the default orientation
 *   {"type":"time","epoch":s,"offset":min}    UTC seconds and the local UTC offset in minutes (e.g. 60 for CET);
 *       send on connect and at least hourly (the display has no RTC battery and follows DST only through this)
 *   {"type":"pomo","cmd":"set","minutes":n}  set the duration (1-180) and reset
 *   {"type":"pomo","cmd":"start"}            start from full when idle/done, resume when paused;
 *       an optional "minutes" sets the duration first when idle/done
 *   {"type":"pomo","cmd":"pause"}
 *   {"type":"pomo","cmd":"reset"}            back to idle with the full duration
 *       Every pomo command is answered with a "pomo" event.
 *
 * Display -> clients (EVENT, broadcast to all subscribed clients unless noted):
 *   {"type":"hello","fw":s,"border":"red|green","pulse":b,"flip":b,"screen":s,"mtu":n}
 *       to a client when it subscribes, followed by a "pomo" event. Clients should keep their writes
 *       (CTRL and IMAGE chunks) within mtu-3 bytes when they cannot negotiate the MTU themselves.
 *   {"type":"mtu","mtu":n}                        to one client when its ATT MTU changes
 *   {"type":"cmd","cmd":"next|prev|toggle"}       swipe left / swipe right / long hold on the music screen;
 *                                                 to the music source only (all clients if there is none)
 *   {"type":"border","color":"red|green","source":"device|remote"}
 *       device = double tap on the display (a manual choice), remote = after a client's "border" command
 *   {"type":"settings","pulse":b,"flip":b}
 *       after a settings command or a long hold on the colour screen
 *   {"type":"pomo","state":"idle|running|paused|done","duration":s,"remaining":s}
 *       on every state change (not every second); clients count down locally while "running"
 *   {"type":"screen","screen":"color|music|pomo|clock"}  after a vertical swipe or an automatic switch
 *   {"type":"ack","id":n,"received":bytes}        image flow control (to the sender)
 *   {"type":"image","id":n,"ok":b}                cover decoded or failed (to the sender)
 *
 * Gestures on the display:
 *   swipe up / down   next / previous screen: color -> music -> pomo -> clock -> color
 *   double tap        toggle red / green (any screen)
 *   long hold         color: toggle pulse/static; music: play/pause; pomo: pause
 *   swipe left/right  music: next / previous track; pomo: swipe left to start / resume / restart
 */

#define OC_FW_VERSION "1.1.0"
#define OC_DEVICE_NAME "OfficeCoin"
#define OC_MAX_CLIENTS 2

/* NimBLE expects 128-bit UUIDs little-endian (byte-reversed string form). */
#define OC_UUID128(b0)                                                                             \
    BLE_UUID128_INIT(0x65, 0x63, 0x69, 0x66, 0x66, 0x6f, 0x51, 0x9c, 0x6e, 0x4b, 0x3e, 0x8d, b0,   \
                     0x00, 0x43, 0x4f)

#define OC_SVC_UUID OC_UUID128(0x01)
#define OC_CTRL_UUID OC_UUID128(0x02)
#define OC_IMAGE_UUID OC_UUID128(0x03)
#define OC_EVENT_UUID OC_UUID128(0x04)

#define OC_CTRL_MAX_LEN 512
#define OC_IMAGE_MAX_BYTES (256 * 1024)
/* Display acks every OC_ACK_STEP bytes; the phone keeps at most OC_WINDOW_BYTES unacknowledged. */
#define OC_ACK_STEP 4096
#define OC_WINDOW_BYTES 16384

#define OC_SCREEN_SIZE 466
