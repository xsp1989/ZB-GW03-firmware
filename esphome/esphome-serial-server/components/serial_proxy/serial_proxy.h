#pragma once

// serial_proxy -- maintained fork of ESPHome's upstream serial_proxy (log tag: zb_serial_proxy).
//
// Why not use the upstream component
// ----------------------------------
// The upstream serial_proxy is experimental: its interface may change at any time, and two
// of its behaviours conflict with running a firmware upgrade on the same UART:
//
//   1. As long as a subscriber exists, loop() keeps draining the UART and forwarding it to
//      the client. During an EFR32 upgrade it reads the bootloader ACK/NAK before the
//      XMODEM sender does, so the sender can only retry after a timeout, and a retransmitted
//      block can overwrite the one actually in flight, corrupting the image. Upstream has
//      no "pause reading" switch.
//   2. write_from_client() truncates the write to the stall budget when the TX buffer is
//      full and **silently drops** the tail bytes. For a framed protocol such as EZSP, a
//      lost byte invalidates the whole frame while the client only sees a timeout.
//
// This component keeps the API protocol compatible with serialx / aioesphomeapi (same
// messages, same instance-index semantics, same result codes) and rewrites only those two
// behaviours, plus an exclusive-access interface for other local components.
//
// Working with the upgrade component
// ----------------------------------
// When an upgrade starts it calls acquire(), and the component:
//   * stops the read path (no longer consumes UART bytes), and
//   * drains the RX buffer.
// The subscription is **kept**: the client does not have to reconnect; it just receives no
// data for a while, and bytes it writes are dropped with a warning
// ("is held by '<owner>'; dropping N bytes"). The subscription is not closed because that
// would make the client reconnect, creating extra traffic during the upgrade.
// release() restores the read path; anything the device said while the port was held is
// discarded and the subscriber continues to receive data.
//
// The upgrade component therefore gets a genuinely exclusive UART instead of relying on
// "unsubscribe first, then grab it" timing assumptions.

#include "esphome/core/defines.h"

#ifdef USE_SERIAL_PROXY

#include "esphome/core/component.h"
#include "esphome/core/hal.h"
#include "esphome/components/uart/uart.h"

// api_pb2.h is only included when the API is enabled; it holds SerialProxyDataReceived by value.
#ifdef USE_API
#include "esphome/components/api/api_pb2.h"
#endif

#ifdef USE_SERIAL_PROXY_USB_IDENTITY
namespace esphome::usb_uart {
class USBUartChannel;
}  // namespace esphome::usb_uart
namespace esphome::usb_host {
struct UsbDeviceInfo;
}  // namespace esphome::usb_host
#endif

#ifdef USE_SERIAL_PROXY_HOST_UART
namespace esphome::uart {
class HostUartComponent;
}  // namespace esphome::uart
#endif

namespace esphome::api {
class APIConnection;
namespace enums {
enum SerialProxyPortType : uint32_t;
enum SerialProxyRequestType : uint32_t;
enum SerialProxyMode : uint32_t;
}  // namespace enums
}  // namespace esphome::api

namespace esphome::serial_proxy {

/// Modem line state bits exchanged with API clients. The bit order is a stable
/// interface; new signals must use the next free bit.
enum SerialProxyLineStateFlag : uint32_t {
  SERIAL_PROXY_LINE_STATE_FLAG_RTS = 1 << 0,  ///< RTS
  SERIAL_PROXY_LINE_STATE_FLAG_DTR = 1 << 1,  ///< DTR
};

/// Result of a client-initiated operation, mapped by the API layer to
/// api::enums::SerialProxyStatus.
enum class SerialProxyResult : uint8_t {
  SERIAL_PROXY_RESULT_OK,               ///< Completed, or the request was accepted
  SERIAL_PROXY_RESULT_ASSUMED_SUCCESS,  ///< Platform cannot confirm TX drained; treated as success
  SERIAL_PROXY_RESULT_PORT_IN_USE,      ///< Rejected: the port is held by another connected client
  SERIAL_PROXY_RESULT_INVALID_ARGUMENT, ///< Argument out of range
  SERIAL_PROXY_RESULT_ERROR,            ///< Driver or hardware error
  SERIAL_PROXY_RESULT_TIMEOUT,          ///< TX did not drain within the timeout
  SERIAL_PROXY_RESULT_NOT_SUPPORTED,    ///< This instance does not support the operation
};

/// Maximum number of bytes read from the UART in one loop pass.
inline constexpr size_t SERIAL_PROXY_MAX_READ_SIZE = 256;

/// Total time client writes may block the main loop in one pass (shared by all instances).
inline constexpr uint32_t SERIAL_PROXY_MAX_WRITE_STALL_MS = 1000;

/// Maximum number of "wait for room, then write" slices per write request. The wait is
/// bounded; on timeout the remaining bytes are dropped and reported as an error instead
/// of being silently truncated like upstream.
inline constexpr uint8_t SERIAL_PROXY_WRITE_MAX_WAIT_STEPS = 3;
/// Maximum wait time per slice, in milliseconds.
inline constexpr uint32_t SERIAL_PROXY_WRITE_WAIT_MS = 30;

#ifdef USE_SERIAL_PROXY_TAP
/// Observes port traffic without owning the port and may inject its own bytes.
///
/// An observer is not a gatekeeper: it cannot suppress or rewrite data in either
/// direction, so a buggy tap cannot corrupt the stream.
class SerialProxyTap {
 public:
  /// Bytes read from the device, before they are forwarded to the subscriber.
  virtual void on_device_rx(const uint8_t *data, size_t len) = 0;

  /// Bytes the subscriber sent to the device, after they were written.
  virtual void on_client_tx(const uint8_t *data, size_t len) = 0;

  /// Whether the port must keep being read while no subscriber exists, so the tap can
  /// do its own protocol work.
  virtual bool tap_needs_port() const = 0;

  /// A client enabled protocol handling for this port. Any state the tap recorded from
  /// traffic it has not seen is now stale.
  virtual void on_protocol_enabled() = 0;

  /// A client explicitly disabled protocol handling, usually because it wants to change
  /// the device state (for example to flash firmware).
  virtual void on_protocol_disabled() = 0;

  /// The device behind the port disappeared (only USB UART can report this).
  virtual void on_device_disconnected() = 0;
};
#endif

class SerialProxy final : public uart::UARTDevice, public Component {
 public:
  void setup() override;
  void loop() override;
  void dump_config() override;
  float get_setup_priority() const override { return setup_priority::AFTER_CONNECTION; }

  // ---- Configuration (called by generated YAML code) ----
  void set_instance_index(uint32_t index) { this->instance_index_ = index; }
  void set_name(const char *name) { this->name_ = name; }
  void set_port_type(api::enums::SerialProxyPortType port_type) { this->port_type_ = port_type; }
  void set_rts_pin(GPIOPin *pin) { this->rts_pin_ = pin; }
  void set_dtr_pin(GPIOPin *pin) { this->dtr_pin_ = pin; }

  uint32_t get_instance_index() const { return this->instance_index_; }
  const char *get_name() const { return this->name_; }
  api::enums::SerialProxyPortType get_port_type() const { return this->port_type_; }

  // ---- Local exclusive access (for other components on the same UART) ----
  //
  // Called by the component that needs the port (the firmware upgrade). Returns false if
  // someone else already holds it. After acquire() the proxy no longer reads the UART and
  // no longer forwards anything to the subscriber.
  bool acquire(const char *owner);
  /// Returns the port. Bytes left in the buffer are discarded so the subscriber does not
  /// receive data it never requested.
  void release();
  /// Whether a local component currently holds the port.
  bool is_acquired() const { return this->owner_ != nullptr; }

  // ---- API client interface (signatures match upstream for direct API-layer use) ----
  SerialProxyResult set_mode_from_client(api::APIConnection *api_connection, api::enums::SerialProxyMode mode);
  SerialProxyResult configure(api::APIConnection *api_connection, uint32_t baudrate, bool flow_control, uint8_t parity,
                              uint8_t stop_bits, uint8_t data_size);
  SerialProxyResult serial_proxy_request(api::APIConnection *api_connection, api::enums::SerialProxyRequestType type);
  void write_from_client(api::APIConnection *api_connection, const uint8_t *data, size_t len);
  SerialProxyResult set_modem_pins(api::APIConnection *api_connection, uint32_t line_states);
  uint32_t get_modem_pins() const;
  uint32_t get_configured_modem_pins() const {
    const bool uart_lines = this->with_modem_uart_([](auto *) {});
    return (this->rts_pin_ != nullptr || uart_lines ? static_cast<uint32_t>(SERIAL_PROXY_LINE_STATE_FLAG_RTS) : 0u) |
           (this->dtr_pin_ != nullptr || uart_lines ? static_cast<uint32_t>(SERIAL_PROXY_LINE_STATE_FLAG_DTR) : 0u);
  }
  SerialProxyResult flush_port(api::APIConnection *api_connection);
  api::APIConnection *get_api_connection() { return this->api_connection_; }

#ifdef USE_API
  void send_identity(api::APIConnection *api_connection);
#endif

#ifdef USE_SERIAL_PROXY_USB_IDENTITY
  void set_usb_channel(usb_uart::USBUartChannel *channel) { this->usb_channel_ = channel; }
#endif
#ifdef USE_SERIAL_PROXY_HOST_UART
  void set_host_uart(uart::HostUartComponent *host_uart) { this->host_uart_ = host_uart; }
#endif

#ifdef USE_SERIAL_PROXY_TAP
  void set_tap(SerialProxyTap *tap) { this->tap_ = tap; }
  bool write_from_tap(const uint8_t *data, size_t len) {
    if (!this->tap_observing_()) {
      return false;
    }
    this->parent_->write_array(data, len);
    return true;
  }
  bool tap_is_observed() const { return this->tap_observing_(); }
  void tap_request_port() { this->enable_loop(); }
  bool is_device_connected() const { return this->parent_->is_connected(); }
  void tap_pump();
#endif

 protected:
#ifdef USE_API
  /// Reads the UART, feeds the tap, then forwards to the subscriber.
  void read_and_send_(size_t available);
  bool is_subscriber_(api::APIConnection *api_connection) const { return this->api_connection_ == api_connection; }
#endif

  template<typename F> bool with_modem_uart_(F &&f) const {
#ifdef USE_SERIAL_PROXY_USB_IDENTITY
    if (this->usb_channel_ != nullptr) {
      f(this->usb_channel_);
      return true;
    }
#endif
#ifdef USE_SERIAL_PROXY_HOST_UART
    if (this->host_uart_ != nullptr) {
      f(this->host_uart_);
      return true;
    }
#endif
    return false;
  }

  uint32_t wire_time_ms_(size_t bytes) const;

#ifdef USE_SERIAL_PROXY_TAP
  void reset_mode_();
#else
  void reset_mode_() {}
#endif

#ifdef USE_SERIAL_PROXY_TAP
  bool tap_observing_() const;
#endif

  /// Discards bytes already present in the RX buffer.
  void drain_rx_();
  /// Whether the port should be read (not held, and a subscriber or a tap needs the port).
  bool should_read_() const;

#ifdef USE_API
#ifdef USE_SERIAL_PROXY_USB_IDENTITY
  using IdentityScratch = usb_host::UsbDeviceInfo;
#else
  struct IdentityScratch {};
#endif
  void fill_identity_(IdentityScratch &scratch, api::SerialProxyIdentity &msg) const;
#endif

#ifdef USE_SERIAL_PROXY_USB_IDENTITY
  void on_usb_connection_changed_(bool connected);
#endif

  uint32_t instance_index_{0};
  static uint32_t stall_loop_time;
  static uint32_t stall_spent_ms;

  api::APIConnection *api_connection_{nullptr};

#ifdef USE_API
  api::SerialProxyDataReceived outgoing_msg_;
#endif

  const char *name_{nullptr};
  api::enums::SerialProxyPortType port_type_{};

#ifdef USE_SERIAL_PROXY_TAP
  api::enums::SerialProxyMode mode_{};
#endif

  GPIOPin *rts_pin_{nullptr};
  GPIOPin *dtr_pin_{nullptr};
  bool rts_state_{false};
  bool dtr_state_{false};

  /// Name of the current exclusive owner (nullptr while the port is free). Main-loop only.
  const char *owner_{nullptr};

#ifdef USE_SERIAL_PROXY_TAP
  SerialProxyTap *tap_{nullptr};
#endif

#ifdef USE_SERIAL_PROXY_USB_IDENTITY
  usb_uart::USBUartChannel *usb_channel_{nullptr};
#endif
#ifdef USE_SERIAL_PROXY_HOST_UART
  uart::HostUartComponent *host_uart_{nullptr};
#endif
};

}  // namespace esphome::serial_proxy

#endif  // USE_SERIAL_PROXY
