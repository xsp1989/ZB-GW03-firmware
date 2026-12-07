#include "uart_tcp.h"

#include "esphome/core/application.h"
#include "esphome/core/log.h"

#include <algorithm>
#include <cerrno>
#include <cinttypes>

namespace esphome::uart_tcp {

ESPHOME_LOG_TAG(TAG, "uart_tcp");

bool UartTcp::acquire(const char *owner) {
  if (this->owner_ != nullptr) {
    ESP_LOGW(TAG, "UART already held by '%s', refusing '%s'", this->owner_, owner != nullptr ? owner : "?");
    return false;
  }
  this->owner_ = owner != nullptr ? owner : "unknown";
  // Whatever the peer sent belongs to the previous session. Forwarding it after the
  // upgrade would inject EZSP frames into the bootloader's XMODEM stream.
  this->discard_socket_();
  ESP_LOGI(TAG, "UART taken over by '%s'; TCP forwarding suspended", this->owner_);
  return true;
}

void UartTcp::release() {
  if (this->owner_ == nullptr) {
    return;
  }
  ESP_LOGI(TAG, "UART released by '%s'; TCP forwarding resumed", this->owner_);
  this->owner_ = nullptr;
  // Same reasoning as in acquire(): bytes that arrived while the bridge was
  // suspended predate the new NCP session and must not reach it.
  this->discard_socket_();
}

void UartTcp::discard_socket_() {
  if (!this->link_.connected()) {
    return;
  }
  uint8_t dump[READ_CHUNK];
  // read() returns 0 when nothing is buffered and -1 when the link dropped.
  while (this->link_.read(dump, sizeof(dump)) > 0) {
  }
  this->rx_pending_ = false;
}

void UartTcp::setup() {
  this->link_.begin(TAG);
#ifdef USE_SOCKET_TCP_LISTENER
  this->listener_.begin(TAG);
#endif
#ifdef USE_BINARY_SENSOR
  PUBLISH_STATE(this->connected_binary_sensor_, false);
#endif
#ifdef USE_SENSOR
  PUBLISH_STATE(this->disconnects_sensor_, 0);
#endif
}

void UartTcp::dump_config() {
  ESP_LOGCONFIG(TAG,
                "UART TCP:\n"
                "  %s: %s:%u\n"
                "  Reconnect Interval: %" PRIu32 "ms",
                this->server_ ? LOG_STR_LITERAL("Listen") : LOG_STR_LITERAL("Host"),
                this->server_ ? LOG_STR_LITERAL("*") : this->link_.host(), this->link_.port(),
                this->link_.reconnect_interval());
#ifdef USE_SOCKET_TCP_LISTENER
  this->listener_.dump_config();
#endif
#ifdef USE_BINARY_SENSOR
  LOG_BINARY_SENSOR("  ", "Connected", this->connected_binary_sensor_);
#endif
#ifdef USE_SENSOR
  LOG_SENSOR("  ", "Disconnects", this->disconnects_sensor_);
#endif
}

void UartTcp::on_shutdown() {
  this->link_.close();
#ifdef USE_SOCKET_TCP_LISTENER
  this->listener_.close();
#endif
}

void UartTcp::sync_link_() {
  bool up = this->link_.connected();
  this->link_was_up_ = up;
  if (up) {
    // The driver kept whatever arrived while the link was down.
    this->discard_uart_();
  }
#ifdef USE_BINARY_SENSOR
  PUBLISH_STATE(this->connected_binary_sensor_, up);
#endif
#ifdef USE_SENSOR
  // Only edges get here, so down is the falling edge.
  if (!up && this->disconnects_sensor_ != nullptr) {
    this->disconnects_++;
    this->disconnects_sensor_->publish_state(this->disconnects_);
  }
#endif
}

void UartTcp::read_socket_() {
  // A hardware write blocks until the driver takes every byte. Leave what does
  // not fit in the socket, so TCP flow control throttles the peer.
  size_t room = this->parent_->paced_write_room(this->last_write_ms_);
  if (room == 0) {
    this->rx_pending_ = true;
    return;
  }
  uint8_t tmp[READ_CHUNK];
  size_t want = std::min(room, sizeof(tmp));
  ssize_t count = this->link_.read(tmp, want);
  if (count <= 0) {
    // A dropped link (-1) is cleaned up by sync_link_() on the next loop.
    if (count == 0) {
      this->rx_pending_ = false;
    }
    return;
  }
  this->rx_pending_ = static_cast<size_t>(count) == want;
  this->write_array(tmp, static_cast<size_t>(count));
  this->last_write_ms_ = App.get_loop_component_start_time();
}

void UartTcp::discard_uart_() {
  // Drain exactly what was buffered while the link was down; later bytes are live.
  uint8_t dump[DISCARD_CHUNK];
  size_t left = this->available();
  while (left != 0) {
    size_t n = std::min(left, sizeof(dump));
    if (!this->read_array(dump, n)) {
      return;
    }
    left -= n;
  }
}

void UartTcp::read_uart_() {
  size_t want = std::min<size_t>(this->available(), this->link_.tx_free());
  if (want != 0 && this->read_array(this->link_.tx_tail(), want)) {
    this->link_.tx_commit(want);
  }
}

void UartTcp::loop() {
  // A local component holds the line (EFR32 bootloader in progress). Reading here
  // would steal the bootloader's ACK/NAK, and writing peer bytes would corrupt the
  // XMODEM stream, so the link is left completely alone until release().
  if (this->owner_ != nullptr) {
    return;
  }
#ifdef USE_SOCKET_TCP_LISTENER
  if (this->server_) {
    // link_was_up_ holds the accept until the previous drop's edge has run,
    // so the sensor and the stale UART discard always see the disconnect.
    this->listener_.poll(this->link_, !this->link_was_up_);
  } else {
    this->link_.poll();
  }
#else
  this->link_.poll();
#endif
  if (this->link_.connected() != this->link_was_up_) {
    this->sync_link_();
  }
  if (!this->link_was_up_) {
    return;
  }
  if (this->rx_pending_ || this->link_.ready()) {
    this->read_socket_();
  }
  // UART bytes picked up here go out in the same pass.
  this->read_uart_();
  this->link_.flush_tx();
}

}  // namespace esphome::uart_tcp
