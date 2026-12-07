#include "serial_proxy.h"

#ifdef USE_SERIAL_PROXY

#include "esphome/core/application.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cinttypes>
#include "esphome/core/util.h"

#ifdef USE_API
#include "esphome/components/api/api_connection.h"
#include "esphome/components/api/api_server.h"
#endif

#ifdef USE_SERIAL_PROXY_USB_IDENTITY
#include "esphome/components/usb_uart/usb_uart.h"
#endif

#ifdef USE_SERIAL_PROXY_HOST_UART
#include "esphome/components/uart/uart_component_host.h"
#endif

namespace esphome::serial_proxy {

ESPHOME_LOG_TAG(TAG, "zb_serial_proxy");

uint32_t SerialProxy::stall_loop_time = 0;
uint32_t SerialProxy::stall_spent_ms = 0;

void SerialProxy::setup() {
  if (this->rts_pin_ != nullptr) {
    this->rts_pin_->setup();
    this->rts_pin_->digital_write(this->rts_state_);
  }
  if (this->dtr_pin_ != nullptr) {
    this->dtr_pin_->setup();
    this->dtr_pin_->digital_write(this->dtr_state_);
  }
#ifdef USE_API
  this->outgoing_msg_.instance = this->instance_index_;
#endif
#ifdef USE_SERIAL_PROXY_USB_IDENTITY
  if (this->usb_channel_ != nullptr) {
    this->usb_channel_->get_parent()->add_on_connection_callback(
        [this](bool connected) { this->on_usb_connection_changed_(connected); });
  }
#endif
#ifdef USE_SERIAL_PROXY_TAP
  if (this->tap_ != nullptr && this->tap_->tap_needs_port()) {
    return;
  }
#endif
  this->disable_loop();
}

#ifdef USE_SERIAL_PROXY_TAP
void SerialProxy::reset_mode_() {
  // Mode belongs to the session, not to the port: carrying the previous client's protocol
  // choice over to the next client would inject protocol bytes into a stream that never
  // asked for them. RAW is the safe direction.
  if (this->mode_ == api::enums::SERIAL_PROXY_MODE_RAW) {
    return;
  }
  ESP_LOGD(TAG, "Session ended, returning [%" PRIu32 "] to RAW mode", this->instance_index_);
  this->mode_ = api::enums::SERIAL_PROXY_MODE_RAW;
}
#endif

void SerialProxy::drain_rx_() {
  uint8_t scratch[SERIAL_PROXY_MAX_READ_SIZE];
  // Bounded, so a device that keeps sending cannot spin this loop forever.
  for (int i = 0; i < 32; i++) {
    size_t available = this->available();
    if (available == 0) {
      return;
    }
    size_t take = std::min(available, sizeof(scratch));
    // read_array() is blocking: if it cannot read len bytes it spins for 100 ms and then
    // logs an ERROR ("Reading from UART timed out at byte 0!"). Another reader may take
    // bytes between available() and read_array(), so check the count again before
    // reading to keep it out of the timeout path.
    if (this->available() < take) {
      take = this->available();
      if (take == 0) {
        return;
      }
    }
    if (!this->read_array(scratch, take)) {
      return;
    }
  }
}

bool SerialProxy::should_read_() const {
  if (this->owner_ != nullptr) {
    return false;
  }
#ifdef USE_API
  if (this->api_connection_ != nullptr) {
    return true;
  }
#endif
#ifdef USE_SERIAL_PROXY_TAP
  return this->tap_ != nullptr && this->tap_->tap_needs_port();
#else
  return false;
#endif
}

bool SerialProxy::acquire(const char *owner) {
  if (this->owner_ != nullptr) {
    ESP_LOGW(TAG, "Port [%" PRIu32 "] already held by '%s', refusing '%s'", this->instance_index_, this->owner_,
             owner != nullptr ? owner : "?");
    return false;
  }
  this->owner_ = owner != nullptr ? owner : "unknown";

  // Stop the read path and discard bytes already buffered: they belong to the previous
  // user (normally NCP application traffic), and handing them to the new user would only
  // cause misinterpretation.
  this->disable_loop();
  this->drain_rx_();

#ifdef USE_API
  if (this->api_connection_ != nullptr) {
    // The subscription is kept: the client needs no reconnect afterwards, it just gets no
    // data while the port is held.
    ESP_LOGW(TAG, "Port [%" PRIu32 "] taken over by '%s'; subscriber traffic suspended until it is released",
             this->instance_index_, this->owner_);
  }
#endif
  ESP_LOGI(TAG, "Port [%" PRIu32 "] acquired by '%s'", this->instance_index_, this->owner_);
  return true;
}

void SerialProxy::release() {
  if (this->owner_ == nullptr) {
    return;
  }
  ESP_LOGI(TAG, "Port [%" PRIu32 "] released by '%s'", this->instance_index_, this->owner_);
  this->owner_ = nullptr;

  // Anything the device said while the port was held belongs to nobody; discard it,
  // otherwise the subscriber would receive frames it never requested.
  this->drain_rx_();

  if (this->should_read_()) {
    this->enable_loop();
  }
}

void SerialProxy::loop() {
  // Do not touch the UART at all while a local component holds it: even one read would
  // break the other side's handshake.
  if (this->owner_ != nullptr) {
    this->disable_loop();
    return;
  }

#ifdef USE_API
  if (this->api_connection_ != nullptr && (this->api_connection_->is_marked_for_removal() ||
                                           !this->api_connection_->is_connection_setup() || !api_is_connected())) {
    ESP_LOGW(TAG, "Subscriber disconnected");
    this->api_connection_ = nullptr;
    this->reset_mode_();
  }

  if (this->api_connection_ == nullptr) [[unlikely]] {
#ifdef USE_SERIAL_PROXY_TAP
    if (this->tap_ == nullptr || !this->tap_->tap_needs_port()) {
      this->disable_loop();
      return;
    }
#else
    this->disable_loop();
    return;
#endif
  }

  size_t available = this->available();
  if (available == 0) {
    return;
  }
  this->read_and_send_(available);
#endif
}

#ifdef USE_API
void __attribute__((noinline)) SerialProxy::read_and_send_(size_t available) {
  // If the subscriber's connection cannot take data right now, leave the bytes in the UART
  // buffer instead of dropping them. The tap still has to be served: its reply cannot wait
  // for the network.
  if (this->api_connection_ != nullptr &&
#ifdef USE_SERIAL_PROXY_TAP
      !this->tap_observing_() &&
#endif
      !this->api_connection_->try_to_clear_buffer(false)) {
    return;
  }

  uint8_t buffer[SERIAL_PROXY_MAX_READ_SIZE];
  size_t to_read = std::min(available, sizeof(buffer));

  // read_array() only returns true when it has read the full len, and len comes from an
  // available() sample -- bytes may have been taken elsewhere between the two calls, so a
  // short read returns false and nothing is forwarded. Read the amount that actually
  // arrived and forward exactly that.
  if (this->available() < to_read) {
    to_read = this->available();
  }
  if (to_read == 0 || !this->read_array(buffer, to_read)) {
    return;
  }

#ifdef USE_SERIAL_PROXY_TAP
  // Feed the tap first, then forward: the tap's reply should not wait for a network round trip.
  if (this->tap_observing_()) {
    this->tap_->on_device_rx(buffer, to_read);
  }
#endif

  if (this->api_connection_ == nullptr) {
    return;
  }
  this->outgoing_msg_.set_data(buffer, to_read);
  this->api_connection_->send_serial_proxy_data(this->outgoing_msg_);
}
#endif

#ifdef USE_SERIAL_PROXY_TAP
bool SerialProxy::tap_observing_() const {
  if (this->tap_ == nullptr) {
    return false;
  }
  if (this->api_connection_ == nullptr && this->tap_->tap_needs_port()) {
    return true;
  }
  return this->mode_ == api::enums::SERIAL_PROXY_MODE_PROTOCOL;
}

void SerialProxy::tap_pump() {
#ifdef USE_API
  if (this->owner_ != nullptr) {
    return;
  }
  if (!this->tap_observing_() && this->api_connection_ == nullptr) {
    return;
  }
  const size_t available = this->available();
  if (available > 0) {
    this->read_and_send_(available);
  }
#endif
}
#endif

void SerialProxy::dump_config() {
  ESP_LOGCONFIG(TAG,
                "Serial Proxy [%" PRIu32 "]:\n"
                "  Name: %s\n"
                "  Port Type: %s\n"
                "  RTS Pin: %s\n"
                "  DTR Pin: %s\n"
                "  TX policy: wait for room, then drop with an explicit error",
                this->instance_index_, this->name_ != nullptr ? this->name_ : "",
                this->port_type_ == api::enums::SERIAL_PROXY_PORT_TYPE_RS485        ? LOG_STR_LITERAL("RS485")
                : this->port_type_ == api::enums::SERIAL_PROXY_PORT_TYPE_RS232      ? LOG_STR_LITERAL("RS232")
                : this->port_type_ == api::enums::SERIAL_PROXY_PORT_TYPE_USB_SERIAL ? LOG_STR_LITERAL("USB_SERIAL")
                                                                                    : LOG_STR_LITERAL("TTL"),
                this->rts_pin_ != nullptr ? LOG_STR_LITERAL("configured") : LOG_STR_LITERAL("not configured"),
                this->dtr_pin_ != nullptr ? LOG_STR_LITERAL("configured") : LOG_STR_LITERAL("not configured"));
}

SerialProxyResult SerialProxy::configure(api::APIConnection *api_connection, uint32_t baudrate, bool flow_control,
                                           uint8_t parity, uint8_t stop_bits, uint8_t data_size) {
#ifdef USE_API
  if (!this->is_subscriber_(api_connection)) {
    ESP_LOGW(TAG, "Ignoring configure from a client without port subscription [%" PRIu32 "]", this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_PORT_IN_USE;
  }
#endif
  if (this->owner_ != nullptr) {
    ESP_LOGW(TAG, "Port [%" PRIu32 "] is held by '%s'; configure refused", this->instance_index_, this->owner_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_PORT_IN_USE;
  }

  ESP_LOGD(TAG, "Configuring [%" PRIu32 "]: baud=%" PRIu32 ", flow_ctrl=%s, parity=%" PRIu8 ", stop=%" PRIu8
                ", data=%" PRIu8,
           this->instance_index_, baudrate, YESNO(flow_control), parity, stop_bits, data_size);

  auto *uart_comp = this->parent_;
  if (uart_comp == nullptr) {
    ESP_LOGE(TAG, "UART component not available");
    return SerialProxyResult::SERIAL_PROXY_RESULT_ERROR;
  }

  // All parameters come from the remote side; validate everything before applying any of
  // them, so a partial configuration never takes effect.
  if (baudrate == 0) {
    ESP_LOGW(TAG, "Invalid baud rate: 0");
    return SerialProxyResult::SERIAL_PROXY_RESULT_INVALID_ARGUMENT;
  }
  if (stop_bits < 1 || stop_bits > 2) {
    ESP_LOGW(TAG, "Invalid stop bits: %u (must be 1 or 2)", stop_bits);
    return SerialProxyResult::SERIAL_PROXY_RESULT_INVALID_ARGUMENT;
  }
  if (data_size < 5 || data_size > 8) {
    ESP_LOGW(TAG, "Invalid data bits: %u (must be 5-8)", data_size);
    return SerialProxyResult::SERIAL_PROXY_RESULT_INVALID_ARGUMENT;
  }
  if (parity > 2) {
    ESP_LOGW(TAG, "Invalid parity: %u (must be 0-2)", parity);
    return SerialProxyResult::SERIAL_PROXY_RESULT_INVALID_ARGUMENT;
  }

  const uart::UARTFlowControl uart_flow_control =
      flow_control ? uart::UART_FLOW_CONTROL_RTS_CTS : uart::UART_FLOW_CONTROL_NONE;

  // Skip repeated configuration without changes: clients resend it every time they open
  // the port, and some bridges treat line-coding changes as a signal channel (for example
  // a magic baud rate to enter the bootloader), so re-applying it is not harmless.
  static const uart::UARTParityOptions PARITY_MAP[] = {
      uart::UART_CONFIG_PARITY_NONE,
      uart::UART_CONFIG_PARITY_EVEN,
      uart::UART_CONFIG_PARITY_ODD,
  };
  if (uart_comp->get_baud_rate() == baudrate && uart_comp->get_stop_bits() == stop_bits &&
      uart_comp->get_data_bits() == data_size && uart_comp->get_parity() == PARITY_MAP[parity] &&
      uart_comp->get_flow_control() == uart_flow_control) {
    ESP_LOGV(TAG, "Settings unchanged, skipping reconfigure [%" PRIu32 "]", this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_OK;
  }

  uart_comp->set_baud_rate(baudrate);
  uart_comp->set_stop_bits(stop_bits);
  uart_comp->set_data_bits(data_size);
  uart_comp->set_parity(PARITY_MAP[parity]);
  uart_comp->set_flow_control(uart_flow_control);

#if defined(USE_ESP8266) || defined(USE_ESP32)
  uart_comp->load_settings(true);
#endif
  return SerialProxyResult::SERIAL_PROXY_RESULT_OK;
}

SerialProxyResult SerialProxy::set_mode_from_client(api::APIConnection *api_connection,
                                                      api::enums::SerialProxyMode mode) {
#ifdef USE_API
  if (!this->is_subscriber_(api_connection)) {
    ESP_LOGW(TAG, "Ignoring mode request from a client without port subscription [%" PRIu32 "]",
             this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_PORT_IN_USE;
  }
#endif
  if (mode != api::enums::SERIAL_PROXY_MODE_RAW && mode != api::enums::SERIAL_PROXY_MODE_PROTOCOL) {
    ESP_LOGW(TAG, "Invalid mode: %" PRIu32, static_cast<uint32_t>(mode));
    return SerialProxyResult::SERIAL_PROXY_RESULT_INVALID_ARGUMENT;
  }
#ifdef USE_SERIAL_PROXY_TAP
  const bool has_tap = this->tap_ != nullptr;
#else
  const bool has_tap = false;
#endif
  if (mode == api::enums::SERIAL_PROXY_MODE_PROTOCOL && !has_tap) {
    ESP_LOGW(TAG, "No tap on [%" PRIu32 "]; PROTOCOL mode unavailable", this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_NOT_SUPPORTED;
  }
  ESP_LOGD(TAG, "[%" PRIu32 "] mode set to %s", this->instance_index_,
           mode == api::enums::SERIAL_PROXY_MODE_PROTOCOL ? LOG_STR_LITERAL("PROTOCOL") : LOG_STR_LITERAL("RAW"));
#ifdef USE_SERIAL_PROXY_TAP
  const bool entering = this->mode_ != api::enums::SERIAL_PROXY_MODE_PROTOCOL &&
                        mode == api::enums::SERIAL_PROXY_MODE_PROTOCOL;
  const bool leaving = this->mode_ != api::enums::SERIAL_PROXY_MODE_RAW && mode == api::enums::SERIAL_PROXY_MODE_RAW;
  this->mode_ = mode;
  if (entering && this->tap_ != nullptr) {
    this->tap_->on_protocol_enabled();
  }
  if (leaving && this->tap_ != nullptr) {
    this->tap_->on_protocol_disabled();
  }
#endif
  return SerialProxyResult::SERIAL_PROXY_RESULT_OK;
}

void SerialProxy::write_from_client(api::APIConnection *api_connection, const uint8_t *data, size_t len) {
#ifdef USE_API
  if (!this->is_subscriber_(api_connection)) {
    if (this->api_connection_ != nullptr) {
      ESP_LOGW(TAG, "Ignoring write from a client that does not hold [%" PRIu32 "]", this->instance_index_);
    } else {
      ESP_LOGV(TAG, "Ignoring write from a client without port subscription [%" PRIu32 "]", this->instance_index_);
    }
    return;
  }
#endif
  if (data == nullptr || len == 0) {
    return;
  }
  if (this->owner_ != nullptr) {
    ESP_LOGW(TAG, "Port [%" PRIu32 "] is held by '%s'; dropping %zu bytes", this->instance_index_, this->owner_, len);
    return;
  }

  // Key difference from upstream: upstream truncates at the stall budget with a single WARN
  // and the remaining bytes vanish, which invalidates a whole frame for a framed protocol
  // such as EZSP. Here we first wait for room in the buffer, drop only if room never
  // appears, and report the drop as an error so the client can tell that it wrote too fast
  // instead of assuming the device stopped responding.
  size_t written = 0;
  bool dropped = false;
  for (uint8_t step = 0; step < SERIAL_PROXY_WRITE_MAX_WAIT_STEPS; step++) {
    size_t free = this->parent_->available_for_write();
    if (free == 0) {
      // Not even one byte fits; wait and try again.
      delay(SERIAL_PROXY_WRITE_WAIT_MS);
      continue;
    }
    size_t take = std::min(free, len - written);
    this->parent_->write_array(data + written, take);
#ifdef USE_SERIAL_PROXY_TAP
    if (this->tap_observing_()) {
      this->tap_->on_client_tx(data + written, take);
    }
#endif
    written += take;
    if (written >= len) {
      return;
    }
  }

  if (written < len) {
    dropped = true;
  }
  if (dropped) {
    ESP_LOGE(TAG,
             "TX buffer full on [%" PRIu32 "]: wrote %zu of %zu bytes, dropped %zu (port at %" PRIu32
             " baud); raise the UART tx_buffer_size or pace the client",
             this->instance_index_, written, len, len - written, this->parent_->get_baud_rate());
  }
}

uint32_t SerialProxy::wire_time_ms_(size_t bytes) const {
  const uint32_t bits_per_byte = 1 + this->parent_->get_data_bits() + this->parent_->get_stop_bits() +
                                 (this->parent_->get_parity() != uart::UART_CONFIG_PARITY_NONE ? 1 : 0);
  return static_cast<uint64_t>(bytes) * bits_per_byte * 1000 / std::max<uint32_t>(this->parent_->get_baud_rate(), 1);
}

SerialProxyResult SerialProxy::set_modem_pins(api::APIConnection *api_connection, uint32_t line_states) {
#ifdef USE_API
  if (!this->is_subscriber_(api_connection)) {
    ESP_LOGW(TAG, "Ignoring modem pin request from a client without port subscription [%" PRIu32 "]",
             this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_PORT_IN_USE;
  }
#endif
  if ((line_states & ~this->get_configured_modem_pins()) != 0) {
    ESP_LOGW(TAG, "Requested modem pin not configured on [%" PRIu32 "]", this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_NOT_SUPPORTED;
  }
  const bool rts = (line_states & SERIAL_PROXY_LINE_STATE_FLAG_RTS) != 0;
  const bool dtr = (line_states & SERIAL_PROXY_LINE_STATE_FLAG_DTR) != 0;
  ESP_LOGV(TAG, "Setting modem pins [%" PRIu32 "]: RTS=%s, DTR=%s", this->instance_index_, ONOFF(rts), ONOFF(dtr));

  // Write the UART first; if that fails, leave every line unchanged.
  bool applied = true;
  if (this->rts_pin_ == nullptr || this->dtr_pin_ == nullptr) {
    this->with_modem_uart_([this, dtr, rts, &applied](auto *uart) {
      applied = uart->set_modem_control(this->dtr_pin_ != nullptr ? uart->get_dtr() : dtr,
                                        this->rts_pin_ != nullptr ? uart->get_rts() : rts);
    });
  }
  if (!applied) {
    ESP_LOGW(TAG, "Modem pins did not reach the UART on [%" PRIu32 "]", this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_ERROR;
  }
  if (this->rts_pin_ != nullptr) {
    this->rts_state_ = rts;
    this->rts_pin_->digital_write(rts);
  }
  if (this->dtr_pin_ != nullptr) {
    this->dtr_state_ = dtr;
    this->dtr_pin_->digital_write(dtr);
  }
  return SerialProxyResult::SERIAL_PROXY_RESULT_OK;
}

uint32_t SerialProxy::get_modem_pins() const {
  bool rts = this->rts_state_;
  bool dtr = this->dtr_state_;
  this->with_modem_uart_([this, &rts, &dtr](auto *uart) {
    if (this->rts_pin_ == nullptr) {
      rts = uart->get_rts();
    }
    if (this->dtr_pin_ == nullptr) {
      dtr = uart->get_dtr();
    }
  });
  return (rts ? static_cast<uint32_t>(SERIAL_PROXY_LINE_STATE_FLAG_RTS) : 0u) |
         (dtr ? static_cast<uint32_t>(SERIAL_PROXY_LINE_STATE_FLAG_DTR) : 0u);
}

SerialProxyResult SerialProxy::flush_port(api::APIConnection *api_connection) {
#ifdef USE_API
  if (!this->is_subscriber_(api_connection)) {
    ESP_LOGW(TAG, "Ignoring flush from a client without port subscription [%" PRIu32 "]", this->instance_index_);
    return SerialProxyResult::SERIAL_PROXY_RESULT_PORT_IN_USE;
  }
#endif
  ESP_LOGV(TAG, "Flushing [%" PRIu32 "]", this->instance_index_);
  switch (this->flush()) {
    case uart::UARTFlushResult::UART_FLUSH_RESULT_SUCCESS:
      return SerialProxyResult::SERIAL_PROXY_RESULT_OK;
    case uart::UARTFlushResult::UART_FLUSH_RESULT_ASSUMED_SUCCESS:
      return SerialProxyResult::SERIAL_PROXY_RESULT_ASSUMED_SUCCESS;
    case uart::UARTFlushResult::UART_FLUSH_RESULT_TIMEOUT:
      return SerialProxyResult::SERIAL_PROXY_RESULT_TIMEOUT;
    case uart::UARTFlushResult::UART_FLUSH_RESULT_FAILED:
      return SerialProxyResult::SERIAL_PROXY_RESULT_ERROR;
  }
  return SerialProxyResult::SERIAL_PROXY_RESULT_ERROR;
}

#ifdef USE_API
void SerialProxy::send_identity(api::APIConnection *api_connection) {
  IdentityScratch scratch;
  api::SerialProxyIdentity msg{};
  this->fill_identity_(scratch, msg);
  api_connection->send_serial_proxy_identity(msg);
}

void SerialProxy::fill_identity_([[maybe_unused]] IdentityScratch &scratch, api::SerialProxyIdentity &msg) const {
  msg.instance = this->instance_index_;
#ifdef USE_SERIAL_PROXY_USB_IDENTITY
  if (this->usb_channel_ != nullptr) {
    msg.source = api::enums::SERIAL_PROXY_IDENTITY_SOURCE_USB;
    if (!this->usb_channel_->is_connected()) {
      return;
    }
    auto *client = this->usb_channel_->get_parent();
    msg.flags = api::enums::SERIAL_PROXY_IDENTITY_FLAG_CONNECTED;
    if (!client->get_device_info(scratch)) {
      msg.flags |= api::enums::SERIAL_PROXY_IDENTITY_FLAG_ERROR;
      return;
    }
    msg.usb.vendor_id = scratch.vendor_id;
    msg.usb.product_id = scratch.product_id;
    msg.usb.bcd_device = scratch.bcd_device;
    msg.usb.interface_number = this->usb_channel_->get_interface_number();
    msg.usb.interface_class = this->usb_channel_->get_interface_class();
    msg.usb.port_number = this->usb_channel_->get_port_number();
    msg.manufacturer = StringRef(scratch.manufacturer);
    msg.product = StringRef(scratch.product);
    msg.serial_number = StringRef(scratch.serial_number);
    return;
  }
#endif
}

SerialProxyResult SerialProxy::serial_proxy_request(api::APIConnection *api_connection,
                                                      api::enums::SerialProxyRequestType type) {
  switch (type) {
    case api::enums::SERIAL_PROXY_REQUEST_TYPE_SUBSCRIBE:
      if (this->api_connection_ == api_connection) {
        ESP_LOGV(TAG, "Already subscribed to [%" PRIu32 "]", this->instance_index_);
        return SerialProxyResult::SERIAL_PROXY_RESULT_OK;
      }
      if (this->api_connection_ != nullptr) {
        if (this->api_connection_->is_connection_setup()) {
          ESP_LOGE(TAG, "Only one API subscription is allowed at a time");
          return SerialProxyResult::SERIAL_PROXY_RESULT_PORT_IN_USE;
        }
        ESP_LOGW(TAG, "Previous subscriber disconnected; taking over subscription");
        this->api_connection_ = nullptr;
        this->reset_mode_();
      }
      this->api_connection_ = api_connection;
      // Do not resume reading while a local component holds the port; the subscription is
      // kept and reading resumes after release().
      if (this->owner_ == nullptr) {
        this->enable_loop();
      }
      ESP_LOGV(TAG, "Subscribed to [%" PRIu32 "]", this->instance_index_);
      return SerialProxyResult::SERIAL_PROXY_RESULT_OK;

    case api::enums::SERIAL_PROXY_REQUEST_TYPE_UNSUBSCRIBE:
      if (this->api_connection_ != api_connection) {
        ESP_LOGV(TAG, "Not subscribed to [%" PRIu32 "]", this->instance_index_);
        return SerialProxyResult::SERIAL_PROXY_RESULT_OK;
      }
      this->api_connection_ = nullptr;
      this->reset_mode_();
      if (!this->should_read_()) {
        this->disable_loop();
      }
      ESP_LOGV(TAG, "Unsubscribed from [%" PRIu32 "]", this->instance_index_);
      return SerialProxyResult::SERIAL_PROXY_RESULT_OK;

    default:
      ESP_LOGW(TAG, "Unknown serial proxy request type: %" PRIu32, static_cast<uint32_t>(type));
      return SerialProxyResult::SERIAL_PROXY_RESULT_NOT_SUPPORTED;
  }
}
#endif

#ifdef USE_SERIAL_PROXY_USB_IDENTITY
void SerialProxy::on_usb_connection_changed_(bool connected) {
  ESP_LOGD(TAG, "USB device %s [%" PRIu32 "]",
           connected ? LOG_STR_LITERAL("attached to") : LOG_STR_LITERAL("removed from"), this->instance_index_);
#ifdef USE_SERIAL_PROXY_TAP
  if (!connected && this->tap_ != nullptr) {
    this->tap_->on_device_disconnected();
  }
#endif
#ifdef USE_API
  if (api::global_api_server == nullptr) {
    return;
  }
  IdentityScratch scratch;
  api::SerialProxyIdentity msg{};
  this->fill_identity_(scratch, msg);
  api::global_api_server->send_serial_proxy_identity(msg);
#endif
}
#endif

}  // namespace esphome::serial_proxy

#endif  // USE_SERIAL_PROXY
