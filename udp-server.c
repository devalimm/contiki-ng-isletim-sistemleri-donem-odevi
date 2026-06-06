/*
 * udp-server.c - OTA Firmware Alici Dugum (ID:1)
 *
 * Gonderici dugumden (ID:2) gelen firmware bloklarini alir,
 * CRC16 ile her blogu dogrular, CFS (Coffee) dosya sistemine yazar.
 * Aktarim tamamlandiginda tum imaj icin CRC32 butunluk kontrolu yapar.
 */

#include "contiki.h"
#include "net/routing/routing.h"
#include "net/netstack.h"
#include "net/ipv6/simple-udp.h"
#include "ota-metadata.h"
#include "ota-common.h"
#include "cfs/cfs.h"

#include <stdint.h>
#include <inttypes.h>
#include <string.h>

#include "sys/log.h"
#define LOG_MODULE "OTA-RX"
#define LOG_LEVEL LOG_LEVEL_INFO

#define UDP_CLIENT_PORT  8765
#define UDP_SERVER_PORT  5678

/* Firmware dosya adi (CFS uzerinde) */
#define FIRMWARE_FILENAME  "firmware.bin"

/* Bitmap boyutu: maksimum 2100 blok icin */
#define MAX_BLOCKS         2100
#define BITMAP_SIZE        ((MAX_BLOCKS + 7) / 8)

static struct simple_udp_connection udp_conn;

/* OTA alici durum degiskenleri */
static uint32_t expected_fw_size = 0;
static uint16_t expected_total_blocks = 0;
static uint32_t expected_crc32 = 0;
static uint16_t received_block_count = 0;
static uint8_t  block_bitmap[BITMAP_SIZE];
static int      cfs_fd = -1;
static uint8_t  transfer_active = 0;
static uint8_t  transfer_complete = 0;

/*
 * Kumulatif CRC32: ota-metadata.c'deki kanitlanmis crc32_update
 * fonksiyonu uzerinden incremental hesaplama yapilir.
 * ota_crc32_incremental(prev, buf, len) cagrisi zincirleme calismaktadir.
 * Ilk cagri: prev = 0, sonraki cagrilar: prev = onceki sonuc.
 */
static uint32_t running_crc32 = 0;
static uint16_t next_crc_block = 0;

/* Boot metadata */
static ota_boot_metadata_t boot_metadata = {
  .magic = OTA_IMAGE_MAGIC,
  .active_slot = OTA_SLOT_A,
  .candidate_slot = OTA_SLOT_NONE,
  .state_a = OTA_IMAGE_STATE_CONFIRMED,
  .state_b = OTA_IMAGE_STATE_EMPTY,
};

/*---------------------------------------------------------------------------*/
PROCESS(udp_server_process, "OTA Receiver");
AUTOSTART_PROCESSES(&udp_server_process);
/*---------------------------------------------------------------------------*/
/* Bitmap islemleri */
static inline void
bitmap_set(uint8_t *bm, uint16_t idx)
{
  bm[idx / 8] |= (1u << (idx % 8));
}
/*---------------------------------------------------------------------------*/
static inline uint8_t
bitmap_test(const uint8_t *bm, uint16_t idx)
{
  return (bm[idx / 8] >> (idx % 8)) & 1u;
}
/*---------------------------------------------------------------------------*/
static void
send_ack(const uip_ipaddr_t *dest, uint16_t block_num)
{
  uint8_t pkt[3];
  pkt[0] = OTA_MSG_ACK;
  memcpy(&pkt[1], &block_num, sizeof(uint16_t));
  simple_udp_sendto(&udp_conn, pkt, sizeof(pkt), dest);
}
/*---------------------------------------------------------------------------*/
static void
send_nack(const uip_ipaddr_t *dest, uint16_t block_num)
{
  uint8_t pkt[3];
  pkt[0] = OTA_MSG_NACK;
  memcpy(&pkt[1], &block_num, sizeof(uint16_t));
  simple_udp_sendto(&udp_conn, pkt, sizeof(pkt), dest);
}
/*---------------------------------------------------------------------------*/
static void
send_init_ack(const uip_ipaddr_t *dest)
{
  uint8_t pkt[1];
  pkt[0] = OTA_MSG_INIT_ACK;
  simple_udp_sendto(&udp_conn, pkt, sizeof(pkt), dest);
}
/*---------------------------------------------------------------------------*/
static void
send_result(const uip_ipaddr_t *dest, uint8_t success)
{
  ota_result_packet_t pkt;
  memset(&pkt, 0, sizeof(pkt));
  pkt.msg_type = OTA_MSG_RESULT;
  pkt.block_num = 0;
  pkt.data_len = 1;
  pkt.crc16 = 0;
  pkt.success = success;

  simple_udp_sendto(&udp_conn, &pkt, sizeof(pkt), dest);
}
/*---------------------------------------------------------------------------*/
static void
handle_init(const uint8_t *data, uint16_t datalen,
            const uip_ipaddr_t *sender_addr)
{
  const ota_init_packet_t *init_pkt;

  if(datalen < sizeof(ota_init_packet_t)) {
    LOG_INFO("INIT paketi cok kisa (%u bayt)\n", datalen);
    return;
  }

  init_pkt = (const ota_init_packet_t *)data;

  expected_fw_size = init_pkt->firmware_size;
  expected_total_blocks = init_pkt->total_blocks;
  expected_crc32 = init_pkt->firmware_crc32;
  received_block_count = 0;
  transfer_complete = 0;

  /* Kumulatif CRC32 sifirla - ilk cagri icin 0 */
  running_crc32 = 0;
  next_crc_block = 0;

  /* Bitmap sifirla */
  memset(block_bitmap, 0, sizeof(block_bitmap));

  LOG_INFO("INIT alindi: boyut=%lu, blok=%u, CRC32=0x%08lx\n",
           (unsigned long)expected_fw_size, expected_total_blocks,
           (unsigned long)expected_crc32);

  /* Onceki dosyayi sil ve yeni dosya ac */
  if(cfs_fd >= 0) {
    cfs_close(cfs_fd);
  }
  cfs_remove(FIRMWARE_FILENAME);

  cfs_fd = cfs_open(FIRMWARE_FILENAME, CFS_WRITE | CFS_READ);
  if(cfs_fd < 0) {
    LOG_INFO("HATA: CFS dosyasi acilamadi!\n");
    return;
  }

  transfer_active = 1;
  LOG_INFO("CFS dosyasi acildi. Firmware alimina hazir.\n");

  /* INIT_ACK gonder */
  send_init_ack(sender_addr);
}
/*---------------------------------------------------------------------------*/
static void
handle_data(const uint8_t *data, uint16_t datalen,
            const uip_ipaddr_t *sender_addr)
{
  const ota_packet_t *pkt;
  uint16_t calc_crc;
  uint32_t offset;
  int written;

  if(!transfer_active) {
    LOG_INFO("DATA alindi ama aktarim aktif degil. Yoksayiliyor.\n");
    return;
  }

  if(datalen < OTA_HEADER_SIZE) {
    LOG_INFO("DATA paketi cok kisa\n");
    return;
  }

  pkt = (const ota_packet_t *)data;

  /* Blok numarasi kontrol */
  if(pkt->block_num >= expected_total_blocks) {
    LOG_INFO("Gecersiz blok numarasi: %u (max %u)\n",
             pkt->block_num, expected_total_blocks - 1);
    return;
  }

  /* Veri uzunlugu kontrol */
  if(pkt->data_len == 0 || pkt->data_len > OTA_BLOCK_DATA_SIZE) {
    LOG_INFO("Gecersiz veri uzunlugu: %u\n", pkt->data_len);
    send_nack(sender_addr, pkt->block_num);
    return;
  }

  if(datalen < OTA_HEADER_SIZE + pkt->data_len) {
    LOG_INFO("Paket uzunlugu yetersiz: %u < %u\n",
             datalen, OTA_HEADER_SIZE + pkt->data_len);
    send_nack(sender_addr, pkt->block_num);
    return;
  }

  /* CRC16 dogrulama */
  calc_crc = ota_crc16(pkt->data, pkt->data_len);
  if(calc_crc != pkt->crc16) {
    LOG_INFO("CRC16 hatasi: blok #%u (beklenen=0x%04x, hesaplanan=0x%04x)\n",
             pkt->block_num, pkt->crc16, calc_crc);
    send_nack(sender_addr, pkt->block_num);
    return;
  }

  /* Blok daha once alindiysa sadece ACK gonder (duplicate) */
  if(bitmap_test(block_bitmap, pkt->block_num)) {
    send_ack(sender_addr, pkt->block_num);
    return;
  }

  /* CFS'ye yaz: dogru offset'e seek yap */
  offset = (uint32_t)pkt->block_num * OTA_BLOCK_DATA_SIZE;
  if(cfs_seek(cfs_fd, (cfs_offset_t)offset, CFS_SEEK_SET) == (cfs_offset_t)-1) {
    LOG_INFO("CFS seek hatasi: blok #%u, offset=%lu\n",
             pkt->block_num, (unsigned long)offset);
    send_nack(sender_addr, pkt->block_num);
    return;
  }

  written = cfs_write(cfs_fd, pkt->data, pkt->data_len);
  if(written != pkt->data_len) {
    LOG_INFO("CFS yazma hatasi: blok #%u (beklenen=%u, yazilan=%d)\n",
             pkt->block_num, pkt->data_len, written);
    send_nack(sender_addr, pkt->block_num);
    return;
  }

  /*
   * Kumulatif CRC32 guncelle (ota-metadata.c'deki crc32_update kullanilir).
   * Stop-and-Wait protokolunde bloklar sirali geldigi icin
   * next_crc_block kontrolu ile dogruluk garanti edilir.
   */
  if(pkt->block_num == next_crc_block) {
    running_crc32 = ota_crc32_incremental(running_crc32,
                                           pkt->data, pkt->data_len);
    next_crc_block++;
  }

  /* Bitmap guncelle */
  bitmap_set(block_bitmap, pkt->block_num);
  received_block_count++;

  /* Her 200 blokta veya son blokta log bas */
  if(pkt->block_num % 200 == 0 || pkt->block_num == expected_total_blocks - 1) {
    LOG_INFO("Blok #%u/%u alindi ve yazildi (%u/%u tamamlandi)\n",
             pkt->block_num, expected_total_blocks - 1,
             received_block_count, expected_total_blocks);
  }

  /* ACK gonder */
  send_ack(sender_addr, pkt->block_num);
}
/*---------------------------------------------------------------------------*/
static void
handle_done(const uip_ipaddr_t *sender_addr)
{
  uint8_t  success;
  uint16_t i;
  uint16_t missing = 0;

  if(!transfer_active) {
    return;
  }

  LOG_INFO("DONE mesaji alindi. Butunluk kontrolu basliyor...\n");

  /* Eksik blok kontrolu */
  for(i = 0; i < expected_total_blocks; i++) {
    if(!bitmap_test(block_bitmap, i)) {
      missing++;
      if(missing <= 10) {
        LOG_INFO("Eksik blok: #%u\n", i);
      }
    }
  }

  if(missing > 0) {
    LOG_INFO("Toplam %u eksik blok var! Aktarim basarisiz.\n", missing);
    success = 0;
    send_result(sender_addr, success);
    transfer_active = 0;
    return;
  }

  LOG_INFO("Tum %u blok alindi. CRC32 dogrulamasi yapiliyor...\n",
           expected_total_blocks);

  /* CFS dosyasini kapat (flush) */
  if(cfs_fd >= 0) {
    cfs_close(cfs_fd);
    cfs_fd = -1;
  }

  /*
   * running_crc32 zaten nihai CRC32 degerini icerir
   * (ota_crc32_incremental her adimda ~crc -> process -> ~crc yapar)
   */
  LOG_INFO("Hesaplanan CRC32: 0x%08lx, Beklenen: 0x%08lx\n",
           (unsigned long)running_crc32, (unsigned long)expected_crc32);

  if(running_crc32 == expected_crc32) {
    success = 1;
    LOG_INFO("CRC32 dogrulamasi BASARILI!\n");
    LOG_INFO("Yuklenmeye hazir yeni firmware alimi tamamlandi.\n");

    /* OTA metadata guncelle */
    if(ota_metadata_mark_verified(&boot_metadata, OTA_SLOT_B,
                                   2, expected_fw_size, running_crc32) &&
       ota_metadata_stage_verified_image(&boot_metadata, OTA_SLOT_B)) {
      LOG_INFO("OTA metadata guncellendi: Slot B dogrulanmis olarak isaretlendi\n");
    }

    transfer_complete = 1;
  } else {
    success = 0;
    LOG_INFO("CRC32 dogrulamasi BASARISIZ! Firmware bozuk.\n");
  }

  transfer_active = 0;
  send_result(sender_addr, success);
}
/*---------------------------------------------------------------------------*/
static void
udp_rx_callback(struct simple_udp_connection *c,
         const uip_ipaddr_t *sender_addr,
         uint16_t sender_port,
         const uip_ipaddr_t *receiver_addr,
         uint16_t receiver_port,
         const uint8_t *data,
         uint16_t datalen)
{
  uint8_t msg_type;

  (void)c;
  (void)sender_port;
  (void)receiver_addr;
  (void)receiver_port;

  if(datalen < 1) {
    return;
  }

  msg_type = data[0];

  switch(msg_type) {
  case OTA_MSG_INIT:
    handle_init(data, datalen, sender_addr);
    break;

  case OTA_MSG_DATA:
    handle_data(data, datalen, sender_addr);
    break;

  case OTA_MSG_DONE:
    handle_done(sender_addr);
    break;

  default:
    LOG_INFO("Bilinmeyen mesaj tipi: 0x%02x\n", msg_type);
    break;
  }
}
/*---------------------------------------------------------------------------*/
PROCESS_THREAD(udp_server_process, ev, data)
{
  PROCESS_BEGIN();

  LOG_INFO("OTA Alici baslatildi. CFS destegi aktif.\n");

  /* DAG root baslat */
  NETSTACK_ROUTING.root_start();

  /* UDP baglantisi kaydet */
  simple_udp_register(&udp_conn, UDP_SERVER_PORT, NULL,
                      UDP_CLIENT_PORT, udp_rx_callback);

  LOG_INFO("Firmware alimina hazir. Gonderici bekleniyor...\n");

  PROCESS_END();
}
/*---------------------------------------------------------------------------*/
