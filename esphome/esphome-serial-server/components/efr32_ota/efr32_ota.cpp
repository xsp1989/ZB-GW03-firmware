#include "efr32_ota.h"

#ifdef USE_ESP32

#include <cinttypes>
#include <cstdio>
#include <cstring>

#include "esphome/core/helpers.h"

#include <esp_rom_crc.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace esphome::efr32_ota {

static const char *const TAG = "efr32_ota";

/// Gecko Bootloader menu prompt. It prints this after the reset sequence.
static const char MENU_PROMPT[] = "BL >";
static const size_t MENU_LEN = 4;

static const uint32_t MENU_TIMEOUT_MS = 5000;
static const uint32_t XMODEM_TIMEOUT_MS = 5000;
static const uint32_t MENU_CR_INTERVAL_MS = 500;

/// Firmware container magics accepted by the bootloader:
///   GBL: EB 17 A6 03 (what Silicon Labs ships as *.gbl / *.ota)
///   EBL: 45 42 4C 00 ("EBL")
static const uint8_t GBL_MAGIC[4] = {0xEB, 0x17, 0xA6, 0x03};
static const uint8_t EBL_MAGIC[4] = {0x45, 0x42, 0x4C, 0x00};

// ---------------------------------------------------------------------------
// setup / config
// ---------------------------------------------------------------------------

void Efr32Ota::setup() {
  if (this->uart_ == nullptr) {
    ESP_LOGE(TAG, "No UART configured");
    this->mark_failed();
    return;
  }
  if (this->reset_sw_ == nullptr || this->boot_sw_ == nullptr) {
    ESP_LOGE(TAG, "reset_switch and bootloader_switch are required");
    this->mark_failed();
    return;
  }

  // Leave the EFR32 in its normal (running) state.
  this->reset_efr32_normal_();

#ifdef USE_SERIAL_PROXY
  if (this->serial_proxy_ != nullptr) {
    ESP_LOGI(TAG, "serial_proxy is attached; the UART is handed over for the duration of an upgrade");
  }
#endif

  auto *base = web_server_base::global_web_server_base;
  if (base == nullptr) {
    ESP_LOGE(TAG, "web_server_base is missing; add a 'web_server:' block");
    this->mark_failed();
    return;
  }
  base->add_handler(this);

  ESP_LOGI(TAG, "EFR32 firmware upload endpoint: %s", this->url_.c_str());
  ESP_LOGI(TAG, "  status: %s/status   info: /api/efr32/info", this->url_.c_str());
}

void Efr32Ota::dump_config() {
  ESP_LOGCONFIG(TAG, "EFR32 OTA:");
  ESP_LOGCONFIG(TAG, "  Upload URL: %s", this->url_.c_str());
  ESP_LOGCONFIG(TAG, "  Reset switch: %s", LOG_STR_ARG(this->reset_sw_->get_log_name()));
  ESP_LOGCONFIG(TAG, "  Bootloader switch: %s", LOG_STR_ARG(this->boot_sw_->get_log_name()));
  ESP_LOGCONFIG(TAG, "  Bootloader entry timing: %" PRIu32 " ms / %" PRIu32 " ms", this->bootloader_delay_ms_,
                this->reset_delay_ms_);
  ESP_LOGCONFIG(TAG, "  Max upload size: %u bytes", static_cast<unsigned>(this->max_upload_size_));
#ifdef USE_SERIAL_PROXY
  ESP_LOGCONFIG(TAG, "  serial_proxy handover: %s", this->serial_proxy_ != nullptr ? "enabled" : "not configured");
#endif
#ifdef USE_UART_TCP
  ESP_LOGCONFIG(TAG, "  uart_tcp handover: %s", this->uart_tcp_ != nullptr ? "enabled" : "not configured");
#endif
  ESP_LOGCONFIG(TAG, "  Verbose bootloader output: %s", YESNO(this->verbose_));
}

// ---------------------------------------------------------------------------
// staging area (the app partition we are not running from)
// ---------------------------------------------------------------------------

const esp_partition_t *Efr32Ota::find_staging_partition_() {
  const esp_partition_t *running = esp_ota_get_running_partition();
  if (running == nullptr) {
    ESP_LOGE(TAG, "esp_ota_get_running_partition() returned null");
    return nullptr;
  }

  // esp_ota_get_next_update_partition() is what the reference firmware uses.
  const esp_partition_t *next = esp_ota_get_next_update_partition(nullptr);
  if (next != nullptr && next != running && next->size >= this->max_upload_size_) {
    return next;
  }

  // Fall back to any app slot that is neither the running one nor the factory image.
  esp_partition_iterator_t it = esp_partition_find(ESP_PARTITION_TYPE_APP, ESP_PARTITION_SUBTYPE_ANY, nullptr);
  while (it != nullptr) {
    const esp_partition_t *p = esp_partition_get(it);
    if (p != running && p->subtype != ESP_PARTITION_SUBTYPE_APP_FACTORY && p->size >= this->max_upload_size_) {
      esp_partition_iterator_release(it);
      return p;
    }
    it = esp_partition_next(it);
  }
  esp_partition_iterator_release(it);

  ESP_LOGE(TAG, "No spare app partition big enough for %u bytes", static_cast<unsigned>(this->max_upload_size_));
  return nullptr;
}

bool Efr32Ota::open_staging_() {
  this->close_staging_();
  const esp_partition_t *target = this->find_staging_partition_();
  if (target == nullptr) {
    return false;
  }
  this->staging_ = target;
  this->staged_ = 0;
  this->erased_ = 0;
  this->sector_fill_ = 0;
  this->received_ = 0;
  this->header_fill_ = 0;
  ESP_LOGD(TAG, "Staging firmware in partition '%s' @ 0x%06" PRIX32 " (%u bytes)", target->label,
           static_cast<uint32_t>(target->address), static_cast<unsigned>(target->size));
  return true;
}

void Efr32Ota::close_staging_() {
  this->staging_ = nullptr;
  this->sector_fill_ = 0;
}

/// Erase [0, end) sector by sector, yielding to the scheduler between sectors.
bool Efr32Ota::ensure_erased_(size_t end) {
  if (this->staging_ == nullptr) {
    return false;
  }
  size_t need = (end + STAGING_SECTOR - 1) & ~(STAGING_SECTOR - 1);
  if (need > this->staging_->size) {
    ESP_LOGE(TAG, "Erase beyond partition: %u > %u", static_cast<unsigned>(need),
             static_cast<unsigned>(this->staging_->size));
    return false;
  }
  while (this->erased_ < need) {
    esp_err_t err = esp_partition_erase_range(this->staging_, this->erased_, STAGING_SECTOR);
    if (err != ESP_OK) {
      ESP_LOGE(TAG, "erase_range(0x%X) failed: %d", static_cast<unsigned>(this->erased_), static_cast<int>(err));
      return false;
    }
    this->erased_ += STAGING_SECTOR;
    // ~35 ms per sector; yield so lwIP and the main loop keep running.
    vTaskDelay(1);
  }
  return true;
}

bool Efr32Ota::write_sector_(const uint8_t *src, size_t len) {
  if (this->staging_ == nullptr || len == 0) {
    return this->staging_ != nullptr;
  }
  if (len % 4 != 0) {
    ESP_LOGE(TAG, "Unaligned write length %u", static_cast<unsigned>(len));
    return false;
  }
  if (this->staged_ + len > this->staging_->size) {
    ESP_LOGE(TAG, "Staging overflow: %u + %u", static_cast<unsigned>(this->staged_), static_cast<unsigned>(len));
    return false;
  }
  if (!this->ensure_erased_(this->staged_ + len)) {
    return false;
  }
  esp_err_t err = esp_partition_write(this->staging_, this->staged_, src, len);
  if (err != ESP_OK) {
    ESP_LOGE(TAG, "partition_write(0x%X, %u) failed: %d", static_cast<unsigned>(this->staged_),
             static_cast<unsigned>(len), static_cast<int>(err));
    return false;
  }
  this->staged_ += len;
  return true;
}

size_t Efr32Ota::read_staging_(size_t offset, uint8_t *dst, size_t len) {
  if (this->staging_ == nullptr || offset + len > this->staged_) {
    ESP_LOGE(TAG, "Read out of range: %u + %u > %u", static_cast<unsigned>(offset), static_cast<unsigned>(len),
             static_cast<unsigned>(this->staged_));
    return 0;
  }
  if (esp_partition_read(this->staging_, offset, dst, len) != ESP_OK) {
    return 0;
  }
  return len;
}

bool Efr32Ota::check_header_() {
  if (this->header_fill_ < 4) {
    this->fail_reason_ = "file too small";
    return false;
  }
  if (memcmp(this->header_, GBL_MAGIC, 4) == 0) {
    ESP_LOGI(TAG, "Firmware is a GBL image (encrypted GBL is decrypted by the EFR32 itself)");
    return true;
  }
  if (memcmp(this->header_, EBL_MAGIC, 4) == 0) {
    ESP_LOGI(TAG, "Firmware is an EBL image");
    return true;
  }
  ESP_LOGE(TAG, "Unknown firmware header %02X %02X %02X %02X (expected GBL EB17A603 or EBL 45424C00)",
           this->header_[0], this->header_[1], this->header_[2], this->header_[3]);
  this->fail_reason_ = "not a GBL/EBL firmware file";
  return false;
}

/// Flush the tail, validate the image and hand over to the state machine.
/// Returns 0 on success, otherwise an HTTP status code.
int Efr32Ota::finalize_upload_() {
  if (this->staging_ == nullptr) {
    this->fail_reason_ = "staging area lost";
    return 500;
  }
  if (this->sector_fill_ > 0) {
    size_t fill = this->sector_fill_;
    size_t aligned = (fill + 3) & ~static_cast<size_t>(3);
    memset(this->sector_buf_ + fill, 0xFF, aligned - fill);
    this->sector_fill_ = 0;
    if (!this->write_sector_(this->sector_buf_, aligned)) {
      this->fail_reason_ = "flash write failed";
      return 500;
    }
  }

  ESP_LOGI(TAG, "Upload finished: %u bytes received, %u bytes staged", static_cast<unsigned>(this->received_),
           static_cast<unsigned>(this->staged_));

  if (!this->check_header_()) {
    return 400;
  }

  // Read the first bytes back: a write into a non-erased sector would silently
  // AND the bits and we would push corrupt data to the bootloader.
  uint8_t check[4];
  if (this->read_staging_(0, check, 4) == 4 && memcmp(check, this->header_, 4) != 0) {
    ESP_LOGE(TAG, "Readback mismatch: %02X%02X%02X%02X != %02X%02X%02X%02X", check[0], check[1], check[2], check[3],
             this->header_[0], this->header_[1], this->header_[2], this->header_[3]);
    this->fail_reason_ = "flash readback mismatch";
    return 500;
  }

  this->total_ = this->staged_;
  this->sent_ = 0;
  return 0;
}

// ---------------------------------------------------------------------------
// HTTP
// ---------------------------------------------------------------------------

/// Path part of the request target.
///
/// Some clients put an absolute URI in the request line ("POST http://host/path
/// HTTP/1.1") — curl does this when it retries a request after a Digest challenge.
/// Browsers send the plain path, but both forms must resolve to the same handler.
static StringRef request_path_(AsyncWebServerRequest *request, char (&buf)[AsyncWebServerRequest::URL_BUF_SIZE]) {
  StringRef url = request->url_to(buf);
  if (url.size() > 8 && (strncmp(buf, "http://", 7) == 0 || strncmp(buf, "https://", 8) == 0)) {
    const char *scheme = strstr(buf, "://");
    const char *slash = scheme != nullptr ? strchr(scheme + 3, '/') : nullptr;
    if (slash != nullptr) {
      url = StringRef(slash, strlen(slash));
    }
  }
  return url;
}

bool Efr32Ota::canHandle(AsyncWebServerRequest *request) const {
  const auto method = request->method();
  if (method != HTTP_GET && method != HTTP_POST) {
    return false;
  }
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  StringRef url = request_path_(request, url_buf);

  if (url == this->url_) {
    return true;
  }
  if (method == HTTP_GET) {
    if (url == (this->url_ + "/status")) {
      return true;
    }
    if (url == "/api/efr32/info") {
      return true;
    }
  }
  return false;
}

void Efr32Ota::handleRequest(AsyncWebServerRequest *request) {
  if (request->method() == HTTP_GET) {
    char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
    StringRef url = request_path_(request, url_buf);
    if (url == "/api/efr32/info") {
      this->send_info_(request);
    } else {
      this->send_status_(request);
    }
    return;
  }

  // POST: the body has been fully consumed here, which is the only safe moment to
  // answer. handleUpload() only records the outcome.
  if (this->has_pending_reply_) {
    this->has_pending_reply_ = false;
    this->reply_(request, this->pending_code_, this->pending_status_, this->pending_message_);
    return;
  }
  if (this->upload_started_ && this->staging_ != nullptr) {
    // ESPHome does not always deliver the final callback; finish here instead.
    ESP_LOGW(TAG, "POST ended without the final upload callback, flushing %u bytes",
             static_cast<unsigned>(this->received_));
    this->upload_started_ = false;
    int err = this->finalize_upload_();
    if (err != 0) {
      const char *reason = this->fail_reason_ != nullptr ? this->fail_reason_ : "upload failed";
      this->close_staging_();
      this->state_ = STATE_FAILED;
      this->state_started_ = millis();
      this->reply_(request, err, "error", reason);
      return;
    }
    char msg[128];
    snprintf(msg, sizeof(msg), "received %u bytes, starting EFR32 upgrade", static_cast<unsigned>(this->staged_));
    this->reply_(request, 200, "accepted", msg);
    this->state_ = STATE_VALIDATING;
    this->state_started_ = millis();
    return;
  }
  this->reply_(request, 400, "error", "send the firmware as multipart/form-data");
}

void Efr32Ota::handleUpload(AsyncWebServerRequest *request, const PlatformString &filename, size_t index, uint8_t *data,
                            size_t len, bool final) {
  // ESPHome emits: start (len == 0), data chunks (index unreliable), end (final).
  // A single multipart request can produce more than one start event, so gate the
  // initialisation on upload_started_ instead of on index.
  if (len == 0 && !final) {
    if (this->upload_started_) {
      return;  // later part of the same request
    }
    if (this->state_ != STATE_IDLE && this->state_ != STATE_SUCCESS && this->state_ != STATE_FAILED) {
      ESP_LOGW(TAG, "Rejecting upload: upgrade already running (%s)", this->state_name_());
      this->defer_reply_(409, "busy", "an upgrade is already running");
      return;
    }
    if (!this->open_staging_()) {
      this->defer_reply_(500, "error", "no spare partition to stage the firmware");
      return;
    }
    this->upload_started_ = true;
    this->state_ = STATE_RECEIVING;
    this->state_started_ = millis();
    this->last_data_ms_ = millis();
    this->fail_reason_ = nullptr;
    this->ncp_ok_ = false;
    ESP_LOGI(TAG, "Receiving firmware '%s'", filename.c_str());
    return;
  }

  if (final) {
    if (!this->upload_started_) {
      return;
    }
    this->upload_started_ = false;
    int err = this->finalize_upload_();
    if (err != 0) {
      const char *reason = this->fail_reason_ != nullptr ? this->fail_reason_ : "upload failed";
      ESP_LOGE(TAG, "Upload rejected: %s", reason);
      this->close_staging_();
      this->state_ = STATE_FAILED;
      this->state_started_ = millis();
      this->defer_reply_(err, "error", reason);
      return;
    }
    char msg[128];
    snprintf(msg, sizeof(msg), "received %u bytes, starting EFR32 upgrade", static_cast<unsigned>(this->staged_));
    this->defer_reply_(200, "accepted", msg);
    this->state_ = STATE_VALIDATING;
    this->state_started_ = millis();
    return;
  }

  if (!this->upload_started_ || this->staging_ == nullptr || len == 0) {
    return;
  }

  this->last_data_ms_ = millis();

  // Cache the first bytes for the container check.
  if (this->header_fill_ < sizeof(this->header_)) {
    size_t take = sizeof(this->header_) - this->header_fill_;
    if (take > len) {
      take = len;
    }
    memcpy(this->header_ + this->header_fill_, data, take);
    this->header_fill_ += take;
  }

  size_t offset = 0;
  while (offset < len) {
    size_t space = STAGING_SECTOR - this->sector_fill_;
    size_t take = (len - offset) < space ? (len - offset) : space;
    memcpy(this->sector_buf_ + this->sector_fill_, data + offset, take);
    this->sector_fill_ += take;
    this->received_ += take;
    offset += take;

    if (this->sector_fill_ >= STAGING_SECTOR) {
      this->sector_fill_ = 0;
      if (!this->write_sector_(this->sector_buf_, STAGING_SECTOR)) {
        this->fail_reason_ = "flash write failed";
        this->upload_started_ = false;
        this->close_staging_();
        this->state_ = STATE_FAILED;
        this->state_started_ = millis();
        this->defer_reply_(500, "error", "flash write failed");
        return;
      }
    }
  }

  if (this->received_ / (64 * 1024) != (this->received_ - len) / (64 * 1024)) {
    ESP_LOGI(TAG, "Received %u bytes", static_cast<unsigned>(this->received_));
  }
}

void Efr32Ota::defer_reply_(int code, const char *status, const char *message) {
  this->pending_code_ = code;
  this->pending_status_ = status;
  snprintf(this->pending_message_, sizeof(this->pending_message_), "%s", message);
  this->has_pending_reply_ = true;
}

void Efr32Ota::reply_(AsyncWebServerRequest *request, int code, const char *status, const char *message) {
  char body[224];
  snprintf(body, sizeof(body), "{\"status\":\"%s\",\"message\":\"%s\"}", status, message);
  request->send(code, "application/json", body);
}

const char *Efr32Ota::state_name_() const {
  switch (this->state_) {
    case STATE_IDLE:
      return "idle";
    case STATE_RECEIVING:
      return "receiving";
    case STATE_VALIDATING:
      return "validating";
    case STATE_PREPARING:
      return "preparing";
    case STATE_FLASHING:
      return "flashing";
    case STATE_REBOOTING:
      return "rebooting";
    case STATE_VERIFYING:
      return "verifying";
    case STATE_SUCCESS:
      return "success";
    case STATE_FAILED:
      return "failed";
  }
  return "unknown";
}

void Efr32Ota::send_status_(AsyncWebServerRequest *request) {
  int progress = 0;
  if (this->state_ == STATE_FLASHING && this->total_ > 0) {
    progress = static_cast<int>(this->sent_ * 100 / this->total_);
  } else if (this->state_ == STATE_SUCCESS) {
    progress = 100;
  }

  const char *message = "";
  switch (this->state_) {
    case STATE_IDLE:
      message = "ready";
      break;
    case STATE_RECEIVING:
      message = "receiving firmware";
      break;
    case STATE_VALIDATING:
      message = "firmware received, validating";
      break;
    case STATE_PREPARING:
      message = "entering EFR32 bootloader";
      break;
    case STATE_FLASHING:
      message = "writing firmware to EFR32";
      break;
    case STATE_REBOOTING:
      message = "bootloader is verifying and writing the image";
      break;
    case STATE_VERIFYING:
      message = "waiting for the EFR32 application to start";
      break;
    case STATE_SUCCESS:
      message = "upgrade finished";
      break;
    case STATE_FAILED:
      message = this->fail_reason_ != nullptr ? this->fail_reason_ : "upgrade failed";
      break;
  }

  char body[480];
  snprintf(body, sizeof(body),
           "{\"status\":\"%s\",\"progress\":%d,\"received\":%u,\"sent\":%u,\"total\":%u,\"ncp_ok\":%s,"
           "\"verified\":%s,\"message\":\"%s\"}",
           this->state_name_(), progress, static_cast<unsigned>(this->received_), static_cast<unsigned>(this->sent_),
           static_cast<unsigned>(this->total_), this->ncp_ok_ ? "true" : "false",
           this->version_ == VERSION_OK ? "true" : "false", message);
  request->send(200, "application/json", body);
}

void Efr32Ota::send_info_(AsyncWebServerRequest *request) {
  char body[320];
  snprintf(body, sizeof(body),
           "{\"module\":\"EFR32MG21\",\"state\":\"%s\",\"max_upload_size\":%u,\"staged\":%u,\"ncp_ok\":%s}",
           this->state_name_(), static_cast<unsigned>(this->max_upload_size_), static_cast<unsigned>(this->staged_),
           this->ncp_ok_ ? "true" : "false");
  request->send(200, "application/json", body);
}

// ---------------------------------------------------------------------------
// UART glue
// ---------------------------------------------------------------------------

bool Efr32Ota::uart_write_(void *ctx, const uint8_t *data, uint16_t len) {
  auto *self = static_cast<Efr32Ota *>(ctx);
  // write_array() returns void: on ESP-IDF it blocks in uart_write_bytes() until the
  // driver has accepted every byte, and marks the component failed if it did not.
  // There is nothing to report here that the state machine could act on, so this stays
  // a plain "handed to the driver" acknowledgement.
  self->uart_->write_array(data, len);
  return true;
}

bool Efr32Ota::uart_read_(void *ctx, uint8_t *byte) {
  auto *self = static_cast<Efr32Ota *>(ctx);
  return self->read_byte_(byte);
}

/// Non-blocking single-byte read.
///
/// UARTComponent::read_array() (and therefore read_byte()) is not a "poll" API: when the
/// buffer is empty it waits up to 100 ms and then logs
/// "Reading from UART timed out at byte 0!" at ERROR level. Every wait for the NCP in
/// this component is a poll loop, so calling it directly flooded the log with hundreds of
/// errors per second and, worse, each miss cost 100 ms -- the bootloader's "BL >" prompt
/// and every XMODEM ACK were sampled that slowly. Checking available() first keeps the
/// call O(1) and silent, which is what the callers assume.
bool Efr32Ota::read_byte_(uint8_t *byte) {
  if (this->uart_->available() == 0) {
    return false;
  }
  return this->uart_->read_byte(byte);
}

// ---------------------------------------------------------------------------
// hardware sequences
// ---------------------------------------------------------------------------

/// Both switches are configured with inverted: true, so turn_on() drives the pin low.
///
/// BOOT is driven high first, on purpose. After an upload the pin may still be low (the
/// upload entry sequence drives it low, and the bootloader has been listening on the
/// UART since). A reset with BOOT low would put the NCP straight back into the
/// bootloader instead of the new application -- the EFR32 answers with a bootloader
/// message, never with an EZSP frame, and the upgrade looks like it failed when in
/// fact it was never started. Reset is held for 100 ms so the chip sees a clean edge.
void Efr32Ota::pulse_reset_() {
  this->boot_sw_->turn_off();
  this->reset_sw_->turn_on();
  delay(10);
  this->reset_sw_->turn_off();
  delay(100);
}

/// Enter the Gecko bootloader. Same timing as ezspLaunchStandaloneBootloader() in the
/// reference firmware: nRST low -> BOOT low -> nRST high -> (300 ms) -> BOOT high.
void Efr32Ota::enter_bootloader_() {
  this->reset_sw_->turn_on();
  delay(this->bootloader_delay_ms_);
  this->boot_sw_->turn_on();
  delay(this->bootloader_delay_ms_);
  this->reset_sw_->turn_off();
  delay(this->reset_delay_ms_);
  this->boot_sw_->turn_off();
}

void Efr32Ota::reset_efr32_normal_() {
  this->boot_sw_->turn_off();
  this->reset_sw_->turn_off();
}

/// Take the UART away from every other local reader for the duration of the upgrade.
///
/// serial_proxy (when a client is subscribed) and the raw TCP bridge (z2m's tcp://
/// port) both read this UART. Their readers would eat the bootloader's ACK/NAK before
/// the XMODEM sender sees them, and a client write would land in the middle of the
/// XMODEM stream.
///
/// Both expose acquire()/release(): acquire() stops the read path, drops buffered
/// input and -- for the bridge -- suspends forwarding while keeping the TCP connection
/// open, so a client such as Zigbee2MQTT does not reconnect in a loop.
void Efr32Ota::release_uart_() {
#ifdef USE_SERIAL_PROXY
  if (this->serial_proxy_ != nullptr && !this->uart_released_) {
    if (!this->serial_proxy_->acquire("efr32_ota")) {
      ESP_LOGW(TAG, "serial_proxy refused to hand over the UART; the transfer may see stale ACKs");
    }
    this->uart_released_ = true;
  }
#endif
#ifdef USE_UART_TCP
  if (this->uart_tcp_ != nullptr && !this->uart_tcp_acquired_) {
    if (!this->uart_tcp_->acquire("efr32_ota")) {
      ESP_LOGW(TAG, "uart_tcp refused to hand over the UART; the transfer may see stale ACKs");
    }
    this->uart_tcp_acquired_ = true;
  }
#endif
}

/// Let serial_proxy subscribers and the TCP bridge serve the port again.
void Efr32Ota::reclaim_uart_() {
#ifdef USE_SERIAL_PROXY
  if (this->serial_proxy_ != nullptr && this->uart_released_) {
    this->serial_proxy_->release();
    this->uart_released_ = false;
  }
#endif
#ifdef USE_UART_TCP
  if (this->uart_tcp_ != nullptr && this->uart_tcp_acquired_) {
    this->uart_tcp_->release();
    this->uart_tcp_acquired_ = false;
  }
#endif
}

void Efr32Ota::begin_upgrade_() {
  ESP_LOGI(TAG, "Entering EFR32 standalone bootloader");

  this->release_uart_();

  // Drop whatever the NCP was saying so the menu scan starts clean.
  uint8_t dummy;
  for (int i = 0; i < 512 && this->read_byte_(&dummy); i++) {
  }
  memset(this->menu_window_, 0, sizeof(this->menu_window_));

  this->enter_bootloader_();

  this->state_ = STATE_PREPARING;
  this->state_started_ = millis();
  this->last_cr_ms_ = millis();
}

void Efr32Ota::abort_upgrade_(const char *reason) {
  ESP_LOGE(TAG, "Upgrade aborted: %s", reason);
  this->fail_reason_ = reason;
  this->state_ = STATE_FAILED;
  this->state_started_ = millis();
  // Leaving BOOT low here would keep the NCP in the bootloader for good, so the pin is
  // released first. The reset is what actually gets the application running again -- and
  // this path only runs when the image was never written, so it cannot interrupt a write.
  this->reset_efr32_normal_();
  this->pulse_reset_();
  this->close_staging_();
  this->reclaim_uart_();
}

/// EOT has been acknowledged. The transfer is over, but the upgrade is not: this
/// bootloader verifies the image and then writes it, which takes 6-10 s on the reference
/// hardware. Resetting the NCP now would interrupt the write and leave it without a
/// valid application -- which is exactly the "transfer finished, upgrade failed" pattern
/// seen in the field. So no reset here: wait for the bootloader itself to come back.
void Efr32Ota::finish_upgrade_() {
  ESP_LOGI(TAG, "All %u bytes acknowledged; waiting for the bootloader to verify and write the image",
           static_cast<unsigned>(this->sent_));
  this->close_staging_();
  this->bootloader_menu_back_ = false;
  memset(this->menu_window_, 0, sizeof(this->menu_window_));
  this->post_eot_line_len_ = 0;
  this->state_ = STATE_REBOOTING;
  this->state_started_ = millis();
}

/// Append the bytes the bootloader prints during verification to a line buffer so the
/// log shows its progress instead of a byte soup. Verbose only.
void Efr32Ota::log_post_eot_bytes_(const uint8_t *data, size_t len) {
  if (!this->verbose_) {
    return;
  }
  for (size_t i = 0; i < len; i++) {
    char c = static_cast<char>(data[i]);
    if (c == '\n' || c == '\r') {
      if (this->post_eot_line_len_ > 0) {
        this->post_eot_line_[this->post_eot_line_len_] = '\0';
        ESP_LOGD(TAG, "BL: %s", this->post_eot_line_);
        this->post_eot_line_len_ = 0;
      }
      continue;
    }
    if (c < 0x20 || c > 0x7E) {
      // Non-printable: keep the log readable, but do not hide the byte.
      if (this->post_eot_line_len_ + 5 < sizeof(this->post_eot_line_)) {
        this->post_eot_line_len_ +=
            snprintf(this->post_eot_line_ + this->post_eot_line_len_, sizeof(this->post_eot_line_) - this->post_eot_line_len_,
                     "\\x%02X", static_cast<unsigned>(data[i]));
      }
      continue;
    }
    if (this->post_eot_line_len_ + 1 < sizeof(this->post_eot_line_)) {
      this->post_eot_line_[this->post_eot_line_len_++] = c;
    }
  }
}

/// Post-transfer wait. Returns true once the bootloader has finished, false while it is
/// still busy. Called from loop(), never blocks: every pass costs one available() check.
///
/// The wait is a fixed POST_EOT_SETTLE_MS. This bootloader verifies and decrypts the
/// image for several seconds after the last XMODEM byte and prints nothing while doing
/// it, so silence must not be read as "finished": resetting the NCP in that window
/// aborts the write. If the "BL >" menu does come back the image is already in place
/// and the wait can end early.
bool Efr32Ota::watch_post_eot_() {
  // Byte-at-a-time through read_byte_(), not read_array(): the latter blocks 100 ms and
  // logs an ERROR whenever the buffer runs dry between two calls, and the bootloader
  // pauses for seconds at a time while it erases and verifies.
  uint8_t b;
  while (this->read_byte_(&b)) {
    // Same sliding window the menu scan uses: "BL >" can arrive glued to the tail of a
    // progress line, so a substring search over the window is what catches it.
    memmove(this->menu_window_, this->menu_window_ + 1, MENU_LEN - 1);
    this->menu_window_[MENU_LEN - 1] = b;
    if (memcmp(this->menu_window_, MENU_PROMPT, MENU_LEN) == 0) {
      this->bootloader_menu_back_ = true;
    }
    this->log_post_eot_bytes_(&b, 1);
  }

  if (this->bootloader_menu_back_) {
    ESP_LOGI(TAG, "Bootloader finished writing the image and its menu is back");
    return true;
  }

  const uint32_t elapsed = millis() - this->state_started_;
  if (elapsed >= POST_EOT_SETTLE_MS) {
    ESP_LOGI(TAG, "Waited %" PRIu32 " ms after EOT for the bootloader to verify, decrypt and write the image",
             elapsed);
    return true;
  }
  return false;
}

void Efr32Ota::reset_version_() {
  // Drop whatever is left from the write phase: it predates the reset.
  uint8_t dummy;
  for (int i = 0; i < 512 && this->read_byte_(&dummy); i++) {
  }
  this->ash_reset_();
  this->version_ = VERSION_PENDING;
  this->ver_started_ = millis();
}

void Efr32Ota::ash_reset_() {
  this->ash_index_ = 0;
  this->ash_crc_ = ASH_CRC_INIT;
  this->ash_escaped_ = false;
  this->ash_discarding_ = false;
  this->ash_poisoned_ = false;
}

/// Byte-at-a-time ASH frame scanner, reduced to what a RSTACK needs: unescape, bound
/// the body, CRC over body + CRC bytes (init 0xFFFF, zero when correct), accept only
/// control 0xC1 / version 0x02 with a body of exactly three bytes.
bool Efr32Ota::feed_ash_byte_(uint8_t byte) {
  if (byte == ASH_FLAG_BYTE) {
    const bool complete = !this->ash_discarding_ && !this->ash_poisoned_ && !this->ash_escaped_ &&
                          this->ash_index_ == ASH_RSTACK_FRAME_SIZE && this->ash_crc_ == 0;
    const bool rstack = complete && this->ash_body_[0] == ASH_RSTACK_CONTROL &&
                        this->ash_body_[1] == ASH_PROTOCOL_VERSION;
    this->ash_reset_();
    return rstack;
  }
  if (byte == ASH_CANCEL_BYTE) {
    this->ash_reset_();
    return false;
  }
  if (this->ash_discarding_ || (byte == ASH_WAKE_BYTE && this->ash_index_ == 0)) {
    return false;
  }
  switch (byte) {
    case ASH_SUBSTITUTE_BYTE:
      this->ash_discarding_ = true;
      return false;
    case ASH_XON_BYTE:
    case ASH_XOFF_BYTE:
      return false;
    case ASH_ESCAPE_BYTE:
      this->ash_escaped_ = true;
      return false;
    default:
      break;
  }
  uint8_t value = byte;
  if (this->ash_escaped_) {
    this->ash_escaped_ = false;
    value = static_cast<uint8_t>(byte ^ ASH_XOR_BYTE);
  }
  if (this->ash_index_ >= ASH_RSTACK_FRAME_SIZE) {
    // Longer than an RSTACK: a DATA frame or noise, not what we are waiting for.
    this->ash_poisoned_ = true;
    return false;
  }
  if (this->ash_index_ < sizeof(this->ash_body_)) {
    this->ash_body_[this->ash_index_] = value;
  }
  this->ash_index_++;
  this->ash_crc_ = crc16be(&value, 1, this->ash_crc_);
  return false;
}

/// Collect the NCP's post-reset announcement one loop() pass at a time.
///
/// Nothing is sent to the NCP here. A reset NCP's ASH stack emits an RSTACK on its own;
/// a CRC-valid RSTACK proves the application is executing, while the bootloader (which
/// never speaks ASH) produces none.
VersionState Efr32Ota::poll_version_() {
  uint8_t b;
  while (this->read_byte_(&b)) {
    if (this->feed_ash_byte_(b)) {
      ESP_LOGI(TAG, "EFR32 announced itself with an ASH RSTACK: the new image is running");
      this->version_ = VERSION_OK;
      return VERSION_OK;
    }
    if (this->verbose_) {
      ESP_LOGD(TAG, "RSTACK scan: 0x%02X", b);
    }
  }

  if (millis() - this->ver_started_ >= RSTACK_TIMEOUT_MS) {
    ESP_LOGE(TAG, "No ASH RSTACK from the EFR32 within %" PRIu32 " ms of the reset", RSTACK_TIMEOUT_MS);
    this->version_ = VERSION_TIMEOUT;
    return VERSION_TIMEOUT;
  }
  return VERSION_PENDING;
}


// ---------------------------------------------------------------------------
// state machine
// ---------------------------------------------------------------------------

void Efr32Ota::loop() {
  // Terminal states fall back to idle so the next upload is accepted.
  if ((this->state_ == STATE_SUCCESS || this->state_ == STATE_FAILED) &&
      millis() - this->state_started_ > 60000) {
    this->state_ = STATE_IDLE;
    this->state_started_ = millis();
  }

  // A client that vanished mid-upload must not leave the component stuck.
  if (this->state_ == STATE_RECEIVING && this->upload_started_ &&
      millis() - this->last_data_ms_ > UPLOAD_STALL_MS) {
    ESP_LOGW(TAG, "Upload stalled for %" PRIu32 " ms, releasing state", UPLOAD_STALL_MS);
    this->upload_started_ = false;
    this->close_staging_();
    this->state_ = STATE_FAILED;
    this->fail_reason_ = "upload stalled (client disconnected?)";
    this->state_started_ = millis();
  }

  switch (this->state_) {
    case STATE_VALIDATING: {
      // Let the HTTP response leave the device before touching the EFR32.
      if (millis() - this->state_started_ < 400) {
        break;
      }
      this->xmodem_.begin();
      this->sent_ = 0;
      this->begin_upgrade_();
      break;
    }

    case STATE_PREPARING: {
      if (millis() - this->state_started_ > MENU_TIMEOUT_MS) {
        this->abort_upgrade_("bootloader menu 'BL >' not seen");
        return;
      }
      uint8_t b;
      while (this->read_byte_(&b)) {
        if (this->verbose_) {
          if (b >= 0x20 && b < 0x7F) {
            ESP_LOGD(TAG, "BL: '%c' (0x%02X)", b, b);
          } else {
            ESP_LOGD(TAG, "BL: 0x%02X", b);
          }
        }
        memmove(this->menu_window_, this->menu_window_ + 1, MENU_LEN - 1);
        this->menu_window_[MENU_LEN - 1] = b;
        if (memcmp(this->menu_window_, MENU_PROMPT, MENU_LEN) == 0) {
          ESP_LOGI(TAG, "Bootloader menu detected, selecting 'upload gbl'");
          const uint8_t cmd = '1';
          this->uart_->write_array(&cmd, 1);
          this->state_started_ = millis();
          this->state_ = STATE_FLASHING;
          // Wait for 'C' inside the flashing state's first pass.
          this->xmodem_.begin();
          if (!this->xmodem_.wait_start(XMODEM_TIMEOUT_MS)) {
            this->abort_upgrade_("bootloader did not start XMODEM");
          }
          return;
        }
      }
      if (millis() - this->last_cr_ms_ > MENU_CR_INTERVAL_MS) {
        const uint8_t cr = '\n';
        this->uart_->write_array(&cr, 1);
        this->last_cr_ms_ = millis();
      }
      break;
    }

    case STATE_FLASHING: {
      size_t remaining = this->total_ - this->sent_;
      size_t chunk = remaining < TRANSFER_CHUNK ? remaining : TRANSFER_CHUNK;
      if (chunk == 0) {
        this->abort_upgrade_("nothing to send");
        return;
      }
      uint8_t buf[TRANSFER_CHUNK];
      if (this->read_staging_(this->sent_, buf, chunk) != chunk) {
        this->abort_upgrade_("cannot read staged firmware");
        return;
      }
      XmodemResult res = this->xmodem_.send(buf, chunk, chunk == remaining);
      if (res != XMODEM_OK) {
        this->abort_upgrade_(xmodem_result_to_str(res));
        return;
      }
      this->sent_ += chunk;

      if (chunk == remaining) {
        this->finish_upgrade_();
      } else if (this->sent_ - this->last_progress_log_ >= 16 * 1024) {
        this->last_progress_log_ = this->sent_;
        ESP_LOGI(TAG, "Flashing: %u / %u bytes (%u%%)", static_cast<unsigned>(this->sent_),
                 static_cast<unsigned>(this->total_), static_cast<unsigned>(this->sent_ * 100 / this->total_));
      }
      break;
    }

    case STATE_REBOOTING: {
      // Nothing here blocks: the bootloader needs a while to verify and write, and the
      // wait is spread across loop() passes so the task watchdog stays fed.
      if (!this->watch_post_eot_()) {
        break;
      }
      // Release BOOT first, then nRST, so the NCP comes up running the new image
      // instead of re-entering the bootloader. Nothing is sent afterwards: the NCP
      // announces itself with its own ASH RSTACK.
      this->reset_efr32_normal_();
      this->pulse_reset_();
      this->reset_version_();
      this->state_ = STATE_VERIFYING;
      this->state_started_ = millis();
      break;
    }

    case STATE_VERIFYING: {
      VersionState res = this->poll_version_();
      if (res == VERSION_PENDING) {
        break;
      }
      if (res == VERSION_OK) {
        // A CRC-valid ASH RSTACK arrived, so the application is running.
        ESP_LOGI(TAG, "EFR32 upgrade finished successfully");
        this->ncp_ok_ = true;
        this->state_ = STATE_SUCCESS;
      } else {
        ESP_LOGE(TAG, "EFR32 upgrade failed: no ASH RSTACK after the reset");
        this->fail_reason_ = "EFR32 did not start after the upgrade";
        // Leave the NCP in the best state available: BOOT released and one more reset,
        // so a chip that is still sitting in the bootloader gets a chance to start the
        // image before the user is told the upgrade failed.
        this->reset_efr32_normal_();
        this->pulse_reset_();
        this->state_ = STATE_FAILED;
      }
      this->reclaim_uart_();
      this->state_started_ = millis();
      break;
    }

    default:
      break;
  }
}

}  // namespace esphome::efr32_ota

#endif  // USE_ESP32
