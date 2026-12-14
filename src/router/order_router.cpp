#include "router/order_router.hpp"
#include "fix/fields.hpp"
#include "fix/msg_types.hpp"
#include "util/time_utils.hpp"

#include <charconv>
#include <cmath>
#include <format>
#include <spdlog/spdlog.h>
#include <stdexcept>

namespace router {

namespace {

// Parse a FIX float field (Qty / Price). Empty means "absent" and yields 0.
// Returns false for anything that is not entirely a finite decimal number.
bool parse_fix_float(std::string_view sv, double& out) noexcept {
    out = 0.0;
    if (sv.empty()) return true;
    const char* end = sv.data() + sv.size();
    auto [ptr, ec] = std::from_chars(sv.data(), end, out, std::chars_format::fixed);
    return ec == std::errc{} && ptr == end && std::isfinite(out);
}

} // namespace

// ── OrderBookState implementation ─────────────────────────────────────────────

void OrderBookState::add_order(PendingOrder order) {
    auto key = order.cl_ord_id;
    orders_.emplace(std::move(key), std::move(order));
}

PendingOrder* OrderBookState::find(const std::string& cl_ord_id) {
    auto it = orders_.find(cl_ord_id);
    return it != orders_.end() ? &it->second : nullptr;
}

const PendingOrder* OrderBookState::find(const std::string& cl_ord_id) const {
    auto it = orders_.find(cl_ord_id);
    return it != orders_.end() ? &it->second : nullptr;
}

OrderStatus OrderBookState::exec_type_to_status(char exec_type, char ord_status) noexcept {
    // FIX 4.2 spec §4.20: ExecType (tag 150) values.
    switch (exec_type) {
        case '0': return OrderStatus::New;
        case '1': return OrderStatus::PartiallyFilled;
        case '2': return OrderStatus::Filled;
        case '4': return OrderStatus::Cancelled;
        case '8': return OrderStatus::Rejected;
        default:  break;
    }
    // Fall back to OrdStatus (tag 39).
    switch (ord_status) {
        case '0': return OrderStatus::New;
        case '1': return OrderStatus::PartiallyFilled;
        case '2': return OrderStatus::Filled;
        case '4': return OrderStatus::Cancelled;
        case '8': return OrderStatus::Rejected;
        default:  return OrderStatus::New;
    }
}

bool OrderBookState::on_execution_report(const std::string& cl_ord_id,
                                          char               exec_type,
                                          char               ord_status,
                                          double             cum_qty,
                                          double             leaves_qty,
                                          double             avg_px) {
    auto* order = find(cl_ord_id);
    if (!order) return false;

    order->status     = exec_type_to_status(exec_type, ord_status);
    order->cum_qty    = cum_qty;
    order->leaves_qty = leaves_qty;
    order->avg_px     = avg_px;
    return true;
}

bool OrderBookState::mark_pending_cancel(const std::string& cl_ord_id) {
    auto* order = find(cl_ord_id);
    if (!order) return false;
    order->status = OrderStatus::PendingCancel;
    return true;
}

void OrderBookState::remove(const std::string& cl_ord_id) {
    orders_.erase(cl_ord_id);
}

std::size_t OrderBookState::active_count() const noexcept {
    std::size_t count = 0;
    for (auto& [k, v] : orders_) {
        if (v.is_active()) ++count;
    }
    return count;
}

// ── OrderRouter implementation ─────────────────────────────────────────────────

OrderRouter::OrderRouter(std::string session_prefix)
    : session_prefix_(std::move(session_prefix)) {}

void OrderRouter::add_venue(VenueConfig config) {
    // Build symbol → venue_name routing entries.
    for (const auto& sym : config.symbols) {
        symbol_to_venue_[sym] = config.name;
    }

    Venue::Config vcfg;
    vcfg.name                   = config.name;
    vcfg.host                   = config.host;
    vcfg.port                   = config.port;
    vcfg.sender_comp_id         = config.sender_comp_id;
    vcfg.target_comp_id         = config.target_comp_id;
    vcfg.heartbeat_interval_secs = config.heartbeat_interval_secs;

    auto venue = std::make_unique<Venue>(std::move(vcfg));

    // Route inbound ExecutionReports from this venue through on_execution_report().
    venue->set_message_callback([this](const std::string& /*venue_name*/,
                                       fix::FIXMessage msg) {
        if (msg.msg_type() == fix::msg_type::ExecutionReport) {
            on_execution_report(msg);
        }
        // Other message types (OrderCancelReject, etc.) can be handled here.
    });

    venues_[config.name] = std::move(venue);
    spdlog::info("[OrderRouter] Venue '{}' registered ({} symbols)",
                 config.name, config.symbols.size());
}

void OrderRouter::connect_all() {
    for (auto& [name, venue] : venues_) {
        if (!venue->connect()) {
            spdlog::error("[OrderRouter] Failed to connect venue '{}'", name);
        }
    }
}

void OrderRouter::disconnect_all(const std::string& reason) {
    for (auto& [name, venue] : venues_) {
        venue->disconnect(reason);
    }
}

std::string OrderRouter::next_cl_ord_id() {
    uint64_t n = order_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
    return std::format("{}_{:08d}", session_prefix_, n);
}

Venue* OrderRouter::venue_for_symbol(const std::string& symbol) {
    auto it = symbol_to_venue_.find(symbol);
    if (it == symbol_to_venue_.end()) return nullptr;
    auto vit = venues_.find(it->second);
    if (vit == venues_.end()) return nullptr;
    return vit->second.get();
}

bool OrderRouter::send_new_order(const NewOrder& order) {
    Venue* venue = venue_for_symbol(order.symbol);
    if (!venue) {
        spdlog::error("[OrderRouter] No venue configured for symbol '{}'", order.symbol);
        return false;
    }

    std::string cl_ord_id = next_cl_ord_id();

    // Register in order book before sending (PENDING_NEW state).
    PendingOrder pending;
    pending.cl_ord_id  = cl_ord_id;
    pending.venue_name = venue->name();
    pending.symbol     = order.symbol;
    pending.side       = order.side;
    pending.order_qty  = order.order_qty;
    pending.leaves_qty = order.order_qty;
    pending.status     = OrderStatus::PendingNew;
    order_book_.add_order(std::move(pending));

    return do_send_new_order(*venue, cl_ord_id, order);
}

bool OrderRouter::send_cancel(const std::string& cl_ord_id,
                               const std::string& orig_cl_ord_id,
                               const std::string& symbol) {
    Venue* venue = venue_for_symbol(symbol);
    if (!venue) {
        spdlog::error("[OrderRouter] No venue for symbol '{}' (cancel)", symbol);
        return false;
    }

    // FIX 4.2 OrderCancelRequest requires the original order's Side (54) and
    // OrderQty (38), which only the tracked order can supply.
    const PendingOrder* orig = order_book_.find(orig_cl_ord_id);
    if (!orig) {
        spdlog::error("[OrderRouter] Cancel for unknown order '{}'", orig_cl_ord_id);
        return false;
    }

    // Mark the original order as PendingCancel.
    order_book_.mark_pending_cancel(orig_cl_ord_id);

    return do_send_cancel(*venue, cl_ord_id, *orig, symbol);
}

void OrderRouter::on_execution_report(const fix::FIXMessage& msg) {
    std::string cl_ord_id(msg.get(fix::tag::ClOrdID));
    if (cl_ord_id.empty()) {
        spdlog::error("[OrderRouter] ExecutionReport missing ClOrdID (tag 11)");
        return;
    }
    // FIX 4.2: reports answering a cancel (or cancel/replace) request carry
    // that request's ClOrdID in tag 11 and the original order's ClOrdID in
    // OrigClOrdID (tag 41). Cancel requests are not tracked as orders, so
    // fall back to tag 41 to find the order the report is about.
    if (!order_book_.find(cl_ord_id)) {
        std::string orig(msg.get(fix::tag::OrigClOrdID));
        if (!orig.empty() && order_book_.find(orig)) cl_ord_id = std::move(orig);
    }

    std::string_view exec_type_sv  = msg.get(fix::tag::ExecType);
    std::string_view ord_status_sv = msg.get(fix::tag::OrdStatus);
    std::string_view cum_qty_sv    = msg.get(fix::tag::CumQty);
    std::string_view leaves_qty_sv = msg.get(fix::tag::LeavesQty);
    std::string_view avg_px_sv     = msg.get(fix::tag::AvgPx);

    char exec_type  = exec_type_sv.empty()  ? '0' : exec_type_sv[0];
    char ord_status = ord_status_sv.empty() ? '0' : ord_status_sv[0];

    // Venue input: never let a malformed number throw out of the session
    // callback (std::stod throws on "abc" / "1e999" and accepts "50.0x").
    double cum_qty = 0.0, leaves_qty = 0.0, avg_px = 0.0;
    if (!parse_fix_float(cum_qty_sv, cum_qty) ||
        !parse_fix_float(leaves_qty_sv, leaves_qty) ||
        !parse_fix_float(avg_px_sv, avg_px)) {
        spdlog::error("[OrderRouter] ExecutionReport for '{}' has a malformed CumQty/LeavesQty/AvgPx — ignored",
                      cl_ord_id);
        return;
    }

    bool updated = order_book_.on_execution_report(
        cl_ord_id, exec_type, ord_status, cum_qty, leaves_qty, avg_px);

    if (!updated) {
        spdlog::warn("[OrderRouter] ExecutionReport for unknown ClOrdID '{}'", cl_ord_id);
        return;
    }

    const auto* order = order_book_.find(cl_ord_id);
    if (order && exec_cb_) {
        exec_cb_(*order);
    }

    spdlog::info("[OrderRouter] ExecReport: {} {} {} CumQty={:.0f} LeavesQty={:.0f} AvgPx={:.4f}",
                 cl_ord_id, order ? std::string(order_status_name(order->status)) : "?",
                 msg.get(fix::tag::Symbol), cum_qty, leaves_qty, avg_px);
}

// ── Private helpers ────────────────────────────────────────────────────────────

bool OrderRouter::do_send_new_order(Venue& venue,
                                     const std::string& cl_ord_id,
                                     const NewOrder& order) {
    // Build FIX NewOrderSingle (MsgType=D). FIX 4.2 spec §4.17.
    auto msg = fix::FIXMessage::make_outbound();
    msg.build_field(fix::tag::MsgType,       fix::msg_type::NewOrderSingle);
    msg.build_field(fix::tag::ClOrdID,       cl_ord_id);
    msg.build_field(fix::tag::Symbol,        order.symbol);
    msg.build_field(fix::tag::Side,          order.side);
    msg.build_field(fix::tag::TransactTime,  util::now_fix_timestamp());
    msg.build_field(fix::tag::OrderQty,      std::format("{:.0f}", order.order_qty));
    msg.build_field(fix::tag::OrdType,       order.ord_type);
    if (order.ord_type == "2" && order.price > 0.0) {
        msg.build_field(fix::tag::Price, std::format("{:.2f}", order.price));
    }
    if (!order.time_in_force.empty()) {
        msg.build_field(fix::tag::TimeInForce, order.time_in_force);
    }
    if (!order.account.empty()) {
        msg.build_field(fix::tag::Account, order.account);
    }

    venue.session().send_app_message(msg);

    spdlog::info("[OrderRouter] NOS sent: ClOrdID={} Symbol={} Side={} Qty={:.0f} Price={:.2f}",
                 cl_ord_id, order.symbol, order.side, order.order_qty, order.price);
    return true;
}

bool OrderRouter::do_send_cancel(Venue& venue,
                                  const std::string& cl_ord_id,
                                  const PendingOrder& orig,
                                  const std::string& symbol) {
    // Build FIX OrderCancelRequest (MsgType=F). FIX 4.2 spec §4.19.
    // Required: OrigClOrdID, ClOrdID, Symbol, Side, TransactTime, and
    // OrderQty (or CashOrderQty) = the order's total quantity.
    const std::string& orig_cl_ord_id = orig.cl_ord_id;
    auto msg = fix::FIXMessage::make_outbound();
    msg.build_field(fix::tag::MsgType,      fix::msg_type::OrderCancelRequest);
    msg.build_field(fix::tag::ClOrdID,      cl_ord_id);
    msg.build_field(fix::tag::OrigClOrdID,  orig_cl_ord_id);
    msg.build_field(fix::tag::Symbol,       symbol);
    msg.build_field(fix::tag::Side,         orig.side);
    msg.build_field(fix::tag::TransactTime, util::now_fix_timestamp());
    msg.build_field(fix::tag::OrderQty,     std::format("{:.0f}", orig.order_qty));

    venue.session().send_app_message(msg);

    spdlog::info("[OrderRouter] CancelRequest sent: ClOrdID={} OrigClOrdID={}",
                 cl_ord_id, orig_cl_ord_id);
    return true;
}

} // namespace router
