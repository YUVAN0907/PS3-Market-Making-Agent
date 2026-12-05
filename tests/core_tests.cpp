#include "core/config.hpp"
#include "core/event.hpp"
#include "core/types.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int g_failures = 0;

void check(bool cond, const char* expr, int line) {
    if (!cond) {
        std::cerr << "FAIL [line " << line << "]: " << expr << '\n';
        ++g_failures;
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void test_fixed_point_conventions() {
    using namespace yubi;

    // 100 ticks * 5 qty = 500 tick-notional = 5,000,000 MoneyFp
    CHECK(notional_to_money_fp(100, 5) == 500LL * kMoneyScale);

    // 2 bps taker fee on 10,000 ticks * 10 qty (= 100,000 tick-notional)
    // = 20.0 tick-units = 200,000 MoneyFp = 0.20 currency at tick_size 0.01
    const MoneyFp fee = compute_fee_fp(10'000, 10, 2);
    CHECK(fee == 200'000);
    CHECK(std::abs(money_fp_to_tick_units(fee) - 20.0) < 1e-12);
    CHECK(std::abs(money_fp_to_currency(fee, 0.01) - 0.20) < 1e-12);

    // -1 bps maker rebate on 100,000 tick-notional = -10.0 tick-units = -100,000 MoneyFp
    const MoneyFp rebate = compute_fee_fp(10'000, 10, -1);
    CHECK(rebate == -100'000);

    // Odd spread half-tick midprice: bid=100, ask=101 -> mid = 100.5 * 10,000 = 1,005,000
    const MoneyFp mid_fp = midprice_to_money_fp(100, 101);
    CHECK(mid_fp == 1'005'000);
    CHECK(std::abs(money_fp_to_tick_units(mid_fp) - 100.5) < 1e-12);

    // Overflow guard must throw explicitly rather than wrap silently
    bool threw = false;
    try {
        (void)notional_to_money_fp(std::numeric_limits<PriceTick>::max(), 2);
    } catch (const std::overflow_error&) {
        threw = true;
    }
    CHECK(threw);
}

void test_tick_rounding_and_shapes() {
    using namespace yubi;

    CHECK(floor_to_tick(100.99) == 100);
    CHECK(ceil_to_tick(100.01) == 101);
    CHECK(floor_to_tick(0.25) == 1);
    CHECK(ceil_to_tick(-5.0) == 1);
    CHECK(floor_to_tick(std::numeric_limits<double>::quiet_NaN()) == kInvalidPriceTick);

    OrderRequest valid_limit{1, 10, Side::Buy, OrderType::Limit, TimeInForce::GTC, 1000, 5, 1};
    CHECK(valid_limit.has_valid_shape());

    OrderRequest bad_price = valid_limit;
    bad_price.price = 0;
    CHECK(!bad_price.has_valid_shape());

    OrderRequest bad_qty = valid_limit;
    bad_qty.quantity = -1;
    CHECK(!bad_qty.has_valid_shape());

    OrderRequest market_gtc{2, 10, Side::Sell, OrderType::Market, TimeInForce::GTC, 0, 5, 1};
    CHECK(!market_gtc.has_valid_shape());

    OrderRequest market_ioc{3, 10, Side::Sell, OrderType::Market, TimeInForce::IOC, 0, 5, 1};
    CHECK(market_ioc.has_valid_shape());

    TopOfBook tob;
    tob.has_bid = true;
    tob.has_ask = true;
    tob.best_bid = 9999;
    tob.best_ask = 10002;
    CHECK(tob.is_two_sided());
    CHECK(!tob.is_crossed());
    CHECK(tob.spread_ticks() == 3);
    CHECK(tob.midprice_fp() == 100005000LL);
    CHECK(std::abs(tob.midprice_ticks() - 10000.5) < 1e-12);
}

void test_event_ordering() {
    using namespace yubi;

    Event e1{100, 2, EventType::TimerTick, TimerTickEvent{1}};
    Event e2{100, 1, EventType::BookUpdate, BookUpdateEvent{}};
    Event e3{99, 99, EventType::Trade, TradeEvent{}};

    CHECK(e3 < e2);
    CHECK(e2 < e1);
    CHECK(!(e1 < e2));
}

void test_config_validation() {
    using namespace yubi;

    SystemConfig cfg;
    CHECK(validate_config(cfg).ok);

    SystemConfig bad = cfg;
    bad.simulation.num_steps = 0;
    CHECK(!validate_config(bad).ok);

    bad = cfg;
    bad.simulation.vol_clustering_alpha = 0.25;
    bad.simulation.vol_clustering_beta = 0.75;
    CHECK(!validate_config(bad).ok);

    bad = cfg;
    bad.risk.max_order_quantity = bad.risk.max_long_inventory + 1;
    CHECK(!validate_config(bad).ok);

    bad = cfg;
    bad.strategy.ewma_vol_lambda = 1.0;
    CHECK(!validate_config(bad).ok);

    bad = cfg;
    bad.evaluation.evaluation_seeds.clear();
    CHECK(!validate_config(bad).ok);
}

void test_config_file_loading() {
    using namespace yubi;

    SystemConfig cfg;
    std::string err;
#ifdef YUBI_SOURCE_DIR
    const std::string base_dir = YUBI_SOURCE_DIR;
#else
    const std::string base_dir = ".";
#endif
    const std::string default_conf = base_dir + "/config/default.conf";
    const std::string scenarios_conf = base_dir + "/config/scenarios.conf";

    CHECK(load_config_file(default_conf, cfg, err));
    if (!err.empty()) {
        std::cerr << "default.conf error: " << err << '\n';
    }
    CHECK(cfg.simulation.seed == 42);
    CHECK(cfg.simulation.num_steps == 10'000);
    CHECK(cfg.risk.max_long_inventory == 100);
    CHECK(cfg.strategy.kind == StrategyKind::EnhancedAdversarial);

    std::vector<NamedScenarioConfig> scenarios;
    err.clear();
    CHECK(load_scenarios_file(scenarios_conf, cfg, scenarios, err));
    if (!err.empty()) {
        std::cerr << "scenarios.conf error: " << err << '\n';
    }
    CHECK(scenarios.size() == 8);
    CHECK(scenarios[0].name == "normal");
    CHECK(scenarios[7].name == "combined_adversarial");
    CHECK(scenarios[7].config.simulation.regime == MarketRegime::CombinedAdversarial);

    SystemConfig missing_cfg;
    CHECK(!load_config_file(base_dir + "/config/does_not_exist.conf", missing_cfg, err));
}

}  // namespace

int main() {
    test_fixed_point_conventions();
    test_tick_rounding_and_shapes();
    test_event_ordering();
    test_config_validation();
    test_config_file_loading();

    if (g_failures == 0) {
        std::cout << "All core_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
