# Project status

[Home](../README.md) · [Build guide](build-your-own.md) · [Owner's guide](using-p64.md)

Documentation reviewed 2026-10-15, updated 2026-12-18. Both p64 variants are finished as
designed and work well: the maintainer's two devices, one p64a and one p64b, run
essentially around the clock (reported 2026-10-20). The firmware is at version 0.9.0, the first
release candidate for 1.0.0, and is being hardened towards 1.0.0 by a written
[testing strategy](../firmware/docs/testing-strategy/README.md) (2026-11-11); each release
is announced on the [releases page](https://github.com/fabkury/p64/releases). The latest,
[v0.9.0](https://github.com/fabkury/p64/releases/tag/v0.9.0) (2026-12-18), fixes a freeze at
the first failed artwork download that every earlier release has, and makes the Makapix
client wait when the server asks it to (see below). It follows
[v0.3.1](https://github.com/fabkury/p64/releases/tag/v0.3.1) (2026-11-25, a memory
release: a slow leak at every update check and three ways of running out of memory),
[v0.3.0](https://github.com/fabkury/p64/releases/tag/v0.3.0) (2026-11-23: a p64 without
a card as a storage mode of its own, ADR 0018; the web interface hardened against slow,
repeated and foreign requests, ADR 0019; the beach clock face; two changed defaults),
[v0.2.2](https://github.com/fabkury/p64/releases/tag/v0.2.2) (2026-11-11, five defects
found by the strategy's first abuse tests),
[v0.2.1](https://github.com/fabkury/p64/releases/tag/v0.2.1) (the intro animations,
2026-10-20) and [v0.2.0](https://github.com/fabkury/p64/releases/tag/v0.2.0) (2026-10-19);
the [web flasher](https://fabkury.github.io/p64/web-flasher/) lists all six. The p64b is
the test unit and runs the public test image; the p64a runs the maintainer's daily image.

| Area | Current state | Evidence or next step |
|---|---|---|
| p64a | v7a, finished as designed; assembled 2026-10-09, in continuous use since; no soldering. The shell source changed in place on 2026-10-20: the rim is 0.5 mm taller (mask 0.5 mm proud instead of 1.0), not printed yet | Maintainer confirmation, 2026-10-15 and 2026-10-20 |
| p64b | v7b, finished as designed; assembled 2026-10-17, in continuous use since: pull-ups soldered on board 1, harness mated, both boards on the pegs, panel seated, knobs working through the closed shell; turn direction matched to the hand on 2026-10-19 (0.2.0-dev), confirmed by the maintainer. Same 0.5 mm rim change as p64a on 2026-10-20, printed with the maker's mark in the order of 2026-10-29 (FDM PLA and MJF nylon; the FDM shell became a second p64b, given away) | `encoders_smoke.py` 0 failures with the shell closed, both boards polled with 0 read errors; [bench record](hardware/encoder-history.md) |
| Firmware | 0.9.0, the first release candidate for 1.0.0, working and under continued development: the product features of the specification are implemented, including encoders, Air, 13 clock faces (the beach added 2026-11-17), 21 intro animations (2026-10-20), PIN and OTA | [Specification](spec/p64-spec.md), [device and host test history](../firmware/docs/PROGRESS.md) |
| Installation | v0.9.0 published 2026-12-18 (v0.3.1 on 2026-11-25, v0.3.0 on 2026-11-23, v0.2.2 on 2026-11-11, v0.2.1 on 2026-10-20, v0.2.0 on 2026-10-19); pre-built releases flash from the [web flasher](https://fabkury.github.io/p64/web-flasher/) or with [one esptool command](flash-firmware.md); building from source stays documented for developers | Verified 2026-10-19 on the development board: the published v0.2.0 files flashed with the guide's esptool command over native USB (21 s, self-reset, booted 0.2.0, Wi-Fi settings kept), and the device's update check found the release and its checksum (`up_to_date`). The first field OTA was exercised on 2026-10-20: the development device (on the private 0.2.0 build) found v0.2.1 on its Update page, downloaded and verified the 2.5 MB image in 54 s, booted it from the other slot, confirmed it and played a boot animation; it was then rolled back and reflashed with the private build of 0.2.1. Before the v0.3.0 tag (2026-11-23) the public 0.3.0 build was flashed to the development device and the smoke lane passed (6 of 6); the published v0.3.0 image itself was not installed on a device. The same was done before the v0.3.1 tag (2026-11-25): the public 0.3.1 build on the development device, the smoke lane (6 of 6), the pages test and the update-check test passed. The same again before the v0.9.0 tag (2026-12-18), with the four lanes of the test build above; after it, the published v0.3.1 files were flashed with the guide's command (esptool 4 spelling, `write_flash`) and that device updated itself to the published v0.9.0 from its update check: 2.56 MB downloaded and verified in 28 s, the restart into the other slot, the image confirmed, the show and the pairing back within 48 s, settings kept. Not yet exercised: a flash through the browser page (it needs a hand on the port picker). Process and image audit: [release build](../firmware/docs/release-build.md) |
| Automated checks | CI builds the public firmware, checks size budgets, and runs host tests with sanitizers | [Workflow](../.github/workflows/firmware.yml); device tests require hardware. What the tests do not cover yet, and the defects found so far, are in the [findings register](../firmware/docs/testing-strategy/findings.md) |
| Reliability | Proven in use: two devices running continuously since their assembly (2026-10-09 and 2026-10-17) without issues, through Makapix refreshes, downloads, clocks and widgets | Maintainer's report, 2026-10-20; the unattended [soak harness](../firmware/docs/PROGRESS.md#log) passed every run up to 55 minutes |

## Remaining checks

Measurements the specification asks for that need instruments or a deliberate session, and
that field use does not stand in for:

- Instrument measurements: sampled high-speed video for seamless changes and Photo
  mode, power at full white, and stream latency against the specification.
- Hands-on checks not yet recorded: shell taps, BOOT hold and the Photo-mode picture.
  (The knob direction was checked on 2026-10-19.)
- Remaining v7 dimensional checks in
  the [enclosure reference](../enclosure/design-reference.md#things-that-could-not-be-verified),
  and the encoder washer and nut diameters (they seat in the 14 mm spot-face, unmeasured).

The formal 12-hour and 24-hour `soak.py` runs of the acceptance list (spec 18.1 and 18.11)
were never run as such; continuous operation of two devices for weeks covers what those
runs were meant to show, so they are not tracked as open work.

## Fixed in v0.9.0

Found and fixed on 2026-11-25 and 2026-12-18; v0.3.1 and the releases before it have all
of them, so a device on an older release should be updated. The candidate passed, on the
development device, the smoke, abuse, full and hooks lanes of the device suite on its
test build (31 tests, 0 failures, plus the four-page memory test run on its own: one run
of two lost a status request, the other passed at its floor) and the smoke lane and the
update check on the release image itself.

- A page left open that stopped reading (a laptop asleep, a phone out of range) made the
  device slow for every other page, several times for five seconds, and delayed their
  updates (F-22). Such a page is now left alone and closed after six seconds.
- p64b: a restart that caught an encoder board in the middle of a read left both knobs
  dead until the device was unplugged (F-37). The firmware now frees the bus by itself.
- A channel index that failed to read was deleted; it is now left alone and replaced at
  the next listing (F-15).
- The first artwork download that failed (a missing or cut-short file, a server error, a
  timeout) froze the device until it was unplugged: the web pages stopped answering and
  the panel stayed on one artwork (F-40). Every release since the first has it; it was
  never seen in use because the real file host has not failed a download, and it was
  found with a fake Makapix server on 2026-12-18.
- When Makapix Club asked the device to slow down (HTTP 429), it ignored the request and
  kept asking every few seconds, and a file the server never sent whole was asked for
  again for ever (F-38). The device now waits as long as the server says, and gives such
  a file up until its channel is listed again.

## Fixed since v0.9.0, not yet released

- Without a card, an artwork too large to keep in memory beside the one playing was
  downloaded again and again, a 5 MB file several times a minute (F-42). It is now tried
  once per listing of its channel. Found with a fake Makapix server serving files of the
  largest allowed size on 2026-12-18; real artworks are far smaller.
- A change of the artwork size limits made in the first seconds after a restart could
  wait up to the refresh interval to reach the channels (F-43).

## Fixed in v0.3.1

Found and fixed on 2026-11-23 and 2026-11-25 while working through the
[findings register](../firmware/docs/testing-strategy/findings.md); v0.3.0 and the
releases before it have all four, so a device on an older release should be updated:

- A slow leak (F-35): every update check, twice a day by itself, kept 360 bytes of
  internal RAM and 12 KB of PSRAM for good. Over a month that is about 22 KB of the 55 KB
  of internal RAM that are free. A device restarted now and then never notices; one left
  running for months would.
- On a network of several access points (a mesh) the device joined the first one it
  heard, not the strongest (F-34). On a far one it lost a quarter of its packets and
  uploads stalled.
- Several large files handled at once could ask for more memory than there is, and the
  device restarted (F-21). The file that does not fit is now refused with its reason.
- Pages loaded again and again while the device talked to a server could take nearly all
  the internal RAM (F-32). Nothing failed in the tests, but the margin was 1.5 KB.

## Engineering notes

Observations from the bench that are worth a change some day. None of them affects a
device in normal use:

- `soak.py` could print the Makapix state (MQTT, last error, views sent) with its
  verdict, so a server-side refusal is readable from the report.
- The newer clock faces (the Retro Diffusion faces and the painted dials, 2026-10-03)
  have had less time on the panel than the rest; the maintainer's eye is the remaining
  review.
- The 21 intro animations (2026-10-20, chosen from 26 on the panel the same day) have
  had little time on the panel yet; a random one plays at each boot.

## Known limits

- Demanding animations slow down rather than skip frames. The September benchmark
  measured 35–45 fps for its 128×128 animated samples.
- Provider downloads can reduce a 16 ms APNG to about 55–57 fps while a download is in
  flight; the 2026-10-04 timing test records the late-frame limit and the uncertainty of
  its own fps samples. This is a known limit of the hardware budget, not a defect.
- A cold boot needs NTP before clocks, night scheduling and online refreshes work.
  Cached artwork on a card can play before Wi-Fi or time synchronization.
- Cardless operation follows ADR 0018 since 0.3.0 (the defects F-11 to F-13 of the
  [findings](../firmware/docs/testing-strategy/findings.md) are fixed). It has passed its
  device test and a 30-minute soak; the 12-hour cardless soak is still owed.
- The web server has one task (ADR 0019): a slow or stalled browser connection is cut
  after 5 s, but while an upload runs the pages wait for it (F-04, bounded, not removed).
- Cardless playback uses memory for downloaded artwork; it does not provide durable
  artwork storage. See [offline and cardless use](using-p64.md#offline-and-cardless-use).

## Keeping this page current

Record implementation, test evidence, physical assembly and release availability
separately. Link dated evidence when closing a check, and move an observation to the
engineering notes when it describes an improvement rather than a gap. The homepage
carries only a short summary; historical logs retain the results and limitations that
applied at the time.
