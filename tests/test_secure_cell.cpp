#include "../c_api/octulip_c_api.h"
#include <cstdint>
#include <cstring>
#include <gtest/gtest.h>


// 1. Temel Şifreleme ve Çözme Testi (Donanım AES-NI)
TEST(SecurityTest, HardwareAesEncryptionDecryption) {
  OctulipPacket packet;

  // Test verisini dolduruyoruz
  packet.id = 1337;
  packet.channel = 1;
  packet.x = 3.14f;
  packet.y = 2.71f;
  packet.z = 1.41f;
  std::memset(packet.payload, 0xAB, sizeof(packet.payload)); // Rastgele payload

  // Orijinal veriyi yedekle (Çözme sonrası karşılaştırmak için)
  OctulipPacket original = packet;

  // Donanım seviyesinde şifrele (Key: 0xAAA... ve 0xBBB...)
  bool encrypted =
      octulip_encrypt_packet(&packet, 0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);
  ASSERT_TRUE(encrypted) << "Şifreleme başarısız oldu.";

  // Şifreli verinin payload kısmı orijinalinden farklı olmalı
  EXPECT_NE(
      std::memcmp(&packet.payload, &original.payload, sizeof(packet.payload)),
      0)
      << "Veri şifrelendi ama payload değişmedi!";

  // Geri çöz
  bool decrypted =
      octulip_decrypt_packet(&packet, 0xAAAAAAAAAAAAAAAA, 0xBBBBBBBBBBBBBBBB);
  ASSERT_TRUE(decrypted) << "Çözme başarısız oldu (Auth Tag eşleşmedi).";

  // Veri başına geldiğinde birebir aynı olmalı
  EXPECT_EQ(packet.id, original.id);
  EXPECT_EQ(packet.channel, original.channel);
  EXPECT_FLOAT_EQ(packet.x, original.x);
  EXPECT_FLOAT_EQ(packet.y, original.y);
  EXPECT_FLOAT_EQ(packet.z, original.z);
  EXPECT_EQ(
      std::memcmp(&packet.payload, &original.payload, sizeof(packet.payload)),
      0)
      << "Çözülen veri orijinaliyle uyuşmuyor!";
}

// 2. Bellek Tahrifatı (Memory Tamper) Testi
TEST(SecurityTest, AuthTagTamperDetection) {
  OctulipPacket packet;
  packet.id = 999;
  packet.x = 100.0f;
  packet.y = 200.0f;
  packet.z = 300.0f;

  // Paketi şifrele
  bool encrypted = octulip_encrypt_packet(&packet, 0x12345678, 0x87654321);
  ASSERT_TRUE(encrypted);

  // KÖTÜ NİYETLİ SİMÜLASYONU: Bellekteki şifreli veriyi tahrif et (1 bit
  // değiştir) Bir hile (cheat) yazılımı bellek okuduğunda veya veri
  // bozulduğunda bunu simüle eder.
  reinterpret_cast<uint8_t *>(&packet.payload)[0] ^= 0x01;

  // Geri çözmeyi dene
  bool decrypted = octulip_decrypt_packet(&packet, 0x12345678, 0x87654321);

  // Auth Tag eşleşmeyeceği için REDDEDİLMELİ
  EXPECT_FALSE(decrypted) << "Memory tamper (veri bozulması) tespit edilemedi! "
                             "Auth Tag çalışmıyor.";
}
