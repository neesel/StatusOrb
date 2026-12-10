#pragma once

/*
 * StatusOrb BLE protocol (display = GATT server/peripheral; clients = Android app and/or browser page).
 * Up to OC_MAX_CLIENTS authenticated bonded clients may be connected at the same time.
 *
 * Service 4f430001-8d3e-4b6e-9c51-6f6666696365
 *   CTRL  4f430002-...  write            UTF-8 JSON message from a client (max 512 bytes)
 *   IMAGE 4f430003-...  write w/o resp   raw JPEG bytes of the cover announced by an "image" message
 *   EVENT 4f430004-...  notify, read     UTF-8 JSON message from the display
 *   OTA   4f430005-...  write with response, authenticated signed firmware transfer
 *       read returns {"mtu":n}, short enough for the default ATT MTU
 *
 * Client -> display (CTRL):
 *   {"type":"sync"}                          request hello and pomodoro state after subscribing
 *   {"type":"client","name":s}               connection label, up to 32 UTF-8 bytes
 *   {"type":"forget_others","id":n}          forget all bonds except the authenticated sender
 *   {"type":"forget_device","id":n,"key":s} forget one saved bond; the sender's bond is protected
 *   {"type":"track","title":s,"artist":s,"album":s,"duration":ms,"position":ms,"playing":b}
 *   {"type":"state","position":ms,"playing":b}
 *   {"type":"image","id":n,"size":bytes}     followed by `size` bytes on IMAGE (same connection)
 *   {"type":"clear"}                          nothing is playing
 *       The client that last sent track/state is the "music source" and receives the "cmd" events;
 *       "clear" from another client is ignored while a music source is connected.
 *   {"type":"border","color":"red|green"}     set the colour; answered with a "border" event (source "remote")
 *   {"type":"settings","pulse":b,"flip":b,"pomo_enabled":b} fields may be omitted
 *       pulse: the current colour pulses (ring opacity / full-screen brightness) instead of being static
 *       flip:  rotate the UI 180 degrees from the default orientation
 *       pomo_enabled: show the Pomodoro screen; disabling pauses an active timer
 *   {"type":"screen","screen":"color|music|pomo|clock|orbit|radial"}
 *       select and persist a face; requires the "faces" capability event. Disabled Pomodoro is rejected.
 *       Answered with a "screen" event; invalid/unavailable selections return {"type":"screen","ok":false}.
 *   {"type":"name","name":s}                 optional name, up to 17 UTF-8 bytes of supported Latin
 *       characters; empty removes the name. Answered with {"type":"name","ok":b}.
 *   {"type":"time","epoch":s,"offset":min}    UTC seconds and the local UTC offset in minutes (e.g. 60 for CET);
 *       send on connect and at least hourly (the display has no RTC battery and follows DST only through this)
 *   {"type":"pomo","cmd":"set","minutes":n}  set the duration (1-180) and reset
 *   {"type":"pomo","cmd":"start"}            start from full when idle/done, resume when paused;
 *       an optional "minutes" sets the duration first when idle/done
 *   {"type":"pomo","cmd":"pause"}
 *   {"type":"pomo","cmd":"reset"}            back to idle with the full duration
 *   {"type":"pomo","cmd":"configure","focus":n,"short_break":n,"long_break":n}
 *       durations are 1-180 minutes, persisted. An active/paused phase keeps its current duration.
 *       Four focus blocks alternate with three short breaks, then one long break. Phases advance
 *       automatically; after the long break, focus block 1 waits in "done" state for start.
 *       Reset returns to focus block 1. Legacy set/start minutes configure the current phase.
 *       Every pomo command is answered with a "pomo" event.
 *   {"type":"booking","title":s,"remaining":seconds}
 *       Temporary active booking; remaining=0 clears it. Refresh at least every 30 seconds.
 *       Shown only over the red full-screen colour (including idle music). Removed at its end,
 *       after 90 seconds without refresh or when its sender disconnects. Never persisted.
 *       A clear from another client does not remove the current sender's booking.
 *
 * Display -> clients (EVENT, broadcast to all subscribed clients unless noted):
 *   {"type":"hello","fw":s,"name":s,"border":"red|green","pulse":b,"flip":b,"pomo_enabled":b,"booking_supported":true,"screen":s,"mtu":n}
 *       to a client when it subscribes, followed by "faces" and "pomo" events. Clients should keep their writes
 *       (CTRL and IMAGE chunks) within mtu-3 bytes when they cannot negotiate the MTU themselves.
 *   {"type":"faces","supported":true,"screen":s}  capability/current face, to a subscribing client
 *       Kept separate so face support does not enlarge hello beyond common MTU 185 notification limits.
 *   {"type":"ota_info","protocol":1,"hardware":"waveshare-esp32s3-touch-amoled-1.32"}
 *       signed OTA capability, separate from hello. Android only; no web or Wi-Fi updater.
 *   {"type":"ota","id":n,"state":"ready|data|verified|error","received":n,"error":s}
 *       acknowledgement after processing each OTA frame; "verified" precedes reboot.
 *
 * OTA frames on OTA (all integers uint32 little-endian):
 *   byte 0: opcode; bytes 1..4: nonzero session ID; bytes 5..8: value; bytes 9..: data.
 *   1 begin: value=total signed image bytes, no data.
 *   2 data: value=exact next byte offset, data=next firmware bytes.
 *   3 finish: value=total bytes, no data; verifies signature, project and newer version.
 *   4 abort: no data. One connection/generation owns the update; interruption discards it.
 *   Frame length <= min(512, mtu-3). Wait for the matching notification before the next frame.
 *   Android verifies a signed release manifest and image hash before transfer. Firmware independently
 *   verifies the ESP-IDF RSA signature, accepting only a newer numeric major.minor.patch version.
 *
 *   {"type":"mtu","mtu":n}                        to one client when its ATT MTU changes
 *       shortened to {"mtu":n} if the full event does not fit; also sent on subscription
 *   {"type":"cmd","cmd":"next|prev|toggle"}       swipe left / swipe right / tap or long hold on music or visualizer faces;
 *                                                 to the music source only (all clients if there is none)
 *   {"type":"border","color":"red|green","source":"device|remote"}
 *       device = double tap on the display (a manual choice), remote = after a client's "border" command
 *   {"type":"settings","pulse":b,"flip":b,"pomo_enabled":b}
 *       after a settings command or a long hold on the colour screen
 *   {"type":"pomo","state":"idle|running|paused|done","duration":s,"remaining":s,
 *    "phase":"focus|short_break|long_break","round":1-4,"focus":n,"short_break":n,"long_break":n}
 *       on every state change (not every second); clients count down locally while "running"
 *   {"type":"screen","screen":"color|music|pomo|clock|orbit|radial"}
 *       after a vertical swipe, remote selection or an automatic switch
 *   {"type":"ack","id":n,"received":bytes}        image flow control (to the sender)
 *   {"type":"image","id":n,"ok":b}                cover decoded or failed (to the sender)
 *   {"type":"booking","ok":b}                    booking accepted or rejected (to the sender)
 *   {"type":"clients","devices":[{"name":s,"self":b},...]}  authenticated connected clients
 *   {"type":"forget_others","id":n,"ok":b}       result, to the sender
 *   {"type":"pairing","index":n,"total":n,"key":s,"name":s,"connected":b,"self":b}
 *       saved bonds sent in order from index 0; a complete sequence replaces the client's list.
 *       Labels persist by bonded identity. Unlabelled older bonds use a device ID suffix.
 *   {"type":"forget_device","id":n,"ok":b}       result, to the sender
 *
 * Gestures on the display:
 *   swipe up / down   next / previous screen: color -> clock -> pomo -> music -> orbit -> radial -> color
 *   double tap        toggle red / green (any screen)
 *   single tap        music/visualizers: play/pause (after the double-tap window)
 *   long hold         color: toggle pulse/static; music/visualizers: play/pause; pomo: pause
 *   swipe left/right  music/visualizers: next / previous track; pomo: swipe left to start / resume / restart
 *   Visualizers use local microphone frequency bands only while visible, including when Spotify is paused.
 *       Raw audio is not persisted or sent over BLE. Pairing/info/startup overlays suspend capture.
 *   hold top 25 px for 3 seconds: firmware / connected-device info (after startup).
 *       Tap "Pair new device" when a bond and connection slot are free to display a code for
 *       up to two minutes; tap the code screen to cancel before a pairing request begins.
 *       Otherwise tap to close; automatically closes after 15 seconds. Pairing prompts take priority.
 */

#define OC_DEVICE_NAME "StatusOrb"
#define OC_NAME_MAX_BYTES 17
#define OC_DEVICE_NAME_MAX_BYTES (sizeof(OC_DEVICE_NAME " - ") - 1 + OC_NAME_MAX_BYTES)
#define OC_MAX_CLIENTS 2
/* Keep the underlying eight-slot store to preserve bonds from older firmware. */
#define OC_MAX_BONDS 4
#define OC_CLIENT_NAME_MAX_BYTES 32

/* NimBLE expects 128-bit UUIDs little-endian (byte-reversed string form). */
#define OC_UUID128(b0)                                                                             \
    BLE_UUID128_INIT(0x65, 0x63, 0x69, 0x66, 0x66, 0x6f, 0x51, 0x9c, 0x6e, 0x4b, 0x3e, 0x8d, b0,   \
                     0x00, 0x43, 0x4f)

#define OC_SVC_UUID OC_UUID128(0x01)
#define OC_CTRL_UUID OC_UUID128(0x02)
#define OC_IMAGE_UUID OC_UUID128(0x03)
#define OC_EVENT_UUID OC_UUID128(0x04)
#define OC_OTA_UUID OC_UUID128(0x05)

#define OC_CTRL_MAX_LEN 512
#define OC_IMAGE_MAX_BYTES (256 * 1024)
/* Display acks every OC_ACK_STEP bytes; the phone keeps at most OC_WINDOW_BYTES unacknowledged. */
#define OC_ACK_STEP 4096
#define OC_WINDOW_BYTES 16384

#define OC_SCREEN_SIZE 466
