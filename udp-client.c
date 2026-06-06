/*
 * udp-client.c - OTA Firmware Gonderici Dugum (ID:2)
 *
 * new-firmware.z1 dosyasini bloklara ayirarak alici dugume (ID:1) gonderir.
 * Stop-and-Wait ARQ protokolu ile guvenilir aktarim saglar.
 * 3 numarali dugum sadece araci komsuluk gorevi yapar.
 */

#include "contiki.h"
#include "net/routing/routing.h"
#include "random.h"
#include "net/netstack.h"
#include "net/ipv6/simple-udp.h"
#include "ota-metadata.h"
#include "ota-common.h"
#include "firmware_image.h"
#include <stdint.h>
#include <inttypes.h>
#include <string.h>

#include "sys/node-id.h"
#include "sys/log.h"
#define LOG_MODULE "OTA-TX"
#define LOG_LEVEL LOG_LEVEL_INFO

#define UDP_CLIENT_PORT  8765
#define UDP_SERVER_PORT  5678

/* Gonderim araliklari */
#define SEND_INTERVAL         (1 * CLOCK_SECOND)
#define WAIT_FOR_NETWORK      (10 * CLOCK_SECOND)

static struct simple_udp_connection udp_conn;

/* OTA durum degiskenleri */
static enum {
  OTA_STATE_WAIT_NETWORK,   /* Ag baglantisi bekleniyor     */
  OTA_STATE_SEND_INIT,      /* INIT mesaji gonderilecek      */
  OTA_STATE_WAIT_INIT_ACK,  /* INIT_ACK bekleniyor           */
  OTA_STATE_SEND_DATA,      /* Veri bloklari gonderiliyor    */
  OTA_STATE_WAIT_ACK,       /* ACK bekleniyor                */
  OTA_STATE_SEND_DONE,      /* DONE mesaji gonderilecek      */
  OTA_STATE_WAIT_RESULT,    /* RESULT bekleniyor             */
  OTA_STATE_FINISHED        /* Aktarim tamamlandi            */
} ota_state = OTA_STATE_WAIT_NETWORK;

static uint16_t current_block = 0;
static uint16_t total_blocks = 0;
static uint8_t  retry_count = 0;
static uint8_t  ack_received = 0;
static uint8_t  result_received = 0;
static uint8_t  transfer_success = 0;

/* Boot metadata (mevcut sablondan) */
static ota_boot_metadata_t boot_metadata = {
  .magic = OTA_IMAGE_MAGIC,
  .active_slot = OTA_SLOT_A,
  .candidate_slot = OTA_SLOT_NONE,
  .state_a = OTA_IMAGE_STATE_CONFIRMED,
  .state_b = OTA_IMAGE_STATE_EMPTY,
};

/*---------------------------------------------------------------------------*/
PROCESS(udp_client_process, "OTA Sender");
AUTOSTART_PROCESSES(&udp_client_process);
/*---------------------------------------------------------------------------*/
static void
send_init_packet(const uip_ipaddr_t *dest)
{
  ota_init_packet_t pkt;

  memset(&pkt, 0, sizeof(pkt));
  pkt.msg_type = OTA_MSG_INIT;
  pkt.block_num = 0;
  pkt.data_len = 0;
  pkt.crc16 = 0;
  pkt.firmware_size = FIRMWARE_IMAGE_SIZE;
  pkt.total_blocks = total_blocks;
  pkt.firmware_crc32 = FIRMWARE_IMAGE_CRC32;

  LOG_INFO("INIT gonderiliyor: boyut=%u, blok=%u, CRC32=0x%08lx\n",
           (unsigned)FIRMWARE_IMAGE_SIZE, total_blocks,
           (unsigned long)FIRMWARE_IMAGE_CRC32);

  simple_udp_sendto(&udp_conn, &pkt, sizeof(pkt), dest);
}
/*---------------------------------------------------------------------------*/
static void
send_data_block(uint16_t block, const uip_ipaddr_t *dest)
{
  ota_packet_t pkt;
  uint32_t offset;
  uint32_t remaining;
  uint8_t  len;

  offset = (uint32_t)block * OTA_BLOCK_DATA_SIZE;
  remaining = FIRMWARE_IMAGE_SIZE - offset;
  len = (remaining >= OTA_BLOCK_DATA_SIZE) ? OTA_BLOCK_DATA_SIZE :
        (uint8_t)remaining;

  memset(&pkt, 0, sizeof(pkt));
  pkt.msg_type = OTA_MSG_DATA;
  pkt.block_num = block;
  pkt.data_len = len;

  /* Firmware verisini calisma zamaninda uret */
  firmware_generate_block(offset, pkt.data, len);

  pkt.crc16 = ota_crc16(pkt.data, len);

  /* Her 200 blokta ve son blokta log bas */
  if(block % 200 == 0 || block == total_blocks - 1) {
    LOG_INFO("Blok #%u/%u gonderiliyor (%u bayt)\n",
             block, total_blocks - 1, len);
  }

  simple_udp_sendto(&udp_conn, &pkt, OTA_HEADER_SIZE + len, dest);
}
/*---------------------------------------------------------------------------*/
static void
send_done_packet(const uip_ipaddr_t *dest)
{
  ota_packet_t pkt;

  memset(&pkt, 0, sizeof(pkt));
  pkt.msg_type = OTA_MSG_DONE;
  pkt.block_num = total_blocks;
  pkt.data_len = 0;
  pkt.crc16 = 0;

  LOG_INFO("DONE gonderiliyor. Tum %u blok aktarildi.\n", total_blocks);
  simple_udp_sendto(&udp_conn, &pkt, OTA_HEADER_SIZE, dest);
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
  case OTA_MSG_INIT_ACK:
    LOG_INFO("INIT_ACK alindi.\n");
    if(ota_state == OTA_STATE_WAIT_INIT_ACK) {
      ack_received = 1;
    }
    break;

  case OTA_MSG_ACK:
    if(datalen >= 3) {
      uint16_t acked_block;
      memcpy(&acked_block, &data[1], sizeof(uint16_t));
      if(acked_block == current_block && ota_state == OTA_STATE_WAIT_ACK) {
        ack_received = 1;
        if(acked_block % 200 == 0 || acked_block == total_blocks - 1) {
          LOG_INFO("ACK alindi: blok #%u\n", acked_block);
        }
      }
    }
    break;

  case OTA_MSG_NACK:
    if(datalen >= 3) {
      uint16_t nacked_block;
      memcpy(&nacked_block, &data[1], sizeof(uint16_t));
      LOG_INFO("NACK alindi: blok #%u - tekrar gonderilecek\n", nacked_block);
      if(nacked_block == current_block && ota_state == OTA_STATE_WAIT_ACK) {
        ack_received = 0;
        retry_count = (retry_count > 0) ? retry_count - 1 : 0;
        ota_state = OTA_STATE_SEND_DATA;
      }
    }
    break;

  case OTA_MSG_RESULT:
    if(datalen >= sizeof(ota_result_packet_t)) {
      const ota_result_packet_t *res = (const ota_result_packet_t *)data;
      result_received = 1;
      transfer_success = res->success;
      if(res->success) {
        LOG_INFO("RESULT: Firmware aktarimi BASARILI!\n");
      } else {
        LOG_INFO("RESULT: Firmware aktarimi BASARISIZ!\n");
      }
    }
    break;
  }
}
/*---------------------------------------------------------------------------*/
PROCESS_THREAD(udp_client_process, ev, data)
{
  static struct etimer timer;
  uip_ipaddr_t dest_ipaddr;

  PROCESS_BEGIN();

  total_blocks = OTA_TOTAL_BLOCKS(FIRMWARE_IMAGE_SIZE);

  LOG_INFO("OTA Gonderici baslatildi. Firmware: %u bayt, %u blok\n",
           (unsigned)FIRMWARE_IMAGE_SIZE, total_blocks);

  /* Baslangicta firmware CRC32 dogrula (Python ile tutarlilik testi) */
  {
    uint32_t verify_crc = 0;
    uint16_t b;
    uint8_t tmp[OTA_BLOCK_DATA_SIZE];
    for(b = 0; b < total_blocks; b++) {
      uint32_t off = (uint32_t)b * OTA_BLOCK_DATA_SIZE;
      uint32_t rem = FIRMWARE_IMAGE_SIZE - off;
      uint8_t blen = (rem >= OTA_BLOCK_DATA_SIZE) ? OTA_BLOCK_DATA_SIZE :
                     (uint8_t)rem;
      firmware_generate_block(off, tmp, blen);
      verify_crc = ota_crc32_incremental(verify_crc, tmp, blen);
    }
    LOG_INFO("Gonderici CRC32 dogrulama: hesaplanan=0x%08lx, beklenen=0x%08lx\n",
             (unsigned long)verify_crc, (unsigned long)FIRMWARE_IMAGE_CRC32);
    if(verify_crc != FIRMWARE_IMAGE_CRC32) {
      LOG_INFO("UYARI: CRC32 uyusmuyor! Veri uretiminde hata var.\n");
    } else {
      LOG_INFO("CRC32 dogrulandi. Firmware verisi tutarli.\n");
    }
  }

  /* UDP baglantisi kaydet */
  simple_udp_register(&udp_conn, UDP_CLIENT_PORT, NULL,
                      UDP_SERVER_PORT, udp_rx_callback);

  /* Ag baglantisi bekle */
  etimer_set(&timer, WAIT_FOR_NETWORK);
  while(1) {
    PROCESS_WAIT_EVENT_UNTIL(etimer_expired(&timer));

    /* Sadece ID:2 dugumu gonderim yapar */
    if(node_id != 2) {
      etimer_set(&timer, SEND_INTERVAL);
      continue;
    }

    if(!NETSTACK_ROUTING.node_is_reachable() ||
       !NETSTACK_ROUTING.get_root_ipaddr(&dest_ipaddr)) {
      LOG_INFO("Ag henuz hazir degil, bekleniyor...\n");
      etimer_set(&timer, WAIT_FOR_NETWORK);
      continue;
    }

    /*-----------------------------------------------------------------------*/
    /* OTA Durum Makinesi                                                     */
    /*-----------------------------------------------------------------------*/
    switch(ota_state) {

    case OTA_STATE_WAIT_NETWORK:
      LOG_INFO("Ag baglantisi kuruldu. OTA aktarim basliyor.\n");
      ota_state = OTA_STATE_SEND_INIT;
      retry_count = 0;
      etimer_set(&timer, CLOCK_SECOND / 2);
      break;

    /*-- INIT gonder --*/
    case OTA_STATE_SEND_INIT:
      ack_received = 0;
      send_init_packet(&dest_ipaddr);
      ota_state = OTA_STATE_WAIT_INIT_ACK;
      retry_count++;
      etimer_set(&timer, OTA_INIT_TIMEOUT);
      break;

    case OTA_STATE_WAIT_INIT_ACK:
      if(ack_received) {
        ota_state = OTA_STATE_SEND_DATA;
        current_block = 0;
        retry_count = 0;
        etimer_set(&timer, CLOCK_SECOND / 4);
      } else if(retry_count >= OTA_MAX_RETRIES) {
        LOG_INFO("INIT icin max deneme asildi. Aktarim iptal.\n");
        ota_state = OTA_STATE_FINISHED;
        etimer_set(&timer, SEND_INTERVAL);
      } else {
        LOG_INFO("INIT_ACK alinmadi, tekrar deneniyor (%u/%u)\n",
                 retry_count, OTA_MAX_RETRIES);
        ota_state = OTA_STATE_SEND_INIT;
        etimer_set(&timer, CLOCK_SECOND);
      }
      break;

    /*-- DATA blok gonder --*/
    case OTA_STATE_SEND_DATA:
      if(current_block >= total_blocks) {
        ota_state = OTA_STATE_SEND_DONE;
        retry_count = 0;
        etimer_set(&timer, CLOCK_SECOND / 2);
        break;
      }
      ack_received = 0;
      send_data_block(current_block, &dest_ipaddr);
      ota_state = OTA_STATE_WAIT_ACK;
      retry_count++;
      etimer_set(&timer, OTA_ACK_TIMEOUT);
      break;

    case OTA_STATE_WAIT_ACK:
      if(ack_received) {
        current_block++;
        retry_count = 0;
        ota_state = OTA_STATE_SEND_DATA;
        etimer_set(&timer, CLOCK_SECOND / 8);
      } else if(retry_count >= OTA_MAX_RETRIES) {
        LOG_INFO("Blok #%u icin max deneme asildi. Aktarim iptal.\n",
                 current_block);
        ota_state = OTA_STATE_FINISHED;
        etimer_set(&timer, SEND_INTERVAL);
      } else {
        LOG_INFO("ACK alinmadi, blok #%u tekrar gonderiliyor (%u/%u)\n",
                 current_block, retry_count, OTA_MAX_RETRIES);
        ota_state = OTA_STATE_SEND_DATA;
        etimer_set(&timer, CLOCK_SECOND / 2);
      }
      break;

    /*-- DONE gonder --*/
    case OTA_STATE_SEND_DONE:
      result_received = 0;
      send_done_packet(&dest_ipaddr);
      ota_state = OTA_STATE_WAIT_RESULT;
      retry_count++;
      etimer_set(&timer, OTA_INIT_TIMEOUT);
      break;

    case OTA_STATE_WAIT_RESULT:
      if(result_received) {
        if(transfer_success) {
          LOG_INFO("=== OTA AKTARIM BASARIYLA TAMAMLANDI ===\n");
          /* OTA metadata guncelle */
          if(ota_metadata_mark_verified(&boot_metadata, OTA_SLOT_B,
                                         2, FIRMWARE_IMAGE_SIZE,
                                         FIRMWARE_IMAGE_CRC32) &&
             ota_metadata_stage_verified_image(&boot_metadata, OTA_SLOT_B)) {
            LOG_INFO("OTA metadata guncellendi: Slot B aktif olarak isaretlendi\n");
          }
        } else {
          LOG_INFO("=== OTA AKTARIM BASARISIZ ===\n");
        }
        ota_state = OTA_STATE_FINISHED;
        etimer_set(&timer, SEND_INTERVAL);
      } else if(retry_count >= OTA_MAX_RETRIES) {
        LOG_INFO("RESULT icin max deneme asildi.\n");
        ota_state = OTA_STATE_FINISHED;
        etimer_set(&timer, SEND_INTERVAL);
      } else {
        LOG_INFO("RESULT alinmadi, DONE tekrar gonderiliyor\n");
        ota_state = OTA_STATE_SEND_DONE;
        etimer_set(&timer, CLOCK_SECOND);
      }
      break;

    case OTA_STATE_FINISHED:
      /* Aktarim tamamlandi - bekleme modunda kal */
      etimer_set(&timer, SEND_INTERVAL * 10);
      break;
    }
  }

  PROCESS_END();
}
/*---------------------------------------------------------------------------*/
