// Host unit tests: the night rule and the settings document.
#include "common.hpp"
#include "p64/storage/fail_latch.hpp"
#include "p64/system/big_alloc.hpp"
#include "p64/system/boot_history.hpp"
#include "p64/system/text.hpp"

namespace {

using p64::gfx::Frame;
using p64::gfx::Rgb;


// --- night schedule (spec 3.2) -----------------------------------------------------

TEST_CASE("boot history: newest first, eight kept, no separator inside an entry (F-41)") {
  namespace bh = p64::system::boot_history;
  std::string h;
  CHECK(bh::entries(h).empty());
  for (int i = 1; i <= 10; ++i) h = bh::push(h, "software #" + std::to_string(i) + " raw 3 rom 12/12");
  const std::vector<std::string> e = bh::entries(h);
  CHECK_EQ(e.size(), bh::kKeep);
  CHECK_EQ(e.front(), "software #10 raw 3 rom 12/12");
  CHECK_EQ(e.back(), "software #3 raw 3 rom 12/12");
  h = bh::push(h, "odd;entry");
  CHECK_EQ(bh::entries(h).front(), "odd,entry");
  CHECK_EQ(bh::entries(h).size(), bh::kKeep);
  CHECK_EQ(bh::push("", std::string(100, 'x')).size(), bh::kMaxEntry);
  CHECK_EQ(bh::entries(";;a;;b;").size(), 2u);  // empty pieces of a damaged value are skipped
  CHECK_EQ(bh::entries(bh::push(";;a;;b;", "c")), (std::vector<std::string>{"c", "a", "b"}));
}

TEST_CASE("night") {
  using namespace p64::system;
  CHECK(night::in_window(22 * 60, 7 * 60, 23 * 60));       // crosses midnight: 23:00 in
  CHECK(night::in_window(22 * 60, 7 * 60, 3 * 60));        // 03:00 in
  CHECK(!night::in_window(22 * 60, 7 * 60, 7 * 60));       // 07:00 out (end exclusive)
  CHECK(!night::in_window(22 * 60, 7 * 60, 12 * 60));
  CHECK(night::in_window(22 * 60, 7 * 60, 22 * 60));       // start inclusive
  CHECK(night::in_window(13 * 60, 14 * 60, 13 * 60 + 30)); // same day
  CHECK(!night::in_window(13 * 60, 14 * 60, 14 * 60));
  CHECK(!night::in_window(13 * 60, 13 * 60, 13 * 60));     // empty window
  Settings s;
  bool night = false;
  s.brightness = 200;
  s.brightness_ceiling = 150;
  CHECK_EQ(night::effective_brightness(s, 12 * 60, night), 150);  // ceiling caps
  CHECK(!night);
  s.night.enabled = true;
  s.night.start_minutes = 22 * 60;
  s.night.end_minutes = 7 * 60;
  s.night.brightness = 40;
  CHECK_EQ(night::effective_brightness(s, 23 * 60, night), 40);
  CHECK(night);
  CHECK_EQ(night::effective_brightness(s, 12 * 60, night), 150);
  CHECK(!night);
  CHECK_EQ(night::effective_brightness(s, -1, night), 150);        // time unknown: no schedule
  CHECK(!night);
  s.night.brightness = 0;                                            // panel off
  CHECK_EQ(night::effective_brightness(s, 2 * 60, night), 0);
  CHECK(night);
  s.night.brightness = 255;
  CHECK_EQ(night::effective_brightness(s, 2 * 60, night), 150);    // still capped
}


// --- the settings document (spec section 16; settings_model.cpp) ----------------------

using p64::system::Settings;

Settings applied(const char *json) {
  Settings s;
  std::string error;
  CHECK(s.apply_json(json, error));
  return s;
}

TEST_CASE("settings: defaults survive their own JSON") {
  const Settings a;
  Settings b;
  std::string error;
  CHECK(b.apply_json(a.to_json().c_str(), error));
  CHECK(b.to_json() == a.to_json());
  CHECK(a.hostname() == "p64");
}

TEST_CASE("settings: every field survives a round trip") {
  Settings a = applied(R"({"display":{"brightness":77,"brightness_ceiling":200,"night":{"enabled":true,
    "start_minutes":1320,"end_minutes":420,"brightness":0},"panel_mode":"photo","rotation":270,
    "rotation_auto":true,"mirror":true,"background":{"r":1,"g":2,"b":3},"gains":{"r":60,"g":70,"b":80},"boot_animation_ms":0},
    "show":{"main_state":"widget","auto_swap_seconds":0,"pick_mode":"recency","channel_select":"swrr",
    "clock_overlay":{"enabled":false,"font":"everyday-typical","corner":"bottom_right","h24":false,
    "colour":{"r":9,"g":8,"b":7},"border":false,"border_colour":{"r":1,"g":2,"b":3},"border_opacity":40}},"widgets":{"widget":"temperature","interlude_minutes":{"clock":10,
    "weather":20,"temperature":0,"air":45},"interlude_random_clock_face":true},"air":{"index":"european"},"stream":{"takeover":false,"silence_ms":900},
    "inputs":{"tap_enabled":false,"tap_sensitivity":9,"encoders_enabled":false,"encoders_swap":true,"encoders_invert":true},"network":{"device_name":"desk-1","timezone":"America/Sao_Paulo"},
    "makapix":{"refresh_seconds":600,"channel_cache_size":512,"min_size":32,"max_size":64,"cache_retention_days":7},
    "updates":{"auto_check":false}})");
  CHECK_EQ(a.brightness, 77);
  CHECK(a.night.enabled);
  CHECK_EQ(a.night.brightness, 0);  // 0 = panel off, allowed for the night only
  CHECK(a.panel_mode == p64::system::PanelMode::Photo);
  CHECK_EQ(a.rotation, 270);
  CHECK(a.mirror);
  CHECK(!Settings{}.mirror);  // off unless asked for
  CHECK(a.main_state == p64::system::MainState::Widget);
  CHECK_EQ(a.auto_swap_seconds, 0u);  // 0 = no auto-swap
  CHECK(a.clock_overlay.corner == p64::system::Corner::BottomRight);
  CHECK(!a.clock_overlay.border);
  for (const char *position : {"top_left", "top_center", "top_right", "bottom_left", "bottom_center", "bottom_right"}) {
    const std::string json = std::string(R"({"show":{"clock_overlay":{"corner":")") + position + R"("}}})";
    const Settings p = applied(json.c_str());
    CHECK(p.to_json().find(std::string("\"corner\":\"") + position + "\"") != std::string::npos);
  }
  CHECK_EQ(a.clock_overlay.border_opacity, 40);
  CHECK(a.widget == p64::system::WidgetKind::Temperature);
  CHECK_EQ(a.interlude_clock, 10);
  CHECK_EQ(a.interlude_weather, 20);
  CHECK_EQ(a.interlude_temperature, 0);
  CHECK_EQ(a.interlude_air, 45);
  CHECK(a.air.european);
  CHECK(!Settings().air.european);        // the US index by default
  CHECK_EQ(Settings().interlude_air, 0);  // and no air interludes
  CHECK(applied(R"({"widgets":{"widget":"air"}})").widget == p64::system::WidgetKind::Air);
  CHECK(applied(R"({"air":{"index":"metric"}})").to_json().find(R"("air":{"index":"us"})") != std::string::npos);
  CHECK(a.interlude_random_clock_face);
  CHECK(!Settings().interlude_random_clock_face);
  CHECK_EQ(a.makapix_max_side, 64);
  CHECK_EQ(a.makapix_min_side, 32);
  CHECK(a.hostname() == "p64-desk-1");
  CHECK(a.timezone == "America/Sao_Paulo");
  CHECK((!a.encoders_enabled && a.encoders_swap && a.encoders_invert));
  Settings b;
  std::string error;
  CHECK(b.apply_json(a.to_json().c_str(), error));
  CHECK(b.to_json() == a.to_json());
}

TEST_CASE("settings: out-of-range numbers clamp, never wrap (the M4 bug)") {
  const Settings a = applied(R"({"display":{"brightness":999,"brightness_ceiling":-5,"gains":{"r":10,"g":300,"b":75},
    "boot_animation_ms":70000,"night":{"start_minutes":5000}},"show":{"auto_swap_seconds":2,"clock_overlay":{"border_opacity":0}},
    "clock":{"scale":9},"weather":{"refresh_minutes":1},"temperature":{"offset_temperature":-99},
    "stream":{"silence_ms":100},"inputs":{"tap_sensitivity":0},"storage":{"downloads_cap_mb":1},
    "makapix":{"refresh_seconds":1,"channel_cache_size":99999,"cache_retention_days":0}})");
  CHECK_EQ(a.brightness, 255);  // 999 would have wrapped to 231 as a uint8_t
  CHECK_EQ(a.brightness_ceiling, 1);
  CHECK_EQ(a.gain_r, 50);
  CHECK_EQ(a.gain_g, 100);
  CHECK_EQ(a.gain_b, 75);
  CHECK_EQ(a.boot_animation_ms, 7000);
  CHECK_EQ(a.boot_animation, "random");  // the default survives a document without it
  Settings named = a;
  std::string error;
  named.apply_json(R"({"display":{"boot_animation":"slide_cross"}})", error);
  CHECK_EQ(named.boot_animation, "slide_cross");
  CHECK(named.to_json().find("\"boot_animation\":\"slide_cross\"") != std::string::npos);
  CHECK_EQ(a.night.start_minutes, 24 * 60 - 1);
  CHECK_EQ(a.auto_swap_seconds, 5u);
  CHECK_EQ(a.clock.scale, 3);
  CHECK_EQ(a.clock_overlay.border_opacity, 1);  // 1..255: a border is never fully transparent
  CHECK_EQ(a.weather.refresh_minutes, 10);
  CHECK_EQ(a.temperature.offset_temperature, -10);
  CHECK_EQ(a.stream_silence_ms, 500u);
  CHECK_EQ(a.tap_sensitivity, 1);
  CHECK_EQ(a.makapix_refresh_seconds, 60u);
  CHECK_EQ(a.channel_cache_size, 4096);
  CHECK_EQ(a.cache_retention_days, 1);
}

TEST_CASE("settings: interlude gaps default to 30, 180 and never, and clamp to 0 or 5..1440 (ADR 0014)") {
  const Settings d;
  CHECK_EQ(d.interlude_clock, 30);
  CHECK_EQ(d.interlude_weather, 180);
  CHECK_EQ(d.interlude_temperature, 0);
  const Settings a = applied(R"({"widgets":{"interlude_minutes":{"clock":3,"weather":100000,"temperature":-4}}})");
  CHECK_EQ(a.interlude_clock, 5);        // below the floor: the floor, not never
  CHECK_EQ(a.interlude_weather, 1440);   // a day at most
  CHECK_EQ(a.interlude_temperature, 0);  // a negative number never wraps: it reads as never
  const Settings z = applied(R"({"widgets":{"interlude_minutes":{"clock":0}}})");
  CHECK_EQ(z.interlude_clock, 0);  // 0 = never
  // The old percent key is gone: it is ignored, the defaults stand.
  const Settings old = applied(R"({"widgets":{"interlude_percent":{"clock":100}}})");
  CHECK_EQ(old.interlude_clock, 30);
  CHECK(std::string(p64::system::clock_face_name(p64::system::ClockFace::Led)) == "led");
  CHECK(std::string(p64::system::clock_face_name(static_cast<p64::system::ClockFace>(200))) == "digital");
  CHECK(old.to_json().find("interlude_percent") == std::string::npos);
  CHECK(old.to_json().find("\"interlude_minutes\":{\"clock\":30,\"weather\":180,\"temperature\":0,\"air\":0}") != std::string::npos);
}

TEST_CASE("settings: the maximum artwork size snaps up to 32, 64, 128 or 256") {
  CHECK_EQ(applied(R"({"makapix":{"max_size":1}})").makapix_max_side, 32);
  CHECK_EQ(applied(R"({"makapix":{"max_size":33}})").makapix_max_side, 64);
  CHECK_EQ(applied(R"({"makapix":{"max_size":100}})").makapix_max_side, 128);
  CHECK_EQ(applied(R"({"makapix":{"max_size":129}})").makapix_max_side, 256);
  CHECK_EQ(applied(R"({"makapix":{"max_size":5000}})").makapix_max_side, 256);
}

TEST_CASE("settings: the minimum artwork size snaps up to 16, 32, 64 or 128 and defaults to 16") {
  CHECK_EQ(Settings().makapix_min_side, 16);
  CHECK(Settings().to_json().find("\"min_size\":16") != std::string::npos);
  CHECK_EQ(applied(R"({"makapix":{"min_size":0}})").makapix_min_side, 16);
  CHECK_EQ(applied(R"({"makapix":{"min_size":17}})").makapix_min_side, 32);
  CHECK_EQ(applied(R"({"makapix":{"min_size":33}})").makapix_min_side, 64);
  CHECK_EQ(applied(R"({"makapix":{"min_size":65}})").makapix_min_side, 128);
  CHECK_EQ(applied(R"({"makapix":{"min_size":5000}})").makapix_min_side, 128);
  CHECK_EQ(applied(R"({"makapix":{"min_size":128,"max_size":128}})").makapix_min_side, 128);  // equal is allowed
  CHECK_EQ(applied(R"({"makapix":{"min_size":100,"max_size":100}})").makapix_min_side, 128);  // both snap to 128
}

TEST_CASE("settings: a minimum artwork size above the maximum is refused and nothing changes") {
  Settings s;
  std::string error;
  const char *code = nullptr;
  REQUIRE(s.apply_json(R"({"makapix":{"min_size":64,"max_size":64},"display":{"brightness":100}})", error, &code));
  CHECK_EQ(s.brightness, 100);
  // The minimum alone, above the stored maximum.
  CHECK(!s.apply_json(R"({"makapix":{"min_size":128},"display":{"brightness":50}})", error, &code));
  CHECK(std::string(code) == "INVALID_SETTINGS");
  CHECK(error == "minimum artwork size 128 above the maximum 64");
  CHECK_EQ(s.makapix_min_side, 64);
  CHECK_EQ(s.makapix_max_side, 64);
  CHECK_EQ(s.brightness, 100);  // the rest of the refused document did not land either
  // The maximum alone, below the stored minimum; and both in one document.
  CHECK(!s.apply_json(R"({"makapix":{"max_size":32}})", error, &code));
  CHECK(std::string(code) == "INVALID_SETTINGS");
  CHECK(!s.apply_json(R"({"makapix":{"min_size":65,"max_size":64}})", error, &code));
  CHECK_EQ(s.makapix_min_side, 64);
  // Malformed JSON keeps its own code.
  CHECK(!s.apply_json("{not json", error, &code));
  CHECK(std::string(code) == "INVALID_JSON");
  // A conflicting pair in a stored document (hand-edited) is not refused by clamp: the
  // maximum wins.
  s.makapix_min_side = 128;
  s.makapix_max_side = 32;
  s.clamp();
  CHECK_EQ(s.makapix_min_side, 32);
}

TEST_CASE("settings: DDP listens by default, raw p64 UDP does not (p137)") {
  const Settings d;
  CHECK(d.ddp_enabled);
  CHECK_FALSE(d.raw_udp_enabled);
}

TEST_CASE("settings: the rotation defaults to 270 (p136)") {
  const Settings d;
  CHECK_EQ(d.rotation, 270);
  CHECK_FALSE(d.rotation_auto);
}

TEST_CASE("settings: invalid values fall back, unknown enum names leave the value alone") {
  const Settings a = applied(R"({"display":{"rotation":45,"panel_mode":"disco"},"show":{"main_state":"nap"},
    "weather":{"location_set":true,"latitude":123,"longitude":0},"network":{"device_name":"Bad Name!",
    "timezone":"","ntp_server":""},"storage":{"card_root":"relative"},"stream":{"ddp_port":0}})");
  CHECK_EQ(a.rotation, 270);
  CHECK(a.panel_mode == p64::system::PanelMode::Quality);
  CHECK(a.main_state == p64::system::MainState::AnimationShow);
  CHECK(!a.weather.location_set);
  CHECK(a.device_name.empty());
  CHECK(a.timezone == "UTC");
  CHECK(a.ntp_server == "pool.ntp.org");
  // The card root and the downloads cap were settings that did nothing (removed 2026-11-12,
  // decision D32): a document that still carries them is read, and they are not written back.
  CHECK(a.to_json().find("card_root") == std::string::npos);
  CHECK(a.to_json().find("downloads_cap_mb") == std::string::npos);
  CHECK_EQ(a.ddp_port, 4048);
  CHECK(applied(R"({"network":{"device_name":"-edge"}})").device_name.empty());
  CHECK(applied(R"({"network":{"device_name":"seventeen-chars-x"}})").device_name.empty());
}

TEST_CASE("settings: a partial document merges, bad JSON is refused") {
  Settings s;
  s.brightness = 40;
  std::string error;
  CHECK(s.apply_json(R"({"inputs":{"tap_sensitivity":7},"nonsense":{"x":1}})", error));
  CHECK_EQ(s.brightness, 40);  // untouched keys keep their value
  CHECK_EQ(s.tap_sensitivity, 7);
  CHECK(!s.apply_json("{not json", error));
  CHECK(error == "invalid JSON");
  CHECK(!s.apply_json("[1,2]", error));
  CHECK(error == "expected an object");
}


// --- F-02 (2026-11-11): a request body of 200 nested brackets overflowed the HTTP task's
// stack inside cJSON's recursive parser and rebooted the device.

std::string nested(int depth, const char *open = "[", const char *close = "]") {
  std::string s;
  for (int i = 0; i < depth; ++i) s += open;
  for (int i = 0; i < depth; ++i) s += close;
  return s;
}

TEST_CASE("json: nothing nests deeper than 16, whoever parses (F-02)") {
  cJSON *ok = cJSON_Parse(nested(16).c_str());
  CHECK(ok != nullptr);
  cJSON_Delete(ok);
  for (int depth : {17, 50, 200, 1000, 15000}) {
    CAPTURE(depth);
    CHECK(cJSON_Parse(nested(depth).c_str()) == nullptr);
    CHECK(cJSON_Parse(nested(depth, "{\"a\":", "}").c_str()) == nullptr);
  }
  // The settings document refuses it as any other unreadable body, and stays what it was.
  p64::system::Settings s;
  s.brightness = 77;
  std::string error;
  CHECK(!s.apply_json(nested(200).c_str(), error));
  CHECK(!s.apply_json(("{\"display\":" + nested(200) + "}").c_str(), error));
  CHECK_EQ(s.brightness, 77);
  // What the firmware itself writes is far inside the limit.
  CHECK(s.apply_json(s.to_json().c_str(), error));
}

// --- F-03 (2026-11-11): after a stack overflow the core dump's task name was raw bytes,
// and the status document that carried it was not valid UTF-8.

TEST_CASE("text: a field read back from memory becomes printable ASCII (F-03)") {
  using p64::system::printable_ascii;
  const char seen[16] = {'\xaa', '4', '\xce', '?', '\xa4', '\xb7', '\xc9', '?', '\x04', 0};  // as on the device
  CHECK(printable_ascii(seen, sizeof seen) == "?4???????");
  CHECK(printable_ascii("httpd", 16) == "httpd");
  const char full[4] = {'m', 'a', 'i', 'n'};  // no terminator: the size bounds it
  CHECK(printable_ascii(full, sizeof full) == "main");
  CHECK(printable_ascii("a\tb\x7f\"c", 16) == "a?b?\"c");
  CHECK(printable_ascii(nullptr, 16).empty());
  // Whatever the bytes, the result serialises to a document a strict parser accepts.
  char noise[16];
  for (int seed = 0; seed < 64; ++seed) {
    for (int i = 0; i < 16; ++i) noise[i] = static_cast<char>((seed * 131 + i * 71 + 7) & 0xFF);
    const std::string name = printable_ascii(noise, sizeof noise);
    for (char c : name) CHECK((c >= 0x20 && c <= 0x7E));
    cJSON *doc = cJSON_CreateObject();
    cJSON_AddStringToObject(doc, "task", name.c_str());
    char *text = cJSON_PrintUnformatted(doc);
    cJSON *back = cJSON_Parse(text);
    REQUIRE(back != nullptr);
    CHECK(name == cJSON_GetObjectItem(back, "task")->valuestring);
    cJSON_Delete(back);
    cJSON_free(text);
    cJSON_Delete(doc);
  }
}


// --- the API's strict reading (decision D28, 2026-11-11) ------------------------------

TEST_CASE("settings: the API refuses a wrong type and names the key; a stored document is read leniently") {
  using p64::system::Settings;
  Settings s;
  s.brightness = 77;
  std::string error;
  const char *code = "";
  struct Case {
    const char *json;
    const char *key;
  };
  const Case wrong[] = {
      {R"({"display":{"brightness":"bright"}})", "brightness"},
      {R"({"display":{"brightness":null}})", "brightness"},
      {R"({"display":{"mirror":1}})", "mirror"},
      {R"({"display":{"panel_mode":3}})", "panel_mode"},
      {R"({"display":{"panel_mode":"cinema"}})", "panel_mode"},
      {R"({"display":"x"})", "display"},
      {R"({"show":{"clock_overlay":{"font":7}}})", "font"},
      {R"({"display":{"night":[1,2]}})", "night"},
  };
  for (const Case &c : wrong) {
    CAPTURE(c.json);
    error.clear();
    CHECK(!s.apply_json(c.json, error, &code, true));
    CHECK(std::string(code) == "INVALID_SETTINGS");
    CHECK(error.find(c.key) == 0);  // the message starts with the key's name
    CHECK_EQ(s.brightness, 77);     // nothing of the document was applied
    // The same document from NVS (an older or newer firmware wrote it) is read, the
    // unusable key skipped: a device must never lose its settings to one odd value.
    Settings stored = s;
    CHECK(stored.apply_json(c.json, error));
  }
  // An unknown enum value says which ones exist.
  CHECK(!s.apply_json(R"({"display":{"panel_mode":"cinema"}})", error, &code, true));
  CHECK(error == "panel_mode: expected one of quality, photo");
  // A wrong key beside good ones refuses the whole document.
  CHECK(!s.apply_json(R"({"display":{"brightness":10,"mirror":"yes"}})", error, &code, true));
  CHECK_EQ(s.brightness, 77);
  // Unknown keys are ignored and numbers out of range clamped, strict or not.
  CHECK(s.apply_json(R"({"display":{"brightness":999,"no_such_key":true},"no_such_group":{"x":1}})", error, &code, true));
  CHECK_EQ(s.brightness, 255);
  // What the firmware writes passes its own strict reading.
  CHECK(s.apply_json(s.to_json().c_str(), error, &code, true));
}

TEST_CASE("storage: when a mounted card counts as failed (ADR 0018, D19)") {
  using p64::storage::FailLatch;
  FailLatch l;
  // Reads: three I/O errors in a row; a read that works clears the count.
  CHECK(!l.read_error());
  CHECK(!l.read_error());
  CHECK(!l.read_ok());
  CHECK(!l.read_error());
  CHECK(!l.read_error());
  CHECK(!l.tripped());
  CHECK(l.read_error());  // the third in a row trips it, and says so once
  CHECK(l.tripped());
  CHECK(!l.read_error());
  CHECK(!l.read_ok());
  CHECK(l.tripped());  // until the restart
  // Writes: a full card is not a failed card; any other write error is, at once.
  FailLatch w;
  CHECK(!w.write_error(true));
  CHECK(!w.tripped());
  CHECK(w.write_error(false));
  CHECK(w.tripped());
  CHECK(!w.write_error(false));
}

// --- large buffers (finding F-21) ---------------------------------------------------
// A whole artwork file is one buffer of up to 5 MB; the buffers that can exist at once
// exceed the PSRAM, and a failed allocation aborts. The rule grants one only while a
// reserve stays free, and bounds how a buffer of unknown final size grows.

TEST_CASE("big buffers: granted only while the reserve stays free (F-21)") {
  using namespace p64::system::big;
  const size_t MB = 1024 * 1024;
  // The device at rest has about 16 MB free: a 5 MB file fits, twice, and a third time.
  CHECK(admits(5 * MB, 16 * MB, 16 * MB));
  CHECK(admits(5 * MB, 11 * MB, 11 * MB));
  // The worst case of the finding: the window's 6 MB and one 5 MB buffer are held
  // (5 MB left); the next 5 MB buffer is refused, not attempted.
  CHECK(!admits(5 * MB, 5 * MB, 5 * MB));
  // Exactly the reserve left over is allowed; one byte less is not.
  CHECK(admits(5 * MB, 5 * MB + kReserve, 6 * MB));
  CHECK(!admits(5 * MB, 5 * MB + kReserve - 1, 6 * MB));
  // Free in total is not enough: the buffer is one block.
  CHECK(!admits(5 * MB, 12 * MB, 4 * MB));
  // Small buffers are not this rule's matter, whatever the heap says.
  CHECK(admits(kThreshold - 1, 0, 0));
  CHECK(!admits(kThreshold, 0, 0));
  // Nothing wraps around.
  CHECK(!admits(SIZE_MAX, 16 * MB, 16 * MB));
}

TEST_CASE("big buffers: a body of unknown length grows to its cap and no further (F-21)") {
  using namespace p64::system::big;
  const size_t MB = 1024 * 1024, cap = 5 * MB;
  CHECK_EQ(grown(0, 2048, cap), 16u * 1024);
  CHECK_EQ(grown(16 * 1024, 16 * 1024 + 2048, cap), 32u * 1024);
  // What the vector did on its own: 4 MB held, 8 MB asked for. Here: the cap.
  CHECK_EQ(grown(4 * MB, 4 * MB + 2048, cap), cap);
  // A small cap (a JSON answer of 64 KB at most) is honoured from the first step.
  CHECK_EQ(grown(0, 100, 4096), 4096u);
  // Never less than what is needed now.
  CHECK_EQ(grown(0, 40000, cap), 40000u);
  // A whole download, chunk by chunk: the capacity never passes the cap, the steps are
  // few, and old and new buffer together never pass twice the cap.
  size_t capacity = 0, size = 0, steps = 0;
  while (size < cap) {
    const size_t need = size + 2048 > cap ? cap : size + 2048;
    if (need > capacity) {
      const size_t next = grown(capacity, need, cap);
      CHECK(next >= need);
      CHECK(next <= cap);
      CHECK(capacity + next <= 2 * cap);
      capacity = next;
      ++steps;
    }
    size = need;
  }
  CHECK(steps <= 12);
}

}  // namespace
