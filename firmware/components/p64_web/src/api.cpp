#include <atomic>
#include <cinttypes>
#include <cstring>
#include <ctime>
#include <memory>
#include <vector>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_random.h"
#include "esp_timer.h"
#if CONFIG_HEAP_TASK_TRACKING
#include "esp_heap_task_info.h"
#endif
#if CONFIG_HEAP_TRACING_STANDALONE
#include "esp_heap_trace.h"
#endif
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "p64/content/memory_window.hpp"
#include "p64/content/provider.hpp"
#include "p64/decode/decoder.hpp"
#include "p64/gfx/fonts.hpp"
#include "p64/gfx/png_encode.hpp"
#include "p64/intro/intro.hpp"
#include "p64/net/clock.hpp"
#include "p64/net/fetch.hpp"
#include "p64/net/http_server.hpp"
#include "p64/net/tz.hpp"
#include "p64/net/wifi.hpp"
#include "p64/playback/artwork.hpp"
#include "p64/storage/card.hpp"
#include "p64/system/big_alloc.hpp"
#include "p64/system/event_bus.hpp"
#include "p64/system/log_ring.hpp"
#include "p64/system/reliability.hpp"
#include "p64/system/settings.hpp"
#include "p64/system/state_store.hpp"
#include "p64/system/test_hooks.hpp"
#include "esp_rom_sys.h"
#include "p64/web/web.hpp"
#include "p64/inputs/inputs.hpp"
#include "p64/ota/ota.hpp"
#include "p64/stream/stream.hpp"
#include "p64/widgets/widgets.hpp"

namespace p64::web {

constexpr int kApiVersion = 1;
Hooks g_hooks;

namespace files {
void register_routes();
}
namespace content {
void register_routes();
}  // namespace content
namespace makapix_routes {
void register_routes();
cJSON *makapix_status();
}  // namespace makapix_routes
namespace ws {
void register_routes();
void start();
void notify();
}  // namespace ws
namespace auth {
void register_routes();
bool gate(httpd_req_t *req);
}  // namespace auth
namespace ui {
void register_routes();
}  // namespace ui

namespace {

constexpr const char *TAG = "api";

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

}  // namespace

bool url_decode(const std::string &in, std::string &out, bool plus_as_space) {
  out.clear();
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (plus_as_space && in[i] == '+') {
      out += ' ';
    } else if (in[i] == '%') {
      if (i + 2 >= in.size()) return false;
      const int hi = hex_value(in[i + 1]), lo = hex_value(in[i + 2]);
      if (hi < 0 || lo < 0) return false;
      out += static_cast<char>(hi * 16 + lo);
      i += 2;
    } else {
      out += in[i];
    }
  }
  return true;
}

// --- helpers ------------------------------------------------------------------

esp_err_t reply_ok(httpd_req_t *req, cJSON *data) {
  cJSON *root = cJSON_CreateObject();
  cJSON_AddBoolToObject(root, "ok", true);
  if (data) {
    cJSON_AddItemToObject(root, "data", data);
  } else {
    cJSON_AddNullToObject(root, "data");
  }
  char *text = cJSON_PrintUnformatted(root);
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  const esp_err_t r = net::http::send(req, "200 OK", "application/json", text ? text : "{\"ok\":true}");
  cJSON_free(text);
  cJSON_Delete(root);
  return r;
}

esp_err_t reply_error(httpd_req_t *req, const char *status, const char *code, const std::string &message) {
  cJSON *root = cJSON_CreateObject();
  cJSON_AddBoolToObject(root, "ok", false);
  cJSON_AddStringToObject(root, "error", message.c_str());
  cJSON_AddStringToObject(root, "code", code);
  char *text = cJSON_PrintUnformatted(root);
  const esp_err_t r = net::http::send(req, status, "application/json", text ? text : "{\"ok\":false}");
  cJSON_free(text);
  cJSON_Delete(root);
  return r;
}

esp_err_t reply_no_card(httpd_req_t *req) {
  return reply_error(req, "409 Conflict", "NO_CARD", "this needs a microSD card, and the device is running without one");
}

esp_err_t reply_busy(httpd_req_t *req) {
  httpd_resp_set_hdr(req, "Retry-After", "1");
  return reply_error(req, "503 Service Unavailable", "BUSY", kBusyError);
}

bool query_param(httpd_req_t *req, const char *name, std::string &out) {
  const size_t len = httpd_req_get_url_query_len(req);
  if (len == 0) return false;
  std::string query(len + 1, '\0');
  if (httpd_req_get_url_query_str(req, query.data(), query.size()) != ESP_OK) return false;
  std::string value(1024, '\0');
  if (httpd_query_key_value(query.c_str(), name, value.data(), value.size()) != ESP_OK) return false;
  value.resize(std::strlen(value.c_str()));
  if (!url_decode(value, out, true)) out = value;
  return true;
}

cJSON *parse_body(httpd_req_t *req) {
  std::string body;
  if (!net::http::read_body(req, body, 32 * 1024)) {
    reply_error(req, "413 Payload Too Large", "PAYLOAD_TOO_LARGE", "body over 32 KB");
    return nullptr;
  }
  cJSON *json = cJSON_Parse(body.c_str());
  if (!json) {
    reply_error(req, "400 Bad Request", "INVALID_JSON", "the body is not valid JSON");
    return nullptr;
  }
  return json;
}

// --- status -------------------------------------------------------------------

// Bumped on the events after which the playset list, the built-ins' availability or the
// card folders may differ (a playset saved or deleted, pairing, the card, the files): the
// web UI refetches /api/v1/playsets and /api/v1/folders when the number moves.
static std::atomic<uint32_t> g_playsets_version{0};

cJSON *build_status() {
  cJSON *d = cJSON_CreateObject();
  cJSON_AddNumberToObject(d, "api_version", kApiVersion);
  const esp_app_desc_t *app = esp_app_get_description();
  cJSON *fw = cJSON_AddObjectToObject(d, "firmware");
  cJSON_AddStringToObject(fw, "version", app->version);
  cJSON_AddStringToObject(fw, "idf", app->idf_ver);
  cJSON_AddStringToObject(fw, "built", (std::string(app->date) + " " + app->time).c_str());
  cJSON_AddNumberToObject(d, "uptime_s", static_cast<double>(esp_timer_get_time() / 1000000));

  cJSON *heap = cJSON_AddObjectToObject(d, "heap");
  cJSON_AddNumberToObject(heap, "internal_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  cJSON_AddNumberToObject(heap, "internal_largest",
                          heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
  cJSON_AddNumberToObject(heap, "psram_free", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
  cJSON_AddNumberToObject(heap, "psram_largest", heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM));
  // Whole-file buffers given and refused since boot (system::big, finding F-21).
  const system::big::Stats big = system::big::stats();
  cJSON_AddNumberToObject(heap, "big_granted", big.granted);
  cJSON_AddNumberToObject(heap, "big_refused", big.refused);

  const net::wifi::Status w = net::wifi::status();
  cJSON *net = cJSON_AddObjectToObject(d, "network");
  cJSON_AddBoolToObject(net, "connected", w.connected);
  cJSON_AddBoolToObject(net, "setup_mode", w.setup_mode);
  cJSON_AddStringToObject(net, "ssid", w.ssid.c_str());
  cJSON_AddStringToObject(net, "ip", w.ip.c_str());
  cJSON_AddStringToObject(net, "gateway", w.gateway.c_str());
  cJSON_AddStringToObject(net, "netmask", w.netmask.c_str());
  cJSON_AddNumberToObject(net, "rssi", w.rssi);
  cJSON_AddStringToObject(net, "hostname", w.hostname.c_str());
  {
    const net::fetch::SlotStatus ts = net::fetch::tls_status();
    cJSON *tls = cJSON_AddObjectToObject(net, "tls_slot");
    cJSON_AddBoolToObject(tls, "held", ts.held);
    cJSON_AddStringToObject(tls, "holder", ts.holder);
    cJSON_AddNumberToObject(tls, "depth", ts.depth);
    cJSON_AddNumberToObject(tls, "waiters", ts.waiters);
    cJSON_AddNumberToObject(tls, "grants", ts.grants);
    cJSON_AddNumberToObject(tls, "waits", ts.waits);
    cJSON_AddNumberToObject(tls, "handoffs", ts.handoffs);
    cJSON_AddNumberToObject(tls, "max_wait_ms", ts.max_wait_ms);
  }

  cJSON *tm = cJSON_AddObjectToObject(d, "time");
  struct tm t;
  const bool synced = net::clock::local_time(t);
  const net::clock::Status cs = net::clock::status();
  cJSON_AddBoolToObject(tm, "synced", synced);
  cJSON_AddStringToObject(tm, "source", net::clock::source());
  if (synced) {
    char buf[32];
    std::strftime(buf, sizeof(buf), "%Y-%m-%dT%H:%M:%S", &t);
    cJSON_AddStringToObject(tm, "local", buf);
    cJSON_AddNumberToObject(tm, "last_sync_s", static_cast<double>(cs.last_sync_s));
  }
  if (cs.waiting_s >= 0) cJSON_AddNumberToObject(tm, "waiting_s", static_cast<double>(cs.waiting_s));
  cJSON_AddStringToObject(tm, "rule", net::clock::posix_rule().c_str());
  cJSON_AddNumberToObject(tm, "syncs", cs.syncs);
  cJSON_AddNumberToObject(tm, "rejected", cs.rejected);
  cJSON_AddNumberToObject(tm, "interval_s", cs.interval_s);
  cJSON *servers = cJSON_AddArrayToObject(tm, "servers");
  for (const net::clock::Server &sv : cs.servers) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "host", sv.host.c_str());
    cJSON_AddBoolToObject(o, "dhcp", sv.dhcp);
    cJSON_AddBoolToObject(o, "answered", (sv.reach & 1) != 0);
    cJSON_AddNumberToObject(o, "reach", sv.reach);
    cJSON_AddItemToArray(servers, o);
  }

  const storage::CardInfo c = storage::info();
  cJSON *card = cJSON_AddObjectToObject(d, "card");
  cJSON_AddBoolToObject(card, "mounted", c.mounted);
  cJSON_AddStringToObject(card, "name", c.card.c_str());
  cJSON_AddNumberToObject(card, "total_bytes", static_cast<double>(c.total));
  cJSON_AddNumberToObject(card, "free_bytes", static_cast<double>(c.free));
  cJSON_AddStringToObject(card, "error", c.error.c_str());
  cJSON_AddBoolToObject(card, "failed", c.failed);            // it stopped answering; until the restart
  cJSON_AddBoolToObject(card, "unformatted", c.unformatted);  // no FAT file system: POST /api/v1/files/format takes it

  // The storage mode (ADR 0018) and the memory window's figures.
  cJSON *sto = cJSON_AddObjectToObject(d, "storage");
  cJSON_AddStringToObject(sto, "mode", c.mounted ? "card" : "cardless");
  {
    const ::p64::content::MemoryWindow::Stats mw = ::p64::content::memory_window().stats();
    cJSON *win = cJSON_AddObjectToObject(sto, "window");
    cJSON_AddNumberToObject(win, "files", static_cast<double>(mw.files));
    cJSON_AddNumberToObject(win, "bytes", static_cast<double>(mw.bytes));
    cJSON_AddNumberToObject(win, "capacity_files", static_cast<double>(mw.capacity_files));
    cJSON_AddNumberToObject(win, "capacity_bytes", static_cast<double>(mw.capacity_bytes));
    cJSON_AddBoolToObject(win, "filled", mw.filled);
    cJSON_AddNumberToObject(win, "stored", mw.stored);
    cJSON_AddNumberToObject(win, "evictions", mw.evictions);
    cJSON_AddNumberToObject(win, "refused", mw.refused);
    cJSON_AddNumberToObject(win, "renewals", mw.renewals);
    cJSON_AddNumberToObject(win, "hits", mw.hits);
    cJSON_AddNumberToObject(win, "misses", mw.misses);
  }

  if (g_hooks.display && g_hooks.display()) {
    const display::Display::Health h = g_hooks.display()->health();
    cJSON *panel = cJSON_AddObjectToObject(d, "panel");
    cJSON_AddStringToObject(panel, "mode", display::mode_name(h.mode));
    cJSON_AddNumberToObject(panel, "refresh_hz", h.refresh_hz);
    cJSON_AddNumberToObject(panel, "bit_depth", h.bit_depth);
    cJSON_AddNumberToObject(panel, "transition_bit", h.transition_bit);
    cJSON_AddNumberToObject(panel, "dma_priority", h.dma_priority);
    cJSON_AddNumberToObject(panel, "frames", h.frames);
    cJSON_AddNumberToObject(panel, "late_flips", h.late_flips);
    cJSON_AddNumberToObject(panel, "timeouts", h.timeouts);
    cJSON_AddBoolToObject(panel, "stalled", h.stalled);
    cJSON_AddNumberToObject(panel, "restarts", h.restarts);
    cJSON_AddBoolToObject(panel, "dma_sync", h.dma_sync);
    cJSON_AddBoolToObject(panel, "dma_moving", h.dma_moving);
    cJSON_AddNumberToObject(panel, "brightness", g_hooks.display()->brightness());
    cJSON_AddNumberToObject(panel, "light", h.light);          // share of the full light (spec 3.2)
    cJSON_AddNumberToObject(panel, "oe_level", h.oe_level);    // the driver's output-enable level
    cJSON_AddNumberToObject(panel, "lut_scale", h.lut_scale);  // the software dimming below the floor
    cJSON_AddNumberToObject(panel, "rotation", static_cast<int>(g_hooks.display()->rotation()));
    cJSON_AddBoolToObject(panel, "mirror", g_hooks.display()->mirror());
    cJSON_AddBoolToObject(panel, "night_active", g_hooks.night_active ? g_hooks.night_active() : false);
  }
  if (g_hooks.playback_status) cJSON_AddItemToObject(d, "playback", g_hooks.playback_status());
  cJSON_AddItemToObject(d, "makapix", makapix_routes::makapix_status());
  cJSON_AddItemToObject(d, "providers", p64::content::providers::status_json());  // ADR 0012
  {
    const widgets::Reading r = widgets::sensor();
    cJSON *sn = cJSON_AddObjectToObject(d, "sensor");
    cJSON_AddBoolToObject(sn, "valid", r.valid);
    cJSON_AddNumberToObject(sn, "temperature_c", r.temperature_c);
    cJSON_AddNumberToObject(sn, "humidity", r.humidity);
    cJSON_AddNumberToObject(sn, "trend_c_per_hour", r.trend_c_per_hour);
    cJSON_AddItemToObject(d, "weather", widgets::weather_json());
    cJSON_AddItemToObject(d, "air", widgets::air_json());
  }
  cJSON_AddItemToObject(d, "stream", stream::status_json());
  cJSON_AddItemToObject(d, "reliability", system::reliability::json());
  cJSON_AddStringToObject(d, "update_state", ota::state_name(ota::status().state));
  cJSON_AddNumberToObject(d, "playsets_version", g_playsets_version.load());
  // Flash writes of the settings since boot: a burst of changes must cost one (decision D30).
  cJSON_AddNumberToObject(d, "settings_nvs_writes", system::settings_nvs_writes());
#ifdef CONFIG_P64_TEST_HOOKS
  cJSON_AddBoolToObject(d, "test_hooks", true);  // a test build can never pass for a release
#endif
  {
    cJSON *in = cJSON_AddObjectToObject(d, "inputs");
    cJSON_AddBoolToObject(in, "imu_present", inputs::imu_present());
    cJSON_AddBoolToObject(in, "auto_rotation_resolved", inputs::auto_rotation_resolved());
    cJSON_AddNumberToObject(in, "auto_rotation", inputs::auto_rotation());
    cJSON_AddBoolToObject(in, "calibrated", inputs::calibrated());
    cJSON_AddNumberToObject(in, "encoders_present", inputs::encoders_present());
  }
  return d;
}

namespace {

esp_err_t status_handler(httpd_req_t *req) { return reply_ok(req, build_status()); }

esp_err_t settings_get(httpd_req_t *req) {
  const std::string json = system::settings().to_json();
  cJSON *data = cJSON_Parse(json.c_str());
  return reply_ok(req, data);
}

esp_err_t settings_put(httpd_req_t *req) {
  std::string body;
  if (!net::http::read_body(req, body, 32 * 1024)) return reply_error(req, "413 Payload Too Large", "PAYLOAD_TOO_LARGE", "body over 32 KB");
  std::string error;
  {  // display.boot_animation names an intro animation or "random" (p101); the model stores any string
    cJSON *root = cJSON_Parse(body.c_str());
    const cJSON *display = root ? cJSON_GetObjectItemCaseSensitive(root, "display") : nullptr;
    const cJSON *ba = display ? cJSON_GetObjectItemCaseSensitive(display, "boot_animation") : nullptr;
    const bool bad = ba && (!cJSON_IsString(ba) || (std::strcmp(ba->valuestring, "random") != 0 && intro::find(ba->valuestring) < 0));
    cJSON_Delete(root);
    if (bad) {
      return reply_error(req, "400 Bad Request", "INVALID_SETTINGS",
                         "display.boot_animation must be \"random\" or an animation name (GET /api/v1/boot_animations)");
    }
  }
  const system::Settings before = system::settings();
  bool parsed = true;
  const char *code = "INVALID_JSON";
  const bool saved =
      system::settings_update([&](system::Settings &s) { parsed = s.apply_json(body.c_str(), error, &code, true); });
  if (!parsed) return reply_error(req, "400 Bad Request", code, error);
  if (!saved) return reply_error(req, "500 Internal Server Error", "SAVE_FAILED", "settings could not be stored");
  const system::Settings after = system::settings();
  if (after.panel_mode != before.panel_mode && g_hooks.request_mode) {
    g_hooks.request_mode(static_cast<display::Mode>(after.panel_mode));  // the same values (settings.hpp)
  }
  ws::notify();
  return reply_ok(req, cJSON_Parse(after.to_json().c_str()));
}

esp_err_t action_next(httpd_req_t *req) {
  if (g_hooks.next && !g_hooks.next()) return reply_busy(req);
  cJSON *d = cJSON_CreateObject();
  cJSON_AddStringToObject(d, "action", "next");
  return reply_ok(req, d);
}

esp_err_t action_play(httpd_req_t *req) {
  cJSON *body = parse_body(req);
  if (!body) return ESP_OK;
  const cJSON *p = cJSON_GetObjectItemCaseSensitive(body, "path");
  const cJSON *post = cJSON_GetObjectItemCaseSensitive(body, "post");
  const cJSON *url = cJSON_GetObjectItemCaseSensitive(body, "url");
  std::string rel = (p && cJSON_IsString(p) && p->valuestring) ? p->valuestring : "";
  const std::string post_ref = (post && cJSON_IsString(post) && post->valuestring) ? post->valuestring : "";
  const std::string url_ref = (url && cJSON_IsString(url) && url->valuestring) ? url->valuestring : "";
  cJSON_Delete(body);
  std::string abs, error;
  if (!post_ref.empty()) {
    if (!g_hooks.play_post) return reply_error(req, "501 Not Implemented", "NOT_SUPPORTED", "no Makapix");
    if (!g_hooks.play_post(post_ref, error)) return reply_error(req, "422 Unprocessable Entity", "REJECTED", error);
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "post", post_ref.c_str());
    cJSON_AddBoolToObject(d, "queued", true);
    return reply_ok(req, d);
  }
  if (!url_ref.empty()) {
    // A provider's own link first (a post page, say); the plain download otherwise.
    std::string provider;
    const p64::content::Provider::PlayUrl claimed = p64::content::providers::play_url(url_ref, error, provider);
    if (claimed == p64::content::Provider::PlayUrl::Rejected) return reply_error(req, "422 Unprocessable Entity", "REJECTED", error);
    if (claimed == p64::content::Provider::PlayUrl::NotMine) {
      if (!g_hooks.play_url) return reply_error(req, "501 Not Implemented", "NOT_SUPPORTED", "no downloads");
      if (!g_hooks.play_url(url_ref, error)) return reply_error(req, "422 Unprocessable Entity", "REJECTED", error);
    }
    cJSON *d = cJSON_CreateObject();
    cJSON_AddStringToObject(d, "url", url_ref.c_str());
    cJSON_AddBoolToObject(d, "queued", true);
    if (!provider.empty()) cJSON_AddStringToObject(d, "provider", provider.c_str());
    return reply_ok(req, d);
  }
  if (rel.empty() || !storage::resolve(rel, abs, error)) return reply_error(req, "400 Bad Request", "INVALID_PATH", "path, post or url required");
  if (!storage::mounted()) return reply_no_card(req);
  if (!g_hooks.play_file) return reply_error(req, "501 Not Implemented", "NOT_SUPPORTED", "no player");
  if (!g_hooks.play_file(abs, error)) {
    return error == kBusyError ? reply_busy(req) : reply_error(req, "422 Unprocessable Entity", "REJECTED", error);
  }
  cJSON *d = cJSON_CreateObject();
  cJSON_AddStringToObject(d, "path", rel.c_str());
  return reply_ok(req, d);
}

void reboot_task(void *) {
  vTaskDelay(pdMS_TO_TICKS(300));
  esp_restart();
}

esp_err_t action_reboot(httpd_req_t *req) {
  cJSON *d = cJSON_CreateObject();
  cJSON_AddBoolToObject(d, "rebooting", true);
  const esp_err_t r = reply_ok(req, d);
  xTaskCreate(reboot_task, "reboot", 2048, nullptr, 5, nullptr);
  return r;
}

// Factory reset (spec 15.4): the body must carry {"confirm": "ERASE"}; answers, then
// erases and reboots from a helper task so the response leaves first.
void factory_reset_task(void *) {
  vTaskDelay(pdMS_TO_TICKS(300));
  if (g_hooks.factory_reset) g_hooks.factory_reset();
  vTaskDelete(nullptr);
}

esp_err_t action_factory_reset(httpd_req_t *req) {
  cJSON *body = parse_body(req);
  if (!body) return ESP_OK;
  const cJSON *c = cJSON_GetObjectItemCaseSensitive(body, "confirm");
  const bool confirmed = c && cJSON_IsString(c) && std::strcmp(c->valuestring, "ERASE") == 0;
  cJSON_Delete(body);
  if (!confirmed) return reply_error(req, "400 Bad Request", "NOT_CONFIRMED", "send {\"confirm\":\"ERASE\"}");
  if (!g_hooks.factory_reset) return reply_error(req, "501 Not Implemented", "UNSUPPORTED", "no factory reset hook");
  cJSON *d = cJSON_CreateObject();
  cJSON_AddBoolToObject(d, "erasing", true);
  const esp_err_t r = reply_ok(req, d);
  xTaskCreate(factory_reset_task, "factory", 4096, nullptr, 5, nullptr);
  return r;
}

esp_err_t diag_imu(httpd_req_t *req) { return reply_ok(req, inputs::imu_json()); }
// ?scan=1 also lists every address that answers on the external bus (a board on the
// wrong address after a jumper mistake shows up here).
esp_err_t diag_encoders(httpd_req_t *req) {
  char query[32] = {};
  httpd_req_get_url_query_str(req, query, sizeof(query));
  char v[4] = {};
  const bool scan = httpd_query_key_value(query, "scan", v, sizeof(v)) == ESP_OK && v[0] == '1';
  return reply_ok(req, inputs::encoders_json(scan));
}

// A turn of the brightness knob by hand of the API: {"detents": N} (positive = up),
// through the same hook the encoder poller calls (p095). 501 without the hook.
esp_err_t diag_encoders_turn(httpd_req_t *req) {
  cJSON *body = parse_body(req);
  if (!body) return ESP_OK;
  const cJSON *n = cJSON_GetObjectItemCaseSensitive(body, "detents");
  const int detents = cJSON_IsNumber(n) ? n->valueint : 0;
  cJSON_Delete(body);
  if (detents == 0 || detents < -100 || detents > 100) return reply_error(req, "400 Bad Request", "INVALID_DETENTS", "detents must be -100..100, not 0");
  if (!g_hooks.brightness_knob) return reply_error(req, "501 Not Implemented", "NO_KNOB", "no brightness knob hook");
  g_hooks.brightness_knob(detents);
  cJSON *d = cJSON_CreateObject();
  cJSON_AddNumberToObject(d, "detents", detents);
  return reply_ok(req, d);
}

// "The panel is upright now": {"rotation": 0|90|180|270} (default: the current display
// rotation) becomes the reference for auto-rotation.
esp_err_t action_calibrate_upright(httpd_req_t *req) {
  int rotation = g_hooks.display && g_hooks.display() ? static_cast<int>(g_hooks.display()->rotation()) : 0;
  if (req->content_len > 0) {
    cJSON *body = parse_body(req);
    if (!body) return ESP_OK;
    const cJSON *r = cJSON_GetObjectItemCaseSensitive(body, "rotation");
    if (r && cJSON_IsNumber(r)) rotation = r->valueint;
    cJSON_Delete(body);
  }
  if (!gfx::valid_rotation(rotation)) return reply_error(req, "400 Bad Request", "INVALID_ARG", "rotation 0, 90, 180 or 270");
  if (!inputs::calibrate_upright(static_cast<uint16_t>(rotation))) return reply_error(req, "503 Service Unavailable", "NO_IMU", "no IMU reading yet");
  return reply_ok(req, inputs::imu_json());
}

// Updates (spec 15.2).
esp_err_t update_get(httpd_req_t *req) { return reply_ok(req, ota::status_json()); }

esp_err_t update_check(httpd_req_t *req) {
  if (!ota::check_now()) return reply_error(req, "409 Conflict", "BUSY", "a check or install is running");
  return reply_ok(req, ota::status_json());
}

// {"url": "...", "sha256": "<64 hex>"} installs from any URL; an empty body installs the
// available release (its published checksum is verified).
esp_err_t update_install(httpd_req_t *req) {
  std::string url, sha;
  if (req->content_len > 0) {
    cJSON *body = parse_body(req);
    if (!body) return ESP_OK;
    const cJSON *u = cJSON_GetObjectItemCaseSensitive(body, "url");
    const cJSON *s = cJSON_GetObjectItemCaseSensitive(body, "sha256");
    if (u && cJSON_IsString(u)) url = u->valuestring;
    if (s && cJSON_IsString(s)) sha = s->valuestring;
    cJSON_Delete(body);
  }
  if (!url.empty() && sha.size() != 64) return reply_error(req, "400 Bad Request", "INVALID_ARG", "an install from a URL needs its sha256 (64 hex digits)");
  if (!ota::install(url, sha)) return reply_error(req, "409 Conflict", "BUSY", "nothing available to install, or a job is running");
  return reply_ok(req, ota::status_json());
}

esp_err_t update_rollback(httpd_req_t *req) {
  std::string error;
  if (!ota::rollback(error)) return reply_error(req, "409 Conflict", "NO_ROLLBACK", error);
  cJSON *d = cJSON_CreateObject();
  cJSON_AddBoolToObject(d, "rebooting", true);
  const esp_err_t r = reply_ok(req, d);
  xTaskCreate(reboot_task, "reboot", 2048, nullptr, 5, nullptr);
  return r;
}

esp_err_t diag_coredump_erase(httpd_req_t *req) {
  cJSON *d = cJSON_CreateObject();
  cJSON_AddBoolToObject(d, "erased", system::reliability::erase_coredump());
  return reply_ok(req, d);
}

esp_err_t frame_png(httpd_req_t *req) {
  auto frame = std::make_unique<gfx::Frame>();
  if (!g_hooks.snapshot || !g_hooks.snapshot(*frame)) return reply_error(req, "503 Service Unavailable", "NO_FRAME", "nothing presented yet");
  const std::vector<uint8_t> png = gfx::encode_png_rgb(frame->data(), gfx::Frame::width(), gfx::Frame::height());
  httpd_resp_set_type(req, "image/png");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(png.data()), png.size());
}

esp_err_t frame_raw(httpd_req_t *req) {
  auto frame = std::make_unique<gfx::Frame>();
  if (!g_hooks.snapshot || !g_hooks.snapshot(*frame)) return reply_error(req, "503 Service Unavailable", "NO_FRAME", "nothing presented yet");
  httpd_resp_set_type(req, "application/octet-stream");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, reinterpret_cast<const char *>(frame->data()), gfx::Frame::bytes());
}

esp_err_t wifi_scan(httpd_req_t *req) {
  cJSON *arr = cJSON_CreateArray();
  for (const net::wifi::ScanEntry &e : net::wifi::scan()) {
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "ssid", e.ssid.c_str());
    cJSON_AddNumberToObject(o, "rssi", e.rssi);
    cJSON_AddBoolToObject(o, "secure", e.secure);
    cJSON_AddItemToArray(arr, o);
  }
  return reply_ok(req, arr);
}

struct WifiChange {
  bool erase;
  std::string ssid, password;
};

void wifi_change_task(void *arg) {
  auto *c = static_cast<WifiChange *>(arg);
  vTaskDelay(pdMS_TO_TICKS(500));
  if (c->erase) {
    net::wifi::erase_credentials();
  } else {
    net::wifi::save_credentials(c->ssid, c->password);
  }
  delete c;
  vTaskDelete(nullptr);
}

esp_err_t wifi_set(httpd_req_t *req) {
  cJSON *body = parse_body(req);
  if (!body) return ESP_OK;
  const cJSON *s = cJSON_GetObjectItemCaseSensitive(body, "ssid");
  const cJSON *p = cJSON_GetObjectItemCaseSensitive(body, "password");
  const std::string ssid = (s && cJSON_IsString(s) && s->valuestring) ? s->valuestring : "";
  const std::string password = (p && cJSON_IsString(p) && p->valuestring) ? p->valuestring : "";
  cJSON_Delete(body);
  if (ssid.empty() || ssid.size() > 32 || password.size() > 64) return reply_error(req, "400 Bad Request", "INVALID_ARG", "ssid (1-32) and password (0-64) required");
  cJSON *d = cJSON_CreateObject();
  cJSON_AddStringToObject(d, "ssid", ssid.c_str());
  cJSON_AddBoolToObject(d, "connecting", true);
  const esp_err_t r = reply_ok(req, d);
  xTaskCreatePinnedToCore(wifi_change_task, "wifi_change", 4096, new WifiChange{false, ssid, password}, 5, nullptr, 0);
  return r;
}

esp_err_t wifi_erase(httpd_req_t *req) {
  cJSON *d = cJSON_CreateObject();
  cJSON_AddBoolToObject(d, "erasing", true);
  const esp_err_t r = reply_ok(req, d);
  xTaskCreatePinnedToCore(wifi_change_task, "wifi_change", 4096, new WifiChange{true, "", ""}, 5, nullptr, 0);
  return r;
}

esp_err_t timezones(httpd_req_t *req) {
  // Streamed as a plain JSON array: 519 names would be a large cJSON tree.
  httpd_resp_set_type(req, "application/json");
  httpd_resp_set_hdr(req, "Cache-Control", "max-age=86400");
  std::string chunk = "[";
  for (size_t i = 0; i < net::tz::count(); ++i) {
    chunk += (i ? ",\"" : "\"");
    chunk += net::tz::name_at(i);
    chunk += "\"";
    if (chunk.size() > 3000) {
      httpd_resp_send_chunk(req, chunk.c_str(), chunk.size());
      chunk.clear();
    }
  }
  chunk += "]";
  httpd_resp_send_chunk(req, chunk.c_str(), chunk.size());
  return httpd_resp_send_chunk(req, nullptr, 0);
}

esp_err_t fonts(httpd_req_t *req) {
  // The bundled fonts, in table order (the first is the default); the web UI builds both
  // font menus from it, the overlay's from those marked `overlay`.
  cJSON *list = cJSON_CreateArray();
  for (size_t i = 0; i < gfx::fonts::kFontCount; ++i) {
    const gfx::fonts::Font &f = *gfx::fonts::kFonts[i];
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", f.name);
    cJSON_AddStringToObject(o, "label", f.label);
    cJSON_AddNumberToObject(o, "size", f.size);
    cJSON_AddBoolToObject(o, "overlay", f.overlay);
    cJSON_AddItemToArray(list, o);
  }
  return reply_ok(req, list);
}

esp_err_t diag_log(httpd_req_t *req) {
  std::string bytes_s;
  size_t bytes = 16 * 1024;
  if (query_param(req, "bytes", bytes_s)) bytes = static_cast<size_t>(std::strtoul(bytes_s.c_str(), nullptr, 10));
  const std::string text = system::logring::tail(std::min<size_t>(bytes, 64 * 1024));
  httpd_resp_set_type(req, "text/plain; charset=utf-8");
  httpd_resp_set_hdr(req, "Cache-Control", "no-store");
  return httpd_resp_send(req, text.c_str(), text.size());
}

esp_err_t diag_dma(httpd_req_t *req) {
  cJSON *body = parse_body(req);
  if (!body) return ESP_OK;
  const cJSON *p = cJSON_GetObjectItemCaseSensitive(body, "priority");
  const int priority = (p && cJSON_IsNumber(p)) ? p->valueint : -1;
  cJSON_Delete(body);
  if (priority < 0 || priority > 5 || !g_hooks.display || !g_hooks.display()) return reply_error(req, "400 Bad Request", "INVALID_ARG", "priority 0..5");
  if (!g_hooks.display()->set_dma_priority(priority)) return reply_error(req, "500 Internal Server Error", "FAILED", "driver refused");
  cJSON *d = cJSON_CreateObject();
  cJSON_AddNumberToObject(d, "priority", priority);
  return reply_ok(req, d);
}

// Memory: every heap region and every task's stack headroom (needs the FreeRTOS trace
// facility, on in sdkconfig.defaults).
esp_err_t diag_memory(httpd_req_t *req) {
  cJSON *d = cJSON_CreateObject();
  cJSON *heaps = cJSON_AddObjectToObject(d, "heap");
  const struct {
    const char *name;
    uint32_t caps;
  } regions[] = {{"internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT}, {"dma", MALLOC_CAP_DMA}, {"psram", MALLOC_CAP_SPIRAM}};
  for (const auto &r : regions) {
    multi_heap_info_t info;
    heap_caps_get_info(&info, r.caps);
    cJSON *o = cJSON_AddObjectToObject(heaps, r.name);
    cJSON_AddNumberToObject(o, "free", info.total_free_bytes);
    cJSON_AddNumberToObject(o, "allocated", info.total_allocated_bytes);
    cJSON_AddNumberToObject(o, "largest_free", info.largest_free_block);
    cJSON_AddNumberToObject(o, "minimum_free", info.minimum_free_bytes);
  }
  cJSON *tasks = cJSON_AddArrayToObject(d, "tasks");
#if configUSE_TRACE_FACILITY
  const UBaseType_t count = uxTaskGetNumberOfTasks();
  std::vector<TaskStatus_t> status(count + 4);
  configRUN_TIME_COUNTER_TYPE total_run_time = 0;
  const UBaseType_t got = uxTaskGetSystemState(status.data(), status.size(), &total_run_time);
  cJSON_AddNumberToObject(d, "total_run_time", static_cast<double>(total_run_time));
  cJSON_AddNumberToObject(d, "uptime_us", static_cast<double>(esp_timer_get_time()));
  for (UBaseType_t i = 0; i < got; ++i) {
    cJSON *t = cJSON_CreateObject();
    cJSON_AddStringToObject(t, "name", status[i].pcTaskName);
    cJSON_AddNumberToObject(t, "priority", status[i].uxCurrentPriority);
    cJSON_AddNumberToObject(t, "stack_free", status[i].usStackHighWaterMark);
    cJSON_AddNumberToObject(t, "core", static_cast<int>(xTaskGetCoreID(status[i].xHandle)));
    cJSON_AddNumberToObject(t, "run_time", static_cast<double>(status[i].ulRunTimeCounter));
    cJSON_AddItemToArray(tasks, t);
  }
#endif
#if CONFIG_HEAP_TASK_TRACKING
  // Review instrumentation: which task allocated how much of each heap (blocks of tasks
  // that no longer exist, and allocations made before the scheduler ran, show as handles).
  {
    static heap_task_totals_t totals[48];
    static heap_task_block_t blocks[1];
    size_t num_totals = 0;
    heap_task_info_params_t params = {};
    params.caps[0] = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    params.mask[0] = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
    params.caps[1] = MALLOC_CAP_SPIRAM;
    params.mask[1] = MALLOC_CAP_SPIRAM;
    params.tasks = nullptr;
    params.num_tasks = 0;
    params.totals = totals;
    params.num_totals = &num_totals;
    params.max_totals = sizeof(totals) / sizeof(totals[0]);
    params.blocks = blocks;
    params.max_blocks = 0;
    heap_caps_get_per_task_info(&params);
    cJSON *owners = cJSON_AddArrayToObject(d, "heap_by_task");
    for (size_t i = 0; i < num_totals; ++i) {
      cJSON *o = cJSON_CreateObject();
      const char *name = nullptr;
      if (totals[i].task) {
        for (UBaseType_t k = 0; k < got; ++k)
          if (status[k].xHandle == totals[i].task) name = status[k].pcTaskName;
      }
      char handle[24];
      snprintf(handle, sizeof handle, "%p", static_cast<void *>(totals[i].task));
      cJSON_AddStringToObject(o, "task", name ? name : (totals[i].task ? handle : "(pre-scheduler/ISR)"));
      cJSON_AddNumberToObject(o, "internal_bytes", totals[i].size[0]);
      cJSON_AddNumberToObject(o, "internal_blocks", totals[i].count[0]);
      cJSON_AddNumberToObject(o, "psram_bytes", totals[i].size[1]);
      cJSON_AddNumberToObject(o, "psram_blocks", totals[i].count[1]);
      cJSON_AddItemToArray(owners, o);
    }
  }
#endif
  return reply_ok(req, d);
}

// The decode benchmark (spec 4.4): decodes and scales every frame of a file for up to
// `loops` loops or 600 frames and reports the per-frame time. Runs on the HTTP task.
// The intro animations (p101): the registry's names, the boot_animation setting and the
// cadence, for the web UI's menu.
esp_err_t boot_animations(httpd_req_t *req) {
  cJSON *d = cJSON_CreateObject();
  cJSON *names = cJSON_AddArrayToObject(d, "names");
  for (int i = 0; i < intro::count(); ++i) cJSON_AddItemToArray(names, cJSON_CreateString(intro::name(i)));
  cJSON_AddStringToObject(d, "setting", system::settings().boot_animation.c_str());
  cJSON_AddNumberToObject(d, "frame_ms", intro::kFrameMs);
  cJSON_AddNumberToObject(d, "hold_from", intro::kHoldFrom);
  return reply_ok(req, d);
}

// An intro animation on the panel now, for one slot of the Animation show (p101):
// `{"name": "<name>" | "random"}`; 400 for an unknown name, 409 outside the show.
esp_err_t action_boot_animation(httpd_req_t *req) {
  cJSON *body = parse_body(req);
  if (!body) return ESP_OK;
  const cJSON *n = cJSON_GetObjectItemCaseSensitive(body, "name");
  std::string name = cJSON_IsString(n) ? n->valuestring : "random";
  cJSON_Delete(body);
  if (name != "random" && intro::find(name.c_str()) < 0) {
    return reply_error(req, "400 Bad Request", "INVALID_ARG", "unknown animation name (GET /api/v1/boot_animations lists them)");
  }
  if (!g_hooks.play_intro) return reply_error(req, "501 Not Implemented", "NOT_SUPPORTED", "no show");
  std::string error;
  if (!g_hooks.play_intro(name, error)) {
    return error == kBusyError ? reply_busy(req) : reply_error(req, "409 Conflict", "NOT_NOW", error);
  }
  cJSON *d = cJSON_CreateObject();
  cJSON_AddStringToObject(d, "action", "boot_animation");
  cJSON_AddStringToObject(d, "name", name.c_str());
  return reply_ok(req, d);
}

// Every intro animation rendered off-screen, `samples` frames spread over its window,
// timed (p101): the render time has to leave the 8 ms panel copy room inside the 20 ms
// frame. Runs on the HTTP task (core 0; the same CPU speed as core 1, with Wi-Fi's
// interrupts on top, so the maximum is a pessimistic figure).
esp_err_t diag_intro_bench(httpd_req_t *req) {
  constexpr int kSamples = 40;
  void *mem = heap_caps_malloc(sizeof(gfx::Frame) + intro::kScratchBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!mem) return reply_error(req, "503 Service Unavailable", "NO_MEMORY", "no PSRAM for the frame");
  auto *frame = new (mem) gfx::Frame();
  intro::Context ctx;
  ctx.seed = esp_random();
  ctx.background = system::settings().background;
  ctx.scratch = static_cast<uint8_t *>(mem) + sizeof(gfx::Frame);
  cJSON *d = cJSON_CreateObject();
  cJSON *list = cJSON_AddArrayToObject(d, "animations");
  for (int i = 0; i < intro::count(); ++i) {
    int64_t total = 0, worst = 0, best = -1;
    for (int k = 0; k < kSamples; ++k) {
      const float t = intro::kHoldFrom * (k + 0.5f) / kSamples;
      const int64_t t0 = esp_timer_get_time();
      intro::render(i, *frame, ctx, t);
      const int64_t dt = esp_timer_get_time() - t0;
      total += dt;
      worst = std::max(worst, dt);
      best = best < 0 ? dt : std::min(best, dt);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "name", intro::name(i));
    cJSON_AddNumberToObject(o, "min_us", static_cast<double>(best));
    cJSON_AddNumberToObject(o, "avg_us", static_cast<double>(total / kSamples));
    cJSON_AddNumberToObject(o, "max_us", static_cast<double>(worst));
    cJSON_AddItemToArray(list, o);
  }
  cJSON_AddNumberToObject(d, "samples", kSamples);
  cJSON_AddNumberToObject(d, "frame_ms", intro::kFrameMs);
  frame->~Frame();
  heap_caps_free(mem);
  return reply_ok(req, d);
}

esp_err_t diag_bench(httpd_req_t *req) {
  std::string rel, loops_s;
  if (!query_param(req, "path", rel)) return reply_error(req, "400 Bad Request", "INVALID_ARG", "path required");
  int loops = 2;
  if (query_param(req, "loops", loops_s)) loops = std::max(1, std::min(10, std::atoi(loops_s.c_str())));
  std::string abs, error;
  if (!storage::resolve(rel, abs, error)) return reply_error(req, "400 Bad Request", "INVALID_PATH", error);
  std::vector<uint8_t> bytes;
  if (!storage::read_file(abs, bytes, playback::kMaxFileBytes, error)) return reply_error(req, "404 Not Found", "NOT_FOUND", error);
  auto art = std::make_unique<playback::Artwork>();
  if (!art->open(std::move(bytes), rel, gfx::kBlack, error)) return reply_error(req, "422 Unprocessable Entity", "REJECTED", error);
  auto frame = std::make_unique<gfx::Frame>();
  uint32_t frames = 0, delay_total = 0;
  int64_t total_us = 0, max_us = 0, first_us = 0;
  int loops_done = 0;
  while (loops_done < loops && frames < 600) {
    uint32_t delay = 0;
    const int64_t t0 = esp_timer_get_time();
    if (!art->next_frame(*frame, delay)) break;
    const int64_t dt = esp_timer_get_time() - t0;
    if (frames == 0) first_us = dt;
    total_us += dt;
    max_us = std::max(max_us, dt);
    delay_total += delay;
    ++frames;
    if (art->at_end() || art->is_static()) {
      ++loops_done;
      if (art->is_static()) break;
    }
  }
  cJSON *d = cJSON_CreateObject();
  cJSON_AddStringToObject(d, "path", rel.c_str());
  cJSON_AddStringToObject(d, "format", decode::format_name(art->format()));
  cJSON_AddNumberToObject(d, "width", art->info().width);
  cJSON_AddNumberToObject(d, "height", art->info().height);
  cJSON_AddNumberToObject(d, "file_bytes", static_cast<double>(art->file_bytes()));
  cJSON_AddNumberToObject(d, "frames", frames);
  cJSON_AddNumberToObject(d, "loops", loops_done);
  cJSON_AddNumberToObject(d, "first_frame_ms", first_us / 1000.0);
  cJSON_AddNumberToObject(d, "avg_frame_ms", frames ? total_us / 1000.0 / frames : 0);
  cJSON_AddNumberToObject(d, "max_frame_ms", max_us / 1000.0);
  cJSON_AddNumberToObject(d, "avg_delay_ms", frames ? static_cast<double>(delay_total) / frames : 0);
  cJSON_AddNumberToObject(d, "sustainable_fps", total_us > 0 ? frames * 1e6 / total_us : 0);
  return reply_ok(req, d);
}

#ifdef CONFIG_P64_TEST_HOOKS
// --- the test build's hooks (system/test_hooks.hpp) ------------------------------------

#if CONFIG_HEAP_TRACING_STANDALONE
// A diagnosis build only (CONFIG_HEAP_TRACING_STANDALONE=y in its sdkconfig): every
// allocation made after "start" is recorded with its callers; a dump prints those still
// held in internal RAM to the console, for tools/heap_trace_report.py (finding F-32).
heap_trace_record_t *g_trace_records = nullptr;
constexpr size_t kTraceRecords = 6000;

void test_heap_trace_dump(const char *label) {
  esp_rom_printf("HEAP TRACE BEGIN %s free %u largest %u\n", label,
                 static_cast<unsigned>(heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)),
                 static_cast<unsigned>(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)));
  heap_trace_dump_caps(MALLOC_CAP_INTERNAL);
  esp_rom_printf("HEAP TRACE END\n");
}

// Dumps once, the moment the internal heap's free size falls below the armed value: the
// low is a matter of milliseconds and no request from outside arrives in time.
void test_heap_trace_watch(void *arg) {
  const size_t below = reinterpret_cast<uintptr_t>(arg);
  while (heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT) >= below) vTaskDelay(1);
  test_heap_trace_dump("armed");
  vTaskDelete(nullptr);
}

// "start", "stop", "dump:<label>", "arm:<bytes>".
void test_heap_trace(const char *what) {
  if (!std::strcmp(what, "start")) {
    if (!g_trace_records) {
      g_trace_records = static_cast<heap_trace_record_t *>(
          heap_caps_malloc(kTraceRecords * sizeof(heap_trace_record_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
      if (!g_trace_records || heap_trace_init_standalone(g_trace_records, kTraceRecords) != ESP_OK) return;
    }
    heap_trace_stop();
    heap_trace_start(HEAP_TRACE_LEAKS);
  } else if (!std::strncmp(what, "dump:", 5)) {
    test_heap_trace_dump(what + 5);
  } else if (!std::strncmp(what, "arm:", 4)) {
    xTaskCreatePinnedToCore(test_heap_trace_watch, "heap_watch", 3072,
                            reinterpret_cast<void *>(static_cast<uintptr_t>(std::atoi(what + 4))), 21, nullptr, 0);
  } else if (!std::strcmp(what, "stop")) {
    heap_trace_stop();
  }
}
#endif

// PSRAM taken away from the firmware, in blocks of 256 KB so a fragmented heap gives
// what it has: what the code sees when the memory is full (finding F-21).
std::vector<void *> g_test_psram;
constexpr size_t kTestPsramBlock = 256 * 1024;

void test_hold_psram(size_t bytes) {
  for (void *p : g_test_psram) heap_caps_free(p);
  g_test_psram.clear();
  for (size_t held = 0; held + kTestPsramBlock <= bytes; held += kTestPsramBlock) {
    void *p = heap_caps_malloc(kTestPsramBlock, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) break;
    g_test_psram.push_back(p);
  }
}

cJSON *test_state() {
  cJSON *d = cJSON_CreateObject();
  cJSON_AddNumberToObject(d, "psram_hold", static_cast<double>(g_test_psram.size() * kTestPsramBlock));
  std::string eject;
  system::state::get(system::test::kEjectKey, eject);
  cJSON_AddStringToObject(d, "card_eject", eject.c_str());  // takes effect at the next boot
  cJSON_AddBoolToObject(d, "card_mounted", storage::mounted());
  cJSON_AddBoolToObject(d, "time_withheld", system::test::time_withheld.load());
  cJSON_AddNumberToObject(d, "hold_worker_ms", system::test::hold_worker_ms.load());
  std::string no_imu;
  system::state::get(system::test::kNoImuKey, no_imu);
  cJSON_AddNumberToObject(d, "imu_absent_s", std::atoi(no_imu.c_str()));  // takes effect at the next boot
  cJSON_AddStringToObject(d, "makapix_host", system::test::makapix_override().c_str());
  return d;
}

esp_err_t test_get(httpd_req_t *req) { return reply_ok(req, test_state()); }

// POST /api/v1/test: any of {"card_eject": "<reason>" | "", "time_withheld": bool,
// "hold_worker_ms": N, "imu_absent_s": N, "psram_hold": bytes, "makapix_host": "host:port" | "",
// "panic": true, "reset": true}. The eject, the time, the IMU and the Makapix host persist
// across reboots until cleared; the eject and the IMU take effect at the next boot, the
// Makapix host at the next request.
esp_err_t test_post(httpd_req_t *req) {
  cJSON *body = parse_body(req);
  if (!body) return ESP_OK;
  if (const cJSON *e = cJSON_GetObjectItem(body, "card_eject"); cJSON_IsString(e)) {
    if (e->valuestring[0]) {
      system::state::set(system::test::kEjectKey, e->valuestring);
    } else {
      system::state::erase(system::test::kEjectKey);
    }
  }
  if (const cJSON *t = cJSON_GetObjectItem(body, "time_withheld"); cJSON_IsBool(t)) {
    const bool on = cJSON_IsTrue(t);
    if (on) {
      system::state::set(system::test::kNoTimeKey, "1");
    } else {
      system::state::erase(system::test::kNoTimeKey);
    }
    const bool was = system::test::time_withheld.exchange(on);
    // Whoever depends on the time re-reads it: released, it is there now; withheld,
    // net::clock::synced() says no from here on.
    if (was != on) system::publish(system::Event::TimeSynced, on ? 0 : 1);
  }
  if (const cJSON *h = cJSON_GetObjectItem(body, "hold_worker_ms"); cJSON_IsNumber(h)) {
    const double ms = h->valuedouble;
    system::test::hold_worker_ms = ms < 0 ? 0u : ms > 120000 ? 120000u : static_cast<uint32_t>(ms);
  }
  if (const cJSON *i = cJSON_GetObjectItem(body, "imu_absent_s"); cJSON_IsNumber(i)) {
    const int s = i->valueint < 0 ? 0 : i->valueint > 600 ? 600 : i->valueint;
    if (s) {
      system::state::set(system::test::kNoImuKey, std::to_string(s));
    } else {
      system::state::erase(system::test::kNoImuKey);
    }
  }
  if (const cJSON *m = cJSON_GetObjectItem(body, "makapix_host"); cJSON_IsString(m) && std::strlen(m->valuestring) < 64) {
    if (m->valuestring[0]) {
      system::state::set(system::test::kMakapixKey, m->valuestring);
    } else {
      system::state::erase(system::test::kMakapixKey);
    }
    system::test::set_makapix_override(m->valuestring);
    ESP_LOGW(TAG, "test hook: Makapix Club is served by %s", m->valuestring[0] ? m->valuestring : "the real site");
  }
#if CONFIG_HEAP_TRACING_STANDALONE
  if (const cJSON *t = cJSON_GetObjectItem(body, "heap_trace"); cJSON_IsString(t)) test_heap_trace(t->valuestring);
#endif
  // PSRAM held back (0 gives it all back): until changed or the restart.
  if (const cJSON *m = cJSON_GetObjectItem(body, "psram_hold"); cJSON_IsNumber(m)) {
    test_hold_psram(m->valuedouble <= 0 ? 0 : static_cast<size_t>(m->valuedouble));
  }
  // "Nothing was ever chosen while cardless": a state no route leads back to.
  if (cJSON_IsTrue(cJSON_GetObjectItem(body, "forget_cardless_playset"))) system::state::erase("playset_nc");
  // A card pulled out while the device runs: its reads and writes fail from now on.
  if (cJSON_IsTrue(cJSON_GetObjectItem(body, "card_fail_io"))) storage::test_fail_io();
  const bool panic = cJSON_IsTrue(cJSON_GetObjectItem(body, "panic"));
  const bool reset = cJSON_IsTrue(cJSON_GetObjectItem(body, "reset"));
  cJSON_Delete(body);
  const esp_err_t r = reply_ok(req, test_state());
  if (panic || reset) {
    vTaskDelay(pdMS_TO_TICKS(200));  // the answer leaves first
    if (panic) {
      ESP_LOGE(TAG, "test hook: panic");
      abort();
    }
    esp_rom_software_reset_system();  // abrupt: no shutdown handler runs, nothing is flushed
  }
  return r;
}
#endif  // CONFIG_P64_TEST_HOOKS

}  // namespace

const Hooks &hooks() { return g_hooks; }

void init(const Hooks &hooks) {
  g_hooks = hooks;
  const httpd_uri_t routes[] = {
      {"/api/v1/status", HTTP_GET, status_handler, nullptr, false, false, nullptr},
      {"/api/v1/settings", HTTP_GET, settings_get, nullptr, false, false, nullptr},
      {"/api/v1/settings", HTTP_PUT, settings_put, nullptr, false, false, nullptr},
      {"/api/v1/action/next", HTTP_POST, action_next, nullptr, false, false, nullptr},
      {"/api/v1/action/play", HTTP_POST, action_play, nullptr, false, false, nullptr},
      {"/api/v1/action/reboot", HTTP_POST, action_reboot, nullptr, false, false, nullptr},
      {"/api/v1/action/factory_reset", HTTP_POST, action_factory_reset, nullptr, false, false, nullptr},
      {"/api/v1/diag/coredump/erase", HTTP_POST, diag_coredump_erase, nullptr, false, false, nullptr},
      {"/api/v1/diag/imu", HTTP_GET, diag_imu, nullptr, false, false, nullptr},
      {"/api/v1/diag/encoders", HTTP_GET, diag_encoders, nullptr, false, false, nullptr},
      {"/api/v1/diag/encoders/turn", HTTP_POST, diag_encoders_turn, nullptr, false, false, nullptr},
      {"/api/v1/update", HTTP_GET, update_get, nullptr, false, false, nullptr},
      {"/api/v1/update/check", HTTP_POST, update_check, nullptr, false, false, nullptr},
      {"/api/v1/update/install", HTTP_POST, update_install, nullptr, false, false, nullptr},
      {"/api/v1/update/rollback", HTTP_POST, update_rollback, nullptr, false, false, nullptr},
      {"/api/v1/action/calibrate_upright", HTTP_POST, action_calibrate_upright, nullptr, false, false, nullptr},
      {"/api/v1/frame", HTTP_GET, frame_png, nullptr, false, false, nullptr},
      {"/api/v1/frame.raw", HTTP_GET, frame_raw, nullptr, false, false, nullptr},
      {"/api/v1/wifi/scan", HTTP_GET, wifi_scan, nullptr, false, false, nullptr},
      {"/api/v1/wifi", HTTP_POST, wifi_set, nullptr, false, false, nullptr},
      {"/api/v1/wifi/erase", HTTP_POST, wifi_erase, nullptr, false, false, nullptr},
      {"/api/v1/timezones", HTTP_GET, timezones, nullptr, false, false, nullptr},
      {"/api/v1/fonts", HTTP_GET, fonts, nullptr, false, false, nullptr},
      {"/api/v1/diag/log", HTTP_GET, diag_log, nullptr, false, false, nullptr},
      {"/api/v1/diag/dma", HTTP_POST, diag_dma, nullptr, false, false, nullptr},
      {"/api/v1/diag/memory", HTTP_GET, diag_memory, nullptr, false, false, nullptr},
      {"/api/v1/diag/bench", HTTP_GET, diag_bench, nullptr, false, false, nullptr},
      {"/api/v1/boot_animations", HTTP_GET, boot_animations, nullptr, false, false, nullptr},
      {"/api/v1/action/boot_animation", HTTP_POST, action_boot_animation, nullptr, false, false, nullptr},
      {"/api/v1/diag/intro_bench", HTTP_GET, diag_intro_bench, nullptr, false, false, nullptr},
  };
  for (const httpd_uri_t &r : routes) net::http::add(r);
#ifdef CONFIG_P64_TEST_HOOKS
  net::http::add({"/api/v1/test", HTTP_GET, test_get, nullptr, false, false, nullptr});
  net::http::add({"/api/v1/test", HTTP_POST, test_post, nullptr, false, false, nullptr});
  ESP_LOGW(TAG, "TEST BUILD: fault-injection hooks at /api/v1/test");
#endif
  files::register_routes();
  content::register_routes();
  makapix_routes::register_routes();
  ws::register_routes();
  auth::register_routes();
  ui::register_routes();
  net::http::set_gate(auth::gate);
  ws::start();
  system::subscribe(system::Event::WifiConnected, [](const system::Message &) { ws::notify(); });
  system::subscribe(system::Event::WifiDisconnected, [](const system::Message &) { ws::notify(); });
  system::subscribe(system::Event::PlaybackSwapped, [](const system::Message &) { ws::notify(); });
  // The show bumps its own channel version and notifies once it has applied a Makapix
  // change or installed a scan; these events change what the pages list.
  for (const system::Event e : {system::Event::PlaysetsChanged, system::Event::MakapixStateChanged,
                                system::Event::CardMounted, system::Event::CardFailed,
                                system::Event::LocalFilesChanged}) {
    system::subscribe(e, [](const system::Message &) {
      ++g_playsets_version;
      ws::notify();
    });
  }
  ESP_LOGI(TAG, "API v%d registered", kApiVersion);
}

void notify() { ws::notify(); }

}  // namespace p64::web
