#pragma once

// efr32_ota — upgrade the EFR32MG21 Zigbee NCP from the ESPHome web UI.
//
// Architecture (follows the skill and the working ZB-GW03-MQTT reference code):
//
//   browser --POST multipart--> httpd task: stream the file into the spare app
//                                          partition, one flash sector at a time
//                                   |
//                          final callback: validate header/size
//                                   |
//                            loop(): pull EFR32 into the Gecko bootloader
//                                   (nRST low -> BOOT low -> nRST high -> BOOT high)
//                                   |
//                            wait "BL >" menu, send '1', wait 'C'
//                                   |
//                            XMODEM-CRC, 128-byte blocks, 1 KB per loop pass
//                                   |
//                            EOT acknowledged -> reset -> listen on UART
//
// Two things are deliberately kept out of the HTTP callback:
//   * the XMODEM conversation (it is bidirectional and takes ~1 minute), and
//   * any long flash erase (a full-partition erase blocks the httpd task for ~20 s
//     and trips the task watchdog).
//
// The staging area is the *other* app partition: ESP-IDF refuses writes that land
// inside the running application region, and esp_ota_begin() rejects a partition
// that is not the running one, so plain esp_partition_erase_range()/write() on the
// spare slot is the only path that works on this board.
//
// Verification is the part that decides success, and the only trustworthy proof is
// the NCP answering an EZSP version command with a valid frame. Anything weaker
// (any byte arriving, the bootloader going quiet) is reported as a failure, because
// the Gecko bootloader ACKs every XMODEM block it receives even when it later
// refuses the image -- a transfer that "completed" says nothing about the result.

#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"

#ifdef USE_ESP32

#include <esp_ota_ops.h>
#include <esp_partition.h>

#include "esphome/components/switch/switch.h"
#include "esphome/components/uart/uart.h"
#include "esphome/components/web_server_base/web_server_base.h"

#ifdef USE_SERIAL_PROXY
#include "esphome/components/serial_proxy/serial_proxy.h"
#endif

#ifdef USE_UART_TCP
#include "esphome/components/uart_tcp/uart_tcp.h"
#endif

#include "xmodem.h"

namespace esphome::efr32_ota {

enum OtaState : uint8_t {
  STATE_IDLE = 0,
  STATE_RECEIVING,   // HTTP upload in progress, bytes are going to flash
  STATE_VALIDATING,  // upload finished, checking the firmware header
  STATE_PREPARING,   // pulling the EFR32 into the bootloader, waiting for "BL >"
  STATE_FLASHING,    // XMODEM transfer running
  STATE_REBOOTING,   // EOT accepted, waiting for the bootloader to verify + write
  STATE_VERIFYING,   // waiting for the NCP to announce its ASH stack after the reset
  STATE_SUCCESS,
  STATE_FAILED,
};

/// Progress of the non-blocking post-upgrade liveness check.
enum VersionState : uint8_t {
  VERSION_PENDING = 0,  // waiting for the NCP to announce itself
  VERSION_UNKNOWN,      // unused
  VERSION_OK,           // valid ASH RSTACK received: the application is running
  VERSION_TIMEOUT,      // nothing came back
};

/// One flash sector. Erase granularity == write granularity, so the upload path can
/// erase exactly the bytes it is about to write instead of wiping the whole slot.
static const size_t STAGING_SECTOR = 4096;
/// Bytes taken from flash per loop() pass: 1024 = 8 XMODEM blocks.
static const size_t TRANSFER_CHUNK = 1024;
/// Give up on an upload if the client stops sending for this long.
static const uint32_t UPLOAD_STALL_MS = 30000;
/// The NCP stops sending an XMODEM block when it still owes the host an ASH
/// acknowledgement (see docs/efr32_ota.md §9). Wait this long before giving up.
static const uint32_t XMODEM_BYTE_TIMEOUT_MS = 15000;
/// Two bytes suffice for every NCP baud rate (115200 = 174 us/byte).
static const uint32_t XMODEM_BYTE_GAP_MS = 5;

/// Time the bootloader needs after the last XMODEM byte before the image has been
/// verified, decrypted and written. nRST/BOOT must not be touched during that window,
/// so the wait is a fixed duration instead of being inferred from UART silence. It
/// matches the 15 s the reference upgrade_handler waits after the transfer.
static const uint32_t POST_EOT_SETTLE_MS = 15000;

/// ASH framing, the protocol the NCP speaks on this UART. After a reset the NCP's ASH
/// stack sends an RSTACK; a CRC-valid RSTACK is proof that the application is running
/// (the bootloader never emits ASH). Nothing has to be sent to the NCP for this.
static const uint8_t ASH_FLAG_BYTE = 0x7E;
static const uint8_t ASH_ESCAPE_BYTE = 0x7D;
static const uint8_t ASH_XOR_BYTE = 0x20;
static const uint8_t ASH_CANCEL_BYTE = 0x1A;
static const uint8_t ASH_SUBSTITUTE_BYTE = 0x18;
static const uint8_t ASH_XON_BYTE = 0x11;
static const uint8_t ASH_XOFF_BYTE = 0x13;
static const uint8_t ASH_WAKE_BYTE = 0xFF;
static const uint8_t ASH_RSTACK_CONTROL = 0xC1;
static const uint8_t ASH_PROTOCOL_VERSION = 0x02;
/// control + version + reset code + CRC16
static const size_t ASH_RSTACK_FRAME_SIZE = 5;
static const uint16_t ASH_CRC_INIT = 0xFFFF;
/// Leftovers from the bootloader can delay the RSTACK by about a second.
static const uint32_t RSTACK_TIMEOUT_MS = 10000;

class Efr32Ota : public Component, public AsyncWebHandler {
 public:
  // ---- configuration ----
  void set_uart(uart::UARTComponent *parent) { this->uart_ = parent; }
  void set_reset_switch(switch_::Switch *sw) { this->reset_sw_ = sw; }
  void set_bootloader_switch(switch_::Switch *sw) { this->boot_sw_ = sw; }
  void set_url(const std::string &url) { this->url_ = url; }
  void set_verbose(bool verbose) { this->verbose_ = verbose; }
  void set_max_upload_size(size_t bytes) { this->max_upload_size_ = bytes; }
  void set_bootloader_delay(uint32_t ms) { this->bootloader_delay_ms_ = ms; }
  void set_reset_delay(uint32_t ms) { this->reset_delay_ms_ = ms; }
  /// While an upgrade runs, take the UART away from serial_proxy (see docs §9).
#ifdef USE_SERIAL_PROXY
  void set_serial_proxy(serial_proxy::SerialProxy *proxy) { this->serial_proxy_ = proxy; }
#endif
#ifdef USE_UART_TCP
  /// TCP bridge sharing this UART; suspended while the upgrade runs.
  void set_uart_tcp(uart_tcp::UartTcp *bridge) { this->uart_tcp_ = bridge; }
#endif

  // ---- Component ----
  void setup() override;
  void loop() override;
  void dump_config() override;
  /// Must run before web_server (setup_priority::WIFI - 1) so the handler is
  /// registered before the HTTP server starts serving.
  float get_setup_priority() const override { return setup_priority::WIFI + 10.0f; }

  // ---- AsyncWebHandler ----
  bool canHandle(AsyncWebServerRequest *request) const override;
  void handleRequest(AsyncWebServerRequest *request) override;
  void handleUpload(AsyncWebServerRequest *request, const PlatformString &filename, size_t index, uint8_t *data,
                    size_t len, bool final) override;
  // NOLINTNEXTLINE(readability-identifier-naming)
  bool isRequestHandlerTrivial() const override { return false; }

 protected:
  // ---- UART glue for the XMODEM sender ----
  static bool uart_write_(void *ctx, const uint8_t *data, uint16_t len);
  static bool uart_read_(void *ctx, uint8_t *byte);
  /// Non-blocking single-byte read: returns false at once when nothing is buffered.
  /// UARTComponent::read_byte() must not be used as a poll -- it blocks 100 ms and logs
  /// an ERROR every time the buffer is empty.
  bool read_byte_(uint8_t *byte);

  // ---- upload path (httpd task) ----
  bool open_staging_();
  void close_staging_();
  const esp_partition_t *find_staging_partition_();
  bool ensure_erased_(size_t end);
  bool write_sector_(const uint8_t *src, size_t len);
  size_t read_staging_(size_t offset, uint8_t *dst, size_t len);
  bool check_header_();
  int finalize_upload_();
  void fail_upload_(int code, const char *reason);
  void defer_reply_(int code, const char *status, const char *message);
  void reply_(AsyncWebServerRequest *request, int code, const char *status, const char *message);

  // ---- upgrade state machine (loop) ----
  void begin_upgrade_();
  void abort_upgrade_(const char *reason);
  void finish_upgrade_();
  /// Feed the bytes the NCP sends after EOT. Returns true once the bootloader has
  /// finished verifying and writing the image and its "BL >" menu is back.
  bool watch_post_eot_();
  /// Drain the UART after EOT: verification progress is logged when verbose is on.
  void log_post_eot_bytes_(const uint8_t *data, size_t len);
  /// Feed one byte of NCP output to the ASH frame scanner. Returns true when a
  /// CRC-valid RSTACK completes, i.e. the application has announced itself.
  bool feed_ash_byte_(uint8_t byte);
  void ash_reset_();
  /// Wait (non-blocking) for the NCP to announce its ASH stack after the reset.
  VersionState poll_version_();
  /// Drain leftovers, restart the scanner and the timeout.
  void reset_version_();
  /// Drive nRST/BOOT into the Gecko bootloader (blocking, ~2 x bootloader_delay + reset).
  void enter_bootloader_();
  void pulse_reset_();
  void reset_efr32_normal_();
  void release_uart_();
  void reclaim_uart_();

  // ---- status ----
  void send_status_(AsyncWebServerRequest *request);
  void send_info_(AsyncWebServerRequest *request);
  const char *state_name_() const;

  // ---- hardware ----
  uart::UARTComponent *uart_{nullptr};
  switch_::Switch *reset_sw_{nullptr};
  switch_::Switch *boot_sw_{nullptr};
#ifdef USE_SERIAL_PROXY
  serial_proxy::SerialProxy *serial_proxy_{nullptr};
#endif
#ifdef USE_UART_TCP
  uart_tcp::UartTcp *uart_tcp_{nullptr};
  bool uart_tcp_acquired_{false};
#endif
  bool uart_released_{false};

  // ---- config ----
  std::string url_{"/api/efr32/ota"};
  uint32_t bootloader_delay_ms_{100};
  uint32_t reset_delay_ms_{300};
  size_t max_upload_size_{1536 * 1024};
  bool verbose_{false};

  // ---- staging ----
  const esp_partition_t *staging_{nullptr};
  size_t staged_{0};
  size_t erased_{0};
  uint8_t sector_buf_[STAGING_SECTOR]{};
  size_t sector_fill_{0};
  uint8_t header_[16]{};
  size_t header_fill_{0};
  size_t received_{0};
  uint32_t last_data_ms_{0};
  bool upload_started_{false};

  // ---- transfer ----
  XmodemSender xmodem_{&Efr32Ota::uart_write_, &Efr32Ota::uart_read_, this, XMODEM_BYTE_TIMEOUT_MS};
  size_t sent_{0};
  size_t total_{0};

  // ---- state machine ----
  OtaState state_{STATE_IDLE};
  uint32_t state_started_{0};
  uint32_t last_cr_ms_{0};
  const char *fail_reason_{nullptr};
  bool ncp_ok_{false};
  uint8_t menu_window_[4]{};
  uint32_t last_progress_log_{0};

  // ---- post-transfer phase (verify + write inside the bootloader) ----
  /// True once the bootloader's "BL >" menu came back, i.e. the image was written.
  bool bootloader_menu_back_{false};
  /// Bytes printed by the bootloader during the write phase (verbose logging).
  char post_eot_line_[96]{};
  size_t post_eot_line_len_{0};

  // ---- post-upgrade verification (ASH RSTACK scanner) ----
  VersionState version_{VERSION_UNKNOWN};
  /// Start of the current liveness wait.
  uint32_t ver_started_{0};
  uint8_t ash_body_[3]{};
  size_t ash_index_{0};
  uint16_t ash_crc_{ASH_CRC_INIT};
  bool ash_escaped_{false};
  bool ash_discarding_{false};
  bool ash_poisoned_{false};

  // ---- deferred HTTP reply ----
  bool has_pending_reply_{false};
  int pending_code_{200};
  const char *pending_status_{"ok"};
  char pending_message_[160]{};
};

}  // namespace esphome::efr32_ota

#endif  // USE_ESP32
