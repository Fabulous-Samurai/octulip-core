#include <gtest/gtest.h>
#include "../colony/trench_warfare.hpp"
#include "../security/secure_cache_cell.hpp"

using namespace octulip::colony;
using namespace octulip::security;

TEST(TrenchWarfareTest, CovalentBond_LockFreeTransfer) {
    CovalentBond<16> ring;

    SecureCacheCell cell_in{};
    cell_in.header.sequence_id = 1;
    cell_in.payload.floats[0] = 100.0f;

    SecureCacheCell cell_out{};

    // Kovalent bağ üzerinden veri gönder
    ASSERT_TRUE(ring.push(cell_in));

    // Veriyi geri al
    ASSERT_TRUE(ring.pop(cell_out));

    // Veri bozulmamış olmalı
    EXPECT_EQ(cell_out.header.sequence_id, 1);
    EXPECT_FLOAT_EQ(cell_out.payload.floats[0], 100.0f);
}

TEST(TrenchWarfareTest, IonicBond_EncryptedTransfer) {
    CovalentBond<64> target_trench;
    IonicBond bond(0xDEADBEEF, 0xCAFEBABE);

    SecureCacheCell cell{};
    cell.header.sequence_id = 1;
    cell.payload.floats[0] = 100.0f;
    cell.payload.floats[1] = 200.0f;

    // İyonik bağ ile şifreleyip diğer siperin tamponuna yolla
    bond.transfer(cell, target_trench);

    SecureCacheCell received_cell{};

    // Diğer siperden şifreyi çöz ve al
    bool valid = bond.receive(received_cell, target_trench);

    // Bütünlük (Auth Tag) sağlanmış olmalı
    ASSERT_TRUE(valid);

    // Veriler doğru gelmeli
    EXPECT_FLOAT_EQ(received_cell.payload.floats[0], 100.0f);
    EXPECT_FLOAT_EQ(received_cell.payload.floats[1], 200.0f);
}
