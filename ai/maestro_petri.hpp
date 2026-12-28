#pragma once

// ============================================================================
// ai/maestro_petri.hpp — Petri Net Tabanli Maestro Orkestratoru
//
// Gorevi:
//   1) Hangi uzmanlarin (Pool 0..7) aktif oldugunu Petri Net jetonlari ve
//      inhibitor (engelleyici) yaylarla deterministik olarak yonetmek.
//   2) Tokenlerin hangi uzmana/komsusuna gonderilecegine karar vermek.
//   3) Modeller arasi gecisi (Fast <-> Deep) yalnizca havuzda bekleyen is
//      kalmadiginda (quiescent) atesleyerek Mamba/RWKV state'ini korumak.
//
// Tum durum yapilari standard-layout & trivially-copyable (64B POD).
// ============================================================================

#include "include/config.hpp"
#include "ai/pruning_engine.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <type_traits>

namespace octulip::ai {

enum class MaestroModel : uint8_t {
    FastA400M = 0, // Dusuk gecikme / yuksek tok/s profili
    DeepMoE   = 1  // Yuksek dogruluk / coklu uzman profili
};

// Petri Net Yerleri (Places) — Toplam 16 yer
enum MaestroPlace : uint8_t {
    P_TOKEN_IN       = 0,  // Giris bekleyen token sayisi
    P_MODEL_FAST     = 1,  // 1 ise FastA400M aktif
    P_MODEL_DEEP     = 2,  // 1 ise DeepMoE aktif
    P_EXPERT_0       = 3,  // Pool 0 aktif token sayisi
    P_EXPERT_1       = 4,
    P_EXPERT_2       = 5,
    P_EXPERT_3       = 6,
    P_EXPERT_4       = 7,
    P_EXPERT_5       = 8,
    P_EXPERT_6       = 9,
    P_EXPERT_7       = 10,
    P_MEM_PRESSURE   = 11, // Yuksek RAM basinci jetonu
    P_SENTINEL_LOCK  = 12, // Izolasyon/guvenlik kilidi
    P_IN_FLIGHT      = 13, // Su an islenen token sayisi
    P_TOKEN_OUT      = 14, // Cikis hazir token sayisi
    P_COUNT          = 16
};

// Tek cache-line (64B) Petri Net Marking (POD)
struct alignas(64) PetriMarking {
    uint32_t tokens[P_COUNT]{};
};
static_assert(sizeof(PetriMarking) == 64);
static_assert(std::is_standard_layout_v<PetriMarking>);
static_assert(std::is_trivially_copyable_v<PetriMarking>);

// Petri Net Gecisi (Transition): pre, post ve inhibitor (engelleyici) yaylar
struct PetriTransition {
    uint8_t pre[P_COUNT]{};
    uint8_t post[P_COUNT]{};
uint8_t inhibit[P_COUNT]{}; // > 0 ise o yerde >= inhibit[i] jeton varken ateslenmez!
};

struct alignas(32) MaestroDecision {
    MaestroModel active_model{MaestroModel::FastA400M};
uint8_t      primary_expert{0};
uint8_t      secondary_expert{1};
uint8_t      expert_mask{0};      // Bit i = Pool i aktif mi?
bool         rerouted{false};     // Inhibitor/basinc yuzunden komsuya sapti mi?
bool         model_switched{false};
uint8_t      active_count{1};     // Top-1 veya Top-2
};
static_assert(std::is_standard_layout_v<MaestroDecision>);
static_assert(std::is_trivially_copyable_v<MaestroDecision>);

class MaestroPetriNet {
    public:
    static constexpr uint32_t kMaxExpertLoad = 4;
    static constexpr uint8_t kNoExpert = 0xFFu;

    MaestroPetriNet() noexcept {
        reset();
    }

    void reset() noexcept {
        marking_ = PetriMarking{};
        marking_.tokens[P_MODEL_FAST] = 1; // Varsayilan: FastA400M aktif
        isolated_mask_ = 0;
    }

    // Bir gecis ateslenebilir mi? (Pre sartlari saglanmis ve Inhibitor engeli yok)
    [[nodiscard]] static bool is_enabled(const PetriMarking& m,
                                         const PetriTransition& t) noexcept {
        for (size_t i = 0; i < P_COUNT; ++i) {
            if (m.tokens[i] < t.pre[i]) return false;
            if (t.inhibit[i] > 0 && m.tokens[i] >= t.inhibit[i]) return false;
        }
        return true;
    }

    static bool fire(PetriMarking& m, const PetriTransition& t) noexcept {
        if (!is_enabled(m, t)) return false;
        for (size_t i = 0; i < P_COUNT; ++i) {
            m.tokens[i] -= t.pre[i];
            m.tokens[i] += t.post[i];
        }
        return true;
    }

    void set_expert_isolated(uint8_t pool_id, bool isolated) noexcept {
        if (pool_id >= core::POOL_COUNT) return;
        if (isolated) isolated_mask_ |= static_cast<uint8_t>(1u << pool_id);
        else          isolated_mask_ &= static_cast<uint8_t>(~(1u << pool_id));
    }

    void set_memory_pressure(bool high_pressure) noexcept {
        marking_.tokens[P_MEM_PRESSURE] = high_pressure ? 1u : 0u;
    }

    // Guvenli Model Gecisi: Yalnizca P_IN_FLIGHT == 0 (quiescent) iken ateslenir!
    [[nodiscard]] bool try_switch_model(MaestroModel target) noexcept {
        PetriTransition t{};
        t.inhibit[P_IN_FLIGHT]     = 1; // Islemdeki token bitmeden model degismez
        t.inhibit[P_SENTINEL_LOCK] = 1;

        if (target == MaestroModel::DeepMoE) {
            t.pre[P_MODEL_FAST]  = 1;
            t.post[P_MODEL_DEEP] = 1;
            t.inhibit[P_MEM_PRESSURE] = 1; // RAM baskisi varsa agir modele gecme
        } else {
            t.pre[P_MODEL_DEEP]  = 1;
            t.post[P_MODEL_FAST] = 1;
        }
        return fire(marking_, t);
    }

    // Token kabul et ve hangi uzmanlara/modele gidecegini Petri Net ile coz
    [[nodiscard]] MaestroDecision route_token(const std::array<float, core::POOL_COUNT>& router_scores,
                                              float observed_latency_us = 0.0f) noexcept {
        MaestroDecision dec{};
        ++marking_.tokens[P_TOKEN_IN];

        // Gecikme veya RAM baskisina gore otomatik model gecis denemesi
        if (observed_latency_us > 2500.0f || marking_.tokens[P_MEM_PRESSURE] > 0) {
            dec.model_switched = try_switch_model(MaestroModel::FastA400M);
        }

        dec.active_model = (marking_.tokens[P_MODEL_DEEP] > 0)
            ? MaestroModel::DeepMoE
            : MaestroModel::FastA400M;
        dec.active_count = (dec.active_model == MaestroModel::DeepMoE) ? 2 : 1;

        // En yuksek skorlu 2 uzmani bul
        uint8_t e0 = 0, e1 = 1;
        if (router_scores[1] > router_scores[0]) { e0 = 1; e1 = 0; }
        for (uint8_t e = 2; e < core::POOL_COUNT; ++e) {
            if (router_scores[e] > router_scores[e0]) {
                e1 = e0;
                e0 = e;
            } else if (router_scores[e] > router_scores[e1]) {
                e1 = e;
            }
        }

        // Petri Inhibitor Kontrolu: Secilen uzman izole veya doluysa Lagrange komsusuna sap
        auto pick_available = [&](uint8_t preferred, uint8_t avoid) -> uint8_t {
            auto can_use = [&](uint8_t id) noexcept {
                if (id >= core::POOL_COUNT) return false;
                const bool iso = (isolated_mask_ & (1u << id)) != 0;
                const bool full = marking_.tokens[P_EXPERT_0 + id] >= kMaxExpertLoad;
                return !iso && !full && id != avoid;
            };
            if (can_use(preferred)) return preferred;

            for (uint8_t nb : MemoryPruningEngine::ADJACENCY[preferred]) {
                if (can_use(nb)) {
                    dec.rerouted = true;
                    return nb;
                }
            }
            for (uint8_t id = 0; id < core::POOL_COUNT; ++id) {
                if (can_use(id)) {
                    dec.rerouted = true;
                    return id;
                }
            }
            return kNoExpert;
        };

        const uint8_t primary = pick_available(e0, kNoExpert);
        if (primary == kNoExpert) {
            --marking_.tokens[P_TOKEN_IN];
            dec.active_count = 0;
            dec.expert_mask = 0;
            dec.primary_expert = kNoExpert;
            dec.secondary_expert = kNoExpert;
            return dec;
        }
        dec.primary_expert = primary;
        dec.expert_mask    = static_cast<uint8_t>(1u << primary);

        // Petri Gecisi: P_TOKEN_IN -> P_EXPERT[e] + P_IN_FLIGHT
        PetriTransition dispatch_t{};
        dispatch_t.pre[P_TOKEN_IN]  = 1;
        dispatch_t.post[P_IN_FLIGHT] = 1;
        dispatch_t.post[P_EXPERT_0 + primary] = 1;
        dispatch_t.inhibit[P_EXPERT_0 + primary] = kMaxExpertLoad;

        if (dec.active_count == 2) {
            const uint8_t secondary = pick_available(e1, primary);
            if (secondary == kNoExpert) {
                dec.active_count = 1;
                dec.secondary_expert = primary;
            } else {
                dec.secondary_expert = secondary;
                dec.expert_mask     |= static_cast<uint8_t>(1u << secondary);
                dispatch_t.post[P_EXPERT_0 + secondary] = 1;
                dispatch_t.inhibit[P_EXPERT_0 + secondary] = kMaxExpertLoad;
            }
        } else {
            dec.secondary_expert = primary;
        }

        if (!fire(marking_, dispatch_t)) {
            --marking_.tokens[P_TOKEN_IN];
            dec.active_count = 0;
            dec.expert_mask = 0;
            dec.primary_expert = kNoExpert;
            dec.secondary_expert = kNoExpert;
        }
        return dec;
    }

    // Token tamamlandiginda jetonlari serbest birak (P_IN_FLIGHT -> P_TOKEN_OUT)
    void complete_token(const MaestroDecision& dec) noexcept {
        if (dec.active_count == 0) return;
        if (dec.primary_expert >= core::POOL_COUNT) return;
        PetriTransition done_t{};
        done_t.pre[P_IN_FLIGHT] = 1;
        done_t.pre[P_EXPERT_0 + dec.primary_expert] = 1;
        if (dec.active_count == 2 && dec.secondary_expert < core::POOL_COUNT &&
            dec.secondary_expert != dec.primary_expert) {
            done_t.pre[P_EXPERT_0 + dec.secondary_expert] = 1;
        }
        done_t.post[P_TOKEN_OUT] = 1;
        fire(marking_, done_t);
    }

    [[nodiscard]] const PetriMarking& marking() const noexcept { return marking_; }
    [[nodiscard]] MaestroModel current_model() const noexcept {
        return (marking_.tokens[P_MODEL_DEEP] > 0) ? MaestroModel::DeepMoE : MaestroModel::FastA400M;
    }

    private:
    PetriMarking marking_{};
    uint8_t isolated_mask_{0};
};

} // namespace octulip::ai
