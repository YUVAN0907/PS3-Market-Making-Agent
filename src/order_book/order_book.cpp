#include "order_book/order_book.hpp"

#include <limits>
#include <utility>

namespace yubi {

template <typename BookMap>
std::vector<DepthLevel> LimitOrderBook::extract_depth(const BookMap& book,
                                                      std::size_t max_levels) {
    std::vector<DepthLevel> levels;
    if (max_levels == 0 || book.empty()) {
        return levels;
    }
    const std::size_t count = std::min(max_levels, book.size());
    levels.reserve(count);
    for (auto it = book.begin(); it != book.end() && levels.size() < max_levels; ++it) {
        levels.push_back(DepthLevel{
            it->first,
            it->second.total_quantity,
            it->second.orders.size(),
        });
    }
    return levels;
}

template <typename BookMap>
const Order* LimitOrderBook::find_in_book(const BookMap& book,
                                          PriceTick price,
                                          OrderId order_id) noexcept {
    const auto level_it = book.find(price);
    if (level_it == book.end()) {
        return nullptr;
    }
    for (const Order& order : level_it->second.orders) {
        if (order.order_id == order_id) {
            return &order;
        }
    }
    return nullptr;
}

template <typename BookMap>
bool LimitOrderBook::cancel_in_book(BookMap& book,
                                    PriceTick price,
                                    OrderId order_id,
                                    Order& out_cancelled) {
    const auto level_it = book.find(price);
    if (level_it == book.end()) {
        return false;
    }
    PriceLevel& level = level_it->second;
    for (auto it = level.orders.begin(); it != level.orders.end(); ++it) {
        if (it->order_id == order_id) {
            out_cancelled = *it;
            out_cancelled.status = OrderStatus::Cancelled;
            level.total_quantity -= it->remaining_quantity;
            level.orders.erase(it);
            if (level.orders.empty()) {
                book.erase(level_it);
            }
            return true;
        }
    }
    return false;
}

namespace {

template <typename BookMap>
bool validate_side_invariants(
    const BookMap& book,
    Side expected_side,
    const std::unordered_map<OrderId, std::pair<Side, PriceTick>>& expected_locations,
    std::size_t& total_orders) noexcept {
    for (const auto& [level_price, level] : book) {
        if (level_price <= 0 || level.orders.empty() || level.total_quantity <= 0) {
            return false;
        }
        Quantity summed_qty = 0;
        for (const Order& order : level.orders) {
            const bool valid_status =
                (order.status == OrderStatus::Active &&
                 order.remaining_quantity == order.initial_quantity) ||
                (order.status == OrderStatus::PartiallyFilled &&
                 order.remaining_quantity < order.initial_quantity);
            if (order.order_id == kInvalidOrderId ||
                order.trader_id == kInvalidTraderId ||
                order.side != expected_side ||
                order.type != OrderType::Limit ||
                order.price != level_price ||
                order.remaining_quantity <= 0 ||
                order.remaining_quantity > order.initial_quantity ||
                !valid_status) {
                return false;
            }
            if (summed_qty > std::numeric_limits<Quantity>::max() - order.remaining_quantity) {
                return false;
            }
            summed_qty += order.remaining_quantity;

            const auto idx_it = expected_locations.find(order.order_id);
            if (idx_it == expected_locations.end() ||
                idx_it->second.first != expected_side ||
                idx_it->second.second != level_price) {
                return false;
            }
            ++total_orders;
        }
        if (summed_qty != level.total_quantity) {
            return false;
        }
    }
    return true;
}

}  // namespace

AddOrderResult LimitOrderBook::add_limit_order(const OrderRequest& request) {
    AddOrderResult result;
    if (request.order_id == kInvalidOrderId) {
        result.reason = RejectReason::InvalidOrderId;
        return result;
    }
    if (request.trader_id == kInvalidTraderId) {
        result.reason = RejectReason::InvalidTraderId;
        return result;
    }
    if (request.type != OrderType::Limit || request.tif != TimeInForce::GTC) {
        result.reason = RejectReason::InvalidTimeInForce;
        return result;
    }
    if (request.price <= 0) {
        result.reason = RejectReason::InvalidPrice;
        return result;
    }
    if (request.quantity <= 0) {
        result.reason = RejectReason::InvalidQuantity;
        return result;
    }

    Order order;
    order.order_id = request.order_id;
    order.trader_id = request.trader_id;
    order.side = request.side;
    order.type = OrderType::Limit;
    order.tif = TimeInForce::GTC;
    order.price = request.price;
    order.initial_quantity = request.quantity;
    order.remaining_quantity = request.quantity;
    order.status = OrderStatus::Active;
    order.created_at = request.timestamp;
    order.updated_at = request.timestamp;
    return add_resting_order(order);
}

AddOrderResult LimitOrderBook::add_resting_order(const Order& order) {
    AddOrderResult result;
    if (order.order_id == kInvalidOrderId) {
        result.reason = RejectReason::InvalidOrderId;
        return result;
    }
    if (order.trader_id == kInvalidTraderId) {
        result.reason = RejectReason::InvalidTraderId;
        return result;
    }
    if (order.type != OrderType::Limit || order.tif != TimeInForce::GTC) {
        result.reason = RejectReason::InvalidTimeInForce;
        return result;
    }
    if (order.price <= 0) {
        result.reason = RejectReason::InvalidPrice;
        return result;
    }
    if (order.remaining_quantity <= 0 || order.remaining_quantity > order.initial_quantity) {
        result.reason = RejectReason::InvalidQuantity;
        return result;
    }
    if (order_index_.find(order.order_id) != order_index_.end()) {
        result.reason = RejectReason::DuplicateOrderId;
        return result;
    }

    auto insert_into_book = [&](auto& book) -> bool {
        auto level_it = book.find(order.price);
        if (level_it != book.end()) {
            if (level_it->second.total_quantity >
                std::numeric_limits<Quantity>::max() - order.remaining_quantity) {
                result.reason = RejectReason::InvalidQuantity;
                return false;
            }
        }

        auto [idx_it, inserted] = order_index_.emplace(
            order.order_id, OrderLocation{order.side, order.price});
        if (!inserted) {
            result.reason = RejectReason::DuplicateOrderId;
            return false;
        }

        try {
            PriceLevel& level = (level_it != book.end()) ? level_it->second : book[order.price];
            level.orders.push_back(order);
            level.total_quantity += order.remaining_quantity;
        } catch (...) {
            order_index_.erase(idx_it);
            if (level_it == book.end()) {
                const auto created_it = book.find(order.price);
                if (created_it != book.end() && created_it->second.orders.empty()) {
                    book.erase(created_it);
                }
            }
            throw;
        }

        result.ok = true;
        result.reason = RejectReason::None;
        result.order = order;
        return true;
    };

    if (order.side == Side::Buy) {
        (void)insert_into_book(bids_);
    } else {
        (void)insert_into_book(asks_);
    }
    return result;
}

CancelOrderResult LimitOrderBook::cancel_order(OrderId order_id) {
    CancelOrderResult result;
    if (order_id == kInvalidOrderId) {
        result.reason = RejectReason::UnknownOrderId;
        return result;
    }

    const auto idx_it = order_index_.find(order_id);
    if (idx_it == order_index_.end()) {
        result.reason = RejectReason::UnknownOrderId;
        return result;
    }

    const OrderLocation loc = idx_it->second;
    Order cancelled;
    const bool removed = (loc.side == Side::Buy)
                             ? cancel_in_book(bids_, loc.price, order_id, cancelled)
                             : cancel_in_book(asks_, loc.price, order_id, cancelled);
    if (!removed) {
        result.reason = RejectReason::UnknownOrderId;
        return result;
    }

    order_index_.erase(idx_it);
    result.ok = true;
    result.reason = RejectReason::None;
    result.cancelled_order = cancelled;
    return result;
}

std::optional<PriceTick> LimitOrderBook::best_bid() const noexcept {
    if (bids_.empty()) {
        return std::nullopt;
    }
    return bids_.begin()->first;
}

std::optional<PriceTick> LimitOrderBook::best_ask() const noexcept {
    if (asks_.empty()) {
        return std::nullopt;
    }
    return asks_.begin()->first;
}

Quantity LimitOrderBook::best_bid_quantity() const noexcept {
    if (bids_.empty()) {
        return 0;
    }
    return bids_.begin()->second.total_quantity;
}

Quantity LimitOrderBook::best_ask_quantity() const noexcept {
    if (asks_.empty()) {
        return 0;
    }
    return asks_.begin()->second.total_quantity;
}

std::optional<double> LimitOrderBook::midprice() const noexcept {
    if (bids_.empty() || asks_.empty()) {
        return std::nullopt;
    }
    return 0.5 * (static_cast<double>(bids_.begin()->first) +
                  static_cast<double>(asks_.begin()->first));
}

TopOfBook LimitOrderBook::top_of_book(Timestamp timestamp,
                                      SequenceNumber sequence) const noexcept {
    TopOfBook tob;
    tob.timestamp = timestamp;
    tob.sequence = sequence;
    if (!bids_.empty()) {
        tob.has_bid = true;
        tob.best_bid = bids_.begin()->first;
        tob.best_bid_qty = bids_.begin()->second.total_quantity;
    }
    if (!asks_.empty()) {
        tob.has_ask = true;
        tob.best_ask = asks_.begin()->first;
        tob.best_ask_qty = asks_.begin()->second.total_quantity;
    }
    return tob;
}

std::vector<DepthLevel> LimitOrderBook::bid_depth(std::size_t max_levels) const {
    return extract_depth(bids_, max_levels);
}

std::vector<DepthLevel> LimitOrderBook::ask_depth(std::size_t max_levels) const {
    return extract_depth(asks_, max_levels);
}

BookDepth LimitOrderBook::depth(std::size_t max_levels) const {
    return BookDepth{bid_depth(max_levels), ask_depth(max_levels)};
}

std::optional<Order> LimitOrderBook::find_order(OrderId order_id) const {
    const auto idx_it = order_index_.find(order_id);
    if (idx_it == order_index_.end()) {
        return std::nullopt;
    }
    const Order* found =
        (idx_it->second.side == Side::Buy)
            ? find_in_book(bids_, idx_it->second.price, order_id)
            : find_in_book(asks_, idx_it->second.price, order_id);
    if (found == nullptr) {
        return std::nullopt;
    }
    return *found;
}

bool LimitOrderBook::contains_order(OrderId order_id) const noexcept {
    return order_index_.find(order_id) != order_index_.end();
}

std::vector<Order> LimitOrderBook::orders_at_level(Side side, PriceTick price) const {
    std::vector<Order> out;
    if (side == Side::Buy) {
        const auto it = bids_.find(price);
        if (it != bids_.end()) {
            out.assign(it->second.orders.begin(), it->second.orders.end());
        }
    } else {
        const auto it = asks_.find(price);
        if (it != asks_.end()) {
            out.assign(it->second.orders.begin(), it->second.orders.end());
        }
    }
    return out;
}

std::size_t LimitOrderBook::active_order_count() const noexcept {
    return order_index_.size();
}

std::size_t LimitOrderBook::bid_level_count() const noexcept {
    return bids_.size();
}

std::size_t LimitOrderBook::ask_level_count() const noexcept {
    return asks_.size();
}

std::size_t LimitOrderBook::total_level_count() const noexcept {
    return bids_.size() + asks_.size();
}

bool LimitOrderBook::empty() const noexcept {
    return order_index_.empty();
}

void LimitOrderBook::clear() noexcept {
    bids_.clear();
    asks_.clear();
    order_index_.clear();
}

bool LimitOrderBook::check_invariants() const noexcept {
    std::unordered_map<OrderId, std::pair<Side, PriceTick>> expected;
    expected.reserve(order_index_.size());
    for (const auto& [id, loc] : order_index_) {
        expected.emplace(id, std::make_pair(loc.side, loc.price));
    }

    std::size_t total_orders = 0;
    if (!validate_side_invariants(bids_, Side::Buy, expected, total_orders)) {
        return false;
    }
    if (!validate_side_invariants(asks_, Side::Sell, expected, total_orders)) {
        return false;
    }
    return total_orders == order_index_.size();
}

}  // namespace yubi
