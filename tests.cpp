#include "inventory.hpp"

#include <cstddef>
#include <cstdint>
#include <exception>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

constexpr const char* HEADER = "event_id,op,sku,from,to,qty\n";

void check(bool cond, const std::string& msg) {
    if (!cond) {
        throw std::runtime_error(msg);
    }
}

bool has(const std::string& s, const std::string& sub) {
    return s.find(sub) != std::string::npos;
}

std::string cfg_err(const std::string& text) {
    std::istringstream in(text);
    try {
        inventory::read_config(in);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

std::string csv_err(const std::string& csv, std::int64_t limit) {
    std::istringstream in(csv);
    try {
        inventory::replay(in, {limit});
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

inventory::Report run_csv(const std::string& csv, std::int64_t limit) {
    std::istringstream in(csv);
    return inventory::replay(in, {limit});
}

class SpyPublisher : public inventory::ReportPublisher {
public:
    void publish(const std::filesystem::path& dest, std::string_view json) override {
        ++calls;
        last_dest = dest;
        last_json = std::string(json);
    }

    int calls = 0;
    std::filesystem::path last_dest;
    std::string last_json;
};

class BrokenPublisher : public inventory::ReportPublisher {
public:
    void publish(const std::filesystem::path&, std::string_view) override {
        ++calls;
        throw std::runtime_error("disk full");
    }

    int calls = 0;
};

std::string read_all(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    std::string s;
    char c = 0;
    while (in.get(c)) {
        s.push_back(c);
    }
    return s;
}

void write_all(const std::filesystem::path& p, const std::string& s) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(s.data(), static_cast<std::streamsize>(s.size()));
    out.close();
    if (!out) {
        throw std::runtime_error("failed to write " + p.string());
    }
}

std::filesystem::path tmp_dir(const std::string& name) {
    auto dir = std::filesystem::temp_directory_path() / "inventory_tests" / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        throw std::runtime_error("cannot create " + dir.string());
    }
    return dir;
}

bool has_tmp_files(const std::filesystem::path& dir) {
    for (const auto& entry : std::filesystem::directory_iterator(dir)) {
        if (has(entry.path().filename().string(), ".tmp")) {
            return true;
        }
    }
    return false;
}

// config tests

void test_cfg_ws() {
    std::istringstream in("{\n  \"max_stock\" : 5\n}\n");
    check(inventory::read_config(in).max_stock == 5, "expected 5");
}

void test_cfg_crlf() {
    std::istringstream in("\r\n\t{\r\n\t\"max_stock\"\t:\t42\r\n}\r\n");
    check(inventory::read_config(in).max_stock == 42, "expected 42");
}

void test_cfg_bounds() {
    std::istringstream lo("{\"max_stock\": 1}");
    check(inventory::read_config(lo).max_stock == 1, "min bound 1");
    std::istringstream hi("{\"max_stock\": 1000000000}");
    check(inventory::read_config(hi).max_stock == 1000000000, "max bound 1e9");
}

void test_cfg_bad() {
    const char* bad[] = {
        "",
        "   ",
        "{}",
        "{\"max_stock\": 5, \"extra\": 1}",
        "{\"max_stock\": 5, \"max_stock\": 6}",
        "{\"max_stock\": 5,}",
        "{\"max_stock\": 5.0}",
        "{\"max_stock\": 5e3}",
        "{\"max_stock\": +5}",
        "{\"max_stock\": -5}",
        "{\"max_stock\": 05}",
        "{\"max_stock\": 0}",
        "{\"max_stock\": 1000000001}",
        "{\"max_stock\": 99999999999}",
        "{\"MAX_STOCK\": 5}",
        "{\"max_stock\" 5}",
        "{\"max_stock\": 5",
        "\"max_stock\": 5}",
        "{\"max_stock\": 5} junk",
        "{\"max_stock\": 5}{\"max_stock\": 5}",
        "{\"max_stock\": }",
    };
    for (const char* s : bad) {
        check(!cfg_err(s).empty(), std::string("must reject cfg: ") + s);
    }
}

void test_cfg_err_msg() {
    std::string err = cfg_err("{\"max_stock\": 1000000001}");
    check(has(err, "max_stock"), "err must mention max_stock");
    check(has(err, "1000000001"), "err must show bad value");
}

// csv format tests

void test_no_header() {
    check(has(csv_err("", 10), "line 1"), "empty csv -> line 1");
}

void test_bad_header() {
    std::string err = csv_err("event_id,op,sku,from,to\nE1,RECEIVE,A,,W,1\n", 10);
    check(has(err, "line 1"), "bad header -> line 1");
    check(has(err, "event_id,op,sku,from,to,qty"), "err shows expected header");
}

void test_header_only() {
    auto r = run_csv(HEADER, 10);
    check(r.applied == 0 && r.duplicates == 0 && r.total_units == 0 && r.stock.empty(),
          "header-only must give empty report");
}

void test_crlf_no_final_nl() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\r\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\r\n"
        "E2,RECEIVE,SCOPE,,LAB_A,1",
        10);
    check(r.applied == 2 && r.total_units == 5, "crlf without final nl failed");
}

void test_line_nums() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\n"
        "E2,RECEIVE,SCOPE,,LAB_A\n",
        10);
    check(has(err, "line 3"), "expected line 3, got: " + err);
}

void test_empty_line() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\n",
        10);
    check(has(err, "line 2"), "expected line 2, got: " + err);
    check(has(err, "empty line"), "expected empty line reason, got: " + err);
}

void test_bad_rows() {
    const char* bad[] = {
        "E1,RECEIVE,SCOPE,,LAB_A",
        "E1,RECEIVE,SCOPE,,LAB_A,4,5",
        "E1, RECEIVE,SCOPE,,LAB_A,4",
        "E1,RECEIVE,SCOPE,,LAB A,4",
        "E 1,RECEIVE,SCOPE,,LAB_A,4",
        ",RECEIVE,SCOPE,,LAB_A,4",
        "E1,RECEIVE,,,LAB_A,4",
        "E1,SHIP,SCOPE,,LAB_A,4",
        "E1,receive,SCOPE,,LAB_A,4",
        "E1,RECEIVE,SCOPE,LAB_B,LAB_A,4",
        "E1,RECEIVE,SCOPE,,,4",
        "E1,ISSUE,SCOPE,LAB_A,LAB_B,4",
        "E1,ISSUE,SCOPE,,,4",
        "E1,MOVE,SCOPE,LAB_A,LAB_A,4",
        "E1,MOVE,SCOPE,,LAB_A,4",
        "E1,MOVE,SCOPE,LAB_A,,4",
        "E1,RECEIVE,SCOPE,,LAB_A,0",
        "E1,RECEIVE,SCOPE,,LAB_A,04",
        "E1,RECEIVE,SCOPE,,LAB_A,+4",
        "E1,RECEIVE,SCOPE,,LAB_A,4.5",
        "E1,RECEIVE,SCOPE,,LAB_A,",
        "E1,RECEIVE,SCOPE,,LAB_A,1000000001",
        "E1,RECEIVE,scope,,LAB_A,4",
        "E1,RECEIVE,SCOPE,,lab_a,4",
        "E1,RECEIVE,SCO-PE,,LAB_A,4",
    };
    for (const char* row : bad) {
        std::string err = csv_err(std::string(HEADER) + row + "\n", 1000000000);
        check(!err.empty(), std::string("must reject row: ") + row);
        check(has(err, "line 2"), std::string("expected line 2 for ") + row + ", got: " + err);
    }
}

void test_name_len_32() {
    std::string ok32(32, 'A');
    auto r = run_csv(std::string(HEADER) + ok32 + ",RECEIVE," + ok32 + ",," + ok32 + ",4\n", 10);
    check(r.applied == 1, "32-char name must pass");

    std::string bad33(33, 'A');
    check(!csv_err(std::string(HEADER) + bad33 + ",RECEIVE,SCOPE,,LAB_A,4\n", 10).empty(),
          "33-char name must fail");
}

// ops, limits, duplicates

void test_exact_limit() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\n"
        "E2,RECEIVE,SCOPE,,LAB_A,1\n",
        5);
    check(r.applied == 2 && r.stock.size() == 1 && r.stock[0].qty == 5, "exact limit failed");
}

void test_receive_over_limit() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\n"
        "E2,RECEIVE,SCOPE,,LAB_A,2\n",
        5);
    check(has(err, "line 3") && has(err, "E2") && has(err, "5"), "bad err: " + err);
}

void test_move_over_limit() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,5\n"
        "E2,RECEIVE,SCOPE,,LAB_B,4\n"
        "E3,MOVE,SCOPE,LAB_A,LAB_B,2\n",
        5);
    check(has(err, "line 4") && has(err, "E3") && has(err, "LAB_B"), "bad err: " + err);
}

void test_issue_over_bal() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\n"
        "E2,ISSUE,SCOPE,LAB_A,,5\n",
        10);
    check(has(err, "line 3") && has(err, "E2") && has(err, "4"), "bad err: " + err);
}

void test_issue_unknown_wh() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,ISSUE,SCOPE,LAB_A,,1\n",
        10);
    check(has(err, "E1"), "expected E1, got: " + err);
}

void test_move_fail_atomic() {
    std::string bad =
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,5\n"
        "E2,RECEIVE,SCOPE,,LAB_B,5\n"
        "E3,MOVE,SCOPE,LAB_A,LAB_B,1\n";
    check(!csv_err(bad, 5).empty(), "move over limit must fail");

    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,5\n"
        "E2,RECEIVE,SCOPE,,LAB_B,5\n",
        5);
    check(r.total_units == 10, "expected total 10");
}

void test_dup_once() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\r\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\r\n"
        "E2,ISSUE,SCOPE,LAB_A,,3\r\n"
        "E2,ISSUE,SCOPE,LAB_A,,3",
        5);
    check(r.applied == 2 && r.duplicates == 1 && r.total_units == 1, "dup applied twice");
    check(r.stock.size() == 1 && r.stock[0].warehouse == "LAB_A" &&
              r.stock[0].sku == "SCOPE" && r.stock[0].qty == 1,
          "wrong stock after dup");
}

void test_dup_after_state_change() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E01,RECEIVE,SCOPE,,LAB_A,6\n"
        "E02,MOVE,SCOPE,LAB_A,LAB_B,4\n"
        "E03,ISSUE,SCOPE,LAB_B,,3\n"
        "E02,MOVE,SCOPE,LAB_A,LAB_B,4\n",
        10);
    check(r.applied == 3 && r.duplicates == 1 && r.total_units == 3,
          "repeat after state change failed");
}

void test_dup_multi() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,2\n"
        "E1,RECEIVE,SCOPE,,LAB_A,2\n"
        "E1,RECEIVE,SCOPE,,LAB_A,2\n",
        10);
    check(r.applied == 1 && r.duplicates == 2 && r.total_units == 2, "multi dup count wrong");
}

void test_id_conflict() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,6\n"
        "E1,RECEIVE,SCOPE,,LAB_A,7\n",
        10);
    check(has(err, "line 3") && has(err, "E1"), "bad conflict err: " + err);
}

void test_conflict_all_fields() {
    const char* rows[] = {
        "E1,MOVE,SCOPE,LAB_A,LAB_B,6",
        "E1,RECEIVE,METER,,LAB_A,6",
        "E1,RECEIVE,SCOPE,,LAB_B,6",
        "E1,RECEIVE,SCOPE,,LAB_A,7",
    };
    for (const char* second : rows) {
        std::string csv = std::string(HEADER) + "E1,RECEIVE,SCOPE,,LAB_A,6\n" + second + "\n";
        std::string err = csv_err(csv, 1000000000);
        check(has(err, "E1"), std::string("missing E1 conflict for ") + second + ", got: " + err);
    }
}

void test_fmt_before_dup() {
    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,6\n"
        "E1,RECEIVE,SCOPE,,LAB_A,06\n",
        10);
    check(has(err, "qty"), "format must fail before dup, got: " + err);
}

void test_sort_multi_sku() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_B,1\n"
        "E2,RECEIVE,METER,,LAB_A,2\n"
        "E3,RECEIVE,SCOPE,,LAB_A,3\n"
        "E4,RECEIVE,ANVIL,,LAB_A,4\n"
        "E5,RECEIVE,METER,,LAB_B,5\n",
        10);
    check(r.stock.size() == 5, "expected 5 entries");
    const char* want[] = {"LAB_A ANVIL", "LAB_A METER", "LAB_A SCOPE", "LAB_B METER", "LAB_B SCOPE"};
    for (std::size_t i = 0; i < r.stock.size(); ++i) {
        std::string got = r.stock[i].warehouse + " " + r.stock[i].sku;
        check(got == want[i], "pos " + std::to_string(i) + ": want " + want[i] + ", got " + got);
    }
}

void test_drop_zero_bal() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\n"
        "E2,ISSUE,SCOPE,LAB_A,,4\n"
        "E3,RECEIVE,METER,,LAB_A,1\n",
        10);
    check(r.applied == 3 && r.stock.size() == 1 && r.stock[0].sku == "METER" && r.total_units == 1,
          "zero balance not dropped");
}

void test_total_64bit() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,1000000000\n"
        "E2,RECEIVE,SCOPE,,LAB_B,1000000000\n"
        "E3,RECEIVE,SCOPE,,LAB_C,1000000000\n",
        1000000000);
    check(r.applied == 3 && r.total_units == 3000000000LL,
          "expected 3000000000, got " + std::to_string(r.total_units));
    check(has(inventory::render_json(r), "\"total_units\": 3000000000"),
          "json missing 64-bit total");
}

void test_move_near_limit() {
    auto r = run_csv(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,1000000000\n"
        "E2,RECEIVE,SCOPE,,LAB_B,1000000000\n",
        1000000000);
    check(r.total_units == 2000000000LL, "expected 2000000000");

    std::string err = csv_err(
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,1000000000\n"
        "E2,RECEIVE,SCOPE,,LAB_B,1000000000\n"
        "E3,MOVE,SCOPE,LAB_A,LAB_B,1\n",
        1000000000);
    check(has(err, "E3") && has(err, "1000000001"), "bad move overflow err: " + err);
}

// json tests

void test_empty_json() {
    inventory::Report empty;
    std::string j = inventory::render_json(empty);
    check(j ==
              "{\n"
              "  \"applied\": 0,\n"
              "  \"duplicates\": 0,\n"
              "  \"total_units\": 0,\n"
              "  \"stock\": []\n"
              "}\n",
          "bad empty json:\n" + j);
}

void test_json_deterministic() {
    std::string csv =
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_B,1\n"
        "E2,RECEIVE,METER,,LAB_A,2\n";
    check(inventory::render_json(run_csv(csv, 10)) == inventory::render_json(run_csv(csv, 10)),
          "json not deterministic");
}

// publisher mock tests

void test_pub_once() {
    auto dir = tmp_dir("pub_once");
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv",
              "event_id,op,sku,from,to,qty\n"
              "E1,RECEIVE,SCOPE,,LAB_A,4\n");

    SpyPublisher pub;
    std::ostringstream errs;
    int rc = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                           dir / "report.json", pub, errs);
    check(rc == 0 && pub.calls == 1 && pub.last_dest == dir / "report.json", "pub_once failed");
    check(has(pub.last_json, "\"applied\": 1") && errs.str().empty(), "bad json or stderr");
}

void test_pub_skip_bad_csv() {
    auto dir = tmp_dir("pub_bad_csv");
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv",
              "event_id,op,sku,from,to,qty\n"
              "E1,RECEIVE,SCOPE,,LAB_A,4\n"
              "E2,ISSUE,SCOPE,LAB_A,,9\n");

    SpyPublisher pub;
    std::ostringstream errs;
    int rc = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                           dir / "report.json", pub, errs);
    check(rc == 1 && pub.calls == 0, "must fail and not publish");
    check(has(errs.str(), "events.csv") && has(errs.str(), "line 3") && has(errs.str(), "E2"),
          "bad stderr: " + errs.str());
}

void test_pub_skip_bad_cfg() {
    auto dir = tmp_dir("pub_bad_cfg");
    write_all(dir / "config.json", "{\"max_stock\": 0}\n");
    write_all(dir / "events.csv", HEADER);

    SpyPublisher pub;
    std::ostringstream errs;
    int rc = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                           dir / "report.json", pub, errs);
    check(rc == 1 && pub.calls == 0 && has(errs.str(), "config.json"), "bad cfg not rejected");
}

void test_missing_csv() {
    auto dir = tmp_dir("missing_csv");
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");

    SpyPublisher pub;
    std::ostringstream errs;
    int rc = inventory::run_with_publisher(dir / "config.json", dir / "absent.csv",
                                           dir / "report.json", pub, errs);
    check(rc == 1 && pub.calls == 0 && has(errs.str(), "absent.csv"), "missing csv failed");
}

void test_missing_cfg() {
    auto dir = tmp_dir("missing_cfg");
    write_all(dir / "events.csv", HEADER);

    SpyPublisher pub;
    std::ostringstream errs;
    int rc = inventory::run_with_publisher(dir / "absent.json", dir / "events.csv",
                                           dir / "report.json", pub, errs);
    check(rc == 1 && pub.calls == 0 && has(errs.str(), "absent.json"), "missing cfg failed");
}

void test_pub_throws() {
    auto dir = tmp_dir("pub_throws");
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv",
              "event_id,op,sku,from,to,qty\n"
              "E1,RECEIVE,SCOPE,,LAB_A,4\n");

    BrokenPublisher pub;
    std::ostringstream errs;
    int rc = inventory::run_with_publisher(dir / "config.json", dir / "events.csv",
                                           dir / "report.json", pub, errs);
    check(rc == 1 && pub.calls == 1, "expected rc=1 and 1 call");
    check(has(errs.str(), "report.json") && has(errs.str(), "disk full"),
          "bad stderr: " + errs.str());
}

// file integration tests

void test_replace_report() {
    auto dir = tmp_dir("replace_report");
    std::string csv =
        "event_id,op,sku,from,to,qty\n"
        "E1,RECEIVE,SCOPE,,LAB_A,4\n";
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv", csv);
    write_all(dir / "report.json", "{\"applied\": 999}\n");

    std::ostringstream errs;
    int rc = inventory::run(dir / "config.json", dir / "events.csv", dir / "report.json", errs);
    check(rc == 0, "run failed: " + errs.str());
    check(read_all(dir / "report.json") == inventory::render_json(run_csv(csv, 10)),
          "report content mismatch");
    check(!has_tmp_files(dir), "leftover tmp file");
}

void test_new_report() {
    auto dir = tmp_dir("new_report");
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv",
              "event_id,op,sku,from,to,qty\n"
              "E1,RECEIVE,SCOPE,,LAB_A,4\n");

    std::ostringstream errs;
    int rc = inventory::run(dir / "config.json", dir / "events.csv", dir / "report.json", errs);
    check(rc == 0 && std::filesystem::exists(dir / "report.json") && !has_tmp_files(dir),
          "new report failed");
}

void test_last_line_err_keeps_old() {
    auto dir = tmp_dir("keep_old");
    std::string old = "{\n  \"applied\": 7,\n  \"note\": \"old\"\n}\n";
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv",
              "event_id,op,sku,from,to,qty\n"
              "E1,RECEIVE,SCOPE,,LAB_A,4\n"
              "E2,RECEIVE,SCOPE,,LAB_A,2\n"
              "E3,ISSUE,SCOPE,LAB_A,,99\n");
    write_all(dir / "report.json", old);

    std::ostringstream errs;
    int rc = inventory::run(dir / "config.json", dir / "events.csv", dir / "report.json", errs);
    check(rc == 1 && read_all(dir / "report.json") == old, "old report modified");
    check(has(errs.str(), "line 4") && !has_tmp_files(dir), "bad err or tmp left");
}

void test_bad_csv_no_report() {
    auto dir = tmp_dir("no_report");
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv",
              "event_id,op,sku,from,to,qty\n"
              "E1,ISSUE,SCOPE,LAB_A,,1\n");

    std::ostringstream errs;
    int rc = inventory::run(dir / "config.json", dir / "events.csv", dir / "report.json", errs);
    check(rc == 1 && !std::filesystem::exists(dir / "report.json") && !has_tmp_files(dir),
          "report created on failure");
}

void test_bad_report_path() {
    auto dir = tmp_dir("bad_report_path");
    write_all(dir / "config.json", "{\"max_stock\": 10}\n");
    write_all(dir / "events.csv",
              "event_id,op,sku,from,to,qty\n"
              "E1,RECEIVE,SCOPE,,LAB_A,4\n");

    std::ostringstream errs;
    int rc = inventory::run(dir / "config.json", dir / "events.csv",
                            dir / "no_such_dir" / "report.json", errs);
    check(rc == 1 && has(errs.str(), "report.json") && !has_tmp_files(dir),
          "bad report path not handled");
}

// bundled examples & scale

void test_example_events() {
    std::filesystem::path cfg = "examples/config.json";
    std::filesystem::path ev = "examples/events.csv";
    std::filesystem::path exp = "examples/expected.json";
    check(std::filesystem::exists(cfg) && std::filesystem::exists(ev) && std::filesystem::exists(exp),
          "run tests from repo root (examples/ not found)");

    auto dir = tmp_dir("example_events");
    std::ostringstream errs;
    int rc = inventory::run(cfg, ev, dir / "report.json", errs);
    check(rc == 0, "example run failed: " + errs.str());
    check(read_all(dir / "report.json") == read_all(exp), "differs from examples/expected.json");
}

void test_example_conflict() {
    std::filesystem::path cfg = "examples/config.json";
    std::filesystem::path ev = "examples/conflict.csv";
    check(std::filesystem::exists(cfg) && std::filesystem::exists(ev),
          "run tests from repo root (examples/ not found)");

    auto dir = tmp_dir("example_conflict");
    std::ostringstream errs;
    int rc = inventory::run(cfg, ev, dir / "report.json", errs);
    check(rc == 1 && has(errs.str(), "E02") && has(errs.str(), "line 4"),
          "bad conflict err: " + errs.str());
    check(!std::filesystem::exists(dir / "report.json"), "report should not exist");
}

void test_long_journal() {
    const int n = 20000;
    std::string csv = HEADER;
    for (int i = 0; i < n; ++i) {
        csv += "E" + std::to_string(i) + ",RECEIVE,SCOPE,,LAB" + std::to_string(i) + ",2\n";
    }
    auto r = run_csv(csv, 10);
    check(r.applied == static_cast<std::size_t>(n) && r.stock.size() == static_cast<std::size_t>(n) &&
              r.total_units == 2LL * n,
          "long journal counts wrong");
    for (std::size_t i = 1; i < r.stock.size(); ++i) {
        bool ok = r.stock[i - 1].warehouse < r.stock[i].warehouse ||
                  (r.stock[i - 1].warehouse == r.stock[i].warehouse &&
                   r.stock[i - 1].sku < r.stock[i].sku);
        check(ok, "not sorted at " + std::to_string(i));
    }
}

}  // namespace

int main() {
    struct Case {
        const char* name;
        void (*fn)();
    };
    const Case cases[] = {
        {"cfg_ws", test_cfg_ws},
        {"cfg_crlf", test_cfg_crlf},
        {"cfg_bounds", test_cfg_bounds},
        {"cfg_bad", test_cfg_bad},
        {"cfg_err_msg", test_cfg_err_msg},
        {"no_header", test_no_header},
        {"bad_header", test_bad_header},
        {"header_only", test_header_only},
        {"crlf_no_final_nl", test_crlf_no_final_nl},
        {"line_nums", test_line_nums},
        {"empty_line", test_empty_line},
        {"bad_rows", test_bad_rows},
        {"name_len_32", test_name_len_32},
        {"exact_limit", test_exact_limit},
        {"receive_over_limit", test_receive_over_limit},
        {"move_over_limit", test_move_over_limit},
        {"issue_over_bal", test_issue_over_bal},
        {"issue_unknown_wh", test_issue_unknown_wh},
        {"move_fail_atomic", test_move_fail_atomic},
        {"dup_once", test_dup_once},
        {"dup_after_state_change", test_dup_after_state_change},
        {"dup_multi", test_dup_multi},
        {"id_conflict", test_id_conflict},
        {"conflict_all_fields", test_conflict_all_fields},
        {"fmt_before_dup", test_fmt_before_dup},
        {"sort_multi_sku", test_sort_multi_sku},
        {"drop_zero_bal", test_drop_zero_bal},
        {"total_64bit", test_total_64bit},
        {"move_near_limit", test_move_near_limit},
        {"empty_json", test_empty_json},
        {"json_deterministic", test_json_deterministic},
        {"pub_once", test_pub_once},
        {"pub_skip_bad_csv", test_pub_skip_bad_csv},
        {"pub_skip_bad_cfg", test_pub_skip_bad_cfg},
        {"missing_csv", test_missing_csv},
        {"missing_cfg", test_missing_cfg},
        {"pub_throws", test_pub_throws},
        {"replace_report", test_replace_report},
        {"new_report", test_new_report},
        {"last_line_err_keeps_old", test_last_line_err_keeps_old},
        {"bad_csv_no_report", test_bad_csv_no_report},
        {"bad_report_path", test_bad_report_path},
        {"example_events", test_example_events},
        {"example_conflict", test_example_conflict},
        {"long_journal", test_long_journal},
    };

    int passed = 0;
    int failed = 0;
    for (const auto& tc : cases) {
        try {
            tc.fn();
            ++passed;
        } catch (const std::exception& e) {
            ++failed;
            std::cerr << "FAIL " << tc.name << ": " << e.what() << '\n';
        }
    }
    std::cerr << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}
