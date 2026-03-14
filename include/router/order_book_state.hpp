#pragma once

#include <string>
#include <unordered_map>
#include <optional>

// Local order state tracking for the order router.
// Mirrors the order lifecycle as reported by ExecutionReports from venues.
//
// Order state diagram:
//
//   PENDING_NEW ──(ExecType=0/New)──► NEW
//                                      │
//                    ┌─────────────────┤
//                    │                 │
//         (ExecType=1/PartFill)   (cancel requested)
//                    │                 │
//           PARTIALLY_FILLED    PENDING_CANCEL
//                    │                 │
//         (ExecType=2/Fill)     (ExecType=4/Cancel)
//                    │                 │
//                 FILLED          CANCELLED
//
//   Any state ──(ExecType=8/Reject)──► REJECTED
//
// Reference: FIX 4.2 spec §4.20 — ExecutionReport, tag 150 (ExecType).

namespace router {

enum class OrderStatus {
    PendingNew,
    New,
    PartiallyFilled,
    Filled,
    PendingCancel,
    Cancelled,
    Rejected,
};

[[nodiscard]] inline std::string_view order_status_name(OrderStatus s) noexcept {
    switch (s) {
        case OrderStatus::PendingNew:      return "PendingNew";
        case OrderStatus::New:             return "New";
        case OrderStatus::PartiallyFilled: return "PartiallyFilled";
        case OrderStatus::Filled:          return "Filled";
        case OrderStatus::PendingCancel:   return "PendingCancel";
        case OrderStatus::Cancelled:       return "Cancelled";
        case OrderStatus::Rejected:        return "Rejected";
    }
    return "Unknown";
}

struct PendingOrder {
    std::string   cl_ord_id;
    std::string   orig_cl_ord_id;  // Non-empty for cancel/replace requests
    std::string   venue_name;      // Which venue this order was sent to
    std::string   symbol;
    std::string   side;            // "1"=Buy "2"=Sell (FIX tag 54 values)
    double        order_qty{0.0};
    double        cum_qty{0.0};
    double        leaves_qty{0.0};
    double        avg_px{0.0};
    OrderStatus   status{OrderStatus::PendingNew};

    [[nodiscard]] bool is_terminal() const noexcept {
        return status == OrderStatus::Filled   ||
               status == OrderStatus::Cancelled ||
               status == OrderStatus::Rejected;
    }

    [[nodiscard]] bool is_active() const noexcept {
        return !is_terminal();
    }
};

/// Container and lifecycle manager for all pending (live) orders.
class OrderBookState {
public:
    /// Add a newly submitted order (status = PendingNew).
    void add_order(PendingOrder order);

    /// Look up an order by ClOrdID.  Returns nullptr if not found.
    [[nodiscard]] PendingOrder*       find(const std::string& cl_ord_id);
    [[nodiscard]] const PendingOrder* find(const std::string& cl_ord_id) const;

    /// Update order state from an ExecutionReport.
    /// @param cl_ord_id   Tag 11 from the ExecutionReport.
    /// @param exec_type   Tag 150 value (ExecType character).
    /// @param ord_status  Tag 39 value (OrdStatus character).
    /// @param cum_qty     Tag 14 value.
    /// @param leaves_qty  Tag 151 value.
    /// @param avg_px      Tag 6 value.
    /// @returns true if the order was found and updated.
    bool on_execution_report(const std::string& cl_ord_id,
                             char               exec_type,
                             char               ord_status,
                             double             cum_qty,
                             double             leaves_qty,
                             double             avg_px);

    /// Mark an order as PendingCancel (called when CancelRequest is sent).
    bool mark_pending_cancel(const std::string& cl_ord_id);

    /// Remove a terminal order from the active map (optional cleanup).
    void remove(const std::string& cl_ord_id);

    /// Number of live (non-terminal) orders.
    [[nodiscard]] std::size_t active_count() const noexcept;

    /// All orders (including terminal).
    [[nodiscard]] const std::unordered_map<std::string, PendingOrder>& all() const noexcept {
        return orders_;
    }

private:
    std::unordered_map<std::string, PendingOrder> orders_;

    static OrderStatus exec_type_to_status(char exec_type, char ord_status) noexcept;
};

} // namespace router
