/*
 * ota-common.h
 * OTA firmware aktarim protokolu - paylasilan yapilar ve sabitler
 * Gonderici (udp-client) ve alici (udp-server) arasinda ortak kullanilir.
 */

#ifndef OTA_COMMON_H_
#define OTA_COMMON_H_

#include <stdint.h>
#include <string.h>

/*---------------------------------------------------------------------------*/
/* Protokol sabitleri                                                         */
/*---------------------------------------------------------------------------*/
#define OTA_BLOCK_DATA_SIZE    64   /* Her bloktaki veri boyutu (bayt)         */
#define OTA_HEADER_SIZE        6    /* Paket basligi boyutu                    */
#define OTA_MAX_RETRIES        5    /* Blok basina max yeniden deneme          */
#define OTA_ACK_TIMEOUT        (5 * CLOCK_SECOND)  /* ACK bekleme suresi      */
#define OTA_INIT_TIMEOUT       (10 * CLOCK_SECOND)  /* INIT ACK bekleme suresi*/

/*---------------------------------------------------------------------------*/
/* Mesaj tipleri                                                              */
/*---------------------------------------------------------------------------*/
#define OTA_MSG_DATA           0x01  /* Firmware blok verisi                   */
#define OTA_MSG_ACK            0x02  /* Blok alindi onay                       */
#define OTA_MSG_NACK           0x03  /* Blok bozuk, tekrar gonder              */
#define OTA_MSG_INIT           0x04  /* Aktarim baslangic                      */
#define OTA_MSG_INIT_ACK       0x05  /* Baslangic onayi                        */
#define OTA_MSG_DONE           0x06  /* Tum bloklar gonderildi                 */
#define OTA_MSG_RESULT         0x07  /* Butunluk dogrulama sonucu              */

/*---------------------------------------------------------------------------*/
/* Paket yapisi                                                               */
/*                                                                            */
/*  Byte 0    : Mesaj tipi (1 bayt)                                           */
/*  Byte 1-2  : Blok numarasi (2 bayt, little-endian)                         */
/*  Byte 3    : Veri uzunlugu (1 bayt)                                        */
/*  Byte 4-5  : CRC16 (2 bayt, little-endian) - sadece veri kismi icin        */
/*  Byte 6+   : Veri (0..OTA_BLOCK_DATA_SIZE bayt)                            */
/*---------------------------------------------------------------------------*/
typedef struct {
  uint8_t  msg_type;          /* Mesaj tipi                                   */
  uint16_t block_num;         /* Blok numarasi                                */
  uint8_t  data_len;          /* Bu paketteki veri uzunlugu                   */
  uint16_t crc16;             /* Veri kisminin CRC16 degeri                   */
  uint8_t  data[OTA_BLOCK_DATA_SIZE]; /* Veri                                 */
} __attribute__((packed)) ota_packet_t;

/*---------------------------------------------------------------------------*/
/* INIT mesaji yapisi (DATA alani icinde tasinir)                             */
/*---------------------------------------------------------------------------*/
typedef struct {
  uint8_t  msg_type;          /* OTA_MSG_INIT                                 */
  uint16_t block_num;         /* 0 (kullanilmaz)                              */
  uint8_t  data_len;          /* sizeof(ota_init_payload_t)                   */
  uint16_t crc16;             /* 0 (kullanilmaz)                              */
  /* Init payload */
  uint32_t firmware_size;     /* Toplam firmware boyutu                       */
  uint16_t total_blocks;      /* Toplam blok sayisi                           */
  uint32_t firmware_crc32;    /* Tum firmware icin CRC32                      */
} __attribute__((packed)) ota_init_packet_t;

/*---------------------------------------------------------------------------*/
/* RESULT mesaji yapisi                                                       */
/*---------------------------------------------------------------------------*/
typedef struct {
  uint8_t  msg_type;          /* OTA_MSG_RESULT                               */
  uint16_t block_num;         /* 0 (kullanilmaz)                              */
  uint8_t  data_len;          /* 1                                            */
  uint16_t crc16;             /* 0 (kullanilmaz)                              */
  uint8_t  success;           /* 1 = basarili, 0 = basarisiz                  */
} __attribute__((packed)) ota_result_packet_t;

/*---------------------------------------------------------------------------*/
/* CRC16-CCITT hesaplama (blok dogrulama icin)                               */
/*---------------------------------------------------------------------------*/
static inline uint16_t
ota_crc16(const uint8_t *data, uint16_t len)
{
  uint16_t crc = 0xFFFF;
  uint16_t i;
  uint8_t bit;

  for(i = 0; i < len; i++) {
    crc ^= (uint16_t)data[i] << 8;
    for(bit = 0; bit < 8; bit++) {
      if(crc & 0x8000) {
        crc = (crc << 1) ^ 0x1021;
      } else {
        crc <<= 1;
      }
    }
  }
  return crc;
}

/*---------------------------------------------------------------------------*/
/* Toplam blok sayisini hesapla                                               */
/*---------------------------------------------------------------------------*/
#define OTA_TOTAL_BLOCKS(fw_size) \
  (uint16_t)(((fw_size) + OTA_BLOCK_DATA_SIZE - 1) / OTA_BLOCK_DATA_SIZE)

#endif /* OTA_COMMON_H_ */
