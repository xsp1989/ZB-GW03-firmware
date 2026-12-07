#pragma once

// Local fork of ESPHome's built-in uart_tcp (see __init__.py).
//
// The byte-copying behaviour is unchanged. The additions are acquire()/release(),
// which let a local component that needs the line to itself (efr32_ota, while it
// talks to the EFR32 bootloader) suspend the bridge without closing the TCP
// connection, so a client such as Zigbee2MQTT does not reconnect in a loop.

#include "esphome/core/defines.h"
#ifdef USE_BINARY_SENSOR
#include "esphome/components/binary_sensor/binary_sensor.h"
#endif
#ifdef USE_SENSOR
#include "esphome/components/sensor/sensor.h"
#endif
#include "esphome/components/socket/tcp_client_link.h"
#ifdef USE_SOCKET_TCP_LISTENER
#include "esphome/components/socket/tcp_listener.h"
#endif
#include "esphome/components/uart/uart.h"
#include "esphome/core/component.h"

#include <cstdint>
#include <memory>

namespace esphome::uart_tcp {

/// Copies raw bytes between one hardware UART and one TCP socket.
class UartTcp final : public Component, public uart::UARTDevice {
#ifdef USE_BINARY_SENSOR
  SUB_BINARY_SENSOR(connected)
#endif
#ifdef USE_SENSOR
  SUB_SENSOR(disconnects)
#endif

 public:
  void set_host(const char *host) { this->link_.set_host(host); }
  void set_port(uint16_t port) { this->link_.set_port(port); }
  void set_reconnect_interval(uint32_t ms) { this->link_.set_reconnect_interval(ms); }
#ifdef USE_SOCKET_TCP_LISTENER
  void set_server(bool server) { this->server_ = server; }
#ifdef USE_SOCKET_IPV4_ALLOW
  void set_allow(const socket::Ipv4AllowEntry *entries, size_t count) { this->listener_.set_allow(entries, count); }
#endif
#endif

  // ---- exclusive access for local components sharing this UART ----
  /// Suspend forwarding in both directions. The TCP connection stays open and the
  /// peer's pending bytes are dropped. Returns false if someone else already holds
  /// the line.
  bool acquire(const char *owner);
  /// Resume forwarding, discarding whatever the peer sent while suspended.
  void release();
  bool is_acquired() const { return this->owner_ != nullptr; }

  void setup() override;
  void loop() override;
  void dump_config() override;
  void on_shutdown() override;
  float get_setup_priority() const override { return setup_priority::AFTER_WIFI; }

 protected:
  void sync_link_();
  void read_socket_();
  void read_uart_();
  void discard_uart_();
  /// Drop everything the peer has already sent, so it is never forwarded to the UART.
  void discard_socket_();

  static constexpr size_t READ_CHUNK = 128;
  // Scratch size for dropping stale UART bytes on connect.
  static constexpr size_t DISCARD_CHUNK = 32;

  socket::TcpClientLink link_;
#ifdef USE_SOCKET_TCP_LISTENER
  socket::TcpListener listener_;
#endif
  // Loop start time of the last socket-to-UART write; sizes the next paced write.
  uint32_t last_write_ms_{0};
#ifdef USE_SENSOR
  uint32_t disconnects_{0};
#endif
  bool server_{false};
  // The link state loop() saw last; edges clear the buffer and publish the sensor.
  bool link_was_up_{false};
  // A read stopped before EAGAIN. ready() stays false until new data arrives.
  bool rx_pending_{false};
  // Owner of the UART while a local component talks to it (nullptr = bridge active).
  const char *owner_{nullptr};
};

}  // namespace esphome::uart_tcp
