// fix_replay — Read a flat file of FIX messages and decode each one.
//
// Input format: one message per line, with SOH replaced by '|'.
// The tool replaces '|' with real SOH (0x01), feeds through the parser,
// and prints a human-readable decode.
//
// Usage:
//   ./fix_replay data/sample_session.txt
//   ./fix_replay -             # read from stdin
//
// Output format:
//   [LOGON     ] SeqNum=1  SenderCompID=BROKER  TargetCompID=VENUE
//   [NOS       ] ClOrdID=ORD001  Symbol=AAPL  Side=BUY  Qty=100  Price=150.00
//   [EXEC_RPT  ] ExecType=NEW  OrdStatus=NEW  CumQty=0  LeavesQty=100

#include "fix/parser.hpp"
#include "fix/fields.hpp"
#include "fix/msg_types.hpp"

#include <fstream>
#include <iostream>
#include <iomanip>
#include <span>
#include <string>
#include <string_view>

using namespace fix;

static std::string side_name(std::string_view s) {
    if (s == "1") return "BUY";
    if (s == "2") return "SELL";
    return std::string(s);
}

static std::string exec_type_name(std::string_view s) {
    if (s == "0") return "NEW";
    if (s == "1") return "PART_FILL";
    if (s == "2") return "FILL";
    if (s == "4") return "CANCEL";
    if (s == "8") return "REJECT";
    return std::string(s);
}

static std::string ord_type_name(std::string_view s) {
    if (s == "1") return "MKT";
    if (s == "2") return "LMT";
    return std::string(s);
}

static void print_msg(const FIXMessage& m, int line_no) {
    std::string_view mt = m.msg_type();
    // Pad label to 10 chars.
    std::string label(fix::msg_type::name(mt));
    label.resize(10, ' ');

    std::cout << "[" << label << "]";
    std::cout << "  SeqNum=" << m.seq_num();
    std::cout << "  Sender=" << m.sender_comp_id();
    std::cout << "  Target=" << m.target_comp_id();

    if (mt == fix::msg_type::NewOrderSingle) {
        std::cout << "  ClOrdID=" << m.get(tag::ClOrdID);
        std::cout << "  Symbol="  << m.get(tag::Symbol);
        std::cout << "  Side="    << side_name(m.get(tag::Side));
        std::cout << "  Qty="     << m.get(tag::OrderQty);
        std::cout << "  OrdType=" << ord_type_name(m.get(tag::OrdType));
        if (m.has(tag::Price)) std::cout << "  Price=" << m.get(tag::Price);
    } else if (mt == fix::msg_type::ExecutionReport) {
        std::cout << "  ClOrdID="   << m.get(tag::ClOrdID);
        std::cout << "  ExecType="  << exec_type_name(m.get(tag::ExecType));
        std::cout << "  Symbol="    << m.get(tag::Symbol);
        std::cout << "  CumQty="    << m.get(tag::CumQty);
        std::cout << "  LeavesQty=" << m.get(tag::LeavesQty);
        std::cout << "  AvgPx="     << m.get(tag::AvgPx);
    } else if (mt == fix::msg_type::OrderCancelRequest) {
        std::cout << "  ClOrdID="     << m.get(tag::ClOrdID);
        std::cout << "  OrigClOrdID=" << m.get(tag::OrigClOrdID);
        std::cout << "  Symbol="      << m.get(tag::Symbol);
    } else if (mt == fix::msg_type::Logon) {
        std::cout << "  HeartBtInt=" << m.get(tag::HeartBtInt);
    } else if (mt == fix::msg_type::Logout) {
        if (m.has(tag::Text)) std::cout << "  Text=" << m.get(tag::Text);
    } else if (mt == fix::msg_type::Heartbeat) {
        if (m.has(tag::TestReqID)) std::cout << "  TestReqID=" << m.get(tag::TestReqID);
    } else if (mt == fix::msg_type::TestRequest) {
        std::cout << "  TestReqID=" << m.get(tag::TestReqID);
    } else if (mt == fix::msg_type::ResendRequest) {
        std::cout << "  BeginSeqNo=" << m.get(tag::BeginSeqNo);
        std::cout << "  EndSeqNo="   << m.get(tag::EndSeqNo);
    }

    std::cout << "\n";
}

static void replay_stream(std::istream& in, const std::string& source) {
    FIXParser parser;
    int line_no = 0;
    int msg_count = 0;
    int error_count = 0;
    std::string line;

    while (std::getline(in, line)) {
        ++line_no;
        if (line.empty() || line[0] == '#') continue;

        // Replace '|' with SOH.
        for (char& c : line) {
            if (c == '|') c = fix::SOH;
        }

        std::vector<ParseError> errors;
        auto msgs = parser.feed(
            std::span<const char>(line.data(), line.size()), &errors);

        // A newline-separated file: flush any partial message by resetting.
        // (Each line is one complete message in this format.)
        if (parser.buffered_bytes() > 0) {
            // The line had no checksum trailer — print a warning.
            std::cerr << "[line " << line_no << "] WARNING: incomplete message in buffer ("
                      << parser.buffered_bytes() << " bytes). Resetting.\n";
            parser.reset();
        }

        for (auto& err : errors) {
            std::cerr << "[line " << line_no << "] ERROR: " << err.detail << "\n";
            ++error_count;
        }

        for (auto& m : msgs) {
            print_msg(m, line_no);
            ++msg_count;
        }
    }

    std::cerr << "\n-- " << source << ": "
              << msg_count << " message(s), "
              << error_count << " error(s) --\n";
}

int main(int argc, char* argv[]) {
    if (argc < 2) {
        std::cerr << "Usage: fix_replay <file|->\n";
        return 1;
    }

    std::string arg = argv[1];
    if (arg == "-") {
        replay_stream(std::cin, "<stdin>");
    } else {
        std::ifstream f(arg);
        if (!f.is_open()) {
            std::cerr << "Cannot open: " << arg << "\n";
            return 1;
        }
        replay_stream(f, arg);
    }
    return 0;
}
