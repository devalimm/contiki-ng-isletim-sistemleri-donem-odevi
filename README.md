# OTA (Over-The-Air) Firmware Güncelleme Sistemi

## Youtube anlatim linki
[![YouTube Video](https://img.shields.io/badge/YouTube-ANLATIM_VIDEOSU-red?style=for-the-badge&logo=youtube)](https://youtu.be/pHdSu8ZVLPI)

## Proje Özeti

Bu proje, Contiki-NG işletim sistemi üzerinde çalışan Z1 düğümler arasında **kablosuz firmware aktarımı (OTA)** gerçekleştiren bir sistemdir. Cooja simülatöründe 3 düğümlü bir senaryo üzerinde çalışır:

| Düğüm ID | Rol | Firmware |
|-----------|-----|----------|
| **1** | Alıcı (Sunucu) | `udp-server.z1` |
| **2** | Gönderici (İstemci) | `udp-client.z1` |
| **3** | Aracı Komşu | `udp-client.z1` |

Gönderici düğüm (ID:2), 129.760 baytlık firmware imajını 64 baytlık bloklara bölerek alıcı düğüme (ID:1) iletir. 3 numaralı düğüm, RPL yönlendirme protokolü kapsamında iletim aracısı (relay) olarak görev yapar.

---

## 1. Güvenilir Aktarım Stratejisi: Stop-and-Wait ARQ

Sistemde **Stop-and-Wait ARQ (Automatic Repeat reQuest)** protokolü uygulanmıştır. Bu protokolde gönderici bir blok gönderir ve alıcıdan onay (ACK) gelene kadar bekler. Onay gelmezse veya olumsuz onay (NACK) gelirse aynı bloğu tekrar gönderir.

### Durum Makinesi (State Machine)

Gönderici düğüm aşağıdaki durum makinesiyle çalışır:

```
WAIT_NETWORK → SEND_INIT → WAIT_INIT_ACK → SEND_DATA ⇄ WAIT_ACK → SEND_DONE → WAIT_RESULT → FINISHED
```

```c
/* udp-client.c - Gonderici durum makinesinin temel yapisi */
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
```

### Mesaj Akışı

```
Gönderici (ID:2)                          Alıcı (ID:1)
     |                                        |
     |--- INIT (boyut, blok sayısı, CRC32) -->|
     |<-- INIT_ACK -----------------------------|
     |                                        |
     |--- DATA (blok #0, 64 bayt, CRC16) ---->|
     |<-- ACK (blok #0) ----------------------|
     |                                        |
     |--- DATA (blok #1, 64 bayt, CRC16) ---->|
     |<-- ACK (blok #1) ----------------------|
     |         ...                             |
     |--- DATA (blok #2027, 32 bayt, CRC16) ->|
     |<-- ACK (blok #2027) --------------------|
     |                                        |
     |--- DONE ------------------------------->|
     |<-- RESULT (başarılı/başarısız) ---------|
```

---

## 2. Paket Yapısı

### 2.1 Genel Paket Formatı (ota_packet_t)

Her UDP paketi aşağıdaki başlık yapısını taşır:

```
+--------+----------+----------+--------+-----------------------+
| Offset | Alan     | Boyut    | Tip    | Açıklama              |
+--------+----------+----------+--------+-----------------------+
| 0      | msg_type | 1 bayt   | uint8  | Mesaj tipi kodu       |
| 1-2    | block_num| 2 bayt   | uint16 | Blok numarası (LE)    |
| 3      | data_len | 1 bayt   | uint8  | Veri uzunluğu (0-64)  |
| 4-5    | crc16    | 2 bayt   | uint16 | CRC16-CCITT (sadece   |
|        |          |          |        | veri kısmı için)      |
| 6-69   | data     | 0-64 bayt| uint8[]| Firmware veri bloğu   |
+--------+----------+----------+--------+-----------------------+
Toplam: 6 bayt başlık + maks 64 bayt veri = maks 70 bayt
```

Bu yapı C dilinde `__attribute__((packed))` ile tanımlanarak bayt hizalama sorunları önlenmiştir:

```c
/* ota-common.h */
typedef struct {
  uint8_t  msg_type;
  uint16_t block_num;
  uint8_t  data_len;
  uint16_t crc16;
  uint8_t  data[OTA_BLOCK_DATA_SIZE]; /* OTA_BLOCK_DATA_SIZE = 64 */
} __attribute__((packed)) ota_packet_t;
```

### 2.2 Mesaj Tipleri

| Kod | Sabit | Yön | Açıklama |
|-----|-------|-----|----------|
| `0x01` | `OTA_MSG_DATA` | TX → RX | Firmware blok verisi |
| `0x02` | `OTA_MSG_ACK` | RX → TX | Blok başarıyla alındı |
| `0x03` | `OTA_MSG_NACK` | RX → TX | Blok bozuk, tekrar gönder |
| `0x04` | `OTA_MSG_INIT` | TX → RX | Aktarım başlangıç bilgisi |
| `0x05` | `OTA_MSG_INIT_ACK` | RX → TX | Başlangıç onayı |
| `0x06` | `OTA_MSG_DONE` | TX → RX | Tüm bloklar gönderildi |
| `0x07` | `OTA_MSG_RESULT` | RX → TX | Bütünlük doğrulama sonucu |

### 2.3 INIT Paketi (ota_init_packet_t)

Aktarım başlamadan önce gönderilen özel paket:

```c
typedef struct {
  uint8_t  msg_type;       /* 0x04 = OTA_MSG_INIT */
  uint16_t block_num;      /* 0 (kullanılmaz) */
  uint8_t  data_len;       /* 0 */
  uint16_t crc16;          /* 0 */
  uint32_t firmware_size;  /* 129760 bayt */
  uint16_t total_blocks;   /* 2028 blok */
  uint32_t firmware_crc32; /* Tüm firmware CRC32 değeri */
} __attribute__((packed)) ota_init_packet_t;
```

### 2.4 Paket Boyutu Kısıtları

Z1 platformunda `UIP_CONF_BUFFER_SIZE = 140` bayt olarak tanımlıdır. IPv6 başlığı (~40 bayt) ve UDP başlığı (~8 bayt) çıkarıldığında kullanılabilir payload yaklaşık **~90 bayt** kadardır. Bu nedenle veri bloğu boyutu **64 bayt** olarak seçilmiştir ve toplam paket boyutu (6 + 64 = 70 bayt) bu sınırın altında kalmaktadır.

```
Firmware boyutu: 129.760 bayt
Blok boyutu:     64 bayt
Toplam blok:     ⌈129760 / 64⌉ = 2028
Son blok:        129760 - 2027×64 = 32 bayt
```

---

## 3. Parçalama (Fragmentation)

Firmware imajı 64 baytlık sabit boyutlu bloklara ayrılır. Her blok bir UDP paketi olarak taşınır.

### Gönderici Tarafı

Gönderici, her blok için firmware verisini çalışma zamanında deterministik olarak üretir ve CRC16 hesaplayarak pakete ekler:

```c
/* udp-client.c - Blok gonderme fonksiyonu */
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

  /* Blok icin CRC16 hesapla */
  pkt.crc16 = ota_crc16(pkt.data, len);

  /* Sadece baslik + gercek veri uzunlugu kadar gonder */
  simple_udp_sendto(&udp_conn, &pkt, OTA_HEADER_SIZE + len, dest);
}
```

> **Not:** Z1 platformunun program flash'ı (92 KB) firmware imajının (129 KB) tamamını barındıramadığından, firmware verisi bir C dizisi yerine `data[i] = (i*7+13) & 0xFF` deterministik formülüyle çalışma zamanında üretilmektedir. Bu formülün CRC32 değeri Python ile önceden hesaplanarak `firmware_image.h` başlık dosyasına gömülmüştür.

---

## 4. Parça Doğrulama (Per-Block Verification): CRC16-CCITT

Her blok için 16-bitlik bir sağlama değeri (CRC16-CCITT, polinom: `0x1021`) hesaplanır ve paketin `crc16` alanında taşınır. Alıcı, gelen blok verisinin CRC16 değerini yeniden hesaplar ve gönderilen değerle karşılaştırır.

```c
/* ota-common.h - CRC16-CCITT hesaplama */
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
```

### Alıcı Tarafında CRC16 Kontrolü

```c
/* udp-server.c - Blok CRC16 dogrulama */
calc_crc = ota_crc16(pkt->data, pkt->data_len);
if(calc_crc != pkt->crc16) {
  LOG_INFO("CRC16 hatasi: blok #%u\n", pkt->block_num);
  send_nack(sender_addr, pkt->block_num);  /* NACK gonder → tekrar gonderim */
  return;
}
```

CRC16 uyuşmazlığı tespit edildiğinde alıcı bir **NACK** mesajı göndererek o bloğun yeniden iletilmesini talep eder.

---

## 5. Tüm-İmaj Doğrulama (Whole-Image Verification): CRC32

Tüm bloklar alındıktan sonra, aktarılan firmware imajının bütünlüğü CRC32 (polinom: `0xEDB88320`, yansıtılmış) ile doğrulanır.

### Kümülatif (İncremental) CRC32 Hesaplama

Alıcı tarafında CRC32, bloklar alındıkça **kümülatif olarak** güncellenir. Bu yaklaşım, tüm imajı bellekte tutmayı veya dosyadan geri okumayı gerektirmez:

```c
/* udp-server.c - Kumulatif CRC32 guncelleme */
static uint32_t running_crc32 = 0;  /* Ilk cagri icin baslangic degeri */

/* Her blok alindiktan sonra: */
if(pkt->block_num == next_crc_block) {
  running_crc32 = ota_crc32_incremental(running_crc32,
                                         pkt->data, pkt->data_len);
  next_crc_block++;
}
```

`ota_crc32_incremental()` fonksiyonu, `ota-metadata.c` dosyasındaki kanıtlanmış CRC32 uygulamasını kullanır:

```c
/* ota-metadata.c */
static uint32_t
crc32_update(uint32_t crc, const void *buf, unsigned len)
{
  const uint8_t *p = (const uint8_t *)buf;
  unsigned i;
  int bit;
  crc = ~crc;
  for(i = 0; i < len; i++) {
    crc ^= p[i];
    for(bit = 0; bit < 8; bit++) {
      if(crc & 1u) {
        crc = (crc >> 1) ^ 0xEDB88320u;
      } else {
        crc >>= 1;
      }
    }
  }
  return ~crc;
}

uint32_t
ota_crc32_incremental(uint32_t prev_crc, const void *buf, unsigned len)
{
  return crc32_update(prev_crc, buf, len);
}
```

### Aktarım Sonu Doğrulama

```c
/* udp-server.c - Aktarim sonunda butunluk kontrolu */
if(running_crc32 == expected_crc32) {
  LOG_INFO("CRC32 dogrulamasi BASARILI!\n");
  LOG_INFO("Yuklenmeye hazir yeni firmware alimi tamamlandi.\n");
} else {
  LOG_INFO("CRC32 dogrulamasi BASARISIZ! Firmware bozuk.\n");
}
```

---

## 6. Yeniden Gönderim (Retransmission)

### Zaman Aşımı (Timeout)

Gönderici, her blok gönderildikten sonra bir zamanlayıcı başlatır. Zamanlayıcı süresi dolduğunda ACK hâlâ gelmemişse blok yeniden gönderilir:

```c
/* udp-client.c - Zaman asimi ve yeniden gonderim */
case OTA_STATE_WAIT_ACK:
  if(ack_received) {
    current_block++;
    retry_count = 0;
    ota_state = OTA_STATE_SEND_DATA;
  } else if(retry_count >= OTA_MAX_RETRIES) {
    LOG_INFO("Blok #%u icin max deneme asildi. Aktarim iptal.\n",
             current_block);
    ota_state = OTA_STATE_FINISHED;
  } else {
    LOG_INFO("ACK alinmadi, blok #%u tekrar gonderiliyor (%u/%u)\n",
             current_block, retry_count, OTA_MAX_RETRIES);
    ota_state = OTA_STATE_SEND_DATA;
  }
  break;
```

### Protokol Parametreleri

| Parametre | Değer | Açıklama |
|-----------|-------|----------|
| `OTA_ACK_TIMEOUT` | 5 saniye | Blok ACK bekleme süresi |
| `OTA_INIT_TIMEOUT` | 10 saniye | INIT/DONE ACK bekleme süresi |
| `OTA_MAX_RETRIES` | 5 | Blok başına maksimum yeniden deneme |

### NACK Tabanlı Yeniden Gönderim

CRC16 hatası tespit edildiğinde alıcı NACK gönderir. Gönderici NACK aldığında o bloğu derhal yeniden gönderir:

```c
/* udp-client.c - NACK alimi */
case OTA_MSG_NACK:
  if(nacked_block == current_block && ota_state == OTA_STATE_WAIT_ACK) {
    ack_received = 0;
    retry_count = (retry_count > 0) ? retry_count - 1 : 0;
    ota_state = OTA_STATE_SEND_DATA;  /* Blogu tekrar gonder */
  }
  break;
```

---

## 7. Durum Yönetimi (State Management)

### Blok Bitmap

Alıcı düğüm, hangi blokların başarıyla alındığını bir **bit haritası (bitmap)** ile takip eder. Her bit bir bloğu temsil eder:

```c
/* udp-server.c - Bitmap ile blok takibi */
#define MAX_BLOCKS  2100
#define BITMAP_SIZE ((MAX_BLOCKS + 7) / 8)  /* 263 bayt */

static uint8_t block_bitmap[BITMAP_SIZE];

/* Bit ayarla */
static inline void bitmap_set(uint8_t *bm, uint16_t idx) {
  bm[idx / 8] |= (1u << (idx % 8));
}

/* Bit sorgula */
static inline uint8_t bitmap_test(const uint8_t *bm, uint16_t idx) {
  return (bm[idx / 8] >> (idx % 8)) & 1u;
}
```

Bitmap sayesinde:
- **Tekrarlı paketler** tespit edilip yalnızca ACK gönderilir (veri tekrar yazılmaz)
- Aktarım sonunda **eksik bloklar** tespit edilebilir
- Bellek kullanımı yalnızca **263 bayt** (2100 blok / 8)

### Eksik Blok Tespiti

DONE mesajı alındığında bitmap taranarak eksik bloklar tespit edilir:

```c
/* udp-server.c - Eksik blok kontrolu */
for(i = 0; i < expected_total_blocks; i++) {
  if(!bitmap_test(block_bitmap, i)) {
    missing++;
    LOG_INFO("Eksik blok: #%u\n", i);
  }
}
```

---

## 8. Kalıcı Depolama: CFS (Coffee File System)

Alıcı düğüm, gelen firmware bloklarını Contiki-NG'nin **CFS (Contiki File System)** arayüzü üzerinden Z1'in harici flash belleğine (M25P16, 2 MB) yazar.

### Dosya İşlemleri

```c
/* udp-server.c - CFS dosya islemleri */

/* 1. Dosya aç */
cfs_fd = cfs_open("firmware.bin", CFS_WRITE | CFS_READ);

/* 2. Her blok icin dogru offset'e seek yap ve yaz */
offset = (uint32_t)pkt->block_num * OTA_BLOCK_DATA_SIZE;
cfs_seek(cfs_fd, (cfs_offset_t)offset, CFS_SEEK_SET);
cfs_write(cfs_fd, pkt->data, pkt->data_len);

/* 3. Aktarim tamamlandiginda dosyayi kapat */
cfs_close(cfs_fd);
```

Z1 platformunda Coffee dosya sistemi, harici SPI flash (M25P16) üzerinde şu parametrelerle çalışır:
- Sektör boyutu: 64 KB
- Sayfa boyutu: 256 bayt
- Toplam alan: ~2 MB

---

## 9. OTA Metadata Yönetimi

Sistem, `ota-metadata.h/c` dosyalarında tanımlanan **çift slot (A/B) mimarisini** kullanır:

```c
typedef struct {
  uint32_t magic;           /* 0x4F544131 = "OTA1" */
  uint32_t active_slot;     /* Aktif çalışan slot */
  uint32_t candidate_slot;  /* Güncelleme adayı slot */
  uint32_t state_a, state_b;/* Slot durumları */
  uint32_t version_a, version_b;
  uint32_t size_a, size_b;
  uint32_t crc_a, crc_b;
  uint32_t boot_attempts;
  uint32_t metadata_crc32;  /* Metadata bütünlük kontrolü */
} ota_boot_metadata_t;
```

Firmware başarıyla alınıp doğrulandıktan sonra metadata güncellenir:

```c
/* Slot B'yi dogrulanmis olarak isaretle */
ota_metadata_mark_verified(&boot_metadata, OTA_SLOT_B,
                           2, expected_fw_size, running_crc32);
/* Slot B'yi aktivasyon adayi olarak ayarla */
ota_metadata_stage_verified_image(&boot_metadata, OTA_SLOT_B);
```

> **Not:** Cooja simülatöründe gerçek bootloader zinciri mevcut olmadığından, reboot işlemi gerçekleştirilmemektedir. Metadata yalnızca güncellemenin başarıyla alındığını ve saklandığını kayıt altına almaktadır.

---

## 10. Düğüm Ayrımı: node-id Mekanizması

2 ve 3 numaralı düğümlere aynı firmware (`udp-client.z1`) yüklenmesine rağmen, `node_id` kütüphanesi kullanılarak farklı davranış sağlanır:

```c
/* udp-client.c - Sadece ID:2 dugumu gonderim yapar */
if(node_id != 2) {
  etimer_set(&timer, SEND_INTERVAL);
  continue;  /* 3 numarali dugum sadece komsu/araci gorevi yapar */
}
```

Bu sayede her cihaz için ayrı firmware hazırlama zahmetinden kurtulunmuştur.

---

## 11. Dosya Yapısı

| Dosya | Açıklama |
|-------|----------|
| `udp-client.c` | Gönderici düğüm (ID:2) - OTA firmware gönderici |
| `udp-server.c` | Alıcı düğüm (ID:1) - OTA firmware alıcı |
| `ota-common.h` | Paylaşılan paket yapıları, mesaj tipleri, CRC16, sabitler |
| `ota-metadata.h/c` | OTA boot metadata yönetimi, CRC32 fonksiyonları |
| `firmware_image.h` | Firmware boyutu, CRC32 sabiti ve blok üretim fonksiyonu |
| `generate_firmware_header.py` | `firmware_image.h` oluşturan Python yardımcı scripti |
| `Makefile` | Derleme yapılandırması |
| `BIL304-OS-Project-1.csc` | Cooja simülasyon senaryosu |

---

## 12. Derleme ve Çalıştırma

### Derleme

```bash
cd contiki-ng/examples/rpl-udp

# 1. Firmware header dosyasini olustur
python3 generate_firmware_header.py

# 2. Derle
make TARGET=z1 clean
make TARGET=z1
```

### Simülasyon

1. Cooja simülatörünü açın
2. `File > Open Simulation > Browse` menüsünden `BIL304-OS-Project-1.csc` dosyasını seçin
3. Simülasyonu başlatın
4. Mote Output penceresinde OTA aktarım sürecini izleyin

### Beklenen Çıktı

```
[OTA-TX] OTA Gonderici baslatildi. Firmware: 129760 bayt, 2028 blok
[OTA-TX] INIT gonderiliyor: boyut=129760, blok=2028, CRC32=0x47929422
[OTA-RX] INIT alindi: boyut=129760, blok=2028, CRC32=0x47929422
[OTA-TX] Blok #0/2027 gonderiliyor (64 bayt)
[OTA-RX] Blok #0/2027 alindi ve yazildi (1/2028 tamamlandi)
...
[OTA-TX] DONE gonderiliyor. Tum 2028 blok aktarildi.
[OTA-RX] Tum 2028 blok alindi. CRC32 dogrulamasi yapiliyor...
[OTA-RX] CRC32 dogrulamasi BASARILI!
[OTA-RX] Yuklenmeye hazir yeni firmware alimi tamamlandi.
[OTA-TX] === OTA AKTARIM BASARIYLA TAMAMLANDI ===
```
