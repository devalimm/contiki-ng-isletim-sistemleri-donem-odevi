#!/usr/bin/env python3
"""
Deterministik firmware verisi icin CRC32 hesaplar.
Veri formulu: data[i] = (i * 7 + 13) & 0xFF  (129760 bayt)
Bu deger firmware_image.h icine yazilir.
"""

import struct

FIRMWARE_SIZE = 129760

def crc32(data):
    crc = 0xFFFFFFFF
    for byte in data:
        crc ^= byte
        for _ in range(8):
            if crc & 1:
                crc = (crc >> 1) ^ 0xEDB88320
            else:
                crc >>= 1
    return crc ^ 0xFFFFFFFF

def main():
    # Ayni formul: data[i] = (i * 7 + 13) & 0xFF
    data = bytes([(i * 7 + 13) & 0xFF for i in range(FIRMWARE_SIZE)])
    checksum = crc32(data)

    print(f"Firmware boyutu: {FIRMWARE_SIZE} bayt")
    print(f"CRC32: 0x{checksum:08X}")

    with open("firmware_image.h", "w") as f:
        f.write("/* Otomatik uretilmistir - generate_firmware_header.py */\n")
        f.write("#ifndef FIRMWARE_IMAGE_H_\n")
        f.write("#define FIRMWARE_IMAGE_H_\n\n")
        f.write("#include <stdint.h>\n\n")
        f.write(f"#define FIRMWARE_IMAGE_SIZE {FIRMWARE_SIZE}u\n")
        f.write(f"#define FIRMWARE_IMAGE_CRC32 0x{checksum:08X}u\n\n")
        f.write("/*\n")
        f.write(" * Firmware verisi calisma zamaninda uretilir:\n")
        f.write(" *   data[i] = (uint8_t)((i * 7 + 13) & 0xFF)\n")
        f.write(" * Z1 platformunda 129KB veri flash'a sigmadigi icin\n")
        f.write(" * deterministik uretim kullanilmaktadir.\n")
        f.write(" */\n")
        f.write("static inline void\n")
        f.write("firmware_generate_block(uint32_t offset, uint8_t *buf, uint8_t len)\n")
        f.write("{\n")
        f.write("  uint8_t i;\n")
        f.write("  for(i = 0; i < len; i++) {\n")
        f.write("    buf[i] = (uint8_t)(((offset + i) * 7 + 13) & 0xFF);\n")
        f.write("  }\n")
        f.write("}\n\n")
        f.write("#endif /* FIRMWARE_IMAGE_H_ */\n")

    print("firmware_image.h basariyla olusturuldu.")

if __name__ == "__main__":
    main()
