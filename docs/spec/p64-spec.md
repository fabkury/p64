# p64 product specification

Version 1 specification, maintained with the firmware. Source of truth for product
behavior and limits; implementation and acceptance status are tracked separately in
[project status](../status.md). Words are defined in the [glossary](../../CONTEXT.md);
hard-to-reverse choices and their reasons are in the [ADRs](../adr/).
This document says what the device does and what its limits are; how the firmware is
built to do it is the architecture's job and is not written here.

How to change this document: edit it in the same commit as the change it describes; add
an ADR when the change reverses one; keep the settings and limits tables complete.

Sources referred to as "p3a" are the user's ESP32-P4 player firmware (v1.2.3, cloned at
`firmware/reference/p3a`); "the server" is Makapix Club (cloned at
`firmware/reference/makapix`); "the hardware tests" are `firmware/reference/hardware-tests/`.


Contents:

- [1. Product](#1-product)
- [2. Hardware](#2-hardware)
- [3. Panel and picture](#3-panel-and-picture)
- [4. Artworks and playback](#4-artworks-and-playback)
- [5. Content model](#5-content-model)
- [6. States](#6-states)
- [7. Widgets](#7-widgets)
- [8. Streams](#8-streams)
- [9. Inputs](#9-inputs)
- [10. Network](#10-network)
- [11. Web UI](#11-web-ui)
- [12. HTTP API](#12-http-api)
- [13. Makapix Club](#13-makapix-club)
- [14. Storage](#14-storage)
- [15. Operations](#15-operations)
- [16. Settings reference](#16-settings-reference)
- [17. Limits reference](#17-limits-reference)
- [18. Acceptance criteria](#18-acceptance-criteria)
- [19. Non-goals and deferred items](#19-non-goals-and-deferred-items)
- [20. Risks and open technical questions](#20-risks-and-open-technical-questions)
- [21. References](#21-references)

## 1. Product

p64 is a self-contained desktop pixel-art player: a 64x64 RGB LED panel in a printed
shell, powered over USB-C, controlled from a browser on the same Wi-Fi network and from
Makapix Club. It plays animated and static pixel art from the owner's microSD card and
from Makapix Club channels, shows clocks, weather, air quality, UV and room temperature as
widgets, and accepts pixel streams from the network.

Posture: a public, open-source, do-it-yourself product (Apache-2.0), the same as p3a:
devices support updates over the air from GitHub Releases, and every feature
must work for a stranger who assembled the device from the parts list. English only.

Principles, in priority order:

1. Playback is accurate, tearless and jitter-free. Nothing the device does in the
   background may disturb the panel.
2. Every change on the panel is seamless.
3. The device keeps working alone: offline, without a card, without Makapix.
4. The web UI feels like p3a's: same navigation, same look, same vocabulary.
5. Nothing is silently dropped or skipped: rejected files, failed downloads and late
   frames are counted and visible in the web UI.

## 2. Hardware

| Part | Facts | Used by v1 |
|---|---|---|
| Driver board | Waveshare ESP32-S3-RGB-Matrix: ESP32-S3-WROOM-2-N32R16V, 32 MB octal flash, 16 MB octal PSRAM, HUB75 header, two USB-C (POWER, USB), BOOT button, IMU (6-axis), RTC, temperature/humidity sensor, audio codec with two microphones, speaker output, TF slot. Native USB Serial/JTAG on the USB port. | Panel, BOOT, IMU, temperature/humidity sensor, TF slot, USB console (the RTC has no battery and is not used, ADR 0011) |
| Panel | Waveshare RGB-Matrix-P2-64x64: 4096 RGB LEDs, 2 mm pitch, 1/32 scan, HUB75E, 5 V, 15 W max, 128x128 mm. | Yes |
| Power | Recommended supply: [Waveshare PSU-27W-USB-C-C](https://www.waveshare.com/psu-27w-usb-c-c.htm) on the POWER port; the USB port takes a computer for console and flashing. Full white at brightness 255 draws close to the panel's 15 W; a USB-only rig cannot supply that (see brightness ceiling). | Yes |
| Shell | [v7 enclosure](../../enclosure/README.md): panel turned 90 degrees clockwise from the front; two right-angle USB-C adapters and a cradle insert. p64a has no knobs; p64b has two Adafruit 5880 encoders. | Rotation default 270 (since 2026-11-23); shared firmware for both variants |
| Not used in v1 | Audio codec, speaker, microphones, Bluetooth. | Extension points only |

Firmware platform: ESP-IDF v5.5, C++, the vendored and patched `esp-hub75` driver from
the hardware tests (pin map, GDMA priority, refresh and tonal-depth findings recorded in
`firmware/reference/hardware-tests/README.md`). Single supported target; the panel's width and height are
one configuration property read everywhere, never literal numbers.

## 3. Panel and picture

### 3.1 Panel modes

| Mode | Bit planes | Refresh (driver timing at 20 MHz; Quality updated 2026-10-02) | Codes per channel | Light at full white | Use |
|---|---|---|---|---|---|
| Quality (default) | 11 | 263.9 Hz (transition bit 5, 37 transmissions per row; low windows 1 2 4 8 16 31 clocks) | 2048 (243 distinct after the gamma 2.2 fit, 51 in the darkest quarter) | 100 % (1984 of 2368 pixel clocks per frame lit) | Normal viewing: dark tones keep their steps |
| Photo | 8 | 813.8 Hz (transition bit 4, 12 transmissions per row) | 256 | about 76 % of Quality (491 of 768 clocks lit, at three times the rate) | Being photographed or filmed: no rolling-shutter banding |

Photo mode is dimmer by design: the five planes sent once carry halved output-enable
windows whatever the plane count, and with only twelve transmissions per row they are a
larger share of the frame. Cameras compensate with exposure; the setting is not meant
for viewing. Quality mode is eleven planes at 264 Hz since 2026-10-02 (ADR 0015; ten
planes at 271.3 Hz and 233 codes before, chosen by the user's eye on the panel). Deeper
settings need a refresh near 140 Hz and 23 to 41 KB more internal RAM, which the device
does not have (settled with the user on 2026-09-20 and 2026-10-02).

Switching modes is a user action in the web UI and the API. The driver's refresh
profile changes in place (no re-initialisation, nothing allocated): the panel shows the
previous picture for a few refresh periods and never blanks; it must not require a
reboot. The mode persists across reboots.

### 3.2 Brightness

- User brightness: integer 1 to 255, default 255, persisted. Never shown or accepted as a
  percentage. 0 is not a brightness; darkness is "panel off" or "pause".
- The number is perceived lightness (ADR 0013, 2026-09-27): 255 is the panel's full
  light, 128 looks about half as bright (about a fifth of the light), 1 is a night-light
  glow (about 0.4 % of the full light, a sixteenth of what the driver's own floor allows).
  Every value is a distinct level. The display maps the number to a share of the full
  light (lightness even in the number, light its cube) and the driver emits it as an
  output-enable level at or above its floor plus a scale on its tone table; below the
  floor that scale alone dims, at one bit of tonal depth per halving (eight grey levels
  per channel at 1).
- Brightness ceiling: advanced setting, 1 to 255, default 255. The effective brightness is
  min(requested, ceiling) at all times, including schedules, Makapix commands and the API.
- Night schedule: one daily window (start HH:MM, end HH:MM, may cross midnight), disabled
  by default, with a target brightness 1 to 255 or "panel off". Inside the window the
  effective brightness is the target (capped by the ceiling); outside it is the user
  brightness. Changing the user brightness inside the window applies after the window.
- The driver's own brightness curve (floored at about 17/255 of output-enable time on this
  panel, 59 distinct levels, values 1 to 7 one picture) is no longer used by the product
  firmware; v1 accepted it until 2026-09-27, when the software dimming above replaced it.
  Any value below 255 still costs the low bit planes first.

### 3.3 Colour

- Tone curve: gamma 2.2 (sRGB monitors are what the artwork is made on), fixed.
- White balance: advanced per-channel gains R, G, B, each 50 to 100 %, default 100. Applied
  after gamma, so 255 white at gains 100/100/100 is the panel's native white.
- Transparency and partial alpha are blended over the background colour in gamma space,
  the way a browser composites, so the panel matches the artist's preview on makapix.club.
- Background colour: RGB, default 0,0,0, used for transparent pixels and for letterbox and
  pillarbox bars. Changing it re-composites the current artwork.

### 3.4 Rotation

Setting: 0, 90, 180, 270 (clockwise) or auto; default 270 (set by the owner on
2026-11-23, 90 before: panels of the same Waveshare model have differed in orientation,
the first units were upright at 90, the two built last at 270; the owner's observation,
cause not established). Applied in the display layer: every state renders in logical orientation
and never knows the physical one. Auto reads gravity from the IMU and picks the multiple of
90 degrees that puts "up" up, with hysteresis so a tilted desk does not flip it; the last
resolved value is used until the IMU reports a new stable orientation.

Mirror: an on/off setting, default off, for a panel that is seen in a mirror or through a
reflection. It flips the picture left-right as the viewer sees it: the flip is applied to
the logical picture first and the rotation after it, so the result is the upright picture
mirrored at every rotation, auto included. Applied in the same place as the rotation, to
everything the panel shows; the live frame of the web UI stays unmirrored, as it stays
unrotated. A top-bottom flip is the mirror with the rotation half a turn further.

### 3.5 Scaling

Canvases are fitted into the panel preserving aspect ratio:

- Smaller than the panel on both axes: nearest-neighbour upscaling by the largest integer
  factor that fits, then centred. (A 32x32 shows at 2x, a 16x16 at 4x; a 48x48 stays 1x,
  never blurred.)
- Larger than the panel on either axis: box-average downscaling by a power of two only
  (1/2, 1/4, 1/8, ...), the fewest halvings that fit both axes; never a fractional ratio
  (a 128x128 becomes 64x64 by averaging 2x2 blocks; a 100x100 becomes 50x50, a 96x96
  48x48, a 160x90 40x23, each centred with bars). An odd remainder is averaged into the
  edge pixel. Decided 2026-10-27 (ADR 0016): a fractional box blurs the pixel grid, a
  power of two keeps it; until then the ratio was fractional and a 100x100 filled the
  panel.
- Exactly the panel size: unchanged.
- Non-square canvases keep their aspect ratio; the unused rows or columns are bars in the
  background colour, centred.

Streams follow the same rules (section 8).

### 3.6 Seamless changes

Definition, also the acceptance test: the previous frame stays on the panel until the next
content's first frame is fully rendered in memory; the change then lands on one panel
refresh boundary; no blank frame, no partial frame, no flicker, no brightness step. This
holds for artwork to artwork, artwork to widget, widget to artwork, stream entry and exit,
and overlay changes. There are no transition effects in v1 (cross-fade and wipes are
possible later because a transition is content that owns two frames).

Exceptions, allowed and documented: panel mode switch (a few refresh periods of the
previous picture), reboot, pause (deliberate darkness).

### 3.7 Live preview

The device hands out its current logical frame (a PNG of the 64x64 picture) on request,
and the web UI asks for it once a second while a page that shows the preview is in view.
Every state is previewable, including widgets, streams and status screens. One frame a
second, by request, is the design: what the device sends costs it internal RAM (finding
F-32), and a preview is not a second display.

## 4. Artworks and playback

### 4.1 Formats

| Format | Static | Animated | Transparency |
|---|---|---|---|
| GIF | yes | yes | 1-bit, per frame, all four disposal methods |
| PNG / APNG | yes | yes (APNG) | 8-bit alpha, APNG blend and dispose ops |
| WebP | yes | yes | 8-bit alpha, animation blend and dispose |
| BMP | yes | no | alpha on V4/V5 headers with an alpha mask; 1, 4, 8, 16, 24, 32 bit; RLE |

Formats are detected from content (magic bytes), never from the file extension alone.
JPEG is not supported (nothing on 64x64 wants a photo codec); a JPEG is rejected with a
clear reason.

### 4.2 Limits

| Limit | Value | Behaviour beyond it |
|---|---|---|
| Canvas | up to 256x256 (any aspect) | rejected |
| File size | up to 5 MB (5 242 880 bytes) | rejected |
| Frame count, duration, fps | unbounded | played |
| Guaranteed smooth envelope | 64x64 at 60 fps, any supported format | see 4.4 |
| Best-effort envelope | up to 128x128 at 60 fps | slows down when decode is late (4.4) |

These are the Makapix upload limits, so every Makapix artwork plays. A rejection is
recorded with the artwork's identity and reason, shown in the web UI (status banner and
diagnostics), and the item is skipped without stopping playback.

A file within these limits can still be turned away for a moment: each file is held
whole in memory, and several large ones at once (a download, an upload, the artwork
playing and the next one) can ask for more than the device has. The file that does not
fit is then refused with its reason ("not enough memory for this file now"), nothing is
remembered against it, and it plays when asked again later.

### 4.3 Frame timing

- Presentation is locked to the panel refresh; a frame changes only on a refresh boundary.
- Presentation rate is capped at 60 frames per second: a frame is never shown for less
  than one 60 Hz period even when its delay is shorter.
- The browser rule applies to stored delays: GIF delays of 10 ms or less become 100 ms;
  APNG and WebP delays of 0 become 100 ms; every other delay is used as written. This
  matches what artists see in a browser and the server's own duration metadata.
- Static images have no delay; they stay until the swap.
- Loop counts in files are ignored: every animation loops forever.
- Timeline: frame targets carry the stored durations exactly on the device clock, so
  there is no cumulative drift while decoding keeps up (a 40-frame loop measures
  40 x delay per loop). A frame lands on the first panel refresh at or after its
  target, so one stay can differ from its delay by up to one refresh period (3.7 ms
  in Quality mode); only a frame that misses by more than a period re-anchors the
  timeline (no catch-up burst).

### 4.4 Decode budget and the no-drop rule

Frames of an animation are never skipped. When decoding a frame takes longer than the
previous frame's delay, the previous frame simply stays up until the new one is ready, so
playback slows down rather than dropping frames; afterwards the timeline re-anchors from
the late frame (no catch-up burst). Late frames are counted per artwork and in totals,
visible in diagnostics and, when an artwork's late-frame share exceeds a threshold, as a
small note in the web UI's artwork info.

Decoding is live (frame by frame from the file) for every artwork; the device does not
cache decoded frames. The first milestone of the firmware is a decode benchmark of every
format at 64x64, 128x128 and 256x256 on the device, recorded in [benchmarks](../../firmware/docs/benchmarks.md); the
guaranteed envelope above must hold on that benchmark's worst case.

### 4.5 Auto-swap and swaps

- Auto-swap interval: default 30 s; 5 to 86400 s; 0 means never. Each artwork gets the
  full interval; the timer restarts on every swap of any kind.
- Auto-swap is a hard cut at the interval, regardless of where the animation is in its
  loop. Static images swap at exactly the interval.
- Manual next and previous are immediate. Play-this is immediate once the artwork is
  available (a URL download first shows nothing new: the current artwork stays up until
  the download is complete and decodable).
- The next artwork is prepared while the current one plays, so a swap costs nothing
  visible. When nothing is ready at the interval (empty cache, download still running),
  the current artwork stays up and the swap happens the moment something is ready.
- Every swap is seamless (3.6).

### 4.6 History and navigation

- History holds the last 32 items shown (artworks and interludes) with a position.
  Previous walks back; next walks forward while there is forward history and picks fresh
  at the end. Items whose file has disappeared are skipped.
- History is in memory only; a reboot starts with an empty history and a fresh pick from
  the active playset (which is persisted).
- Play-this items enter history. Widget interludes enter history and replay as a widget
  for one interval when revisited.

### 4.7 Pause and panel off

- Pause: the panel goes dark, playback stops on the current artwork, the auto-swap timer
  stops. Resume restores the same artwork and restarts the timer. Pause is a user action
  (web UI, API, Makapix command) and survives nothing: a reboot resumes playing.
- Panel off (night schedule) does not stop playback: the show continues in the dark and
  the panel lights up at the end of the window on whatever is current.

## 5. Content model

### 5.1 Channel kinds

| Kind | Identity | Needs | v1 |
|---|---|---|---|
| Local | a folder path under `animations/` on the card; the root folder counts | card | yes |
| Makapix Promoted | none | network | yes (no pairing needed) |
| Makapix All | none | pairing | yes |
| Makapix Own | the owner's own posts | pairing | yes |
| Makapix Artist | an artist's sqid | pairing | yes |
| Makapix Hashtag | a hashtag without `#` | pairing | yes |
| Makapix Reactions | a user's sqid (posts they liked) | pairing | yes |
| URL list | a list of artwork URLs (file on the card or pasted in the UI) | network | reserved (v1.x) |
| Pinned list | a named list of pinned artworks | card | reserved (v1.x) |
| Giphy, Klipy, museum IIIF | as on p3a | keys | possible, not planned |

A local folder is a channel; subfolders are separate channels (one level below
`animations/` is enough for v1; deeper folders are listed but not offered as channels).

### 5.2 Playsets

Semantics are p3a's, unchanged:

- User playsets live where the storage mode puts them (ADR 0018): on the card (card
  playsets, up to 32 of up to 64 channels), or, on a device that booted without a
  card, on the device itself (device playsets: up to 8 of up to 16 channels, none of
  them local, about 16 KB in all). The two lists are separate: each is shown and
  edited only in its own mode and nothing moves between them. The name rules are the
  same in both.
- Up to 32 user playsets; names up to 32 characters of any printable text, with no
  leading or trailing space (ADR 0017, since 2026-10-27; before that, letters, digits
  and underscore). Names that differ only in ASCII case or in the spacing between
  words are the same playset, kept in the spelling it was first saved with. A playset
  can be renamed; the active one stays active under the new name.
- Up to 64 channels per playset, each with a display name (up to 64 characters), a weight
  (0 mutes; all zero means equal) and an offset (ordered sources only: local, URL list,
  pinned).
- Channel selection per pick: SWRR or stochastic; default stochastic; global setting.
- Pick mode within a channel: random or recency; default random; global setting.
- Playback picks only among artworks whose file is on the card (or, without a card, in
  the device's memory cache, 5.4). A channel with nothing available is skipped; a playset
  with nothing available shows the "no artwork" status screen until something lands.
- Built-in playsets: Promoted, All, Followed, Local. They are shown as pills, cannot be
  edited or deleted, and All and Followed are disabled until the device is paired.
- Followed is the server-generated `followed_artists` playset: fetched from the server at
  activation and on refresh, one Artist channel per followed artist, equal weights. The
  server's "play this playset" command is honoured (p3a never implemented it).
- The active playset is persisted and restored at boot, one per storage mode (ADR 0018):
  the choice made with a card returns with the card, the choice made cardless when the
  device boots without one. A device on which nothing was ever chosen in the mode it
  boots in plays Promoted. A choice that cannot play (a playset that is gone, Followed
  without a pairing, Local without a card) stays the choice: the panel shows "No
  artwork" with the reason and nothing the owner did not choose plays in its place.
  A playset chosen while another plays takes the panel with that reason at once when
  waiting cannot cure it; a transient reason (downloading, offline) leaves the artwork
  that is up until the new playset has one ready.

### 5.3 Channel index and refresh

- Each channel keeps an index of up to the per-channel cap: hard cap 4096 entries,
  default 2048, user setting per device ("channel cache size").
- Makapix channels list only artworks that fit the "minimum artwork size" and "maximum
  artwork size" settings (both sides at least the minimum, 16, 32, 64 or 128 pixels,
  default 16, and at most the maximum, 32, 64, 128 or 256, default 128; the minimum
  cannot exceed the maximum, such a pair is refused): the paired listings ask the server
  for both (`width`/`height` `gte` and `lte` criteria of `query_posts`), the anonymous
  promoted feed has no such filter so the device drops the entries outside the limits as
  they are listed, and the show never picks such an entry from an index walked before a
  setting changed. A change of either setting refreshes every channel. Explicit requests
  (play-this, the site's commands, URLs, the card) are not subject to them; the 256x256
  canvas limit (section 17) applies to everything.
- Makapix channels refresh every 4 h by default (60 s to 24 h), walking the server's
  listing newest-first up to the cap, dropping entries that vanished, marking entries whose
  file changed on the server for re-download.
- Local channels refresh on demand (file manager actions, card mount) and at most every
  60 s when polled.
- Refresh failures back off exponentially (30 s doubling to 15 min) and never block
  playback; the last successful index stays in use. At most two refreshes run at once.
- When Makapix Club answers 429, every request to it (listings, downloads, views, likes,
  pairing polls, renewals) waits the server's `Retry-After` (60 s when it gives none,
  15 min at most); a like or play-this asked for meanwhile fails at once with the reason.
  A file whose download fails three times in a row is passed over until its channel lists
  again (decision D51 of the testing strategy, finding F-38).

### 5.4 Artwork cache and downloads

- With a card: channel artworks are downloaded into the cache on the card, round-robin
  across the playset's channels, oldest-missing first, atomically (temporary file, sync,
  rename). Missing remote files are remembered so they are not retried every cycle.
- Without a card (cardless, ADR 0018): channel and play-this artworks are kept in the
  memory window, one bounded store in PSRAM shared by every provider (48 files, 6 MB).
  It is filled once; after that it takes at most one new artwork per swap, and no more
  than one a minute, in place of the least recently played; the eight artworks played
  last are never evicted, so "previous" finds them. A channel's listing is fetched again
  at each boot and walked only as far as the window needs (100 entries, deeper when
  every listed entry has been seen). The web UI shows a persistent notice; local
  channels are unavailable.
- Card space: downloads pause when free space is below a floor. The cache sweep (ADR
  0010) runs once a night, at the night schedule's start, and deletes every cached
  artwork not played for the cache retention (a setting, default 30 days), even one a
  channel of the active playset still lists: the channel downloads it again when it
  needs it. It also deletes URL downloads and channel indexes older than the retention,
  never touches `animations/`, and does not run while the night schedule is off or the
  clock is unknown. A file's last-played time is its modification time, touched whenever
  the file is read for the show (a fresh download counts as played).
- One TLS download at a time, in addition to the persistent Makapix connection; the
  memory budget for both is fixed at design time (ADR 0009).

### 5.5 Play-this

- From the web UI: a local file (file manager), a Makapix post (pasted URL or sqid), or an
  arbitrary URL.
- From Makapix: "send to device" commands (show artwork, play channel, play playset).
- URL downloads are transient: stored in `downloads/` on the card (aged out by the cache sweep like cached artworks; in memory without a
  card), so they replay from history but do not enter any local channel. Uploads from the file manager are local files in the folder the user
  chose (default `animations/`).
- A play-this artwork holds the panel for one auto-swap interval like any artwork, then
  the show continues from the active playset. A play-this with interval 0 stays until the
  user acts.

## 6. States

The device is always in exactly one main state: Animation show, Widget, or Stream. The
main state is chosen by the user (web UI, API) and persisted. Stream takeover (8.3) and
status screens (6.4) are overlays on the main state, not states. Any request for an
artwork (choosing a playset, next, previous, history, play-this, a Makapix command, a
tap on the shell) is also a choice: it switches the device to the Animation show and
persists that, so an artwork never plays inside the Widget or Stream state (settled
2026-09-21, after an artwork was found frozen on the panel with the state still Widget).

### 6.1 Animation show

Plays the active playset as in section 4, with:

- Clock overlay: optional (default on), HH:MM, 24-hour by default with a 12-hour option
  that appends AM or PM after a 2 px gap, as the Clock widget's digital face does
  (2026-09-26: without the marker the 12-hour overlay drew the same digits as the 24-hour
  one at 10, 11 and 12 o'clock and never said which half of the day it was),
  in one of the bundled pixel fonts offered for it (Capital Hill, Everyday Slight,
  Standard, Typical or Ample; default Capital Hill 6 px) at 1x, text colour configurable
  (default white) with a 1 px border so it reads over any artwork: on or off, its colour
  (default black) and its opacity (1 to 255, default 255; the text itself stays opaque)
  are settings (2026-09-23: the overlay stays on top of everything, so it must look
  exactly as the user wants), in one of six positions (the four corners, or centred at
  the top or the bottom; default top-left) with a 1 px margin, no seconds. Not shown
  in the other states.
- Interludes (ADR 0014, 2026-09-28): per widget the user sets the median gap in minutes
  between its interludes (0 = never, else 5 to 1440; defaults clock 30, weather 180,
  temperature 0, air 0). At every auto-swap the firmware rolls each widget with the per-swap
  probability that gives that median at the current auto-swap interval
  (p = 1 - 2^(-T / 60M)); a gap shorter than the interval cannot be met and that widget
  is off. When two widgets win the same swap the one with the larger gap shows (ties in
  the fixed order Clock, Weather, Temperature, Air), and the compensation for the slots lost
  that way keeps every widget's realised per-swap probability at its target. The winner
  is shown for one auto-swap interval, seamlessly, and enters history. Manual next and
  previous never trigger an interlude; next during an interlude ends it;
  `action/interlude` plays a widget as an interlude now. Until 2026-09-28 the setting
  was a per-swap percentage, default 0. Random clock face (off by default; p057,
  2026-09-28): every clock interlude, rolled or asked for, draws one of the available faces
  at random, never the previous interlude's face twice running, with the configured LED
  style; the Clock widget keeps its configured face; a revisit through history shows
  the face the interlude had.

### 6.2 Widget state

One chosen widget stays on the panel indefinitely and updates itself (clock every second,
weather and air on their refresh, temperature every minute). No overlay, no interludes.

### 6.3 Stream state

The device shows the "stream: waiting" status screen (hostname, IP, ports) until frames
arrive, then shows frames as they come (section 8). When the stream ends (silence
timeout) it returns to the waiting screen. Leaving the state is a user action.

### 6.4 Status screens

Text on the panel, only when the user must act or wait, in the firmware's own fonts
(settled 2026-09-23): Everyday Standard 6 px for regular text, Everyday Ample 9 px for
short lines that deserve a bigger letter, in sentence case. The clock overlay and the
widgets have their own font settings.

| Screen | When | Content |
|---|---|---|
| Boot | power-on until the first artwork | boot animation (default 3 s; 1 to 7 s, or 0 = off): one of the intro animations, a random one at each boot or the one chosen in the settings; the logo's two layers (the panel with the bird, the wordmark) arrive each in its own way, the finished logo holds from 85 % of the window (decided 2026-10-20) |
| Setup | setup mode with no network saved (holds the panel); with a saved network only in place of "no artwork" (artworks keep playing from the cache) | pages cycling every 3 s: "Wi-Fi setup", "Join" the AP name `p64-setup`, "Open" `192.168.4.1` |
| Pairing | while a pairing code is valid | the 6-character code, then "paired" for 10 s |
| No artwork | the active playset has nothing available, from the boot animation's end | "No artwork" and the reason (needs a card, offline, waiting for the time, downloading, needs pairing, playset not found, empty); on a network also the hostname and the address. The one screen for "nothing plays": the separate "connected" screen was retired on 2026-11-12 |
| Stream waiting | Stream state, no frames | hostname, IP, ports |
| Update | from the download of a firmware update until the reboot | version and progress bar while downloading and verifying, then "Update ready, restart to run it" until the reboot; a failed install shows "Update failed" and the reason for 10 s |

Routine work (downloads, refreshes, decoding) never shows text; the current artwork stays
up. Status screens are drawn seamlessly like any content.

## 7. Widgets

Common to all widgets: fonts are bitmap glyphs rasterised at build time from the bundled
pixel fonts (Capital Hill 6 px; Everyday Slight 5 px, Everyday Standard 6 px, Everyday
Typical 7 px and Everyday Ample 9 px; High Birth 9 px and Everyday Vast Black 11 px, for
the Clock widget only, the latter also the Horizon RD face's time since 2026-10-01; all by
VEXED, CC-BY 4.0, with attribution shown in the web UI's About section; settled
2026-09-23); text and background
colours are per-widget settings; every widget renders its first frame within one panel
refresh of being asked so it can be shown seamlessly.

### 7.1 Clock

- Digital face: time in the chosen font at 2x (12 to 14 px tall), 12/24 h, optional
  seconds, optional blinking colon; below it the date and weekday at 1x, with a day-month
  or month-day order setting (default day-month-year).
- Analogue face (settled 2026-09-20): twelve tick marks at the rim, the cardinal four
  longer; the numerals 12, 3, 6 and 9 in the 6 px font inside them; crisp pixel hands
  with no anti-aliasing (hour hand 2 px wide and short, moving continuously; minute
  hand 1 px and long, stepping per minute); a second hand in the accent colour when the
  seconds setting is on; a hub; the date in dimmed small text under the centre.
- Themed faces (designed and approved 2026-09-26, prompts p043 to p046), each drawn from
  its own pixel-art assets (`firmware/assets/clock/`, baked into the firmware) with its own
  colours and fonts, so the font, scale and colour settings do not apply to them:
  - Flip: two split-flap tiles with the hour and the minute in 9x16 numerals, the weekday
    and the date above, an amber seconds rail below (with the seconds setting); a minute
    change turns the tiles in ten frames of 45 ms (the old upper leaf falls, the new lower
    leaf lands; the hour tile one frame behind the minute tile).
  - Nixie: four tubes with orange wire numerals and a neon colon (the blinking-colon
    setting applies) on a brass-trimmed walnut base, the date in dim amber under it.
  - Horizon RD (`horizon_rd`, 2026-10-03, p075 and p076): a sky computed from where the sun
    really is (NOAA's low-precision formulas from the weather location and the local
    time; 40 N and solar time when no location is set): its colours and its twilight glow
    on the sun's side, stars once the sun is 4 degrees down, the moon with its phase,
    clouds by the weather's cover drifting with the minute, rain or snow from the current
    condition; over a landscape painted with Retro Diffusion (snow peaks, a lake,
    pines, a log cabin). The land keeps its colours by day, sinks to a blue night and is
    warmed at the twilights; the lake mirrors the sky and glitters under the sun and the
    moon (the glints move twice a second); the cabin's windows are lit while it is dark.
    The time on top with AM or PM beside it, the date small on the lake. The sun and the
    moon are 12 px discs, the moon with its computed phase over its painted craters.
  - Aquarium (`aquarium`, same dates): a goldfish tank painted with Retro Diffusion: a
    stone castle, a plant that sways, a treasure chest that bubbles, gravel, and a wooden
    sign that carries the time (the time only: no date, and no AM or PM in 12 h). Three
    goldfish swim from wall to wall and turn, two behind the decor and one in front of
    it. The tank's light follows the sun over the weather location: by night the water
    is dark blue, the castle's window and door glow, the small fish hides and the others
    swim at half speed. A frame every 150 ms.
  - Bracket clock (`bracket`, 2026-10-03, p077 and p078): an analogue face on a dial
    painted with Retro Diffusion, the face of an antique bracket clock: a cream enamel
    dial in an engraved brass plate. Roman numerals at the quarters, a diamond at the
    other hours, a dot a minute; blued-steel hands with a spade on the hour hand; a brass
    cap; the date in small letters; a mock pendulum whose brass bob swings in a slot
    under the XII once every two seconds. The seconds setting adds a thin red second
    hand that ticks.
  - Beach (`beach`, 2026-11-17, p130): the Horizon RD's computed sky (the sun and the
    moon where they really are over the weather location, the stars, the weather's
    clouds and rain) above one beach painted with Retro Diffusion: a palm's fronds at the
    top left, a lifeguard hut on stilts at the right, the sea across the middle, the sand
    in front. One painting, so nothing in the scene is ever regenerated; the firmware
    moves the rest. The sea mirrors the sky and glitters under the sun and the moon (the
    sun sets into it). The tide follows the moon: the equilibrium tide's M2 (cos 2H of the
    moon's hour angle), high water at the moon's transits, the waterline climbing the sand
    by up to two rows and leaving wet sand at the low, a foam line breaking along it four
    times a second. By the hour: a sailing boat sails from the left edge to behind the hut and
    back, a crossing every 23 minutes or so (its pace breathes over the hour), while the
    sun is up; a gull flies over every other minute by day; the umbrella and the
    towel are out from 09:00 to 18:00 in the sun; a beachgoer in a straw hat strolls the
    waterline at the twilights; the campfire burns on the sand from 19:00 to 01:00 once it is dark, its
    glow flickering; the hut's window is lit while it is dark; the land sinks to a blue
    night and is warmed at the twilights. The time at the top right (the meridiem under
    it in 12 h), the date at the bottom right. A frame every 250 ms.
  - Station clock (`station`, same dates): an analogue face on a painted railway station
    dial, white in a steel rim: a bar at every hour, heavier at the quarters, a tick a
    minute, black bar hands, the date in grey, a glint that crosses the glass every
    twelve seconds. With the seconds setting the red second hand goes round in 58.5
    seconds and waits at the top for the minute hand to jump, as station clocks do.
  - Words: a 12x9 letter grid behind a brushed bezel, the letters that spell the time lit
    ("IT IS HALF PAST TEN AM", to the five minutes) and four corner dots for the minutes
    past; twelve-hour by nature (AM and PM are on the grid).
  - Hourglass: the hour as sand (the top bulb holds what is left, the bottom the heap that
    has run, a stream between them that loses a grain every second with the seconds
    setting), the hour and the minute stacked beside it, the date under them.
  - Orrery: on a star chart with brass rings, the Earth goes round the Sun once in twelve
    hours, its Moon round the Earth once an hour and Mercury round the Sun once a minute
    (with the seconds setting); the time in figures on a brass plaque.
  - LED (designed 2026-09-28, prompts p052 and p053, from VEXED's Digital Display font at
    its native 19 px): a seven-segment clock, the hours at the upper left and the minutes
    at the lower right (HH:MM in one row would be 67 px), the seconds in small
    seven-segment digits at the lower left (with the seconds setting), AM, PM and a
    decorative ALM indicator at the upper right, a ghost "8" behind every digit; a style
    setting picks a red, green, amber or blue LED behind a tinted filter in a plastic
    bezel, or a cyan vacuum fluorescent display in a chrome frame whose indicator words
    light up, with a bell and a little six-bar meter. Alive all the time: the glow around
    the lit segments breathes over four seconds (a frame every 200 ms), and every digit
    change cross-fades in five frames of 40 ms; the colon blinks with its setting.
  In 12 h mode the themed faces blank the leading zero of the hour and show AM or PM
  where each has room. They redraw once a minute unless a setting gives them a
  per-second element (the LED's breathing excepted).
- Face choice, font, scale and colours are settings.

### 7.2 Weather

- Source: Open-Meteo (free, no key): current conditions and daily forecast. Location as
  latitude and longitude, entered directly or found with a city search in the web UI
  (Open-Meteo geocoding). Units metric or imperial. Refresh every 30 min (10 to 180).
- Layout on 64x64: current condition icon (24x24) and current temperature; today's high
  and low; a strip of the next three days (weekday letter, 12x12 icon, high/low).
- Icons: one pixel-art raster per WMO weather-code group, in 24x24 and 12x12, day and
  night variants, drawn ahead of time as PNGs in `firmware/assets/weather/` and converted
  at build time. Groups: clear, partly cloudy, overcast, fog, drizzle, rain, freezing rain,
  snow, rain showers, snow showers, thunderstorm, thunderstorm with hail.
- Offline: the last fetched forecast is kept and shown with its age; after 6 h without a
  refresh the widget shows "no data" rather than stale numbers.

### 7.3 Temperature

- Source: the board's temperature/humidity sensor. Calibration offsets for both values
  (the sensor sits in a shell with a warm panel).
- Layout: temperature at 2x with unit, humidity at 1x below, optional trend arrow from the
  last hour. Units follow the weather widget's setting.
- Both values are also in the status API at all times, whether or not the widget is used.

### 7.4 Air

Air quality and the UV index (prompt p074, 2026-10-03; the research behind it is
`firmware/docs/widget-research/`).

- Source: Open-Meteo's air quality API (free, no key, the forecast's terms): the current
  US AQI, European AQI, PM2.5, PM10 and UV index, and two days of hourly indexes and UV.
  The weather widget's location and refresh interval; no settings of its own but the
  index. Fetched only while the widget is in use (it is the Widget state's widget, its
  interlude gap is not 0, or it was drawn in the last two hours), since it is one more
  TLS session per refresh; asked for out of the blue (an interlude now, a history
  revisit) it shows "NO DATA" for the second or two the first fetch takes.
- Index: a setting, the US AQI (default) or the European AQI. Both are fetched and both
  are in the status API.
- Layout on 64x64, fixed colours on black, every font at its native size (the user's
  rule of 2026-10-03: pixel fonts are never scaled): the index at the upper left and the
  UV index at the upper right in Everyday Vast Black, each in its band's colour; "AQI"
  and the band's word below on the left, "UV" and its word on the next line at the
  right; PM2.5 and PM10 in ug/m3; at the bottom the location's day as 24 bars of the
  hourly index in their band colours (the current hour at full brightness with a white
  mark under it, the others at half), scaled to the upper bound of the band the day's
  peak is in, and the UV index over them as a white line.
- Bands and words. US AQI: Good to 50, Moderate to 100, Sensitive (unhealthy for
  sensitive groups) to 150, Unhealthy to 200, V.Unhealthy to 300, Hazardous above.
  European AQI: Good to 20, Fair to 40, Moderate to 60, Poor to 80, Very poor to 100,
  Extreme above. UV (rounded): Low to 2, Moderate to 5, High to 7, Very high to 10,
  Extreme from 11. The colours are the indexes' usual ones, the darkest lifted to read
  on a black panel.
- Offline: as the weather: the last reply with its age from 90 min on, "NO DATA" after
  6 h; a value the reply lacks shows as "--".
- A new location (or new units, for the weather) is fetched at once, not at the next
  refresh; if that fetch fails the other place's numbers are dropped.
- `tools/mock_air_widget.py` is the design reference (approved 2026-10-03) and writes the
  pixel-exact references of the host tests.

## 8. Streams

### 8.1 Protocols

| Protocol | Port | Pixel formats | Frame size |
|---|---|---|---|
| DDP (Distributed Display Protocol) | UDP 4048 | RGB888 | 64x64 (12 288 bytes, split over datagrams by DDP offsets) or 128x128 (box-downscaled 2:1); other sizes rejected |
| Raw p64 UDP | UDP 4064 | RGB888, RGB565 (little-endian), 8-bit indexed with a 256-entry RGB888 palette in the frame | any width and height up to 128x128, scaled by the artwork rules (3.5) |

Raw p64 UDP frame: a fixed header (magic `P64F`, version, pixel format, width, height,
frame sequence number, flags with a "palette present" and a "last chunk" bit, byte offset
of this chunk, total frame length) followed by the palette when present and by pixel data;
frames may be split into chunks of at most 1400 bytes of payload and are assembled by
offset; a frame is complete when its last chunk (or all bytes) has arrived. The exact
field layout is fixed by the API reference.

Both protocols: latest complete frame wins (an incomplete frame is discarded when a newer
one completes), presented on the next panel refresh; sequence numbers detect loss and
reordering for diagnostics only. No WebSocket stream in v1 (ADR 0007).

### 8.2 Latency

Target: a complete frame is on the panel within one panel refresh plus one Wi-Fi receive
of arriving, with no buffering beyond one frame. Measured latency and loss counters are in
diagnostics.

### 8.3 Takeover and silence

- Stream takeover, default on: while in Animation show or Widget state, the first complete
  stream frame takes the panel seamlessly; the previous state keeps running invisibly
  (timers continue) and returns, seamlessly, after the silence timeout with no frames
  (default 5 s, 500 ms to 60 s). With takeover off, streams are ignored outside the
  Stream state.
- A stream that starts during a status screen that requires the user (setup, pairing,
  update) waits until that screen is gone.
- Streams are LAN-trust only: they are not covered by the PIN.

## 9. Inputs

- BOOT button: held for 10 s at power-on performs a factory reset (the panel counts down
  the last 3 s). No other function in v1.
- IMU: a single firm tap on the shell is next; a double tap is previous; a sensitivity
  setting (1 to 10) and a 1 s lockout; tap gestures can be disabled. Auto-rotation as in
  3.4.
- Rotary encoders (p64b): knob A (0x36) adjusts brightness by 7 per detent and presses
  to pause/resume; knob B (0x37) turns to next/previous and presses to like the current
  Makapix artwork when paired. Long press is unassigned. Settings can disable the
  actions, swap roles, or reverse the direction. Wiring and bench evidence are in the
  [encoder guide](../hardware/encoders-soldered.md). A turn up at brightness 255 shows
  nothing new on the panel, so it flashes a sun (20 px, with a white ring so it reads
  over any artwork) in the middle of whatever is up except a stream: held while the
  detents keep coming, gone 600 ms after the last one with a 200 ms fade (decided
  2026-10-19).
- Everything else is the web UI, the API and Makapix commands.

## 10. Network

### 10.1 Wi-Fi

- One saved network (SSID, password), DHCP only, 2.4 GHz.
- Boot: try the saved network. After 60 s without a connection, start setup mode while
  continuing to try the saved network every 30 s; the moment it connects, setup mode
  ends. Setup mode is never on while connected.
- Loss of connection while running: reconnect with backoff; the same 60 s rule then opens
  setup mode underneath. Playback continues throughout from the cache.
- Setup mode: open access point `p64-setup` on 192.168.4.1 with a captive portal (DNS
  answers everything with the device's address, the usual OS probe URLs are handled); the
  setup portal offers a scan list of visible networks, typed SSID and password, and the
  device name; saving reboots into the new network and the portal's success page counts
  down to `http://<hostname>.local/`.
- Hostname `p64` or `p64-<device name>`, announced over mDNS with an HTTP service; also set
  as the DHCP hostname.

### 10.2 Time

The time is trusted only once an NTP server has answered in the current boot (ADR 0011).
The on-board RTC has no battery and is not used; there is no way to set the time by hand.
SNTP asks, in order, the server the router offers over DHCP (option 42), the configured
server (default `pool.ntp.org`), then `time.google.com` and `time.cloudflare.com`: at boot,
on every Wi-Fi connection, and every 6 hours. An answer earlier than the firmware's build
date is refused. Once trusted, the time stays trusted until the next reboot, even if NTP
stops answering (the status shows the age of the last answer). Until the first answer,
clock features show `--:--`, and Makapix's refreshes and downloads, the night schedule and
the cache sweep wait (a channel's index and cached artworks are read from the card and
play before that, since 2026-09-26); the
log and the web UI say the device is waiting for NTP. Accepted deviation: a file written
to the card before the first answer (an upload in the first seconds after boot) carries
FAT's 1980 date. Time zone: chosen from the IANA list in the web UI and mapped by an
embedded table to the POSIX rule, so daylight saving is automatic; default UTC.

### 10.3 PIN

Optional 4 to 8 digit PIN, off by default, set, changed or cleared in Settings, cleared
by factory reset. When on: every page and API route requires it, entered once per browser
(session cookie) or sent by scripts in a header; after 5 failures the device delays
answers for 30 s (for everyone: the count is the device's, not a client's, and a restart
clears it). The setup portal in setup mode and the UDP streams are not covered; the
portal's routes that change the device answer only in setup mode.

Whatever changes the device, and the WebSocket, is refused when it comes from another
site's page (a request whose `Origin` header does not name the device, since
2026-11-11): a page on the internet cannot drive a p64 through its visitor's browser.
Scripts and tools, which send no `Origin`, are served as before.

## 11. Web UI

Served by the device on port 80 (`http://<hostname>.local/`), embedded in the firmware
image, mobile-first, installable as a PWA, with p3a's stylesheet and its five themes
(Spectrum default, Gallery, Pixel Console, Dither Pop, Blossom) under a p64 wordmark.

### 11.1 Pages

Bottom navigation: Home, Playsets, Settings, Update (badge when an update is available).

- Home: live preview of the panel (3.7); now-playing card (playset name, per-channel
  counts and refresh state, shuffle toggle); transport row: previous, like/unlike (Makapix,
  paired), pause/resume, artwork info, next; playset pills (user playsets, then built-ins
  Promoted, All, Followed, Local); "Play from..." (upload a file to a chosen folder, or
  a URL or Makapix link); status banners (no card, offline, pairing needed, rejected
  artwork, update available).
- Playsets: list of user playsets (play, edit, delete, create up to 32) and the editor:
  name, channel balance bar, channels list with reorder, per-channel display name, weight,
  offset, and an "add channel" dialog offering Local (folder picker) and Makapix
  (Promoted, All, Own, Artist with a check, Hashtag with a check, Reactions with a check).
- Settings tabs:
  - Display: brightness (1 to 255), brightness ceiling, night schedule, panel mode,
    rotation (including auto), mirror, background colour, RGB gains, clock overlay (on/off, font,
    corner, 12/24 h, colour), boot animation length.
  - Widgets: main state selector (Animation show, Widget: which, Stream), per-widget
    settings (clock face and font, weather location and units, the air quality index,
    temperature offsets), the time (time zone, NTP server with the NTP status; under
    Network until 2026-11-23) and each widget's interlude gap.
  - Stream: takeover on/off, silence timeout, DDP and raw UDP on/off with their ports.
  - Network: connection status (SSID, IP, gateway, signal), device name, PIN, erase Wi-Fi and restart in setup mode.
  - Inputs: tap gestures and sensitivity, encoder enable, role swap, direction and detected boards.
  - Storage: card status and space, the Makapix cache size and last sweep, root folder,
    the file manager (browse folders, upload,
    create folder, rename, delete, play now), explicit format with confirmation.
  - Makapix: pairing status and code, player key, certificate expiry, pair, unpair, refresh
    interval, channel cache size, minimum and maximum artwork size, cache retention.
  - System: firmware version and build, uptime, reboot, factory reset, diagnostics (panel
    health, refresh rate, late frames, memory, tasks, log, reboot counters, last crash),
    About (licences and font attributions).
- Update: installed and available versions, release notes, check, install, rollback.
- Setup portal (setup mode only): the streamlined Wi-Fi page.

### 11.2 Behaviour

- Status changes (now playing, counters, banners) are pushed to open pages over a
  WebSocket; polling every 4 s is the fallback. Four pages open at once are supported
  (any mix of tabs and devices); beyond that the page idle longest loses its WebSocket
  and polls.
- One request is served at a time (ADR 0019). A client that stalls holds the others for
  at most 5 s; a file being uploaded holds them for as long as it takes (up to about
  18 s for 5 MB), and the pages say so.
- Every destructive action (delete, format, unpair, factory reset, erase Wi-Fi) asks for
  confirmation in the UI.
- A control pressed again before the device has answered sends nothing more (the page
  merges identical requests in flight), a refusal by the device is shown, one status
  poll runs at a time, and a lost WebSocket is retried after 2, 4, 8 and then every
  15 s. A file larger than 5 MB is refused in the page, before it is sent.
- The UI never assumes a source URL: the preview comes from the device.

## 12. HTTP API

- Own API, p3a-inspired: versioned under `/api/v1/`, JSON bodies, p3a's envelope
  (`{"ok":true,"data":...}` and `{"ok":false,"error":"...","code":"..."}`), actions as
  POST to `/api/v1/action/<name>` answering 202 when queued, settings read and merged with
  GET and PUT on `/api/v1/settings`, resource routes for playsets, channels, files,
  history, Makapix, network, update, diagnostics; one WebSocket for the status push; the
  live preview as a route of its own (3.7); an API version number reported in status. Route-level detail lives in the
  API reference written with the architecture.
- A JSON body is at most 32 KB and 16 levels deep. A settings write merges the keys it
  knows: numbers out of range are clamped, unknown keys ignored, and a known key with a
  value of the wrong type (or an unknown name for a choice) refuses the whole document
  with 400 and the key's name. A change takes effect at once and is stored a moment
  later (within 2 s; an orderly restart stores it first), so a burst of changes costs
  one write; a change that changes nothing costs none.
- A burst of `next`, `previous` and history jumps is coalesced (the last one plays). A
  command the device cannot take at that moment is answered 503 with `Retry-After`,
  never accepted and dropped. An unknown route or a wrong method answers in the same
  envelope as every other error.
- No route is disabled in release builds; the optional PIN covers all of them.
- The API is the only way the web UI talks to the device; anything the UI can do, a
  script can do.

## 13. Makapix Club

The device is a Makapix "player". The server's contract is in its repository
(`docs/player/`, `docs/mqtt-api/`, `docs/http-api/player-rpc.md`, `api/openapi.json`);
p3a's client is the reference implementation. p64 uses:

- Identity: every HTTP request carries `User-Agent: p64/<firmware version>`; the device
  registers with `device_model` `p64`.
- Pairing: the device asks the server for a player key and a 6-character code (valid
  15 min), shows the code on the panel and in the web UI, polls for its credentials until
  the owner has entered the code on the site, then stores the certificate, key, CA and
  API token. Token-based certificate renewal within the server's renewal window; the
  "registration invalid" state after repeated authentication failures, with re-pairing
  from the web UI. Unpairing deletes the credentials.
- Listing: the player RPC (`query_posts`) over HTTPS with the token (the same contract
  the MQTT request topics carry; HTTPS spares the device the 128 KB reassembly of
  fragmented MQTT replies and keeps one transient TLS session at a time); Promoted
  without pairing through the public promoted feed. Pages of 50 over a kept-alive
  connection, within the server's per-device rate limits; the first pages of a channel
  that has no index yet play before the walk completes.
- Files: downloaded from the server's file store in the artwork's native format, over
  plain HTTP as the server offers players (`docs/player/displaying-artwork.md`): the
  files are public, every download is checked against its Content-Length and decoded
  before use, and a TLS session per file would cost internal RAM the device does not
  have. `P64_MAKAPIX_VAULT_TLS` switches to HTTPS.
- Push: MQTT over mutual TLS: commands (show artwork, play channel, play playset, next,
  previous, pause, brightness, rotation, mirror, background colour), presence (status
  every 30 s and a last-will "offline"), advertised capabilities (pause, brightness 1 to
  255, rotation values, mirror none or horizontal) and state. Reconnect with jittered backoff.
- Engagement: views reported for every artwork shown (artwork views and channel
  impressions as the server distinguishes them, at most one per 5 s); Like and unlike from
  the web UI; artwork info (title, author, date) fetched by the browser from the site as
  p3a does.
- Memory: the persistent MQTT TLS session plus one download TLS session must fit the
  ESP32-S3's internal RAM alongside the panel buffers; the budget is set in the
  architecture (ADR 0009) and verified before pairing ships.

## 14. Storage

- microSD card, optional (5.4), FAT32 only (exFAT is out; a card without a FAT file system
  is reported, never formatted automatically). Formatting is an explicit, confirmed action
  in the web UI.
- Layout under the root `/sdcard/p64/`:
  `animations/` (local files and folders, the user's), `downloads/` (transient URL plays), `cache/` (channel artworks, sharded), `channels/` (indexes and playsets),
  `state/` (reserved for larger on-card state). The active playset's name lives in NVS (namespace `p64state`), not on
  the card, so a device without a card still remembers which built-in it plays
  (ADR 0006).
- Every write is atomic (temporary file, sync, rename); nothing is deleted because a read
  failed (a dying card misreads healthy files). A card that stops answering latches a
  "card failed" state (ADR 0018): a write that fails for any reason but a full card, or
  three read errors in a row, and the device goes on as cardless until the restart; the
  running playset's provider channels continue from the memory window, local channels say
  "needs a card", and the web UI says the card stopped answering. The card is mounted
  once, at boot, and never remounted: it is changed with the device unpowered.
- A card that answers at boot without a FAT file system leaves the device cardless with
  that reason shown; Settings, Storage offers to format it (the usual confirmation), and
  the device restarts when the format is done.
- Settings live in NVS as one JSON document, replaced whole at each write: NVS writes the
  new document before it retires the old one, so a reset during a write leaves one of the
  two, never a mixture or the defaults. A change is applied at once and written a moment
  later (0.3 s after the last change, 2 s at most; an orderly restart writes what is
  pending). Wi-Fi credentials and Makapix credentials live in their own NVS namespaces;
  nothing else is in flash except the firmware and its embedded web UI.
- No card-detect line: a card put in or changed while the device runs is not noticed
  until the next restart.

## 15. Operations

### 15.1 Boot

Power-on to the first artwork no later than 2 s after the boot animation ends, with a
card and a cached artwork (any playset: a local folder, or a provider channel whose index
and files are on the card; neither the network nor the time is needed). Order of
appearance: boot animation (default 3 s) while the card mounts, the active playset is
restored and the providers read their indexes from the card; first artwork; Wi-Fi joins
in the background. A normal boot shows no network message at all (decided 2026-09-26,
after a "connected" screen was found holding the panel for 15 s on every boot). When
nothing can play at the boot animation's end, the "No artwork" screen says why and, on
a network, shows the hostname and the address (2026-11-12, ADR 0018). The IP is in the
web UI and at `p64.local`. The status document carries `boot.first_artwork_ms` and
`boot.animation_end_ms`; `budgets.json` holds the 2 s allowance.

### 15.2 Updates

- Firmware from GitHub Releases: automatic check every 12 h (and on request), never an
  automatic install; the user installs from the Update page; SHA256 of the image verified
  against the release asset before the swap; two application slots with rollback to the
  previous version from the Update page; a failed boot rolls back automatically.
- The web UI is part of the firmware image and updates with it (ADR 0005).
- The firmware version, build date and API version are shown in the UI and status.

### 15.3 Reliability

- Task watchdog on every task; crashes write a core dump to flash and reboot; the reboot
  reason, crash count and last core dump summary are shown in diagnostics.
- Brownout detection on; the panel is blanked before the supply collapses where the
  hardware allows it.
- The panel's DMA channel keeps GDMA priority over the crypto engines (hardware tests:
  without it, TLS traffic freezes the panel). Any new DMA user (SD, SPI, I2S) is checked
  with the device tests that load the network while the panel's DMA counters are read
  (the soak and the pages test).
- Reboot counters by cause (watchdog, panic, brownout, Wi-Fi recovery) persist in NVS
  and reset on a successful update.

### 15.4 Factory reset

From the web UI (confirmed) or BOOT held 10 s at power-on: erases settings, Wi-Fi
credentials, PIN and Makapix credentials, then reboots into setup mode. The card is not
touched.

### 15.5 Diagnostics

Always on, behind the PIN: panel health (DMA stall flag, refresh rate, mode, timing),
GDMA priority (read and set live), late-frame counters, stream loss and latency, memory (internal, PSRAM, largest
free block), tasks, an in-memory log ring buffer readable over HTTP, reboot counters and
the last crash summary, and a reboot action.

## 16. Settings reference

All persisted unless noted. Ranges are inclusive.

| Group | Setting | Type and range | Default |
|---|---|---|---|
| Display | brightness | 1 to 255 (perceived lightness, 3.2) | 255 |
| Display | brightness ceiling | 1 to 255 | 255 |
| Display | night schedule | enabled; start, end HH:MM; brightness 1 to 255 or off | disabled |
| Display | panel mode | quality, photo | quality |
| Display | rotation | 0, 90, 180, 270, auto | 270 |
| Display | mirror | off, on (the picture flipped left-right) | off |
| Display | background colour | RGB 0 to 255 each | 0, 0, 0 |
| Display | RGB gains | 50 to 100 % each | 100, 100, 100 |
| Display | boot animation length | 0 (off), or 1000 to 7000 ms | 3000 |
| Display | boot animation | random (one per boot), or one of the intro animations by name (2026-10-20) | random |
| Show | main state | animation show, widget, stream | animation show |
| Show | auto-swap interval | 0, or 5 to 86400 s | 30 |
| Show | pick mode | random, recency | random |
| Show | channel selection | stochastic, swrr | stochastic |
| Show | clock overlay | enabled; font (all but High Birth and Everyday Vast Black); position (4 corners, top or bottom centre); 12/24 h; colour; border; border colour; border opacity 1..255 | on; Capital Hill; top-left; 24 h; white; on; black; 255 |
| Widgets | chosen widget (Widget state) | clock, weather, temperature, air | clock |
| Widgets | interlude median gap, per widget | 0 (never), or 5 to 1440 min | clock 30, weather 180, temperature 0, air 0 |
| Widgets | random clock face at clock interludes | on/off | off |
| Clock | face; LED style; font; scale; seconds; blinking colon; 12/24 h; date order; colours | face: digital, analogue, flip, nixie, words, hourglass, orrery, led, horizon_rd, aquarium, bracket, station, beach (horizon, retired 2026-10-21, loads as horizon_rd); LED style: red, green, amber, blue, vfd; the rest as listed | digital; red; Capital Hill; 2x; off; off; 24 h; day-month; white on black |
| Weather | latitude, longitude; units; refresh | decimal degrees; metric, imperial; 10 to 180 min | unset; metric; 30 |
| Air | index | us, european | us |
| Temperature | offsets; trend arrow | -10 to +10 units each; on/off | 0; on |
| Stream | takeover; silence timeout; DDP on, port; raw UDP on, port | on/off; 500 to 60000 ms; on/off, port | on; 5000; on, 4048; off, 4064 |
| Inputs | tap gestures; sensitivity | on/off; 1 to 10 | on; 5 |
| Inputs | encoders enabled; swap roles; invert direction | on/off each | on; off; off |
| Network | Wi-Fi SSID, password | strings (NVS, separate) | unset |
| Network | device name | up to 16 chars `[a-z0-9-]`, no edge hyphen | empty |
| Network | time zone; NTP server | IANA name; host | UTC; pool.ntp.org |
| Network | PIN | 4 to 8 digits, stored hashed | off |
| Makapix | refresh interval; channel cache size | 60 to 86400 s; 32 to 4096 | 14400; 2048 |
| Makapix | minimum artwork size | 16, 32, 64 or 128 (pixels per side; other values snap up; never above the maximum, the pair is refused) | 16 |
| Makapix | maximum artwork size | 32, 64, 128 or 256 (pixels per side; other values snap up) | 128 |
| Makapix | cache retention | 1 to 365 days (the nightly cache sweep's age limit) | 30 |
| Makapix | credentials | player key, certificate, private key, CA, token (NVS, separate) | unset |
| Updates | automatic check | on/off | on |

Runtime, not persisted: pause, current stream, history.

## 17. Limits reference

| Item | Limit |
|---|---|
| Panel | 64x64, one property |
| Artwork canvas | 256x256 |
| Artwork file | 5 MB |
| Stream frame | 128x128; raw UDP chunk payload 1400 bytes |
| Playsets | 32 user, plus built-ins |
| Channels per playset | 64 |
| Channel index | 4096 (default 2048) |
| History | 32 |
| Playset name | 32 characters (code points) |
| Channel display name | 64 characters |
| Device name | 16 characters |
| PIN | 4 to 8 digits |
| Downloads folder | aged out by the cache sweep (no size cap) |
| Fonts bundled | 7 (5 offered for the clock overlay); enumerate with `/api/v1/fonts` |
| Clock faces | 13 (digital, analogue and eleven themed; the LED in five styles) |

## 18. Acceptance criteria

Each is a test the firmware must pass before a release; measurements are logged by the
device and read over diagnostics.

1. Seamless: over a 12 h soak of the Promoted playset at a 5 s interval, no blank or
   partial frame is presented at any swap (verified by the frame counter and DMA health,
   and by camera at 240 fps for a sample).
2. Jitter: for every artwork in the test corpus at 64x64, no presented frame is later than
   one panel refresh period past its due time; late-frame counters stay at 0.
3. Best effort: at 128x128 60 fps, no frame is skipped; late frames are counted; playback
   slows rather than drops.
4. Timing: a GIF with 10 ms delays plays at 10 fps; an APNG with 16 ms delays plays at
   60 fps; a 40-frame loop measures 40 x delay per loop within 1 % over 10 minutes.
   Known limit (measured 2026-09-29, accepted): while a provider walk downloads and
   transcodes on core 0, the 16 ms APNG plays at 55 to 57 fps with no frame skipped (the
   decode on core 1 slows from about 10 to 15 ms per frame under the shared PSRAM
   traffic); the criterion holds with the walks idle, and a yield throttle in the
   worker recovered only 2 fps, so nothing was changed for it.
5. Scaling: 32x32 shows at exactly 2x with hard edges; 128x128 averages 2x2; a 96x96
   shows at 48x48 (halved, never stretched to 64); a 64x32 shows pillar/letterboxed in
   the background colour, centred.
6. Modes: switching to Photo mode measures at least 600 Hz; back to Quality at 264 Hz;
   both with under 1 s of blank. Verified 2026-09-20 from the driver's timing (813.8
   and 271.3 Hz) over 12 switches plus a five-request burst, frame lock kept, no
   allocation (`tests/device/panel_mode_smoke.py`); again on 2026-10-02 with Quality at
   eleven planes (263.9 Hz); a camera measurement is still open.
7. Brightness: 255 with the 27 W supply draws under 15 W at full white; the ceiling holds
   under Makapix commands and schedules.
8. Boot: power-on to the first artwork within 2 s of the boot animation's end with a
   cached artwork (`first_artwork_ms - animation_end_ms` in the status, checked by
   `api_smoke.py` against `budgets.json`); setup mode reachable
   within 60 s on a device with wrong credentials; the AP disappears within 5 s of the
   saved network connecting.
9. Streams: a 60 fps DDP stream at 64x64 shows every frame with latency under 30 ms on a
   quiet network; silence returns the previous state exactly 5 s after the last frame.
10. Pairing: the code appears within 5 s of the request; credentials are stored within
    10 s of the owner entering it; "send to device" shows the artwork within 15 s.
11. Robustness: a 24 h soak with Makapix refreshes, downloads and the web UI open shows
    no panel stall, no watchdog and no memory growth.
12. Recovery: pulling power mid-download leaves a mountable card and a playable playset;
    a corrupt cached file is rejected once, recorded, and never retried in a loop.

## 19. Non-goals and deferred items

Not in v1: transition effects; state scheduling; USB mass storage; WebSocket streams;
Art-Net/E1.31; Giphy, Klipy and museum sources; multi-device synchronisation;
per-artwork dwell from Makapix metadata; audio, microphones, Bluetooth; multiple saved
networks; static IP; HTTPS on the device; multi-panel geometry; exFAT.

Planned for v1.x: URL list channels; pinned lists;
a temperature line on the clock face; screen-saver style blanking when idle beyond the
night schedule.

## 20. Risks and open technical questions

1. The [decode benchmark](../../firmware/docs/benchmarks.md) measured 35 to 45 fps for
   its 128x128 animated samples. A 60 fps file may play slowly under the no-drop rule;
   results depend on the file and concurrent work (acceptance criterion 4).
2. Internal RAM remains constrained by the 11-plane display and network tasks.
   [Resource budgets](../../firmware/budgets.json) set the checked floors; the
   [architecture](../../firmware/docs/architecture.md) records allocation and TLS rules.
3. IMU tap detection through a printed shell on a desk may be unreliable; sensitivity
   setting and lockout are the knobs; the feature can be disabled.
4. The photo-mode refresh figure (813.8 Hz) comes from the driver's timing, not from a
   camera; the acceptance threshold is 600 Hz. Photo mode gives about 76 % of Quality's
   light (3.1).
5. The server plans daily caps on its anonymous endpoints; the Promoted channel without
   pairing depends on them staying generous.
6. Box-average downscaling of pixel art (128x128 to 64x64) softens it by design; the spec
   accepts this per the user's requirement. Since 2026-10-27 the ratio is a power of
   two only, so the softening is uniform (every panel pixel averages the same block)
   and a canvas between 65 and 127 px shows smaller than the panel rather than blurred
   across it.

## 21. References

- p3a firmware: `firmware/reference/p3a/AGENTS.md`, `docs/infrastructure/*.md`,
  `docs/HOW-TO-USE.md`, `components/play_scheduler/include/play_scheduler_types.h`,
  `components/config_store/`, `components/makapix/`, `components/wifi_manager/`,
  `components/http_api/`, `webui/`.
- Makapix Club server: `firmware/reference/makapix/CONTEXT.md`, `docs/player/`,
  `docs/mqtt-api/README.md`, `docs/http-api/player-rpc.md`, `api/openapi.json`,
  `docs/protect-artworks/`, `docs/p3a/messages/0001` (User-Agent contract).
- Hardware tests: `firmware/reference/hardware-tests/README.md` sections "Frame pacing", "Tonal depth and
  refresh", "Network throughput", "Hardware facts baked into sdkconfig.defaults";
  `firmware/reference/hardware-tests/components/esp-hub75/P64-CHANGES.md`.
- Fonts: `firmware/assets/fonts/*/​*-Info.md` (VEXED, CC-BY 4.0).
- Protocols: DDP (3waylabs, "Distributed Display Protocol"), Open-Meteo API, WMO weather
  interpretation codes.
