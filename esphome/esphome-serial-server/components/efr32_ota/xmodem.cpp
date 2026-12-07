#include "xmodem.h"

#include "esphome/core/hal.h"
#include "esphome/core/log.h"

namespace esphome::efr32_ota {

static const char *const TAG = "efr32_ota.xmodem";

static const uint8_t SOH = 0x01;  // 128-byte block header
static const uint8_t EOT = 0x04;  // end of transmission
static const uint8_t ACK = 0x06;
static const uint8_t NAK = 0x15;
static const uint8_t CAN = 0x18;

static const size_t DATA_SIZE = 128;
static const size_t HEADER_SIZE = 3;
static const size_t FULL_BLOCK_SIZE = HEADER_SIZE + DATA_SIZE + 2;

/// Same retry budget as the reference implementation (xmodem.c: retry = 5).
static const int MAX_RETRIES = 5;
/// Reference retries the EOT three times.
static const int EOT_RETRIES = 3;

const char *xmodem_result_to_str(XmodemResult result) {
  switch (result) {
    case XMODEM_OK:
      return "ok";
    case XMODEM_ERR_WRITE:
      return "uart write failed";
    case XMODEM_ERR_NO_START:
      return "no 'C' handshake from bootloader";
    case XMODEM_ERR_NAK:
      return "block retries exhausted";
    case XMODEM_ERR_EOT:
      return "EOT not acknowledged";
    default:
      return "unknown";
  }
}

/// CRC16-CCITT (poly 0x1021, init 0), MSB first.
/// Verified bit-for-bit identical to Silabs halCommonCrc16() for random payloads.
static uint16_t crc16_update(uint8_t byte, uint16_t crc) {
  crc ^= static_cast<uint16_t>(byte) << 8;
  for (uint8_t i = 0; i < 8; i++) {
    if (crc & 0x8000) {
      crc = static_cast<uint16_t>((crc << 1) ^ 0x1021);
    } else {
      crc = static_cast<uint16_t>(crc << 1);
    }
  }
  return crc;
}

void XmodemSender::begin() {
  this->block_num_ = 1;
  this->buffer_fill_ = 0;
}

bool XmodemSender::read_byte_(uint8_t *byte) {
  const uint32_t start = millis();
  while (millis() - start < this->byte_timeout_ms_) {
    if (this->read_fn_(this->ctx_, byte)) {
      return true;
    }
    delay(1);  // never spin the main loop hard while waiting for the peer
  }
  return false;
}

bool XmodemSender::wait_start(uint32_t timeout_ms) {
  const uint32_t start = millis();
  while (millis() - start < timeout_ms) {
    uint8_t byte;
    if (!this->read_fn_(this->ctx_, &byte)) {
      delay(1);
      continue;
    }
    if (byte == 'C') {
      ESP_LOGD(TAG, "Bootloader sent 'C', XMODEM-CRC transfer can start");
      return true;
    }
    if (byte >= 0x20 && byte < 0x7F) {
      ESP_LOGV(TAG, "Bootloader said '%c' while waiting for 'C'", byte);
    } else {
      ESP_LOGV(TAG, "Bootloader sent 0x%02X while waiting for 'C'", byte);
    }
  }
  ESP_LOGE(TAG, "Timed out waiting for the bootloader's 'C'");
  return false;
}

XmodemResult XmodemSender::send_block_(uint8_t block_num, const uint8_t *data) {
  uint8_t frame[FULL_BLOCK_SIZE];
  frame[0] = SOH;
  frame[1] = block_num;
  frame[2] = static_cast<uint8_t>(~block_num);

  uint16_t crc = 0;
  for (size_t i = 0; i < DATA_SIZE; i++) {
    frame[HEADER_SIZE + i] = data[i];
    crc = crc16_update(data[i], crc);
  }
  frame[HEADER_SIZE + DATA_SIZE] = static_cast<uint8_t>(crc >> 8);
  frame[HEADER_SIZE + DATA_SIZE + 1] = static_cast<uint8_t>(crc & 0xFF);
 
  for (int attempt = 0; attempt < MAX_RETRIES; attempt++) {
    if (!this->write_fn_(this->ctx_, frame, FULL_BLOCK_SIZE)) {
      return XMODEM_ERR_WRITE;
    }

    uint8_t status = 0;
    if (!this->read_byte_(&status)) {
      ESP_LOGW(TAG, "Block %u: no answer (attempt %d/%d)", block_num, attempt + 1, MAX_RETRIES);
      continue;
    }

    // Right after the handshake the bootloader keeps repeating 'C' until it has a
    // whole block; those are not answers to us, so skip them. Once the block has been
    // taken the next byte is its verdict: stopping at the first ACK would leave the
    // remaining 'C's in the receive buffer, where they get taken for the *next*
    // block's answer (the reference xmodem.c drains them in the same place).
    int guard = 0;
    while (status == 'C' && guard++ < 8) {
      if (!this->read_byte_(&status)) {
        status = NAK;
        break;
      }
    }

    if (status == ACK) {
      this->drain_start_chars_();
      return XMODEM_OK;
    }
    if (status == CAN) {
      ESP_LOGE(TAG, "Block %u: bootloader cancelled the transfer (CAN)", block_num);
      return XMODEM_ERR_NAK;
    }
    ESP_LOGW(TAG, "Block %u: got 0x%02X, resending (attempt %d/%d)", block_num, status, attempt + 1, MAX_RETRIES);
  }

  return XMODEM_ERR_NAK;
}

void XmodemSender::drain_start_chars_() {
  // The bootloader emits 'C' roughly once a second for as long as it is waiting for a
  // block. While we are busy sending, several can pile up. Leaving them there costs
  // nothing while blocks flow, but at the very end the EOT would read the stale 'C'
  // instead of the verdict. They can only be told apart from a real answer by their
  // spacing: a queued 'C' is already in the buffer, a fresh one arrives a second later.
  uint8_t byte;
  int drained = 0;
  while (drained < 16 && this->read_fn_(this->ctx_, &byte)) {
    if (byte != 'C') {
      break;  // not ours to consume: leave the buffer as we found it
    }
    drained++;
  }
}

XmodemResult XmodemSender::send(const uint8_t *data, size_t length, bool finished) {
  for (size_t i = 0; i < length; i++) {
    this->buffer_[this->buffer_fill_++] = data[i];
    if (this->buffer_fill_ >= DATA_SIZE) {
      XmodemResult res = this->send_block_(this->block_num_, this->buffer_);
      if (res != XMODEM_OK) {
        return res;
      }
      this->block_num_++;
      this->buffer_fill_ = 0;
    }
  }

  if (!finished) {
    return XMODEM_OK;
  }

  // Pad the tail block with 0xFF, exactly like the reference implementation.
  if (this->buffer_fill_ != 0) {
    while (this->buffer_fill_ < DATA_SIZE) {
      this->buffer_[this->buffer_fill_++] = 0xFF;
    }
    XmodemResult res = this->send_block_(this->block_num_, this->buffer_);
    if (res != XMODEM_OK) {
      return res;
    }
    this->block_num_++;
    this->buffer_fill_ = 0;
  }

  for (int attempt = 0; attempt < EOT_RETRIES; attempt++) {
    if (!this->write_fn_(this->ctx_, &EOT, 1)) {
      return XMODEM_ERR_WRITE;
    }
    uint8_t status = 0;
    if (this->read_byte_(&status) && status == ACK) {
      ESP_LOGD(TAG, "EOT acknowledged");
      return XMODEM_OK;
    }    ESP_LOGW(TAG, "EOT not acknowledged (attempt %d/%d)", attempt + 1, EOT_RETRIES);
  }
  return XMODEM_ERR_EOT;
}

}  // namespace esphome::efr32_ota
