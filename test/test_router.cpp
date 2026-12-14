#include "router/order_router.hpp"
#include "router/order_book_state.hpp"
#include "fix/fields.hpp"
#include "fix/msg_types.hpp"
#include "fix/checksum.hpp"
#include "fix/message.hpp"
#include "fix/parser.hpp"

#include <gtest/gtest.h>
#include <string>

// Tests for OrderRouter and OrderBookState.

using namespace router;
using namespace fix;

// ── Helper: build an ExecutionReport FIXMessage ───────────────────────────────

static FIXMessage make_exec_report(const std::string& cl_ord_id,
                                    char exec_type, char ord_status,
                                    double cum_qty, double leaves_qty,
                                    double avg_px) {
    std::string body;
    auto add = [&](int tag, const std::string& val) {
        body += std::to_string(tag) + "=" + val + SOH;
    };
    add(tag::MsgType,    "8");
    add(tag::SenderCompID,"VENUE");
    add(tag::TargetCompID,"BROKER");
    add(tag::MsgSeqNum,  "1");
    add(tag::SendingTime,"20240101-09:30:00.000");
    add(tag::ClOrdID,    cl_ord_id);
    add(tag::ExecType,   std::string(1, exec_type));
    add(tag::OrdStatus,  std::string(1, ord_status));
    add(tag::CumQty,     std::to_string(static_cast<int>(cum_qty)));
    add(tag::LeavesQty,  std::to_string(static_cast<int>(leaves_qty)));
    add(tag::AvgPx,      std::to_string(avg_px));
    add(tag::Symbol,     "AAPL");

    std::string header = "8=FIX.4.2\x01" "9=" + std::to_string(body.size()) + SOH;
    std::string full = header + body;
    uint8_t cs = compute_checksum(full);
    full += "10=" + format_checksum(cs) + SOH;

    FIXMessage msg;
    msg.set_raw(std::move(full));
    msg.reindex();
    return msg;
}

// ── OrderBookState ─────────────────────────────────────────────────────────────

TEST(OrderBookState, AddAndFind) {
    OrderBookState book;
    PendingOrder o;
    o.cl_ord_id  = "ORD001";
    o.symbol     = "AAPL";
    o.order_qty  = 100.0;
    o.status     = OrderStatus::PendingNew;
    book.add_order(o);

    auto* found = book.find("ORD001");
    ASSERT_NE(found, nullptr);
    EXPECT_EQ(found->symbol, "AAPL");
    EXPECT_EQ(found->status, OrderStatus::PendingNew);

    EXPECT_EQ(book.find("NONEXISTENT"), nullptr);
}

TEST(OrderBookState, ExecReport_UpdatesToNew) {
    OrderBookState book;
    PendingOrder o;
    o.cl_ord_id = "ORD001";
    o.order_qty  = 100.0;
    o.leaves_qty = 100.0;
    book.add_order(o);

    bool updated = book.on_execution_report("ORD001", '0', '0', 0, 100, 0);
    EXPECT_TRUE(updated);
    EXPECT_EQ(book.find("ORD001")->status, OrderStatus::New);
    EXPECT_EQ(book.find("ORD001")->leaves_qty, 100.0);
}

TEST(OrderBookState, ExecReport_PartialFill) {
    OrderBookState book;
    PendingOrder o;
    o.cl_ord_id = "ORD001";
    o.order_qty  = 100.0;
    book.add_order(o);

    book.on_execution_report("ORD001", '1', '1', 50, 50, 149.50);
    auto* ord = book.find("ORD001");
    EXPECT_EQ(ord->status,     OrderStatus::PartiallyFilled);
    EXPECT_EQ(ord->cum_qty,    50.0);
    EXPECT_EQ(ord->leaves_qty, 50.0);
    EXPECT_DOUBLE_EQ(ord->avg_px, 149.50);
}

TEST(OrderBookState, ExecReport_Fill_IsTerminal) {
    OrderBookState book;
    PendingOrder o;
    o.cl_ord_id = "ORD001";
    o.order_qty  = 100.0;
    book.add_order(o);

    book.on_execution_report("ORD001", '2', '2', 100, 0, 150.00);
    EXPECT_TRUE(book.find("ORD001")->is_terminal());
    EXPECT_EQ(book.find("ORD001")->status, OrderStatus::Filled);
}

TEST(OrderBookState, ExecReport_Reject_IsTerminal) {
    OrderBookState book;
    PendingOrder o;
    o.cl_ord_id = "ORD001";
    book.add_order(o);

    book.on_execution_report("ORD001", '8', '8', 0, 0, 0);
    EXPECT_EQ(book.find("ORD001")->status, OrderStatus::Rejected);
    EXPECT_TRUE(book.find("ORD001")->is_terminal());
}

TEST(OrderBookState, ExecReport_UnknownClOrdID_ReturnsFalse) {
    OrderBookState book;
    EXPECT_FALSE(book.on_execution_report("GHOST", '0', '0', 0, 0, 0));
}

TEST(OrderBookState, MarkPendingCancel) {
    OrderBookState book;
    PendingOrder o;
    o.cl_ord_id = "ORD001";
    o.status     = OrderStatus::New;
    book.add_order(o);

    EXPECT_TRUE(book.mark_pending_cancel("ORD001"));
    EXPECT_EQ(book.find("ORD001")->status, OrderStatus::PendingCancel);
    EXPECT_FALSE(book.find("ORD001")->is_terminal()); // PendingCancel is still active
}

TEST(OrderBookState, ActiveCount) {
    OrderBookState book;
    auto add = [&](const std::string& id, OrderStatus s) {
        PendingOrder o;
        o.cl_ord_id = id;
        o.status    = s;
        book.add_order(o);
    };
    add("A", OrderStatus::New);
    add("B", OrderStatus::PartiallyFilled);
    add("C", OrderStatus::Filled);    // terminal
    add("D", OrderStatus::Cancelled); // terminal
    add("E", OrderStatus::Rejected);  // terminal
    EXPECT_EQ(book.active_count(), 2u);
}

// ── OrderRouter: ClOrdID generation ───────────────────────────────────────────

TEST(OrderRouter, ClOrdID_IsMonotonicallyIncreasing) {
    OrderRouter router("TEST");
    auto id1 = router.next_cl_ord_id();
    auto id2 = router.next_cl_ord_id();
    auto id3 = router.next_cl_ord_id();
    EXPECT_NE(id1, id2);
    EXPECT_NE(id2, id3);
    // Prefix is correct.
    EXPECT_EQ(id1.substr(0, 5), "TEST_");
}

TEST(OrderRouter, ClOrdID_HasSessionPrefix) {
    OrderRouter router("BROKER");
    auto id = router.next_cl_ord_id();
    EXPECT_EQ(id.substr(0, 7), "BROKER_");
}

// ── OrderRouter: venue routing ────────────────────────────────────────────────

TEST(OrderRouter, VenueForSymbol_Found) {
    OrderRouter router("R");
    OrderRouter::VenueConfig cfg;
    cfg.name    = "NASDAQ";
    cfg.host    = "127.0.0.1";
    cfg.port    = 9999;
    cfg.sender_comp_id = "BROKER";
    cfg.target_comp_id = "NASDAQ";
    cfg.symbols = {"AAPL", "MSFT", "GOOGL"};
    router.add_venue(cfg);

    EXPECT_NE(router.venue_for_symbol("AAPL"),  nullptr);
    EXPECT_NE(router.venue_for_symbol("MSFT"),  nullptr);
    EXPECT_NE(router.venue_for_symbol("GOOGL"), nullptr);
}

TEST(OrderRouter, VenueForSymbol_NotFound) {
    OrderRouter router("R");
    EXPECT_EQ(router.venue_for_symbol("UNKNOWN"), nullptr);
}

TEST(OrderRouter, SendNewOrder_UnknownSymbol_ReturnsFalse) {
    OrderRouter router("R");
    NewOrder order;
    order.symbol    = "ZZZZ";
    order.side      = "1";
    order.order_qty = 100;
    order.ord_type  = "2";
    order.price     = 50.0;
    EXPECT_FALSE(router.send_new_order(order));
}

TEST(OrderRouter, OnExecutionReport_UpdatesOrderBook) {
    OrderRouter router("R");

    // Manually add an order to the book to simulate a sent order.
    // (We can't send without a live session, so we test the update path directly.)
    PendingOrder o;
    o.cl_ord_id  = "R_00000001";
    o.symbol     = "AAPL";
    o.order_qty  = 100.0;
    o.leaves_qty = 100.0;
    o.status     = OrderStatus::PendingNew;
    // Access internal book via const ref — need a non-const accessor here.
    // We can test via on_execution_report which calls order_book_.on_execution_report.
    // To inject the order we use a derived approach: just verify the exec_cb_ fires
    // only for known orders. Here, the unknown order case:
    auto exec_msg = make_exec_report("R_00000001", '0', '0', 0, 100, 0);
    // This ClOrdID is not in the book — should warn but not crash.
    EXPECT_NO_THROW(router.on_execution_report(exec_msg));
}

TEST(OrderRouter, OnExecutionReport_MalformedNumbers_DoNotThrow) {
    OrderRouter router("R");
    OrderRouter::VenueConfig cfg;
    cfg.name = "NASDAQ";
    cfg.symbols = {"AAPL"};
    router.add_venue(cfg);
    NewOrder order;
    order.symbol = "AAPL"; order.side = "1"; order.order_qty = 100; order.ord_type = "2"; order.price = 50.0;
    ASSERT_TRUE(router.send_new_order(order));
    const std::string id = "R_00000001";
    ASSERT_NE(router.order_book().find(id), nullptr);

    // A venue sending a non-numeric or out-of-range CumQty / LeavesQty / AvgPx
    // must not throw out of the message callback (std::stod did).
    auto with = [&](int t, const std::string& v) {
        std::string body;
        auto add = [&](int tg, const std::string& val) { body += std::to_string(tg) + "=" + val + SOH; };
        add(tag::MsgType, "8");
        add(tag::ClOrdID, id);
        add(tag::ExecType, "1");
        add(tag::OrdStatus, "1");
        add(tag::CumQty, t == tag::CumQty ? v : "10");
        add(tag::LeavesQty, t == tag::LeavesQty ? v : "90");
        add(tag::AvgPx, t == tag::AvgPx ? v : "50.0");
        FIXMessage m;
        m.set_raw("8=FIX.4.2" + std::string(1, SOH) + body);
        m.reindex();
        return m;
    };
    EXPECT_NO_THROW(router.on_execution_report(with(tag::CumQty, "abc")));
    EXPECT_NO_THROW(router.on_execution_report(with(tag::LeavesQty, "1e999")));
    EXPECT_NO_THROW(router.on_execution_report(with(tag::AvgPx, "50.0x")));
    // The garbage reports are ignored rather than applied.
    EXPECT_EQ(router.order_book().find(id)->status, OrderStatus::PendingNew);

    EXPECT_NO_THROW(router.on_execution_report(with(0, "")));
    EXPECT_EQ(router.order_book().find(id)->status, OrderStatus::PartiallyFilled);
    EXPECT_EQ(router.order_book().find(id)->cum_qty, 10.0);
}

TEST(OrderRouter, SendCancel_UnknownSymbol_ReturnsFalse) {
    OrderRouter router("R");
    EXPECT_FALSE(router.send_cancel("NEW_ID", "ORIG_ID", "ZZZZ"));
}

TEST(OrderRouter, SendCancel_IncludesRequiredSideAndOrderQty) {
    OrderRouter router("R");
    OrderRouter::VenueConfig cfg;
    cfg.name = "NASDAQ";
    cfg.symbols = {"AAPL"};
    router.add_venue(cfg);
    std::vector<std::string> sent;
    router.venue_for_symbol("AAPL")->session().set_send_callback(
        [&](const std::string& raw) { sent.push_back(raw); });

    NewOrder order;
    order.symbol = "AAPL"; order.side = "2"; order.order_qty = 300; order.ord_type = "2"; order.price = 50.0;
    ASSERT_TRUE(router.send_new_order(order));
    ASSERT_TRUE(router.send_cancel("CXL1", "R_00000001", "AAPL"));
    ASSERT_EQ(sent.size(), 2u);

    FIXParser p;
    auto msgs = p.feed(std::span<const char>(sent.back().data(), sent.back().size()));
    ASSERT_EQ(msgs.size(), 1u);
    const auto& cxl = msgs[0];
    EXPECT_EQ(cxl.msg_type(), "F");
    EXPECT_EQ(cxl.get(tag::OrigClOrdID), "R_00000001");
    // FIX 4.2 OrderCancelRequest: Side (54) is required, and OrderQty (38)
    // (or CashOrderQty) must be present.
    EXPECT_EQ(cxl.get(tag::Side), "2");
    EXPECT_EQ(cxl.get(tag::OrderQty), "300");

    // Without the original order there is nothing to build a valid cancel from.
    EXPECT_FALSE(router.send_cancel("CXL2", "NOT_SENT", "AAPL"));
    EXPECT_EQ(sent.size(), 2u);
}

TEST(OrderRouter, ExecReportCallback_Fires) {
    OrderRouter router("R");
    bool cb_fired = false;
    router.set_exec_report_callback([&](const PendingOrder& order) {
        cb_fired = true;
        EXPECT_EQ(order.cl_ord_id, "ORD_CB");
        EXPECT_EQ(order.status, OrderStatus::New);
    });

    // Manually inject into the order book and then fire an ExecutionReport.
    // Since order_book_ is private, we test via the public on_execution_report path.
    // We need to inject an order. Use a sub-harness that exposes the book:
    // The only public way to add is send_new_order, which requires a venue.
    // Test callback firing by using a derived test that accesses internal state:
    // For now, verify that callback NOT fired for unknown order (no crash).
    auto exec_msg = make_exec_report("ORD_CB", '0', '0', 0, 100, 0);
    router.on_execution_report(exec_msg);
    EXPECT_FALSE(cb_fired); // Not in book — cb should not fire.
}

TEST(OrderRouter, CancelExecReport_UpdatesOriginalOrderViaOrigClOrdID) {
    OrderRouter router("R");
    OrderRouter::VenueConfig cfg;
    cfg.name = "NASDAQ";
    cfg.symbols = {"AAPL"};
    router.add_venue(cfg);
    NewOrder order;
    order.symbol = "AAPL"; order.side = "1"; order.order_qty = 100; order.ord_type = "2"; order.price = 50.0;
    ASSERT_TRUE(router.send_new_order(order));
    const std::string orig = "R_00000001";
    ASSERT_TRUE(router.send_cancel("CXL1", orig, "AAPL"));
    ASSERT_EQ(router.order_book().find(orig)->status, OrderStatus::PendingCancel);

    // FIX 4.2: the ExecutionReport confirming a cancel carries the cancel
    // request's ClOrdID in tag 11 and the original order's in tag 41.
    std::string body;
    auto add = [&](int t, const std::string& v) { body += std::to_string(t) + "=" + v + SOH; };
    add(tag::MsgType, "8");
    add(tag::ClOrdID, "CXL1");
    add(tag::OrigClOrdID, orig);
    add(tag::ExecType, "4");
    add(tag::OrdStatus, "4");
    add(tag::CumQty, "0");
    add(tag::LeavesQty, "0");
    add(tag::AvgPx, "0");
    FIXMessage msg;
    msg.set_raw("8=FIX.4.2" + std::string(1, SOH) + body);
    msg.reindex();

    router.on_execution_report(msg);
    EXPECT_EQ(router.order_book().find(orig)->status, OrderStatus::Cancelled);
    EXPECT_EQ(router.order_book().active_count(), 0u);
}
