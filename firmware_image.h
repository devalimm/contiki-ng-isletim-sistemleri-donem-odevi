/* Otomatik uretilmistir - generate_firmware_header.py */
#ifndef FIRMWARE_IMAGE_H_
#define FIRMWARE_IMAGE_H_

#include <stdint.h>

#define FIRMWARE_IMAGE_SIZE 129760u
#define FIRMWARE_IMAGE_CRC32 0x47929422u

/*
 * Firmware verisi calisma zamaninda uretilir:
 *   data[i] = (uint8_t)((i * 7 + 13) & 0xFF)
 * Z1 platformunda 129KB veri flash'a sigmadigi icin
 * deterministik uretim kullanilmaktadir.
 */
static inline void
firmware_generate_block(uint32_t offset, uint8_t *buf, uint8_t len)
{
  uint8_t i;
  for(i = 0; i < len; i++) {
    buf[i] = (uint8_t)(((offset + i) * 7 + 13) & 0xFF);
  }
}

#endif /* FIRMWARE_IMAGE_H_ */
