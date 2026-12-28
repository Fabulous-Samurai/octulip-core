#pragma once

#include "include/config.hpp"
#include <atomic>
#include <vector>
#include <cstdint>

namespace octulip::colony {

// Atom (Hesaplama Küresi) Durumları - TLA+ State Machine
enum class AtomState : uint8_t {
    Healthy = 0,   // Normal veri işliyor
    Isolated = 1,  // Zehirlendi, bağları kesildi, Honeypot aktif
    Cloning = 2    // Temiz klon diriliyor (Mitosis)
};

// Bir Hesaplama Küresinin (Atom) çevresel durumu
struct alignas(64) AtomicCell {
    // Tek 32-bit atomik kelime icinde paketlenmis durum bitfield'i:
    // [0..7]  : AtomState (Healthy=0, Isolated=1, Cloning=2)
    // [8]     : ionBond   (1=aktif, 0=kesik)
    // [9]     : decoyMode (1=honeypot aktif, 0=kapali)
    static constexpr uint32_t kStateMask = 0xFFu;
    static constexpr uint32_t kIonBondBit = 1u << 8;
    static constexpr uint32_t kDecoyModeBit = 1u << 9;

    static constexpr uint32_t pack(AtomState state, bool ion_bond, bool decoy_mode) noexcept {
        return static_cast<uint32_t>(state)
             | (ion_bond ? kIonBondBit : 0u)
             | (decoy_mode ? kDecoyModeBit : 0u);
    }

    static constexpr AtomState unpack_state(uint32_t word) noexcept {
        return static_cast<AtomState>(word & kStateMask);
    }

    static constexpr bool unpack_ion_bond(uint32_t word) noexcept {
        return (word & kIonBondBit) != 0u;
    }

    static constexpr bool unpack_decoy_mode(uint32_t word) noexcept {
        return (word & kDecoyModeBit) != 0u;
    }

    std::atomic<uint32_t> word{pack(AtomState::Healthy, true, false)};
};

class AtomicColonySupervisor {
private:
    std::vector<AtomicCell> atoms_;

public:
    explicit AtomicColonySupervisor(size_t num_atoms) : atoms_(num_atoms) {}

    // T-Akyuvar (Sentinel) bir anomali tespit ettiğinde çağrılır.
    // TLA+ Kuralı: PoisonAndIsolate (Zehirlenme ve İzolasyon aynı anda, atomik yapılır)
    void poison_and_isolate(size_t atom_idx) noexcept {
        if (atom_idx >= atoms_.size()) return;
        uint32_t expected = AtomicCell::pack(AtomState::Healthy, true, false);
        constexpr uint32_t desired = AtomicCell::pack(AtomState::Isolated, false, true);
        // Sadece sağlıklı ve bağlı hücreler tek CAS ile izole edilip honeypot'a alınabilir
        atoms_[atom_idx].word.compare_exchange_strong(
            expected, desired, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    // TLA+ Kuralı: Mitosis (Hücre bölünmesi ve dirilme)
    // Sistem hileciyi yeterince izledikten sonra temiz bir klon başlatır.
    void mitosis(size_t atom_idx) noexcept {
        if (atom_idx >= atoms_.size()) return;
        uint32_t expected = AtomicCell::pack(AtomState::Isolated, false, true);
        constexpr uint32_t desired = AtomicCell::pack(AtomState::Healthy, true, false);
        // Sadece izole edilmiş hücreler tek CAS ile temizlenip sağlıklı duruma döner
        atoms_[atom_idx].word.compare_exchange_strong(
            expected, desired, std::memory_order_acq_rel, std::memory_order_acquire);
    }

    [[nodiscard]] AtomState get_state(size_t atom_idx) const noexcept {
        if (atom_idx >= atoms_.size()) return AtomState::Healthy;
        return AtomicCell::unpack_state(atoms_[atom_idx].word.load(std::memory_order_acquire));
    }

    [[nodiscard]] bool is_bond_active(size_t atom_idx) const noexcept {
        if (atom_idx >= atoms_.size()) return false;
        return AtomicCell::unpack_ion_bond(atoms_[atom_idx].word.load(std::memory_order_acquire));
    }

    [[nodiscard]] bool is_decoy_active(size_t atom_idx) const noexcept {
        if (atom_idx >= atoms_.size()) return false;
        return AtomicCell::unpack_decoy_mode(atoms_[atom_idx].word.load(std::memory_order_acquire));
    }
};

} // namespace octulip::colony
