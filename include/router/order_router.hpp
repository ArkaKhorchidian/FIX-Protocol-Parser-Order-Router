#pragma once

#include "venue.hpp"
#include "order_book_state.hpp"
#include "../fix/message.hpp"
#include "../fix/session.hpp"

#include <string>
#include <vector>
#include <unordered_map>
#include <memory>
#include <atomic>
#include <functional>

// Order router: dispatches NewOrderSingle and OrderCancelRequest to the
// appropriate downstream venue based on the order's symbol.
//
// Routing table: symbol → venue name.  Built from VenueConfig.symbols lists.
// Multiple venues can handle different symbol sets; a symbol must not appear
// in more than one venue's list (first-match wins in practice).
//
// ClOrdID generation: monotonically increasing counter, prefixed with a
// session identifier:
//
//   ClOrdID = "<session_prefix>_<08d counter>"
//   e.g.    = "BROKER_00000001"
//
// This guarantees uniqueness within a session and makes log correlation trivial.

namespace router {

struct NewOrder {
    std::string symbol;
    std::string side;       // "1"=Buy "2"=Sell
    double      order_qty{0.0};
    std::string ord_type;   // "1"=Market "2"=Limit
    double      price{0.0}; // Required for OrdType=Limit
    std::string time_in_force{"0"}; // "0"=Day default
    std::string account;
};

class OrderRouter {
public:
    struct VenueConfig {
        std::string              name;
        std::string              host;
        uint16_t                 port{0};
        std::string              sender_comp_id;
        std::string              target_comp_id;
        std::vector<std::string> symbols;  // Symbols routed to this venue
        int                      heartbeat_interval_secs{30};
    };

    // Callback fired when an ExecutionReport updates an order's state.
    using ExecReportCallback = std::function<void(const PendingOrder& order)>;

    explicit OrderRouter(std::string session_prefix = "ROUTER");

    // ── Configuration ──────────────────────────────────────────────────────────

    /// Register a venue and build the symbol→venue routing entries.
    void add_venue(VenueConfig config);

    void set_exec_report_callback(ExecReportCallback cb) {
        exec_cb_ = std::move(cb);
    }

    // ── Lifecycle ──────────────────────────────────────────────────────────────

    /// Connect all configured venues.
    void connect_all();

    /// Disconnect all venues cleanly.
    void disconnect_all(const std::string& reason = "Router shutdown");

    // ── Order flow ─────────────────────────────────────────────────────────────

    /// Route a NewOrderSingle to the venue responsible for @p order.symbol.
    /// @returns true if the order was dispatched; false if no venue found.
    bool send_new_order(const NewOrder& order);

    /// Send an OrderCancelRequest for a previously submitted order.
    /// @param cl_ord_id       New ClOrdID for the cancel request.
    /// @param orig_cl_ord_id  ClOrdID of the order being cancelled.
    /// @param symbol          Symbol (used for venue routing).
    /// @returns true if the request was dispatched; false if no venue is
    ///          configured for @p symbol or @p orig_cl_ord_id is not a known
    ///          order (its Side and OrderQty are required on the cancel).
    bool send_cancel(const std::string& cl_ord_id,
                     const std::string& orig_cl_ord_id,
                     const std::string& symbol);

    /// Handle an inbound ExecutionReport: update pending order state and fire
    /// the exec_report_callback if registered.
    void on_execution_report(const fix::FIXMessage& msg);

    // ── Accessors ──────────────────────────────────────────────────────────────

    [[nodiscard]] const OrderBookState& order_book() const noexcept {
        return order_book_;
    }

    [[nodiscard]] std::string next_cl_ord_id();

    /// Look up which venue handles a given symbol.
    /// Returns nullptr if no venue is configured for the symbol.
    [[nodiscard]] Venue* venue_for_symbol(const std::string& symbol);

private:
    std::string                                         session_prefix_;
    std::atomic<uint64_t>                               order_counter_{0};

    std::unordered_map<std::string, std::string>        symbol_to_venue_;  // symbol → venue name
    std::unordered_map<std::string, std::unique_ptr<Venue>> venues_;        // name → Venue

    OrderBookState                                      order_book_;
    ExecReportCallback                                  exec_cb_;

    // Build and send a FIX NewOrderSingle message via the venue's session.
    bool do_send_new_order(Venue& venue,
                           const std::string& cl_ord_id,
                           const NewOrder& order);

    // Build and send a FIX OrderCancelRequest message for @p orig.
    bool do_send_cancel(Venue& venue,
                        const std::string& cl_ord_id,
                        const PendingOrder& orig,
                        const std::string& symbol);
};

} // namespace router
