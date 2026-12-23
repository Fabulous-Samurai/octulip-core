#include "ai/maestro_petri.hpp"
#include "ai/maestro_cql_cqr.hpp"
#include "ai/bach_engine.hpp"

#include <array>
#include <iostream>

int main() {
    using namespace octulip::ai;
    using namespace octulip::runtime;
    using namespace octulip::bach;

    MaestroPetriNet maestro;

    // 1. Guvenli model gecis testi (Fast -> Deep)
    if (maestro.current_model() != MaestroModel::FastA400M ||
        !maestro.try_switch_model(MaestroModel::DeepMoE) ||
        maestro.current_model() != MaestroModel::DeepMoE) {
        std::cerr << "HATA: Fast -> Deep gecisi basarisiz!\n";
        return 1;
    }
    std::cout << "[1/4] Model Gecisi (Fast -> Deep): OK\n";

    // 2. Inhibitor Arc testi: Pool 3 izole edildiginde token Lagrange komsusuna sapmali
    maestro.set_expert_isolated(3, true);
    std::array<float, 8> scores{0.1f, 0.2f, 0.3f, 9.9f, 0.4f, 0.5f, 8.8f, 0.0f};

    auto dec = maestro.route_token(scores, 500.0f);
    if (!dec.rerouted || dec.primary_expert == 3 || dec.active_count != 2) {
        std::cerr << "HATA: Inhibitor/Lagrange yonlendirmesi basarisiz!\n";
        return 2;
    }
    std::cout << "[2/4] Inhibitor + Lagrange Yonlendirme: Pool 3 izole -> Pool "
        << static_cast<int>(dec.primary_expert)
        << " (ikincil=" << static_cast<int>(dec.secondary_expert)
        << ", mask=0x" << std::hex << static_cast<int>(dec.expert_mask) << std::dec << ")\n";

    // 3. In-flight token varken model gecisi inhibitor ile engellenmeli!
    if (maestro.marking().tokens[P_IN_FLIGHT] != 1 ||
        maestro.try_switch_model(MaestroModel::FastA400M)) {
        std::cerr << "HATA: In-flight token varken model gecisi engellenmeliydi!\n";
        return 3;
    }

    // Token tamamlaninca (quiescent) gecis acilmali
    maestro.complete_token(dec);
    if (maestro.marking().tokens[P_IN_FLIGHT] != 0 ||
        !maestro.try_switch_model(MaestroModel::FastA400M)) {
        std::cerr << "HATA: Quiescent sonrasi Deep -> Fast gecisi basarisiz!\n";
        return 4;
    }
    std::cout << "[3/4] Quiescent Model Gecis Kilidi: OK (Deep -> Fast)\n";

    // 4. BachEngine + CoreRuntimeEngine uzerinde Maestro kontrolu
    CoreEngineConfig rt_cfg{};
    rt_cfg.duckdb.db_path = ":memory:";
    CoreRuntimeEngine runtime(rt_cfg);
    if (!runtime.initialize()) {
        std::cerr << "HATA: CoreRuntimeEngine baslatilamadi!\n";
        return 5;
    }

    BachConfig mcfg{};
    mcfg.vocab_size = 256;
    mcfg.d_model    = 256;
    mcfg.d_inner    = 512;
    mcfg.n_heads    = 8;
    mcfg.head_dim   = 32;
    mcfg.ffn_hidden = 512;
    mcfg.n_layers   = 2;
    mcfg.top_k      = dec.active_count;

    BachEngine bach(runtime, mcfg);
    if (!bach.initialize_weights(42)) {
        std::cerr << "HATA: Bach agirliklari baslatilamadi!\n";
        runtime.shutdown();
        return 6;
    }

    auto logits = bach.step_token_id('A');
    const uint32_t next_tok = bach.sample_top_k(logits);
    std::cout << "[4/4] Maestro + Bach Entegrasyonu: OK (next_tok=" << next_tok
        << ", model=" << (maestro.current_model() == MaestroModel::FastA400M ? "FastA400M" : "DeepMoE")
        << ")\n";

    // 5. CQL + CQR Ceza/Odul & Konformal Kapsama Dogrulamasi
    MaestroCqlCqr cql_cqr(0.5f, 0.9f, 0.08f, 0.10f);
    std::array<float, 4> ctx{1.0f, 0.2f, 0.3f, 0.1f};

    // Pool 2'ye yuksek odul + dusuk gecikme (~200us), Pool 5'e ceza + yuksek gecikme (~1500us)
    for (int i = 0; i < 150; ++i) {
        const float noise = static_cast<float>((i % 11) - 5) * 15.0f;
        cql_cqr.observe(2, ctx, ctx, 200.0f + noise, 1.0f);
        cql_cqr.observe(5, ctx, ctx, 1500.0f + noise, 0.05f);
    }

    const auto cql_dec = cql_cqr.select_expert(ctx, 0x00, 1000.0f);
    if (cql_dec.best_expert != 2) {
        std::cerr << "HATA: CQL en odullu Pool 2 yerine Pool "
            << static_cast<int>(cql_dec.best_expert) << " secti!\n";
        runtime.shutdown();
        return 7;
    }

    // CQR kapsama kontrolu (target_alpha=0.10 -> >=%85 kapsama beklenir)
    int covered = 0;
    for (int i = 0; i < 40; ++i) {
        const float y = 200.0f + static_cast<float>((i % 9) - 4) * 15.0f;
        const auto [lo, hi] = cql_cqr.predict_latency_interval(ctx);
        if (y >= lo && y <= hi) ++covered;
    }
    if (covered < 34) {
        std::cerr << "HATA: CQR konformal kapsama dusuk: " << covered << "/40\n";
        runtime.shutdown();
        return 8;
    }
    std::cout << "[5/5] CQL + CQR: OK (best=Pool " << static_cast<int>(cql_dec.best_expert)
        << ", CQR=[" << cql_dec.cqr_lower_us << ", " << cql_dec.cqr_upper_us
        << "] us, coverage=" << covered << "/40)\n";

    runtime.shutdown();
    return 0;
}
