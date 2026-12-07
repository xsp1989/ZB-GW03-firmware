#pragma once

// XMODEM-CRC sender for the EFR32 standalone (Gecko) bootloader.
//
// Ported from the working reference implementation (upgrade/xmodem.c in the
// ZB-GW03-MQTT project). Wire format is unchanged:
//   - 128-byte data blocks
//   - SOH + block number + one's complement + 128 data bytes + CRC16 (hi, lo)
//   - CRC16-CCITT, polynomial 0x1021, initial value 0 (Silabs halCommonCrc16)
//   - 'C' from the bootloader starts the transfer, ACK/NAK per block, EOT to finish
//
// The bootloader repeats 'C' about once a second while it waits for a block, so the
// receive path has to keep telling those apart from the verdict on the block it just
// got. Missing that distinction is invisible while blocks flow and only shows up as a
// garbled final block or a rejected EOT.
//
// The transport is injected as callbacks so this file stays free of any UART or
// ESPHome dependency.
//
// The read callback must be non-blocking: return false immediately when no byte is
// waiting. ESPHome's UARTComponent::read_array() is the opposite -- on an empty buffer
// it spins for 100 ms and logs "Reading from UART timed out at byte 0!" at ERROR level.
// Calling that in a polling loop is what turned a normal wait for the bootloader into
// hundreds of error lines per second, so Efr32Ota::uart_read_() checks available()
// before reading.

#include <cstddef>
#include <cstdint>

namespace esphome::efr32_ota {

enum XmodemResult : uint8_t {
  XMODEM_OK = 0,
  XMODEM_ERR_WRITE,     // UART write failed
  XMODEM_ERR_NO_START,  // bootloader never sent 'C'
  XMODEM_ERR_NAK,       // retries exhausted (peer kept NAKing or stayed silent)
  XMODEM_ERR_EOT,       // EOT not acknowledged
};

const char *xmodem_result_to_str(XmodemResult result);

class XmodemSender {
 public:
  using WriteFn = bool (*)(void *ctx, const uint8_t *data, uint16_t len);
  using ReadFn = bool (*)(void *ctx, uint8_t *byte);

  XmodemSender(WriteFn write_fn, ReadFn read_fn, void *ctx, uint32_t byte_timeout_ms)
      : write_fn_(write_fn), read_fn_(read_fn), ctx_(ctx), byte_timeout_ms_(byte_timeout_ms) {}

  /// Reset block counter and partial-block buffer. Call once before a transfer.
  void begin();

  /// Wait for the bootloader's 'C' (CRC mode) handshake character.
  bool wait_start(uint32_t timeout_ms);

  /// Push a chunk of firmware bytes. `finished` flushes the tail block and sends EOT.
  XmodemResult send(const uint8_t *data, size_t length, bool finished);

  /// Number of blocks acknowledged so far (1-based counter of the next block).
  uint8_t block_number() const { return this->block_num_; }

 private:
  bool read_byte_(uint8_t *byte);
  XmodemResult send_block_(uint8_t block_num, const uint8_t *data);
  void drain_start_chars_();

  WriteFn write_fn_;
  ReadFn read_fn_;
  void *ctx_;
  uint32_t byte_timeout_ms_;

  uint8_t block_num_{1};
  uint8_t buffer_[128]{};
  size_t buffer_fill_{0};
};

}  // namespace esphome::efr32_ota
