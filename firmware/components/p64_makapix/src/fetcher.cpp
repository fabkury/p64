// The worker task: every HTTPS request in turn (one TLS session at a time, ADR 0009):
// pairing, channel refreshes, artwork downloads, play-this downloads, likes, views over
// HTTPS, certificate renewal. Core 0, priority 4, internal stack (TLS runs here).
#include <algorithm>
#include <cstring>
#include <ctime>
#include <unordered_map>

#include "cache.hpp"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"
#include "internal.hpp"
#include "policy.hpp"
#include "mqtt.hpp"
#include "p64/content/makapix_index.hpp"
#include "p64/content/memory_window.hpp"
#include "p64/system/test_hooks.hpp"
#include "p64/decode/decoder.hpp"
#include "p64/net/clock.hpp"
#include "p64/playback/artwork.hpp"
#include "p64/storage/card.hpp"
#include "p64/system/event_bus.hpp"
#include "p64/system/night.hpp"
#include "p64/system/settings.hpp"

namespace p64::makapix::internal {
namespace {

using policy::kSecond;
constexpr int64_t kPollIntervalUs = 3 * kSecond;
constexpr uint64_t kFreeSpaceFloor = 64ULL * 1024 * 1024;  // downloads stop below this (spec 5.4)
constexpr uint32_t kSaveEveryDownloads = 8;
constexpr int64_t kRenewalCheckUs = 24LL * 3600 * kSecond;
constexpr uint32_t kRenewalWindowDays = 45;

QueueHandle_t g_jobs = nullptr;
// A Followed request that arrived before the network and the clock were up (the boot
// restore of a saved Followed playset queues it seconds before Wi-Fi connects); it runs
// as soon as the fetcher is online. Only the fetcher task touches it.
Job *g_parked_followed = nullptr;
size_t g_round_robin = 0;
net::fetch::Session g_vault;  // the file host connection, kept open across downloads
int64_t g_vault_used_us = 0;
constexpr int64_t kVaultIdleUs = 20 * kSecond;
uint32_t g_unsaved_downloads = 0;
// Failed downloads in a row per post (finding F-38): the third gives the entry up until
// its channel lists again. Only the worker task touches it. Its nodes are small, so they
// live in internal RAM: never more than kMaxTrackedFailures of them.
std::unordered_map<int32_t, uint8_t> g_file_failures;
constexpr size_t kMaxTrackedFailures = 64;
int64_t g_next_renewal_check_us = 0;

std::string sanitise_name(const std::string &raw) {
  std::string out;
  for (char c : raw) {
    const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-';
    out += ok ? c : '_';
    if (out.size() >= 60) break;
  }
  if (out.empty() || out[0] == '.') out = "download" + out;
  return out;
}

void finish(Job *job, bool ok, const std::string &error) {
  job->ok = ok;
  job->error = error;
  if (!ok && !error.empty()) set_error(error);
  if (!job->done) {
    delete job;
  } else if (job->handoff.finish()) {
    xSemaphoreGive(job->done);  // the submitter is waiting and owns the job
  } else {
    // The submitter gave up (its wait timed out): the outcome goes to the status and the
    // job is ours to free.
    if (job->type == JobType::Like) {
      std::lock_guard<std::mutex> lock(g_mutex);
      if (g_status.like_post == job->number) {
        g_status.like_pending = false;
        g_status.like_error = ok ? "" : (error.empty() ? "failed" : error);
      }
    }
    vSemaphoreDelete(job->done);
    delete job;
  }
}

// --- pairing --------------------------------------------------------------------------

void run_provision(Job *job) {
  set_activity("asking for a pairing code");
  api::Provision p;
  std::string error;
  if (!api::provision(p, error)) {
    set_activity("");
    set_state(State::Unpaired);
    finish(job, false, error);
    return;
  }
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_creds = creds::Credentials{};
    g_creds.player_key = p.player_key;
    g_creds.mqtt_host = p.mqtt_host;
    g_creds.mqtt_port = p.mqtt_port;
    g_creds.https_base = p.https_base;
    g_status.player_key = p.player_key;
    g_status.code = p.code;
    g_status.code_expires_us = esp_timer_get_time() + 15 * 60 * kSecond;
    g_status.last_error.clear();
    g_next_poll_us = esp_timer_get_time() + kPollIntervalUs;
  }
  ESP_LOGI(TAG, "pairing code %s (valid 15 min); enter it on the site", p.code.c_str());
  set_activity("");
  set_state(State::Pairing);
  finish(job, true, "");
}

void poll_credentials() {
  std::string key;
  int64_t expires;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    key = g_creds.player_key;
    expires = g_status.code_expires_us;
    g_next_poll_us = esp_timer_get_time() + kPollIntervalUs;
  }
  if (key.empty()) return;
  creds::Credentials c;
  std::string error;
  const int r = api::credentials(key, c, error);
  if (r == 1) {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      if (c.mqtt_host.empty()) c.mqtt_host = g_creds.mqtt_host;
      if (c.mqtt_port == 0) c.mqtt_port = g_creds.mqtt_port;
      if (c.https_base.empty()) c.https_base = g_creds.https_base;
      g_creds = c;
      g_status.code.clear();
      g_status.code_expires_us = 0;
      g_status.cert_expires_at = cert_not_after(c.cert_pem);
    }
    creds::save(c);
    ESP_LOGI(TAG, "paired: credentials stored%s", c.api_token.empty() ? " (no API token in the reply)" : "");
    set_state(State::Paired);
    mqtt::start();
    return;
  }
  if (r < 0) ESP_LOGW(TAG, "credentials: %s", error.c_str());
  if (esp_timer_get_time() >= expires) {
    ESP_LOGW(TAG, "the pairing code expired");
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_status.code.clear();
      g_status.code_expires_us = 0;
      g_creds = creds::Credentials{};
      g_status.player_key.clear();
    }
    set_error("the pairing code expired; start again");
    set_state(State::Unpaired);
  }
}

// --- channel refresh ---------------------------------------------------------------

Channel *next_channel_needing_service() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return policy::next_channel_needing_service(g_channels, esp_timer_get_time());
}

Channel *next_unloaded_channel() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return policy::next_unloaded_channel(g_channels);
}

// A walk whose channel left the playset gives its session (and the TLS slot) back; the
// walk itself resumes, or starts over, when the channel is active again.
void release_paused_walks() {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (Channel *ch : policy::paused_walks(g_channels)) {
    ESP_LOGI(TAG, "channel %s: walk paused (out of the playset); its session closes", ch->id.c_str());
    ch->walk_session.reset();
  }
}

// The slot is contended: a keep-alive session with nothing in flight closes now rather
// than at its idle time, and a walk closes its listing session between two pages (the
// next page reconnects and queues behind the waiter).
void yield_slot_if_waiting(Channel *walking) {
  if (!net::fetch::tls_waiting()) return;
  if (walking && walking->walk_session && walking->walk_session->open()) walking->walk_session->close();
  if (g_vault.open()) g_vault.close();
}

// The index from the card, read as soon as the channel is active: before the network
// and the time (2026-09-26), so the cache plays from the boot animation's end and plays
// offline. The age of the index, and so its next refresh, waits for a trusted clock
// (settle_ages) when the load comes first.
void load_channel(Channel *ch) {
  content::MakapixEntries entries;
  uint32_t last_refresh = 0;
  const bool loaded = cache::load_index(ch->id, entries, last_refresh);
  const uint32_t interval = system::settings().makapix_refresh_seconds;
  const bool time_known = net::clock::synced();
  const uint32_t now = epoch_now();
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    ch->loaded = true;
    if (loaded) {
      ch->entries = std::move(entries);
      ch->last_refresh = last_refresh;
      recount_cached(*ch);
      // Fresh enough: the next refresh waits for the interval; else refresh now.
      const uint32_t age = now > last_refresh ? now - last_refresh : 0;
      ch->age_unknown = !time_known;
      ch->next_refresh_us = time_known ? policy::next_refresh_after_load(age, interval, esp_timer_get_time())
                                       : policy::kNeverUs;
      if (time_known) {
        ESP_LOGI(TAG, "channel %s: %u entries from the card, %u cached, %lld s old", ch->id.c_str(),
                 static_cast<unsigned>(ch->entries.size()), static_cast<unsigned>(ch->cached), static_cast<long long>(age));
      } else {
        ESP_LOGI(TAG, "channel %s: %u entries from the card, %u cached (age known once the time is)", ch->id.c_str(),
                 static_cast<unsigned>(ch->entries.size()), static_cast<unsigned>(ch->cached));
      }
    }
  }
  publish_channel_changed();
}

// Online implies a trusted clock (ADR 0011): indexes loaded before it get their refresh due.
void settle_ages() {
  const uint32_t interval = system::settings().makapix_refresh_seconds;
  const uint32_t now = epoch_now();
  std::lock_guard<std::mutex> lock(g_mutex);
  for (auto &ch : g_channels) {
    if (!ch->age_unknown) continue;
    ch->age_unknown = false;
    const uint32_t age = now > ch->last_refresh ? now - ch->last_refresh : 0;
    ch->next_refresh_us = policy::settled_refresh(ch->next_refresh_us, age, interval, esp_timer_get_time());
  }
}

void finish_walk(Channel *ch, bool ok, const std::string &error) {
  const uint32_t interval = system::settings().makapix_refresh_seconds;
  bool save = false;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    ch->refreshing = false;
    ch->walk_session.reset();
    ch->walk_cursor.clear();
    if (ok) {
      content::MakapixEntries fresh = std::move(ch->walk_fresh);
      ch->walk_fresh = content::MakapixEntries();
      const size_t dropped = content::merge_index(ch->entries, fresh);
      ch->entries = std::move(fresh);
      recount_cached(*ch);
      ch->last_refresh = epoch_now();
      ch->last_oversized = ch->walk_oversized;
      ch->next_refresh_us = esp_timer_get_time() + static_cast<int64_t>(interval) * kSecond;
      ch->retry_at_us = 0;
      ch->fail_streak = 0;
      ch->dirty = true;
      if (ch->download_cursor >= ch->entries.size()) ch->download_cursor = 0;
      ++g_status.refreshes;
      save = true;
      ESP_LOGI(TAG, "channel %s: %u entries in %lu pages (%u cached, %u dropped, %u over the size limit)", ch->id.c_str(),
               static_cast<unsigned>(ch->entries.size()), static_cast<unsigned long>(ch->walk_pages),
               static_cast<unsigned>(ch->cached), static_cast<unsigned>(dropped), static_cast<unsigned>(ch->walk_oversized));
      if (ch->rewalk) ch->next_refresh_us = 0;  // the size limit changed while this walk ran
    } else {
      ch->walk_fresh = content::MakapixEntries();
      ++ch->fail_streak;
      const int64_t wait = std::max(policy::retry_delay_us(ch->fail_streak, error), api::throttle_remaining_us());
      ch->retry_at_us = esp_timer_get_time() + wait;
      ch->error = error;
      ESP_LOGW(TAG, "channel %s: refresh failed: %s (retry in %lld s)", ch->id.c_str(), error.c_str(),
               static_cast<long long>(wait / kSecond));
    }
    ch->walk_pages = 0;
    ch->walk_oversized = 0;
    ch->rewalk = false;
  }
  if (save) {
    content::MakapixEntries copy;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      copy = ch->entries;
      ch->dirty = false;
    }
    std::string e;
    if (cache::has_card() && !cache::save_index(ch->id, copy, e)) ESP_LOGW(TAG, "index %s not saved: %s", ch->id.c_str(), e.c_str());
  } else {
    set_error(ch->id + ": " + error);
  }
  set_activity("");
  publish_channel_changed();
}

// One page of a channel refresh. The first call starts the walk; the last merges it in.
void refresh_step(Channel *ch) {
  ChannelRef ref;
  std::string token, cursor;
  bool paired, first;
  size_t have;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    ref = ch->ref;
    token = g_creds.api_token;
    paired = g_status.state == State::Paired && !token.empty();
    // A walk pauses while its channel is out of the playset; resumed much later, its
    // kept-alive connection is dead (ESP_ERR_HTTP_WRITE_DATA, seen 2026-09-21) and its
    // cursor may be stale, so it starts over.
    const policy::StepStart start = policy::begin_step(ch->refreshing, ch->walk_last_us, esp_timer_get_time());
    if (start.stale) ESP_LOGI(TAG, "channel %s: refresh paused too long; starting over", ch->id.c_str());
    first = start.first;
    ch->walk_last_us = esp_timer_get_time();
    if (first) {
      ch->refreshing = true;
      ch->error.clear();
      ch->walk_cursor.clear();
      ch->walk_fresh.clear();
      ch->walk_pages = 0;
      ch->walk_oversized = 0;
      ch->walk_session = std::make_unique<net::fetch::Session>();
    }
    cursor = ch->walk_cursor;
    have = ch->walk_fresh.size();
  }
  if (!paired && ref.kind != content::ChannelKind::MakapixPromoted) {
    finish_walk(ch, false, "needs pairing");
    return;
  }
  // Cardless: only as far as the memory window needs (policy::end_window_lap deepens it).
  const size_t cap = cache::has_card() ? system::settings().channel_cache_size
                                       : std::min<size_t>(system::settings().channel_cache_size, ch->walk_depth);
  const uint16_t min_side = system::settings().makapix_min_side;
  const uint16_t max_side = system::settings().makapix_max_side;
  set_activity("refreshing " + ch->id + " (page " + std::to_string(ch->walk_pages + 1) + ")");
  content::MakapixEntries page;
  std::string next, error;
  bool more = false;
  const bool ok = paired ? api::query_page(token, ref, min_side, max_side, cursor, page, next, more, error,
                                           ch->walk_session.get())
                         : api::promoted_page(cursor, page, next, more, error, ch->walk_session.get());
  if (!ok) {
    finish_walk(ch, false, error);
    return;
  }
  // The size limits, on the device as well: the promoted feed has no size filter, and a
  // listing that ignored the criteria must not fill the index with what cannot play.
  const bool listed_none = page.empty();
  const size_t oversized = policy::drop_oversized(page, min_side, max_side);
  bool done;
  bool cold;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    ch->walk_oversized += static_cast<uint32_t>(oversized);
    ch->walk_fresh.insert(ch->walk_fresh.end(), page.begin(), page.end());
    if (ch->walk_fresh.size() > cap) ch->walk_fresh.resize(cap);
    ++ch->walk_pages;
    ch->walk_cursor = next;
    ch->walk_more = more && !listed_none;
    const policy::PageOutcome outcome =
        policy::after_page(ch->walk_fresh.size(), cap, more, listed_none, ch->entries.empty());
    done = outcome.done;
    cold = outcome.install_now;
    if (cold) {
      // Nothing to play yet: let the first pages count so downloads start now.
      ch->entries = ch->walk_fresh;
      recount_cached(*ch);
    }
  }
  (void)have;
  if (done) {
    finish_walk(ch, true, "");
  } else if (cold) {
    publish_channel_changed();
  }
}

// --- downloads ----------------------------------------------------------------------

// Picks the next entry to fetch, round-robin across the active channels. Cardless, an
// entry already seen this lap is passed over, and a lap that ran out ends here (deeper
// walks, or the flags cleared for the next lap).
bool next_download(Channel *&channel, content::MakapixEntry &entry, size_t &index) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const uint8_t base =
      content::kMakapixCached | content::kMakapixMissing | content::kMakapixRejected | content::kMakapixGaveUp;
  if (cache::has_card()) {
    channel = policy::next_download(g_channels, g_round_robin, index);
  } else {
    channel = policy::next_download(g_channels, g_round_robin, index, base | content::kMakapixSeen);
    if (!channel && policy::end_window_lap(g_channels, system::settings().channel_cache_size)) {
      channel = policy::next_download(g_channels, g_round_robin, index, base | content::kMakapixSeen);
    }
  }
  if (!channel) return false;
  entry = channel->entries[index];
  return true;
}

void flag_entry(Channel *ch, size_t index, const content::MakapixEntry &entry, uint8_t flag) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (index < ch->entries.size() && ch->entries[index].post_id == entry.post_id) {
    ch->entries[index].flags |= flag;
    ch->dirty = true;
    recount_cached(*ch);
  }
}

void save_dirty_indexes() {
  std::vector<std::pair<std::string, content::MakapixEntries>> work;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto &ch : g_channels) {
      if (ch->dirty && ch->loaded) {
        work.emplace_back(ch->id, ch->entries);
        ch->dirty = false;
      }
    }
  }
  for (auto &w : work) {
    std::string e;
    if (cache::has_card() && !cache::save_index(w.first, w.second, e)) ESP_LOGW(TAG, "index %s not saved: %s", w.first.c_str(), e.c_str());
  }
  g_unsaved_downloads = 0;
}

bool download_step() {
  Channel *ch = nullptr;
  content::MakapixEntry entry;
  size_t index = 0;
  // Cardless: the window fills once, then takes one new file per swap (ADR 0018).
  const bool cardless = !cache::has_card();
  if (cardless && !content::memory_window().claim_download()) return false;
  if (!next_download(ch, entry, index)) {
    if (cardless) content::memory_window().unclaim_download();  // nothing to fetch: another provider may
    if (g_unsaved_downloads) save_dirty_indexes();
    return false;
  }
  if (cache::has_card() && cache::free_bytes() < kFreeSpaceFloor) {
    static int64_t last_warning = 0;
    if (esp_timer_get_time() - last_warning > 60 * kSecond) {
      last_warning = esp_timer_get_time();
      ESP_LOGW(TAG, "card below the free-space floor; downloads paused");
    }
    return false;
  }
  if (cache::artwork_present(entry)) {  // already there (an index rebuilt without its flags)
    flag_entry(ch, index, entry, content::kMakapixCached | (cardless ? content::kMakapixSeen : 0));
    publish_channel_changed();
    return true;
  }
  set_activity("downloading post " + std::to_string(entry.post_id));
  std::vector<uint8_t> bytes;
  bool missing = false;
  std::string error;
  const std::string url = api::download_url(entry);
  g_vault_used_us = esp_timer_get_time();
  if (!api::download(url, bytes, playback::kMaxFileBytes, missing, error, &g_vault)) {
    // The bookkeeping under the lock, and nothing else: set_activity() takes the same
    // lock, and the pause below must not hold it (finding F-40: from M6 to 0.3.1 both
    // were inside it, and the first failed download deadlocked the worker on itself,
    // then the view timer, the show and the web server behind it).
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      ++g_status.download_failures;
      if (missing) {
        if (index < ch->entries.size() && ch->entries[index].post_id == entry.post_id) {
          ch->entries[index].flags |= content::kMakapixMissing;
          ch->dirty = true;
        }
      } else {
        // A transport failure: leave the entry for the next round, but slow down.
        ch->error = error;
      }
    }
    ESP_LOGW(TAG, "post %ld: %s", static_cast<long>(entry.post_id), error.c_str());
    // A file that never arrives whole is not asked for again and again (F-38): the third
    // failure in a row passes it over until the channel lists again. A 429 is the server's
    // pause, not the file's fault, and does not count.
    if (missing) g_file_failures.erase(entry.post_id);
    if (!missing && !api::throttled() && g_file_failures.size() >= kMaxTrackedFailures &&
        !g_file_failures.count(entry.post_id)) {
      g_file_failures.clear();  // a bound, not a policy: the counts start over
    }
    if (!missing && !api::throttled() && policy::give_up_after_failure(g_file_failures[entry.post_id])) {
      g_file_failures.erase(entry.post_id);
      flag_entry(ch, index, entry, content::kMakapixGaveUp);
      ESP_LOGW(TAG, "post %ld: %u failures in a row; passed over until %s lists again", static_cast<long>(entry.post_id),
               static_cast<unsigned>(policy::kMaxFileFailures), ch->id.c_str());
    }
    set_activity("");
    if (!missing) vTaskDelay(pdMS_TO_TICKS(5000));
    return true;
  }
  g_file_failures.erase(entry.post_id);
  const decode::Format format = decode::sniff(bytes.data(), bytes.size());
  if (format == decode::Format::Unknown) {
    flag_entry(ch, index, entry, content::kMakapixRejected);
    ESP_LOGW(TAG, "post %ld: not a GIF, PNG, WebP or BMP", static_cast<long>(entry.post_id));
    set_activity("");
    return true;
  }
  const size_t size = bytes.size();
  if (!cache::store_artwork(entry, bytes, error)) {
    ESP_LOGW(TAG, "post %ld: cannot store: %s", static_cast<long>(entry.post_id), error.c_str());
    set_activity("");
    if (cardless) {
      // The window refused it: not again until the channel lists again (F-42). "Seen"
      // alone was cleared at the end of every lap, and since a refused file never fills
      // the window, the first-fill rule granted every download: a 5 MB file that cannot
      // fit beside the playing one was fetched again and again, 46 times in 4 minutes.
      flag_entry(ch, index, entry, content::kMakapixSeen | content::kMakapixGaveUp);
      return true;
    }
    set_error(error);
    vTaskDelay(pdMS_TO_TICKS(5000));
    return true;
  }
  flag_entry(ch, index, entry, content::kMakapixCached | (cardless ? content::kMakapixSeen : 0));
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_status.downloads;
  }
  ESP_LOGI(TAG, "cached post %ld (%u bytes, %s) for %s", static_cast<long>(entry.post_id), static_cast<unsigned>(size),
           decode::format_name(format), ch->id.c_str());
  if (++g_unsaved_downloads >= kSaveEveryDownloads) save_dirty_indexes();
  set_activity("");
  publish_channel_changed();
  return true;
}

// --- play-this --------------------------------------------------------------------

void play_downloaded(Job *job, const content::MakapixEntry &entry, int32_t post_id, const std::string &name) {
  std::string path;
  std::string error;
  if (cache::artwork_present(entry)) {
    path = cache::artwork_path(entry);
  } else {
    set_activity("downloading post " + std::to_string(post_id));
    std::vector<uint8_t> bytes;
    bool missing = false;
    if (!api::download(api::download_url(entry), bytes, playback::kMaxFileBytes, missing, error)) {
      set_activity("");
      finish(job, false, error);
      return;
    }
    if (decode::sniff(bytes.data(), bytes.size()) == decode::Format::Unknown) {
      set_activity("");
      finish(job, false, "post " + std::to_string(post_id) + ": not an artwork file");
      return;
    }
    const std::string file = content::format_uuid(entry.storage_key) +
                             content::makapix_format_ext(static_cast<content::MakapixFormat>(entry.format));
    path = cache::store_download(file, bytes, error);
    set_activity("");
    if (path.empty()) {
      finish(job, false, error);
      return;
    }
  }
  set_activity("");  // also when the file was at hand: "looking up ..." stayed until the next job (2026-11-12)
  if (g_hooks.play_artwork) g_hooks.play_artwork(path, post_id, name);
  finish(job, true, "");
}

void run_play_post(Job *job) {
  set_activity("looking up " + job->text);
  content::MakapixEntry entry;
  std::string title, error;
  if (!api::post_by_sqid(job->text, entry, title, error)) {
    set_activity("");
    finish(job, false, error);
    return;
  }
  std::strncpy(entry.sqid, job->text.c_str(), sizeof(entry.sqid) - 1);
  play_downloaded(job, entry, entry.post_id, title.empty() ? job->text : title);
}

void run_play_url(Job *job) {
  set_activity("downloading " + job->text);
  std::vector<uint8_t> bytes;
  bool missing = false;
  std::string error;
  if (!api::download(job->text, bytes, playback::kMaxFileBytes, missing, error, nullptr, false)) {
    set_activity("");
    finish(job, false, error);
    return;
  }
  const decode::Format format = decode::sniff(bytes.data(), bytes.size());
  if (format == decode::Format::Unknown) {
    set_activity("");
    finish(job, false, "not a GIF, PNG, WebP or BMP");
    return;
  }
  std::string name = job->text.substr(job->text.rfind('/') + 1);
  const size_t q = name.find('?');
  if (q != std::string::npos) name.resize(q);
  name = sanitise_name(name);
  if (name.rfind('.') == std::string::npos) {
    name += format == decode::Format::Gif ? ".gif" : format == decode::Format::WebP ? ".webp" : format == decode::Format::Bmp ? ".bmp" : ".png";
  }
  const std::string path = cache::store_download(name, bytes, error);
  set_activity("");
  if (path.empty()) {
    finish(job, false, error);
    return;
  }
  if (g_hooks.play_artwork) g_hooks.play_artwork(path, -1, name);
  finish(job, true, "");
}

void run_like(Job *job) {
  std::string token;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    token = g_creds.api_token;
  }
  if (token.empty()) {
    finish(job, false, "likes need pairing");
    return;
  }
  set_activity(job->flag ? "liking" : "unliking");
  std::string error;
  const bool ok = api::reaction(token, job->number, job->flag, error);
  set_activity("");
  finish(job, ok, error);
}

void run_view(Job *job) {
  std::string token;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    token = g_creds.api_token;
  }
  if (token.empty()) {
    finish(job, false, "");
    return;
  }
  std::string error;
  const bool ok = api::view(token, job->view, error);
  if (ok) {
    std::lock_guard<std::mutex> lock(g_mutex);
    ++g_status.views_sent;
  } else {
    ESP_LOGW(TAG, "view event: %s", error.c_str());
  }
  finish(job, ok, "");
}

void run_followed(Job *job) {
  std::string token;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    token = g_creds.api_token;
  }
  if (token.empty()) {
    finish(job, false, "needs pairing");
    return;
  }
  set_activity("fetching the followed artists");
  content::Playset p;
  std::string error;
  const bool ok = api::get_playset(token, "followed_artists", p, error);
  set_activity("");
  if (!ok) {
    finish(job, false, error);
    return;
  }
  p.name = content::builtin_name(content::Builtin::Followed);
  p.builtin = true;
  if (g_hooks.play_playset) g_hooks.play_playset(p);
  finish(job, true, "");
}

void run_renew(Job *job) {
  creds::Credentials c;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    c = g_creds;
  }
  if (c.api_token.empty()) {
    finish(job, false, "renewal needs the API token");
    return;
  }
  set_activity("renewing the certificate");
  uint32_t expires = 0;
  std::string error;
  bool ok = api::renew_cert(c.api_token, c, expires, error);
  if (!ok && error.find("HTTP 401") != std::string::npos) {
    std::string token;
    if (api::rotate_token(c.player_key, token, error)) {
      c.api_token = token;
      creds::save_token(token);
      {
        std::lock_guard<std::mutex> lock(g_mutex);
        g_creds.api_token = token;
      }
      ok = api::renew_cert(c.api_token, c, expires, error);
    }
  }
  set_activity("");
  if (!ok) {
    finish(job, false, error);
    return;
  }
  creds::save_pems(c.ca_pem, c.cert_pem, c.key_pem);
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    g_creds.ca_pem = c.ca_pem;
    g_creds.cert_pem = c.cert_pem;
    g_creds.key_pem = c.key_pem;
    g_status.cert_expires_at = expires;
  }
  ESP_LOGI(TAG, "certificate renewed; valid until %lu", static_cast<unsigned long>(expires));
  mqtt::stop();
  mqtt::start();
  finish(job, true, "");
}

// The cache sweep fires when the local clock crosses into the night window while the
// device runs with a synced clock (spec 5.4). Booting inside the window, or enabling the
// schedule inside it, arms the detector without firing; a night missed is skipped.
void nightly_sweep_tick() {
  static int64_t last_check_us = 0;
  static bool armed = false;
  static bool was_inside = false;
  const int64_t now = esp_timer_get_time();
  if (now - last_check_us < 10 * kSecond) return;
  last_check_us = now;
  const system::Settings s = system::settings();
  struct tm lt = {};
  if (!s.night.enabled || !net::clock::synced() || !net::clock::local_time(lt)) {
    armed = false;
    return;
  }
  const bool inside = system::night::in_window(s.night.start_minutes, s.night.end_minutes,
                                              static_cast<uint16_t>(lt.tm_hour * 60 + lt.tm_min));
  if (armed && !was_inside && inside) {
    SweepResult r;
    std::string error;
    if (!cache_sweep(static_cast<uint32_t>(s.cache_retention_days) * 86400u, false, r, error)) {
      ESP_LOGW(TAG, "nightly cache sweep skipped: %s", error.c_str());
    }
  }
  was_inside = inside;
  armed = true;
}

bool renewal_due() {
  uint32_t expires;
  State state;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    expires = g_status.cert_expires_at;
    state = g_status.state;
  }
  if (state != State::Paired || expires == 0) return false;
  const uint32_t now = epoch_now();
  return now + kRenewalWindowDays * 86400 >= expires;
}

void run_job(Job *job) {
  switch (job->type) {
    case JobType::Provision: run_provision(job); break;
    case JobType::PlayPost: run_play_post(job); break;
    case JobType::PlayUrl: run_play_url(job); break;
    case JobType::ShowArtwork: play_downloaded(job, job->entry, job->entry.post_id, job->name); break;
    case JobType::Like: run_like(job); break;
    case JobType::View: run_view(job); break;
    case JobType::Followed: run_followed(job); break;
    case JobType::Renew: run_renew(job); break;
    case JobType::Sweep: {
      // The result and any refusal land in the sweep state (status document), not in
      // the Makapix error line: a refused dry run is not a fault of the integration.
      SweepResult r;
      std::string error;
      cache_sweep(job->age_s, job->flag, r, error);
      finish(job, true, "");
      break;
    }
  }
}

void task(void *) {
  g_next_renewal_check_us = esp_timer_get_time() + 90 * kSecond;
  while (true) {
#ifdef CONFIG_P64_TEST_HOOKS
    if (const uint32_t hold = system::test::hold_worker_ms.exchange(0)) {
      ESP_LOGW(TAG, "test hook: the worker is held for %u ms", static_cast<unsigned>(hold));
      vTaskDelay(pdMS_TO_TICKS(hold));
    }
#endif
    Job *job = nullptr;
    if (xQueueReceive(g_jobs, &job, pdMS_TO_TICKS(500)) == pdTRUE && job) {
      switch (policy::job_disposition(online(), job->type == JobType::Like, job->type == JobType::Followed,
                                      job->done != nullptr)) {
        case policy::JobDisposition::Run:
          run_job(job);
          break;
        case policy::JobDisposition::Park:
          ESP_LOGI(TAG, "Followed requested offline; parked until the network is up");
          delete g_parked_followed;
          g_parked_followed = job;
          break;
        case policy::JobDisposition::Fail:
          finish(job, false, "offline");
          break;
      }
      continue;
    }
    nightly_sweep_tick();
    const bool up = online();
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      g_status.online = up;
    }
    // Card work, network or not: an active channel's index (its cache plays at once).
    if (Channel *ch = next_unloaded_channel()) {
      load_channel(ch);
      continue;
    }
    if (!up) continue;
    settle_ages();
    // HTTP 429 (F-38, D51): no listing, download, poll or renewal until the server's
    // Retry-After has passed; jobs above still run and fail at once with the reason, and
    // a parked Followed stays parked.
    if (api::throttled()) {
      vTaskDelay(pdMS_TO_TICKS(500));
      continue;
    }
    if (g_parked_followed) {
      Job *parked = g_parked_followed;
      g_parked_followed = nullptr;
      run_job(parked);
      continue;
    }
    State state;
    int64_t next_poll;
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      state = g_status.state;
      next_poll = g_next_poll_us;
    }
    if (state == State::Pairing && esp_timer_get_time() >= next_poll) {
      poll_credentials();
      continue;
    }
    if (esp_timer_get_time() >= g_next_renewal_check_us) {
      g_next_renewal_check_us = esp_timer_get_time() + kRenewalCheckUs;
      if (renewal_due()) {
        auto *renew = new Job{JobType::Renew};
        run_job(renew);
        continue;
      }
    }
    release_paused_walks();
    Channel *walking = next_channel_needing_service();
    if (walking) {
      refresh_step(walking);  // one page; downloads get their turn below (the index is loaded above)
      yield_slot_if_waiting(walking);
    }
    const bool downloaded = download_step();
    if (g_vault.open() && esp_timer_get_time() - g_vault_used_us > kVaultIdleUs) g_vault.close();
    yield_slot_if_waiting(walking);
    if (!downloaded) vTaskDelay(pdMS_TO_TICKS(500));
  }
}

}  // namespace

bool submit(Job *job) {
  if (!g_jobs || xQueueSend(g_jobs, &job, pdMS_TO_TICKS(200)) != pdTRUE) {
    ESP_LOGW(TAG, "worker queue full");
    return false;
  }
  return true;
}

void fetcher_start() {
  if (g_jobs) return;
  g_jobs = xQueueCreate(8, sizeof(Job *));
  // Internal stack: TLS handshakes and the hardware crypto run on this task.
  // PSRAM stack: TLS and card I/O; its NVS writes run through the flash guard.
  xTaskCreatePinnedToCoreWithCaps(task, "makapix", 12288, nullptr, 4, nullptr, 0, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
}

}  // namespace p64::makapix::internal
