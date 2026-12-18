# p64 HTTP API v1 (route reference)

The device's own API (spec section 12, ADR 0002): `http://<hostname>.local/api/v1/...`,
JSON bodies, p3a's envelope `{"ok":true,"data":...}` / `{"ok":false,"error":"...","code":"..."}`.
Authentication is optional. When a PIN is set, protected requests need a session cookie,
Bearer session token, or `X-P64-Pin` header; see [PIN](#pin). UDP streams are outside
the PIN gate. See the [testing guide](testing.md) for device checks and their effects.

## Quick start

These examples use PowerShell 7. Replace the hostname if you named your device.

```powershell
$p64Url = 'http://p64.local'
Invoke-RestMethod "$p64Url/api/v1/status"
```

If a PIN is enabled, read it without placing it in command history, then log in:

```powershell
$p64Pin = Read-Host 'Device PIN' -MaskInput
$p64Login = @{ pin = $p64Pin } | ConvertTo-Json
Invoke-RestMethod "$p64Url/api/v1/auth/login" -Method Post -ContentType 'application/json' -Body $p64Login -SessionVariable p64Session
```

Read or change a setting (omit `-WebSession` when no PIN is set):

```powershell
Invoke-RestMethod "$p64Url/api/v1/status" -WebSession $p64Session
Invoke-RestMethod "$p64Url/api/v1/settings" -Method Put -ContentType 'application/json' -Body '{"display":{"brightness":64}}' -WebSession $p64Session
```

Successful JSON responses wrap the result in `data`. Errors carry `ok: false`,
`error`, and `code`; for example, 401 `UNAUTHORIZED` means authentication is required.
PowerShell throws on HTTP errors; inspect the response body for the device's error code.
An accepted action can finish later: watch status or WebSocket updates for its outcome.
Some routes, such as likes, wait for network work; see each route's description.

A JSON request body may be up to 32 KB and nest up to 16 levels (since 0.2.2; nothing
the API takes nests deeper than 4); a deeper or malformed body is answered 400
`INVALID_JSON`. A burst of `next`, `previous` and `history_go` is coalesced: one file
loads at a time and the last request is the one that plays (since 0.2.2). The setup
portal's `/setup/save` and `/setup/erase` answer 403 unless the device is in setup mode
(since 0.2.2).

Since 2026-11-11 (after 0.2.2):

- **Busy**: a command the device cannot queue right now answers 503 `BUSY` with
  `Retry-After: 1`. Nothing is accepted and then dropped.
- **Other sites**: a request with a method other than GET, and the WebSocket, is refused
  with 403 `FOREIGN_ORIGIN` when it carries an `Origin` header that does not name the
  device (its `Host`). Requests without `Origin` (scripts, curl) are unaffected.
- **Settings types**: `PUT /api/v1/settings` answers 400 `INVALID_SETTINGS` with the
  key's name when a known key has a value of the wrong type or an unknown choice
  (`brightness: expected a number`, `panel_mode: expected one of quality, photo`), and
  applies nothing of that document. Unknown keys are still ignored and numbers out of
  range still clamped.
- **Settings writes**: a change is applied at once and written to flash within 2 s (0.3 s
  after the last change); `status.settings_nvs_writes` counts the writes since boot.
- **Errors**: an unknown route answers 404 `NOT_FOUND` and a wrong method 405
  `METHOD_NOT_ALLOWED`, both in the JSON envelope. An upload that is refused (too large,
  no card, a bad path) is answered and the connection closed; the body is not read.
- **Timeouts**: the server waits 5 s for a stalled client (10 before).

File paths are relative to the p64 storage root: `animations/demo.gif`
means `p64/animations/demo.gif` on a card using the default root. URL-encode query values.
PNG, raw-frame and log responses are not JSON envelopes.

Jump to [status](#status-and-settings), [show](#show), [playsets](#playsets),
[Makapix](#makapix-club), [widgets](#widgets), [updates](#updates), [PIN](#pin),
[operations](#operations), [streams](#streams), [files](#files),
[network](#network-and-time), or [diagnostics](#diagnostics).

## Web UI

`/` (Home), `/playsets`, `/settings` (tabs by `#display`, `#widgets`, `#stream`,
`#network`, `#inputs`, `#storage`, `#makapix`, `#system`), `/update`, `/static/common.css`,
`/static/theme.js`, `/static/app.js`, `/manifest.json`, `/static/icon-192.png`,
`/static/icon-512.png`, `/favicon.png`: embedded in the image. Static pages load without a PIN; protected API calls
require authentication when a PIN is set. Static assets are served
with an `ETag` of the firmware version (`If-None-Match` answers 304).

## Status and settings

| Route | Method | What |
|---|---|---|
| `/api/v1/status` | GET | firmware, uptime, heap (`internal_free`, `internal_largest`, `psram_free`; since 2026-11-23 `psram_largest` and `big_granted`/`big_refused`, the whole-file buffers given and refused since boot, finding F-21), network, time, card, panel health (`panel`: mode, refresh, planes, DMA counters, `brightness` in force, and its light plan since 2026-09-27: `light`, the share of the profile's full light, 0..1; `oe_level`, the driver's output-enable level, 17..255 on this panel; `lut_scale`, the software dimming below the driver floor, 0..1, 1 above it), `playback` (below), `makapix`, `providers` (below) Since 2026-11-12 `storage`: `mode` (`card` or `cardless`, ADR 0018) and `window`, the memory window a cardless device keeps its artwork in: `files`, `bytes`, `capacity_files`, `capacity_bytes`, `filled` (the first fill is over: new files come one per swap, one a minute at most), `stored`, `evictions`, `refused` (files that did not fit), `renewals`, `hits`, `misses`. |
| `/api/v1/settings` | GET | the settings document (spec section 16 groups) |
| `/api/v1/settings` | PUT | merge the keys present, clamped to their ranges; returns the document |
| `/api/v1/ws` | WebSocket | `{"type":"status","data":...}` every 2 s and at once on events (Wi-Fi, a swap, a settings write, a channel list or count change, a playset saved or deleted, pairing, the card, the files) |
| `/api/v1/frame` | GET | the panel's current logical frame as PNG (live preview) |
| `/api/v1/frame.raw` | GET | the same as 64x64x3 RGB888 bytes |
| `/api/v1/action/factory_reset` | POST | `{"confirm": "ERASE"}` required; answers, then erases settings, state, Wi-Fi, Makapix credentials and the PIN and reboots into setup mode (the card is untouched) |
| `/api/v1/diag/coredump/erase` | POST | erases the stored core dump |
| `/api/v1/diag/imu` | GET | live accelerometer reading (g), gravity angle and in-plane magnitude, calibration and resolution state, the tap threshold, the peak impulse of the last 2 s, tap counters, samples and read errors |
| `/api/v1/diag/encoders` | GET | the p64b rotary encoders: `enabled` (built in), `acting`, `swap` and `invert` (the settings as the poller holds them), the bus pins, `polls`, `bus_recoveries` (times a bus held by a board left mid-read was clocked free, finding F-37), and per knob (`A` 0x36, `B` 0x37) `role` (`brightness` or `navigate`), `present`, `hw_id`, `position` (the board's counter), `detents` (net, sign applied), `pressed`, `presses`, `long_presses`, `read_errors`, `lost`, `last_event` (`cw`, `ccw`, `press`, `long`, `release`) and its age; `sda_level` and `scl_level` are the lines' idle levels (both 1 on a free bus; a 0 is a board or cable holding the line down); `?scan=1` adds `scan`, every address that answers on the bus |
| `/api/v1/diag/encoders/turn` | POST | `{"detents": N}` (-100..100, not 0): turns the brightness knob by N detents through the poller's own hook, so a test can drive it (a turn up at 255 flashes the sun notice); 501 when the firmware has no knob hook |
| `/api/v1/action/calibrate_upright` | POST | `{"rotation": 0|90|180|270}` (default: the display's current rotation): "the panel is upright now" becomes auto-rotation's reference |

`playback`: `state`, `paused`, `stream_up` (a stream holds the panel), `playset {name, builtin, channels, scanning, version}`, `artwork
{name, path, format, width, height, bytes, animated, frames_decoded, since_s, channel,
channel_index, source}` (absent on a status screen or pause), `screen` (the status
screen holding the panel: `pairing`, `paired`, `connected`, `setup`, `update`, or ""),
`no_artwork` (reason or "": `needs a card`, `offline`, `waiting for the time` when the device is on a network without an NTP answer yet, `downloading`, `no listing yet`, `needs pairing`, `playset not found`, `empty`, ...), `last_error`, `history {count, position, can_back, can_forward}`, `auto_swap
{interval_s, remaining_s}`, `interludes {clock, weather, temperature, air: {median_minutes,
per_swap_percent, state}}` (the plan of ADR 0014: the per-swap chance in percent to a
tenth, and `state` `rolled`, `never`, `no_auto_swap` or `interval_longer`), `prepared`, `intro` (the name of an intro animation playing for one slot, else null; p101), `boot {animation (the intro animation of this boot), animation_end_ms, first_artwork_ms}` (ms since
the app started, about 0.7 s after reset; the first artwork of this boot, -1 until one has
played: spec 15.1, acceptance 18.8),
`swaps`, `load_failures`, `frames`, `late`,
`skipped`. Two change counters let a page refetch only when something moved: `playback.playset.version`
grows whenever the channel list or its counts change (a scan installed, a Makapix index
refreshed, an artwork cached), `playsets_version` whenever the playset list, the
built-ins' availability or the card folders may differ (a playset saved or deleted,
pairing, the card, the files). The Home page refetches `/api/v1/channels` on the first
and at most every 2 s, `/api/v1/playsets` on the second; the Playsets page reloads on the
second.

## Show

| Route | Method | Body | What |
|---|---|---|---|
| `/api/v1/action/next` | POST | | forward in history, or a fresh pick at its end |
| `/api/v1/action/previous` | POST | | back in history (no-op at the start) |
| `/api/v1/action/history_go` | POST | `{"position":n}` | show that history item |
| `/api/v1/action/interlude` | POST | `{"widget":"clock"|"weather"|"temperature"|"air"}` | that widget as an interlude now: one auto-swap slot, into history (409 outside the Animation show, 400 for an unknown widget) |
| `/api/v1/action/boot_animation` | POST | `{"name":"<animation>"|"random"}` | that intro animation on the panel now, for one slot of the configured boot animation length (3 s when the boot animation is off), not into history; answers `{name}` with the one that plays (409 outside the Animation show, 400 for an unknown name; p101) |
| `/api/v1/boot_animations` | GET | | the intro animations: `{names:[...], setting, frame_ms, hold_from}` (`setting` is `display.boot_animation`; p101) |
| `/api/v1/action/pause` | POST | | panel dark, timer stopped |
| `/api/v1/action/resume` | POST | | the same artwork again, timer restarted |
| `/api/v1/action/reset_timer` | POST | | restart the auto-swap interval |
| `/api/v1/action/refresh` | POST | | rescan the local channels |
| `/api/v1/action/play` | POST | `{"path":"animations/x.gif"}` | play-this from the card (422 when missing) |
| `/api/v1/action/play_playset` | POST | `{"name":"..."}` | activate a playset (built-in or stored; 404 otherwise) |
| `/api/v1/history` | GET | | `{count, position, items:[{index, kind, source, name, path, channel, channel_index, playset, shown_s_ago, current}]}` |
| `/api/v1/channels` | GET | | the active playset's channels: `{playset, scanning, version, last_scan_ms, channels:[{index, kind, identifier, display_name, weight, offset, entries, available, status, share, credit, cursor}]}` (provider channels, Makapix and external, add `provider`, `cached`, `last_refresh`, `oversized`, `unchecked`, `refreshing`, `error`) |
| `/api/v1/folders` | GET | | folders that can be local channels: `[{folder, name, files}]` |

The home page's info box (2026-10-06) shows Title, Author, Date, Channel and a link for
the artwork playing. The channel comes with the status document; the rest is looked up
when the box opens, by the source's own API: a Makapix post browser-direct by its sqid
(`https://makapix.club/api/player/p/{sqid}`) or, when the listing carried none, by the
storage key the cache file is named after (`/api/player/post/{storage_key}`; the frozen
player endpoints that answer cross-origin, the same calls p3a makes), and any other
provider's item through the
device by the **provider item-info convention**: `GET /api/v1/<provider>/item?id=<item
id>` (the `provider` and `post_id` of the status document's artwork), answering 200 with
`{title, author, date_epoch, ...}` (`caption`, `likes`, `views` when the source has them),
202 `{"pending":true}` while the device fetches it (the page polls every 700 ms, up to
20 s) and 503 when the lookup failed. A provider offers the route or not; the page shows
'—' for what it cannot learn. Opening the box also posts `reset_timer`, so the artwork is
not swapped out from under the reader. A card file shows its name without the extension
as the title.

## Playsets

| Route | Method | What |
|---|---|---|
| `/api/v1/playsets` | GET | `{active, playsets:[{name, channels}], builtins:[{name, enabled, reason}], store, max_playsets, max_channels}`. `store` is `card` or, on a device that booted without a card, `device` (ADR 0018): the device's own list of up to 8 playsets of up to 16 channels, none local. Every playset route works on the list of the mode in force; a limit of the device's store is refused with 409 `SAVE_FAILED` and its reason |
| `/api/v1/playsets/<name>` | GET | the playset (`{name, builtin, channels:[...]}`); built-in names work too |
| `/api/v1/playsets/<name>` | PUT | create or replace: `{"channels":[{kind, identifier, display_name, weight, offset}]}` |
| `/api/v1/playsets/<name>` | DELETE | remove a user playset |
| `/api/v1/playsets/<name>/rename` | POST | `{"name":"<new>"}`: rename a user playset (answers `{name, previous}`; 404 unknown, 400 a built-in on either side, 409 `RENAME_FAILED` when the name is taken or collides); the active playset and its history entries follow the new name, the stored one too (p108) |

Names: 1 to 32 characters (code points) of printable text, no leading or trailing space,
no control characters (ADR 0017); percent-encode them in the path (`+` is not a space
there). `Promoted`, `All`, `Followed`, `Local` are reserved in any case. Names that
differ only in ASCII case or in spacing are the same playset: a PUT under another
spelling updates it and every answer carries the stored spelling; the body's `name` is
ignored. On the card a name of `[A-Za-z0-9_]` is the file `channels/playsets/<name>.json`,
any other name is `<slug>~<hash>.json` with the name inside.
Channel kinds: `local` (identifier = folder under `animations/`, "" = the root),
`promoted`, `all`, `own`, `artist` (sqid), `hashtag` (tag without `#`), `reactions`
(sqid), `external` (identifier = `<provider>:<channel>`, a channel of a registered content
provider, ADR 0012; a provider the build lacks leaves the channel with the status "not
supported yet"); `url_list` and `pinned` are reserved. p3a's shape (`type`/`name`,
`sdcard`, `user`, `named`) is accepted on input.

`providers` (in `/api/v1/status`): the registered content providers,
`[{id, label, online, authorized, channels:[{identifier, label}], status?}]`; `channels`
are the external channels the provider offers (their identifiers without the
`<provider>:` prefix), `status` the provider's own document when it has one, and
`settings_path` the absolute path of its own settings page when it serves one (the
Settings page links to it). Makapix Club
is listed as `makapix` with no offered channels (its channels are kinds of their own);
the public firmware lists nothing else.

## Makapix Club

| Route | Method | Body | What |
|---|---|---|---|
| `/api/v1/makapix` | GET | | `{state: unpaired|pairing|paired|invalid, host, player_key, code, code_seconds_left, online, mqtt_connected, activity, last_error, cert_expires_at, refreshes, downloads, download_failures, views_sent, commands, cache {files, bytes, last_sweep, last_deleted, last_freed_bytes}}` (also under `makapix` in the status document; `cache` counts the card cache as the last sweep or dry run saw it) |
| `/api/v1/diag/cache_sweep` | POST | `{"older_than_s": N, "dry_run": true|false}` (defaults: the cache retention setting in seconds, true) | the cache sweep now (spec 5.4): deletes, or with `dry_run` only counts, every file under `cache/`, `downloads/` and `channels/` not played (or refreshed) for `older_than_s`, and clears the cached flag of the entries whose file went. Queued for the Makapix worker and answered `202 {queued: true, dry_run, older_than_s}` at once; the outcome appears in the status document's `makapix.cache.sweep` (`{queued, running, last: {ok, error, finished, result: {dry_run, older_than_s, examined, bytes, deleted, freed_bytes, indexes_deleted, downloads_deleted, took_ms}}}`, `last` null before the first sweep of the boot). 409 without a card, without a synced clock or while a sweep is queued or running (since 2026-09-29; it used to run on the HTTP task and block every request for the duration) |
| `/api/v1/makapix/pair` | POST | | asks the server for a pairing code; `code` appears in the status within seconds and on the panel |
| `/api/v1/makapix/pair/cancel` | POST | | drops the code |
| `/api/v1/makapix/unpair` | POST | | erases the credentials, closes the MQTT session |
| `/api/v1/makapix/like` | POST | `{"post_id":n,"like":true|false}` | reacts as the owner (needs pairing). Waits up to 5 s for the Makapix worker (a like takes about 3 s): 200 `{post_id, liked}` when done; 202 `{post_id, liked, queued: true}` when the worker is busy (the like runs when it gets there, and `status.makapix.like` `{post_id, liked, pending, error}` says how it ended); 409 `LIKE_FAILED` otherwise. It blocked up to 20 s until 2026-11-11 |
| `/api/v1/action/play` | POST | `{"post":"<sqid or makapix.club/p/<sqid>>"}` | play-this of a Makapix post (looked up and downloaded, then played) |
| `/api/v1/action/play` | POST | `{"url":"http(s)://..."}` | play-this of a URL: a registered content provider that recognises the link as one of its artworks (a post page, say) looks it up and downloads it (the answer carries `provider`; 422 when it rejects the link), otherwise an arbitrary artwork URL downloaded into `downloads/` (since 2026-10-27, ADR 0012) |

Channel objects of `/api/v1/channels` for Makapix kinds add `cached`, `last_refresh`
(epoch seconds), `oversized` (entries the last refresh listed but dropped for being over
the size limit; kept in RAM only, 0 after a reboot until the next refresh), `unchecked`
(index entries a provider's post-load check of the cached files has not reached yet; the
cached items play meanwhile, so the UI shows it as a hint, not a status), `refreshing`
and `error`. A Makapix channel with nothing cached has the `status` "checking files" (a
provider holding its entries back until they are checked), "downloading" (its index has
entries), "offline", "no listing yet" (no refresh has landed), "no artworks" (the refresh
landed empty) or "nothing fits N to M px (K outside)" (everything listed was outside the
size limits); the same texts apply to external channels. History items and the
status artwork carry `provider` and `post_id` (the provider's item id) for provider
artworks, and `sqid` for Makapix ones.

`network.tls_slot` in the status document is the one-TLS-session slot (ADR 0009):
`held`, `holder` (the task's name), `depth` (nested holds), `waiters`, and the counters
`grants`, `waits`, `handoffs` and `max_wait_ms` since boot. A holder that keeps a
keep-alive session gives the slot up when a waiter appears, and the waiters are served in
the order they asked (2026-09-28).

`settings.makapix.min_size` (16, 32, 64 or 128; default 16) and
`settings.makapix.max_size` (32, 64, 128 or 256; default 128; other numbers snap up to the
next step of each) are the artwork size limits of the provider channels, both sides at
least the minimum and at most the maximum: the paired listings carry them as
`width`/`height` `gte` and `lte` criteria, the promoted feed is filtered on the device, and
entries outside them are never picked. Writing a different value refreshes every channel.
A minimum above the maximum (after snapping) is refused with 400 `INVALID_SETTINGS`
("minimum artwork size N above the maximum M") and nothing of that document is stored;
malformed JSON stays 400 `INVALID_JSON`. Play-this and the site's commands are not
limited by them (only by the 256x256 canvas).

## Widgets

The status document carries `sensor {valid, temperature_c, humidity, trend_c_per_hour}`
and `weather {valid, error, age_s, temperature, units, humidity, code, condition, is_day,
today_max, today_min, days:[{weekday, condition, max, min}]}` and `air {valid, error,
age_s, us_aqi, european_aqi, us_category, european_category, uv_index, uv_category, pm2_5,
pm10}` (`valid` false until an air widget has asked for the data: it is fetched only
while one is in use, spec 7.4; a missing value is -1); `playback.state` is
`animation_show`, `widget` or `stream` and `playback.widget` names the widget on the
panel. Every action that asks for an artwork (`play_playset`, `next`, `previous`,
`history/go`, `resume`, `play`, the Makapix commands, a tap) switches
`show.main_state` to `animation_show` and persists it (spec 6); a client that wants the
Widget or Stream state back sets it again afterwards. Settings groups `clock` (face: `digital`, `analogue`, `flip`, `nixie`, `words`,
`hourglass`, `orrery`, `led`, `horizon_rd`, `aquarium`, `bracket`, `station` or `beach`; a saved `horizon`,
retired on 2026-10-21, loads as `horizon_rd`; led_style: `red`, `green`, `amber`, `blue` or `vfd`, the
LED face's look; font, scale, seconds, blink_colon, h24,
date_order, colour, background), `weather` (latitude, longitude, units,
refresh_minutes), `air` (index: `us` or `european`) and `temperature`
(offset_temperature, offset_humidity, trend) join
`show.clock_overlay` (enabled, font, corner: `top_left`, `top_center`, `top_right`,
`bottom_left`, `bottom_center` or `bottom_right`, h24, colour, border, border_colour,
border_opacity 1..255) and `widgets` (widget: `clock`, `weather`, `temperature` or `air`,
interlude_minutes {clock, weather, temperature, air}: the median gap in minutes between
interludes of that kind, 0 = never, else 5..1440; ADR 0014; interlude_random_clock_face:
every clock interlude draws one of the available faces at random, never the previous one
again). With the clock on the panel, `playback.widget_face` names the face shown (an
interlude's random face, else the setting's), and history items of kind `interlude`
carry `face` when one was drawn. Setting `display.boot_animation` (p101) is `random` (one of
the intro animations per boot, the default) or an animation's name from `GET
/api/v1/boot_animations`; any other value is refused with 400 `INVALID_SETTINGS`, and
`display.boot_animation_ms` stays the window (0 = no boot animation). `GET /api/v1/fonts` lists the bundled fonts in table order, the
first being the default: `[{name, label, size, overlay}]`; `name` is the value of the
`font` settings, and the clock overlay draws only the fonts with `overlay` true (any
other name, or an unknown one, draws the default). History items of kind
`interlude` carry `widget`.

## Updates

| Route | Method | What |
|---|---|---|
| `/api/v1/update` | GET | `{state, current_version, private_build, available_version, notes, available_size, download_url, sha256_published, bytes_read, image_size, progress_percent, error, last_check_age_s, can_rollback, rollback_version, rollback_partition, repository, asset}`; `state` is `idle`, `checking`, `up_to_date`, `available`, `downloading`, `verifying`, `ready_to_reboot` or `error` |
| `/api/v1/update/check` | POST | asks GitHub for the latest release now (409 `BUSY` while a job runs) |
| `/api/v1/update/install` | POST | empty body: installs the available release (its `.sha256` asset is verified); `{"url": "...", "sha256": "<64 hex>"}`: installs any image, plain HTTP allowed on the LAN, the checksum required |
| `/api/v1/update/rollback` | POST | makes the other slot bootable (409 `NO_ROLLBACK` when it holds no valid image) and reboots |

The status document carries `update_state`. The check runs 90 s after boot once online
and every 12 h while `updates.auto_check` is on. The image is written to the other OTA
slot while the panel keeps playing, its SHA256 read back from flash and compared, then
the slot is made bootable; the user reboots. The new image confirms itself 30 s after
boot; a crash before that rolls back automatically. Releases: tag `v<MAJOR.MINOR.PATCH>`
at the repository in `P64_OTA_GITHUB_REPO` with the assets `tools/release_assets.py`
collects (`p64-firmware.bin` and `p64-firmware.bin.sha256` are the ones the updater
reads; the rest serve USB flashing), published by CI when the tag is pushed
([release-build.md](release-build.md)).

## PIN

| Route | Method | What |
|---|---|---|
| `/api/v1/auth` | GET | `{pin_set, authenticated, locked_for_s}` (open) |
| `/api/v1/auth/login` | POST | `{"pin": "..."}`: sets the `p64_session` cookie (open; 401 `WRONG_PIN`, 429 `LOCKED` with `Retry-After`) |
| `/api/v1/auth/logout` | POST | forgets this browser's session (open) |
| `/api/v1/auth/pin` | PUT | `{"pin": "1234", "current": "..."}` sets or changes the PIN (4 to 8 digits); `"pin": ""` clears it; with a PIN set the request must be authenticated and carry the current PIN; every session is dropped |

With a PIN set, every other route (including the WebSocket handshake and `/api/v1/frame`)
needs one of: the session cookie from a login, `Authorization: Bearer <session>`, or the
PIN itself in an `X-P64-Pin` header (for scripts; counted like a login attempt). Otherwise
401 `UNAUTHORIZED`. Five wrong PINs lock logins and header checks for 30 s (429 `LOCKED`,
`Retry-After`); sessions already open keep working. Open regardless: the UI shell page
(`/`, which shows the PIN prompt), the auth routes, the setup portal in setup mode, and the
UDP streams. Sessions live in RAM (up to 8; a reboot signs every browser out); the PIN is
stored as a salted SHA-256 in NVS and erased by the factory reset.

## Operations

The status document carries `time {synced, source ("ntp" once an NTP server answered in
this boot, else "none"), local (while synced), last_sync_s (seconds since the last
accepted answer), waiting_s (while not synced and Wi-Fi is up: seconds since the
connection), rule, syncs, rejected (answers earlier than the build date, refused),
interval_s (21600), servers [{host, dhcp (offered by the router), answered (the last poll
of that server was answered), reach (lwIP's 8-poll reachability register)}]}` (ADR 0011:
there is no way to set the time by hand),
`panel.night_active` and `panel.brightness` (the effective brightness: the user's value,
or the night schedule's target inside its window, capped by the ceiling; 0 = panel off),
and `reliability {reset_reason, counters {power, software, panic, watchdog, brownout,
usb, deep_sleep, other}, boots [...], crash {present, task, pc, cause, backtrace}, image {partition,
pending_verify, other_partition, other_version, other_date}}`. The counters persist in
NVS and reset when a new image is confirmed (30 s after boot). `boots` (since
2026-12-18, finding F-41): the last eight boots, newest first, kept in NVS across the
counters' reset, each a line such as `software #12 raw 3 rom 12/12` (the cause counted,
its counter's value then, `esp_reset_reason()`'s number, both cores' ROM reset causes). Settings group
`display.night` (enabled, start_minutes, end_minutes, brightness 0..255 with 0 = off).

Inputs (spec 9): the status document carries `inputs {imu_present, auto_rotation_resolved,
auto_rotation, calibrated, encoders_present}` (the last is how many of the two p64b
rotary encoder boards answer). The p64b knobs: settings `inputs.encoders_enabled` (the
knobs act; they are always polled), `inputs.encoders_swap` (knob A takes knob B's role
and vice versa) and `inputs.encoders_invert` (reverses the turn direction; off means a
turn the user feels as clockwise, device facing them, counts up: the boards sit behind
the back face, so the firmware negates their counter since 2026-10-19). Knob A (0x36):
turn = brightness, 7 per detent (an even step of perceived lightness, 37 detents from 1 to 255; `knob_rules.hpp`),
applied to the panel at once and written to the setting 800 ms after the last detent;
press = pause / resume. Knob B (0x37): turn clockwise = next, counter-clockwise =
previous; press = like the Makapix artwork on the panel (nothing on a card artwork). A
long press is reported in the diagnostics and does nothing. Settings `inputs.tap_enabled` and `inputs.tap_sensitivity`
(1 firm knock .. 10 light touch: threshold 2.5 g .. 0.25 g above gravity), and
`display.rotation_auto` (the IMU's resolved rotation drives the display once it has one;
`display.rotation` is the fallback and the value shown before the first resolution;
`display.mirror`, a boolean, default false, flips the picture left-right as the viewer sees
it at every rotation, and the status document reports what the display applies as
`panel.rotation` and `panel.mirror`; the live frame is neither rotated nor mirrored). A
single tap is "next", a double tap "previous", with a 1 s lockout. Auto-rotation needs one
calibration (above); the direction the picture turns with the gravity angle is the Kconfig
`P64_IMU_ROTATION_SIGN` (see PROGRESS: unverified until the panel is turned by hand).

## Streams

No HTTP routes: pixels arrive over UDP (spec 8, ADR 0007). The status document carries
`stream {active, protocol, width, height, frames, incomplete, rejected, lost, datagrams,
fps, last_latency_ms, sender, ddp_listening, raw_listening}` and `playback.stream_up`.
Settings group `stream` (takeover, silence_ms 500..60000, ddp_enabled, ddp_port,
raw_udp_enabled, raw_udp_port); changing a port or an enable reopens the sockets.
DDP listens by default; raw p64 is off by default since 2026-11-23, so turn it on
(Settings > Stream, or `raw_udp_enabled`) before sending raw, or send with `--ddp`.
`tools/stream_send.py` sends a test pattern, an image or the PC screen over either
protocol; `tests/device/stream_smoke.py` checks both pixel for pixel.

**DDP** (UDP 4048, the protocol LedFx, xLights and WLED speak): 10-byte header, flags
`0x40` (version 1) with `0x01` on the last chunk of a frame ("push") and `0x10` when a
4-byte timecode follows the header; byte 1 low nibble sequence; byte 2 data type (RGB
8-bit assumed); byte 3 destination id; bytes 4-7 the byte offset (big-endian); bytes
8-9 the payload length (big-endian). A chunk at offset 0 starts a frame; the byte count
at the push decides the size: 12 288 = 64x64, 49 152 = 128x128 (box-downscaled 2:1);
any other count is dropped as incomplete. Queries are ignored, and no reply is sent.

**Raw p64** (UDP 4064), little-endian, 22-byte header then up to 1400 bytes of payload:

| Offset | Field | Meaning |
|---|---|---|
| 0 | `char[4]` | magic `P64F` |
| 4 | u8 | version, 1 |
| 5 | u8 | pixel format: 0 RGB888, 1 RGB565 (little-endian), 2 indexed 8-bit with a palette |
| 6 | u16 | width, 1..128 |
| 8 | u16 | height, 1..128 |
| 10 | u16 | frame sequence number; a change starts a new frame; gaps count as `lost` |
| 12 | u8 | flags: bit 0 a 768-byte RGB888 palette opens the frame's stream (required for indexed), bit 1 last chunk |
| 13 | u8 | reserved, 0 |
| 14 | u32 | byte offset of this chunk in the frame's stream (palette, then pixels) |
| 18 | u32 | total bytes of the frame's stream; must equal width x height x bytes per pixel (+ 768 with a palette) |
| 22 | bytes | the chunk |

Chunks may arrive in any order; a frame is complete when every byte is in (the "last"
flag is the sender's end mark, not a cut-off); a chunk with a new sequence number or
geometry abandons an unfinished frame, counted as `incomplete`. Any size up to 128x128 is
scaled by the artwork rules (integer nearest up, box average down, background bars).
Both protocols: the latest complete frame wins; a frame is on the panel about 10 ms
after its last chunk (assembly and scaling on core 0, the copy to the panel on core 1,
one refresh); senders above 60 fps are sampled at the panel's 60 fps cap, always the
freshest frame.

Takeover (spec 8.3): with `stream.takeover` on, the first complete frame takes the panel
in the Animation show and Widget states (after the boot animation; a pairing screen
finishes first) and the state keeps running invisibly (swap timer, navigation, history)
until `silence_ms` pass without a frame; then the panel returns to whatever the state
has up. With takeover off, frames are counted but ignored outside the Stream state. In
the Stream state a waiting screen (hostname, IP, ports) shows between streams. Streams
never enter history and the clock overlay is not drawn over them.

## Files

| Route | Method | What |
|---|---|---|
| `/api/v1/files?path=<rel>` | GET | list a folder (relative to the p64 storage root) |
| `/api/v1/files?path=<rel>` | POST | upload the raw body as that file (sniffed and trial-decoded first; 5 MB cap); the answer carries `kept: true`. `507 NO_MEMORY` (since 2026-11-23) when the device has no memory for the file at that moment: the body is read and dropped, nothing else is disturbed, and the same upload works a moment later. On a device without a card (ADR 0018) the file is not kept: it goes into the memory window and plays once, as a play-this, and the answer carries `kept: false, playing: true`. Every other route that needs the card (`GET`/`DELETE /api/v1/files`, `files/get`, `files/mkdir`, `files/rename`, `files/format`, `/api/v1/folders`, `action/play` with a `path`) then answers `409 NO_CARD` (five different codes before 2026-11-12) |
| `/api/v1/files/get?path=<rel>` | GET | download a file |
| `/api/v1/files?path=<rel>` | DELETE | delete a file or empty folder (the p64 folders are protected) |
| `/api/v1/files/mkdir?path=<rel>` | POST | create a folder |
| `/api/v1/files/rename` | POST | `{"from":..., "to":...}` |
| `/api/v1/files/format` | POST | `{"confirm":"FORMAT"}` required: formats the card (FAT32) and recreates the p64 folders; the show rescans. A card that answered at boot without a FAT file system (`status.card.unformatted`) is formatted the same way; the answer then carries `restarting: true` and the device restarts to use it. `status.card.failed` says the card stopped answering since the boot (the device then runs cardless until the restart) |

Changes under `animations/` make the show rescan its local channels (2 s debounce).

## Network and time

| Route | Method | What |
|---|---|---|
| `/api/v1/wifi/scan` | GET | networks in range |
| `/api/v1/wifi` | POST | `{"ssid":..., "password":...}` save and connect |
| `/api/v1/wifi/erase` | POST | forget the network, restart in setup mode |
| `/api/v1/timezones` | GET | the IANA zone names the device knows |

## Diagnostics

| Route | Method | What |
|---|---|---|
| `/api/v1/diag/log?bytes=N` | GET | the tail of the log ring buffer (text) |
| `/api/v1/diag/memory` | GET | heaps and task stacks |
| `/api/v1/diag/dma` | POST | `{"priority":0..5}` the panel's GDMA priority, live |
| `/api/v1/diag/bench?path=<rel>&loops=N` | GET | decode benchmark of a card file |
| `/api/v1/diag/intro_bench` | GET | every intro animation rendered off-screen, 40 frames over its window, timed: `{animations:[{name, min_us, avg_us, max_us}], samples, frame_ms}` (the render must leave the 8 ms panel copy room in the 20 ms frame; `tests/device/intro_smoke.py` holds it under 10 ms; p101) |
| `/api/v1/action/reboot` | POST | |
