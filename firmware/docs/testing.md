# Testing p64

[Developer guide](../README.md) · [Current acceptance status](../../docs/status.md)

All commands run from `firmware/`. Tests returning zero passed their automated
checks; this does not establish visual quality or close instrument-based acceptance.
This page describes the tests that exist. What they do not cover, and the plan towards
1.0.0 (a suite, fault injection, cardless and abuse tests), is in the
[testing strategy](testing-strategy/README.md) of 2026-11-11, with its
[findings](testing-strategy/findings.md).

## Host tests

Install a native gcc/g++ toolchain and Python with Pillow. The runner also needs cJSON
from ESP-IDF and zlib from managed components. Configure the project once to fetch it.
On Windows, with PowerShell 7 and the paths in `tools/env.ps1` adjusted:

```powershell
. ./tools/env.ps1
python -m pip install pillow
idf.py reconfigure
python tests/host/run.py --werror
```

On Linux, source ESP-IDF v5.5.4's `export.sh` first and use the same Python/IDF commands.
`--sanitize` adds ASan/UBSan on Linux/WSL; `--tc "show*"` filters unit cases and
`--junit host-junit.xml` writes a report. The [runner](../tests/host/run.py) tests pure
product logic and compares decoded/rendered image corpora with reference pixels.

## Firmware and resource checks

In the ESP-IDF environment:

```powershell
idf.py build
python tools/check_size.py
```

The size check reads the build image/map and uses `esp_idf_size` from the IDF Python
environment. [budgets.json](../budgets.json) also defines runtime heap and timing floors
checked by device tests. A budget change needs an explicit reason and measurements.

[CI](../../.github/workflows/firmware.yml) builds the public firmware, checks sizes and
runs host tests with sanitizers and `-Werror`. It does not run hardware tests.

## Device tests

The suite runs them for you, with a health check of the device between tests (did it
stay up, does the show go on, did memory come back, are the settings what they were) and
one report:

```powershell
python tests/device/run_suite.py http://192.168.1.100 --lane smoke   # about two minutes
python tests/device/run_suite.py http://192.168.1.100 --lane full    # every feature test, about ten
python tests/device/run_suite.py --list                              # the tests, their lanes and needs
```

Lanes: `smoke`, `full`, `abuse`, `hooks` (needs the test build, below; it reboots the
device several times), `update` (installs your build over the air and rolls back),
`soak` (`--minutes N`). A test the device cannot run (no card, no pairing, no hooks) is
reported as skipped with the reason, never as passed; the exit code is 2 when something
was skipped and nothing failed. Reports go to `tests/device/reports/` (git-ignored). With
the board on USB the console is recorded too.

The test build carries fault-injection hooks that no release has:

```powershell
idf.py -B build_test -DP64_TEST=ON -DSDKCONFIG=build_test/sdkconfig build
idf.py -B build_test -p COM13 flash
python tests/device/run_suite.py http://192.168.1.100 --lane hooks
```

Its version ends in `+test` and its status document says `test_hooks: true`. The hooks
are `GET` and `POST /api/v1/test`: boot as if no card had mounted, withhold the time,
hold the Makapix worker, panic, reset abruptly
([infrastructure](testing-strategy/infrastructure.md)).

The pages themselves run in a real browser (Playwright):

```powershell
python -m pip install playwright; python -m playwright install chromium   # once
python tests/ui/run_ui.py                              # against a fake device on this PC
python tests/ui/run_ui.py --device http://192.168.1.100   # the real pages, then the health check
```

The fake device (`tests/ui/fake_device.py`) serves the firmware's own page files and a
scripted API, so the tests can make the "device" slow, busy or absent and count what a
page sends: a button pressed 40 times must not send 40 requests, a slow device must not
be polled twice at once, a lost WebSocket must be retried with a back-off. CI runs this
lane on every push.

The individual scripts still run alone:

Use a development device on your LAN. Read each script's opening instructions before
running it: tests can change settings and playback, upload/delete files, contact online
services, or reboot. Many restore settings on normal completion, but an interrupted
test may not. Use the IP address for timing tests to avoid mDNS lookup delays. A script exits 0
when its checks passed, 1 when one failed, and 2 (printing `SKIP`) when it could not run
because a precondition is missing: a skip is not a pass.

```powershell
$p64Url = 'http://192.168.1.100' # replace with the device IP
python tests/device/api_smoke.py $p64Url --corpus
python tests/device/content_smoke.py $p64Url
python tests/device/ui_smoke.py $p64Url
```

| Test | Prerequisites and effects |
|---|---|
| `api_smoke.py` | Card; changes settings, creates/uploads/deletes test files and plays them. `--corpus` uploads the corpus; `--bench` measures decode performance. |
| `content_smoke.py` | Card artwork; creates/deletes a test playset and exercises playback. |
| `makapix_smoke.py` | Internet and NTP; downloads and plays artwork. `--paired` also exercises account likes and paired playsets. |
| `widgets_smoke.py`, `faces_smoke.py` | Select and inspect widgets/faces; network-backed widgets need their data prerequisites. |
| `intro_smoke.py [--all]` | The intro animations (p101): the list, the off-screen render bench of all 21 against the frame budget, the `boot_animation` setting round trip, one animation (every one with `--all`) played on the panel for a slot with no late flips. |
| `stream_smoke.py` | Sends UDP frames and takes over playback: raw and DDP, 64x64 and 128x128 pixel-exact, the counters, takeover off, the Stream state. Since 2026-11-25 also acceptance 18.9 as worded: DDP at 60 fps for 3 s with every frame received and latency under 30 ms, and the show back 5 s after the last frame. |
| `panel_mode_smoke.py`, `brightness_smoke.py`, `timing_smoke.py` | Change display/playback settings; timing tests need suitable test artwork. |
| `ops_smoke.py` | Changes night settings and ceiling; does not factory-reset. |
| `imu_smoke.py`, `encoders_smoke.py` | Exercise input settings and diagnostics; encoder tests can watch physical turns/presses. |
| `pin_smoke.py` | Sets/tests a PIN and lockout; **leaves the device without a PIN**. |
| `ota_smoke.py` | Needs `build/p64.bin`; installs it over HTTP, reboots and rolls back. `--no-install` skips installation. Either way it runs four more update checks with the show paused and fails if they keep memory (finding F-35: a worker task that was never freed). |
| `cache_sweep_smoke.py` | Card and NTP; dry-run by default. `--delete` actually removes older cached/downloaded files and indexes. |
| `tls_slot_smoke.py` | Pairing; checks that a paused provider walk frees the TLS slot. |
| `abuse_smoke.py` | The findings of 2026-11-11: the setup routes outside setup mode, request bodies nested up to 15000 levels, bursts of navigation and activations from 16 connections, then the show must go on by itself. Sets the auto-swap interval to 5 s and restores the settings and the playset. A firmware older than 0.2.2 reboots on it. |
| `cardless_smoke.py` | (Also: device playsets, the card routes and an upload without a card, a card made to fail while playing, and the format of a card without a file system.) The test build only, with a card to eject virtually and give back. On Promoted without the card: the first artwork within 30 s of the boot, the memory window filled once and never beyond its capacity, then at most one new file per swap and per minute, no missing file, "previous" from memory. |
| `pages_tls_probe.py` | Finding F-32, with Playwright: N pages open in a browser while the device makes update checks and play-this downloads; prints the internal heap's lows, what worked, and the recovery over three minutes. With `--reload` (how the full lane runs it) one page is loaded again every 3 s and it is a test: the largest free block stays at or above `pages_tls_largest_block_min` of `budgets.json`, is back at its floor 180 s after the pages close, and no page load fails. Needs a pairing, and a post: `--post SQID`, or a Makapix post with its sqid in the history (a paired device's listings carry none; the full lane passes `--post BVLa`). |
| `cardless_soak.py` | The test build only. Ejects the card virtually, runs `soak.py` on the cardless device and records the memory window every minute (downloads an hour, different artworks seen, heap lows) into `reports/`; gives the card back. `--minutes 720` is the overnight run. |
| `memory_smoke.py` | The test build only (finding F-21). Holds the PSRAM back to 4 MB free, then: a 3 MB upload is refused with `507 NO_MEMORY` and a 1 MB one taken; a 3 MB play-this by URL is refused, served with its length and without it (this PC serves the filler); no restart, nothing lost; with the memory given back the same upload and download are taken. Nothing is written to the card. It moves megabytes, so it needs a healthy Wi-Fi link. |
| `hooks_smoke.py` | The test build only. Reboots the device about ten times: the like path with the worker held, the time withheld, the IMU found late, a deliberate panic, abrupt resets during settings writes, two boots without the card. Clears every hook at the end. |
| `ws_stall_smoke.py` | Finding F-22 (abuse lane): a WebSocket opened with a small receive buffer and never read, for 90 s, beside one status request a second and a healthy WebSocket client. No answer may take longer than one send timeout (8 s allowed), at most two may be slow, the healthy client keeps its pushes, no restart. |
| `ws_smoke.py`, `ui_smoke.py` | WebSocket and browser-route checks; inspect scripts for their complete scope. |
| `soak.py` | Changes playset and swap interval for the run; restores them at normal completion. |
| `makapix_fake_smoke.py` | The test build only (hooks lane; decision D49, finding F-38). Starts `fake_makapix.py` on this PC (port 8064) and points the device at it: Promoted listed, downloaded and played from the fake; four posts whose files arrive cut short never play and the device does not restart; then every request answered 429 for `--minutes-429` (3), recording the requests per minute by kind (the measurement of D50, reported, not judged), and the time until it lists again. Puts the settings, the playset and the hook back; the fake's GIFs stay in the card cache until the sweep. Report in `reports/makapix_fake-*.json`. |
| `memory_worst_smoke.py` | The test build only (hooks lane; NC-D3, findings F-21, F-42). Ejects the card virtually and reboots; the fake Makapix serves eight valid GIFs of 5 MB; for `--minutes` (4) a 5 MB play-this by URL and a 5 MB upload alternate every 20 s. No restart, PSRAM's lowest free over 1 MB, every refusal with a memory reason (507 or 422), no file fetched more than three times, the status answering except during an upload. Gives the card back (two reboots), puts the settings, the playset and the hooks back, waits for a listing from the real site. Report in `reports/memory_worst-*.json`. |
| `trend.py` | Read only, for days (LONG-3, finding F-07): the status and `diag/memory` every 10 minutes (`--every`) for a week (`--hours`), one JSON line a reading in `reports/trend-<host>.jsonl`; `--report` prints the run since the last restart with the slope per day of the heap figures, the stack high-water marks that fell and the counters that moved. It changes nothing on the device. |

For a short soak:

```powershell
python tests/device/soak.py $p64Url --minutes 10
```

The specification calls for separate 12-hour and 24-hour runs, with additional visual,
stress and recovery checks. Use `--minutes 720` or `--minutes 1440` as appropriate;
the script alone does not cover every [acceptance criterion](../../docs/spec/p64-spec.md#18-acceptance-criteria).
Record the firmware/build, configuration, duration and failures alongside results.

## Diagnostics and benchmarks

Use Settings → System or the [API diagnostics](api.md#diagnostics) for heap, task,
display and log information. [cpu_sample.py](../tools/cpu_sample.py) samples task/heap
data. [serial_peek.py](../tools/serial_peek.py) reads a chosen COM port without resetting
the board; use the IDF Python environment with pyserial installed.

The [September decode benchmark](benchmarks.md) records its files and conditions.
Repeat it after decoder/scaler changes; it is not a current performance guarantee.
