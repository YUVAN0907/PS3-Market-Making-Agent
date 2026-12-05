#include "signals/market_features.hpp"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>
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

yubi::ObservableMarketView make_view(yubi::Timestamp ts,
                                     yubi::PriceTick bid,
                                     yubi::Quantity bid_qty,
                                     yubi::PriceTick ask,
                                     yubi::Quantity ask_qty,
                                     std::vector<yubi::TradeEvent> trades = {},
                                     std::vector<yubi::CancelAcknowledgedEvent> cancels = {}) {
    yubi::ObservableMarketView v;
    v.timestamp = ts;
    if (bid > 0) {
        v.top_of_book.has_bid = true;
        v.top_of_book.best_bid = bid;
        v.top_of_book.best_bid_qty = bid_qty;
        v.depth.bids.push_back({bid, bid_qty, 1});
    }
    if (ask > 0) {
        v.top_of_book.has_ask = true;
        v.top_of_book.best_ask = ask;
        v.top_of_book.best_ask_qty = ask_qty;
        v.depth.asks.push_back({ask, ask_qty, 1});
    }
    v.top_of_book.timestamp = ts;
    v.recent_trades = std::move(trades);
    v.recent_cancellations = std::move(cancels);
    return v;
}

yubi::TradeEvent make_trade(yubi::TradeId id,
                            yubi::Side aggressor,
                            yubi::PriceTick price,
                            yubi::Quantity qty) {
    yubi::TradeEvent t;
    t.trade_id = id;
    t.buyer_id = 100;
    t.seller_id = 101;
    t.aggressor_side = aggressor;
    t.price = price;
    t.quantity = qty;
    return t;
}

void test_empty_one_sided_crossed_and_zero_depth() {
    yubi::MarketFeatureExtractor extractor;

    // Empty book
    yubi::ObservableMarketView empty_v;
    empty_v.timestamp = 1;
    auto f = extractor.update(empty_v);
    CHECK(!f.has_valid_book);
    CHECK(f.order_book_imbalance == 0.0);
    CHECK(f.top_obi == 0.0);
    CHECK(f.trade_flow_imbalance == 0.0);

    // One-sided bid only -> has_valid_book is false, OBI = +1.0
    f = extractor.update(make_view(2, 100, 25, 0, 0));
    CHECK(!f.has_valid_book);
    CHECK(std::abs(f.order_book_imbalance - 1.0) < 1e-12);

    // One-sided ask only -> OBI = -1.0
    f = extractor.update(make_view(3, 0, 0, 102, 25));
    CHECK(!f.has_valid_book);
    CHECK(std::abs(f.order_book_imbalance - (-1.0)) < 1e-12);

    // Crossed book -> invalid book, no NaN
    f = extractor.update(make_view(4, 102, 10, 101, 10));
    CHECK(!f.has_valid_book);
    CHECK(std::isfinite(f.ewma_volatility_ticks));

    // Zero depth on two-sided prices -> microprice falls back cleanly to midprice
    f = extractor.update(make_view(5, 100, 0, 102, 0));
    CHECK(f.has_valid_book);
    CHECK(std::abs(f.midprice_ticks - 101.0) < 1e-12);
    CHECK(std::abs(f.microprice_ticks - 101.0) < 1e-12);
    CHECK(f.top_obi == 0.0);
    CHECK(f.order_book_imbalance == 0.0);
}

void test_microprice_and_obi_boundaries() {
    yubi::MarketFeaturesConfig cfg;
    cfg.obi_depth_levels = 2;
    yubi::MarketFeatureExtractor extractor(cfg);

    // bid=100 (qty 30), ask=102 (qty 10) -> microprice = (100*10 + 102*30)/40 = 101.5, top_obi = +0.5
    auto v = make_view(1, 100, 30, 102, 10);
    v.depth.bids.push_back({99, 20, 1});
    v.depth.bids.push_back({98, 999, 1});  // beyond depth level 2 -> must be ignored
    v.depth.asks.push_back({103, 40, 1});
    v.depth.asks.push_back({104, 999, 1});  // beyond depth level 2 -> must be ignored

    const auto f = extractor.update(v);
    CHECK(f.has_valid_book);
    CHECK(std::abs(f.midprice_ticks - 101.0) < 1e-12);
    CHECK(std::abs(f.microprice_ticks - 101.5) < 1e-12);
    CHECK(std::abs(f.top_obi - 0.5) < 1e-12);
    // Depth sum over 2 levels: bid=50, ask=50 -> OBI = 0.0
    CHECK(f.total_bid_depth == 50);
    CHECK(f.total_ask_depth == 50);
    CHECK(std::abs(f.order_book_imbalance) < 1e-12);
}

void test_own_order_exclusion_from_book() {
    yubi::LimitOrderBook book;
    // External bid: 100 (qty 10), MM bid: 100 (qty 90)
    // External ask: 102 (qty 10), MM ask: 101 (qty 50) -> MM is alone at 101!
    CHECK(book.add_limit_order({1, 100, yubi::Side::Buy, yubi::OrderType::Limit,
                                yubi::TimeInForce::GTC, 100, 10, 1}).ok);
    CHECK(book.add_limit_order({2, yubi::kMarketMakerTraderId, yubi::Side::Buy,
                                yubi::OrderType::Limit, yubi::TimeInForce::GTC, 100, 90, 1}).ok);
    CHECK(book.add_limit_order({3, yubi::kMarketMakerTraderId, yubi::Side::Sell,
                                yubi::OrderType::Limit, yubi::TimeInForce::GTC, 101, 50, 1}).ok);
    CHECK(book.add_limit_order({4, 101, yubi::Side::Sell, yubi::OrderType::Limit,
                                yubi::TimeInForce::GTC, 102, 10, 1}).ok);

    yubi::MarketFeatureExtractor ext;
    const auto f = ext.update_from_book(2, book, {}, {}, yubi::kMarketMakerTraderId);
    CHECK(f.has_valid_book);
    // Excluding MM reveals true external BBO [100, 102] with balanced 10 vs 10
    CHECK(std::abs(f.midprice_ticks - 101.0) < 1e-12);
    CHECK(std::abs(f.microprice_ticks - 101.0) < 1e-12);
    CHECK(f.total_bid_depth == 10);
    CHECK(f.total_ask_depth == 10);
    CHECK(std::abs(f.order_book_imbalance) < 1e-12);
}

void test_ewma_causality_signed_flow_and_momentum() {
    yubi::MarketFeaturesConfig cfg;
    cfg.flow_window_steps = 3;
    cfg.momentum_window_steps = 3;
    cfg.ewma_vol_lambda = 0.80;
    cfg.initial_volatility_ticks = 1.0;
    cfg.min_volatility_ticks = 0.1;
    cfg.max_volatility_ticks = 20.0;
    yubi::MarketFeatureExtractor ext(cfg);

    // Step 1: mid=100, buy 10
    auto f1 = ext.update(make_view(1, 99, 10, 101, 10,
                                   {make_trade(1, yubi::Side::Buy, 101, 10)}));
    CHECK(std::abs(f1.ewma_volatility_ticks - 1.0) < 1e-12);
    CHECK(f1.step_signed_flow == 10);
    CHECK(f1.rolling_signed_flow == 10);
    CHECK(std::abs(f1.trade_flow_imbalance - 1.0) < 1e-12);
    CHECK(f1.short_term_momentum_ticks == 0.0);

    // Step 2: mid=104 (diff=+4), sell 4
    auto f2 = ext.update(make_view(2, 103, 10, 105, 10,
                                   {make_trade(2, yubi::Side::Sell, 103, 4)}));
    const double expected_var2 = 0.80 * 1.0 + 0.20 * 16.0;
    CHECK(std::abs(f2.ewma_volatility_ticks - std::sqrt(expected_var2)) < 1e-12);
    CHECK(f2.step_signed_flow == -4);
    CHECK(f2.rolling_buy_volume == 10);
    CHECK(f2.rolling_sell_volume == 4);
    CHECK(f2.rolling_signed_flow == 6);
    CHECK(std::abs(f2.trade_flow_imbalance - (6.0 / 14.0)) < 1e-12);
    CHECK(std::abs(f2.short_term_momentum_ticks - 4.0) < 1e-12);

    // Step 3: mid=106, sell 6 -> window has [B10, S4, S6] => TFI = 0.0, momentum = 106 - 100 = +6
    auto f3 = ext.update(make_view(3, 105, 10, 107, 10,
                                   {make_trade(3, yubi::Side::Sell, 105, 6)}));
    CHECK(f3.rolling_signed_flow == 0);
    CHECK(std::abs(f3.trade_flow_imbalance) < 1e-12);
    CHECK(std::abs(f3.short_term_momentum_ticks - 6.0) < 1e-12);

    // Step 4: mid=107, sell 10 -> Step 1 (B10) evicted! Window = [S4, S6, S10] => TFI = -1.0
    // Momentum window [104, 106, 107] => momentum = 107 - 104 = +3
    auto f4 = ext.update(make_view(4, 106, 10, 108, 10,
                                   {make_trade(4, yubi::Side::Sell, 106, 10)}));
    CHECK(f4.rolling_buy_volume == 0);
    CHECK(f4.rolling_sell_volume == 20);
    CHECK(std::abs(f4.trade_flow_imbalance - (-1.0)) < 1e-12);
    CHECK(std::abs(f4.short_term_momentum_ticks - 3.0) < 1e-12);

    // Extreme / NaN input to EwmaVolatilityEstimator must not corrupt state
    yubi::EwmaVolatilityEstimator vol_est(0.9, 1.5, 0.25, 10.0);
    (void)vol_est.update_midprice(100.0);
    (void)vol_est.update_midprice(std::numeric_limits<double>::quiet_NaN());
    (void)vol_est.update_midprice(-50.0);
    CHECK(std::abs(vol_est.volatility() - 1.5) < 1e-12);
    (void)vol_est.update_midprice(5000.0);
    CHECK(std::isfinite(vol_est.volatility()));
    CHECK(vol_est.volatility() <= 10.0 + 1e-12);
}

void test_determinism_with_simulator() {
    yubi::SystemConfig cfg;
    cfg.simulation.seed = 42;
    cfg.simulation.num_steps = 100;

    auto run_seq = [&]() {
        yubi::MarketSimulator sim(cfg, false);
        yubi::MarketFeatureExtractor ext(
            yubi::MarketFeaturesConfig::from_system_config(cfg));
        std::vector<yubi::MarketFeatures> out;
        for (int t = 0; t < 100; ++t) {
            const auto sr = sim.step();
            out.push_back(ext.update(sim.observable_market_view()));
            (void)sr;
        }
        return out;
    };

    const auto a = run_seq();
    const auto b = run_seq();
    CHECK(a.size() == b.size());
    for (std::size_t i = 0; i < a.size(); ++i) {
        CHECK(a[i].midprice_ticks == b[i].midprice_ticks);
        CHECK(a[i].microprice_ticks == b[i].microprice_ticks);
        CHECK(a[i].order_book_imbalance == b[i].order_book_imbalance);
        CHECK(a[i].ewma_volatility_ticks == b[i].ewma_volatility_ticks);
        CHECK(a[i].trade_flow_imbalance == b[i].trade_flow_imbalance);
        CHECK(a[i].short_term_momentum_ticks == b[i].short_term_momentum_ticks);
    }
}

}  // namespace

int main() {
    test_empty_one_sided_crossed_and_zero_depth();
    test_microprice_and_obi_boundaries();
    test_own_order_exclusion_from_book();
    test_ewma_causality_signed_flow_and_momentum();
    test_determinism_with_simulator();

    if (g_failures == 0) {
        std::cout << "All market_features_tests passed.\n";
        return 0;
    }
    std::cerr << g_failures << " check(s) failed.\n";
    return 1;
}
