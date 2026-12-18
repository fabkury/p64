#!/usr/bin/env python3
r"""The memory's worst case without a card (NC-D3, findings F-21): the test build ejects the
card virtually and points Makapix at the fake server, which serves artworks of 5 MB
(valid GIFs padded with comment blocks) back to back; on top come play-this requests of
5 MB files by URL and uploads of 5 MB, which a cardless device plays once from memory.

Expected: no restart; the PSRAM's lowest free since the boot stays above 1 MB (every
whole-file buffer is granted only while 2 MB stay free, `system::big`); a file that does
not fit is refused with its reason (`507 NO_MEMORY` for an upload, "not enough memory
for this file now" otherwise), never by a crash; the show keeps an artwork.

    python tests\device\memory_worst_smoke.py [http://p64.local] [--minutes 4] [--port 8064]

Reboots the device three times (eject, give back, and once more if the first give-back
did not mount). Puts the settings, the playset, the card and the hooks back, and waits
for a listing from the real site. Writes `reports/memory_worst-<time>.json`. Exit 1 on a
failure, 2 (SKIP) without the test build, a card, the network or the time.
"""

import json
import os
import socket
import sys
import threading
import time
import urllib.parse
from datetime import datetime

import harness
import api_smoke
from api_smoke import check, request, skipped, playset_restored
from fake_makapix import Fake, padded_gif
from hooks_smoke import hook, reboot

MB = 1024 * 1024
BIG = 5_000_000  # under the 5 MiB cap (playback::kMaxFileBytes)
PSRAM_MIN = 1 * MB


def arg(name, default):
    if name in sys.argv:
        return type(default)(sys.argv[sys.argv.index(name) + 1])
    return default


def local_ip_towards(host):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.connect((socket.gethostbyname(host), 80))
    ip = s.getsockname()[0]
    s.close()
    return ip


def memory(base):
    st, j = request(base, "GET", "/api/v1/diag/memory")
    return j["data"]["heap"]["psram"] if st == 200 else {}


def main():
    pos = [a for i, a in enumerate(sys.argv[1:], 1)
           if not a.startswith("--") and sys.argv[i - 1] not in ("--minutes", "--port")]
    base = (pos[0] if pos else "http://p64.local").rstrip("/")
    minutes = arg("--minutes", 4.0)
    s0 = harness.status(base)
    if not s0.get("test_hooks"):
        return skipped("needs the test build (CONFIG_P64_TEST_HOOKS)")
    if not s0["card"]["mounted"]:
        return skipped("needs a card to give back after the run")
    if not s0["network"]["connected"] or not s0["time"]["synced"]:
        return skipped("needs the network and the time")

    fake = Fake(local_ip_towards(urllib.parse.urlparse(base).hostname), arg("--port", 8064), posts=2)
    big_ids = fake.add_posts(8, size=BIG)
    fake.start()
    big_urls = [p["art_url"] for p in fake.posts if p["id"] in big_ids]
    upload_body = padded_gif(990001, BIG)
    result = {"version": s0["firmware"]["version"], "fake": fake.host, "minutes": minutes}
    samples, stop = [], threading.Event()

    def sampler():
        while not stop.is_set():
            try:
                d = harness.status(base, timeout=10)
                samples.append((round(time.time(), 1), d["uptime_s"], d["heap"]["psram_free"],
                                d["heap"].get("big_granted"), d["heap"].get("big_refused"),
                                d["reliability"]["counters"]["panic"], d["playback"]["prepared"]))
            except Exception as e:  # noqa: BLE001  a missed sample is noted, not fatal
                samples.append((round(time.time(), 1), "error", str(e)[:80]))
            stop.wait(2)

    print("fake Makapix at %s: 2 small and 8 posts of %d bytes" % (fake.host, BIG))
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S")
    try:
        with harness.settings_restored(base) as original, playset_restored(base):
            try:
                # Both hooks before the restart (both persist): set after it, the boot's first
                # listing can start on the real site and end on the fake (2026-12-18, a run
                # whose index held real posts that the fake's file host answered 404).
                hook(base, card_eject="memory worst case (NC-D3)", makapix_host=fake.host)
                d = reboot(base)
                check(d is not None and d["storage"]["mode"] == "cardless", "the device runs cardless")
                up0, panics0 = d["uptime_s"], d["reliability"]["counters"]["panic"]
                request(base, "PUT", "/api/v1/settings", {"show": {"main_state": "animation_show", "auto_swap_seconds": 5}})
                request(base, "POST", "/api/v1/action/play_playset", {"name": "Promoted"})
                lo = harness.settings(base)["makapix"]["min_size"]
                request(base, "PUT", "/api/v1/settings", {"makapix": {"min_size": 32 if lo != 32 else 16}})
                request(base, "PUT", "/api/v1/settings", {"makapix": {"min_size": lo}})
                threading.Thread(target=sampler, daemon=True).start()
                t_end = time.time() + minutes * 60
                answers = {"play": [], "upload": []}
                k = 0
                while time.time() < t_end:
                    time.sleep(20)
                    if k % 2 == 0:  # a 5 MB play-this by URL, from the fake's file host
                        st, j = request(base, "POST", "/api/v1/action/play", {"url": big_urls[k // 2 % len(big_urls)]}, timeout=30)
                        answers["play"].append(st)
                    else:           # a 5 MB upload, played once from memory
                        st, j = request(base, "POST", "/api/v1/files?path=animations/worst.gif", upload_body,
                                        content_type="application/octet-stream", timeout=120)
                        code = j.get("code") if isinstance(j, dict) else None
                        kept = (j.get("data") or {}).get("kept") if isinstance(j, dict) else None
                        why = json.dumps(j)[:200] if st == 422 else ""
                        answers["upload"].append("%s %s%s" % (st, code or ("kept=%s" % kept), (" " + why) if why else ""))
                    k += 1
                stop.set()
                time.sleep(3)
                d = harness.status(base)
                psram = memory(base)
                big_served = sum(1 for _, _, kind, s in fake.log if kind == "file" and s == 200)
                result.update(answers=answers, psram_minimum_free=psram.get("minimum_free"),
                              big_granted=d["heap"].get("big_granted"), big_refused=d["heap"].get("big_refused"),
                              files_served=big_served, makapix_error=d["makapix"]["last_error"],
                              downloads=d["makapix"]["downloads"], download_failures=d["makapix"]["download_failures"])
                print("     answers %s" % answers)
                print("     PSRAM lowest free since boot %.2f MB; big buffers granted %s, refused %s; files served %d" % (
                    (psram.get("minimum_free") or 0) / MB, d["heap"].get("big_granted"), d["heap"].get("big_refused"), big_served))
                check(d["uptime_s"] >= up0 and d["reliability"]["counters"]["panic"] == panics0, "no restart under the load")
                check((psram.get("minimum_free") or 0) >= PSRAM_MIN, "the PSRAM never fell below 1 MB free")
                check(big_served >= 4, "the device downloaded large files from the fake (%d)" % big_served)
                check(all(s == 200 for s in answers["play"]), "every play-this was accepted (%s)" % answers["play"])
                # Refused for memory: 507 NO_MEMORY from the buffer guard, or 422 from the memory
                # window when the file cannot sit beside the playing artwork (two answers for one
                # cause, noted with F-42).
                check(all(a.startswith("200") or a.startswith("507") or (a.startswith("422") and "memory" in a)
                          for a in answers["upload"]),
                      "every upload was played or refused for memory (%s)" % [a[:60] for a in answers["upload"]])
                check(d["playback"]["prepared"], "the show still has an artwork ready")
                # One HTTP task (ADR 0019): while a 5 MB upload is read, other requests wait
                # (F-04, a documented limit), so a status sample may miss once per upload.
                errors = [s for s in samples if s[1] == "error"]
                check(len(errors) <= len(answers["upload"]) + 1,
                      "the status answered except during uploads (%d misses of %d, %d uploads)" %
                      (len(errors), len(samples), len(answers["upload"])))
                # F-42: a file the memory window refuses is not fetched again until its channel
                # lists again (before the fix: 46 downloads of 8 files in 4 minutes).
                per_file = {}
                for _, _, kind, _ in fake.log:
                    if kind.startswith("file:"):
                        per_file[kind] = per_file.get(kind, 0) + 1
                result["requests_per_file"] = sorted(per_file.values(), reverse=True)
                check(max(per_file.values() or [0]) <= 3,
                      "no large file is fetched again and again (most for one file: %d)" % max(per_file.values() or [0]))
            finally:
                stop.set()
                try:
                    hook(base, makapix_host="", card_eject="")
                except Exception as e:  # noqa: BLE001
                    print("FAIL the hooks could not be cleared: %s" % e)
                    api_smoke.failures += 1
                d = reboot(base)
                if d is not None and not d["card"]["mounted"]:
                    d = reboot(base)
                check(d is not None and d["card"]["mounted"], "the card is back after the run")
        # The settings put back change nothing that lists again: make one listing from the
        # real site, so the card's indexes hold no fake posts (see makapix_fake_smoke.py).
        deadline = time.time() + 60
        while time.time() < deadline and not harness.status(base)["time"]["synced"]:
            time.sleep(2)
        time.sleep(5)
        r0 = harness.status(base)["makapix"]["refreshes"]
        lo = harness.settings(base)["makapix"]["min_size"]
        request(base, "PUT", "/api/v1/settings", {"makapix": {"min_size": 32 if lo != 32 else 16}})
        request(base, "PUT", "/api/v1/settings", {"makapix": {"min_size": lo}})
        deadline = time.time() + 120
        while time.time() < deadline and harness.status(base)["makapix"]["refreshes"] <= r0:
            time.sleep(3)
        check(harness.status(base)["makapix"]["refreshes"] > r0, "the device lists from the real site again")
        time.sleep(5)
    finally:
        fake.stop()
        os.makedirs(os.path.join(os.path.dirname(__file__), "reports"), exist_ok=True)
        path = os.path.join(os.path.dirname(__file__), "reports", "memory_worst-%s.json" % stamp)
        with open(path, "w", encoding="utf-8") as f:
            json.dump(dict(result, samples=samples, log=fake.log), f, indent=1)
        print("report: " + path)
    print("%d failures" % api_smoke.failures)
    return 1 if api_smoke.failures else 0


if __name__ == "__main__":
    sys.exit(main())
