#include "inventory.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <fstream>
#include <istream>
#include <ostream>
#include <stdexcept>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace inventory {
namespace {

constexpr std::int64_t MAX_LIMIT = 1000000000;
constexpr std::size_t MAX_NAME_LEN = 32;
constexpr const char* HEADER = "event_id,op,sku,from,to,qty";

bool is_space(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool is_digit(char c) {
    return c >= '0' && c <= '9';
}

bool valid_name(const std::string& s) {
    if (s.empty() || s.size() > MAX_NAME_LEN) {
        return false;
    }
    for (char c : s) {
        if (!((c >= 'A' && c <= 'Z') || is_digit(c) || c == '_')) {
            return false;
        }
    }
    return true;
}

bool parse_amount(const std::string& s, std::int64_t& out) {
    if (s.empty() || s.size() > 10) {
        return false;
    }
    if (s[0] == '0' && s.size() > 1) {
        return false;
    }
    std::int64_t val = 0;
    for (char c : s) {
        if (!is_digit(c)) {
            return false;
        }
        val = val * 10 + (c - '0');
    }
    if (val < 1 || val > MAX_LIMIT) {
        return false;
    }
    out = val;
    return true;
}

std::string line_err(std::size_t line, const std::string& msg) {
    return "line " + std::to_string(line) + ": " + msg;
}

std::string pair_key(const std::string& wh, const std::string& sku) {
    return wh + '\n' + sku;
}

struct Row {
    std::string id;
    std::string op;
    std::string sku;
    std::string from;
    std::string to;
    std::int64_t qty = 0;
};

bool split_csv(const std::string& line, std::string fields[6]) {
    for (int i = 0; i < 6; ++i) {
        fields[i].clear();
    }
    int idx = 0;
    for (char c : line) {
        if (c == ',') {
            ++idx;
            if (idx >= 6) {
                return false;
            }
        } else {
            fields[idx].push_back(c);
        }
    }
    return idx == 5;
}

Row parse_row(const std::string& line, std::size_t line_no) {
    std::string fields[6];
    if (!split_csv(line, fields)) {
        throw std::runtime_error(line_err(line_no, "expected 6 fields"));
    }

    Row row;
    row.id = fields[0];
    row.op = fields[1];
    row.sku = fields[2];
    row.from = fields[3];
    row.to = fields[4];

    if (!valid_name(row.id)) {
        throw std::runtime_error(line_err(line_no, "bad event_id"));
    }
    if (row.op != "RECEIVE" && row.op != "MOVE" && row.op != "ISSUE") {
        throw std::runtime_error(line_err(line_no, "bad op \"" + row.op + "\""));
    }
    if (!valid_name(row.sku)) {
        throw std::runtime_error(line_err(line_no, "bad sku"));
    }

    if (row.op == "RECEIVE") {
        if (!row.from.empty()) {
            throw std::runtime_error(line_err(line_no, "RECEIVE must have empty from"));
        }
        if (!valid_name(row.to)) {
            throw std::runtime_error(line_err(line_no, "RECEIVE needs valid to"));
        }
    } else if (row.op == "ISSUE") {
        if (!valid_name(row.from)) {
            throw std::runtime_error(line_err(line_no, "ISSUE needs valid from"));
        }
        if (!row.to.empty()) {
            throw std::runtime_error(line_err(line_no, "ISSUE must have empty to"));
        }
    } else {
        if (!valid_name(row.from) || !valid_name(row.to)) {
            throw std::runtime_error(line_err(line_no, "MOVE needs valid from and to"));
        }
        if (row.from == row.to) {
            throw std::runtime_error(line_err(line_no, "MOVE from == to (\"" + row.from + "\")"));
        }
    }

    if (!parse_amount(fields[5], row.qty)) {
        throw std::runtime_error(line_err(line_no, "bad qty \"" + fields[5] + "\""));
    }
    return row;
}

bool same_payload(const Row& a, const Row& b) {
    return a.op == b.op && a.sku == b.sku && a.from == b.from && a.to == b.to && a.qty == b.qty;
}

std::int64_t get_balance(const std::unordered_map<std::string, StockEntry>& balances,
                         const std::string& wh, const std::string& sku) {
    auto it = balances.find(pair_key(wh, sku));
    return it == balances.end() ? 0 : it->second.qty;
}

void set_balance(std::unordered_map<std::string, StockEntry>& balances,
                 const std::string& wh, const std::string& sku, std::int64_t qty) {
    auto& entry = balances[pair_key(wh, sku)];
    if (entry.warehouse.empty()) {
        entry.warehouse = wh;
        entry.sku = sku;
    }
    entry.qty = qty;
}

void apply_row(std::unordered_map<std::string, StockEntry>& balances,
               const Row& row, std::int64_t max_stock, std::size_t line_no) {
    if (row.op == "RECEIVE") {
        std::int64_t after = get_balance(balances, row.to, row.sku) + row.qty;
        if (after > max_stock) {
            throw std::runtime_error(line_err(
                line_no, "event " + row.id + ": " + row.to + "/" + row.sku + " would be " +
                             std::to_string(after) + ", limit " + std::to_string(max_stock)));
        }
        set_balance(balances, row.to, row.sku, after);
        return;
    }

    if (row.op == "ISSUE") {
        std::int64_t have = get_balance(balances, row.from, row.sku);
        if (have < row.qty) {
            throw std::runtime_error(line_err(
                line_no, "event " + row.id + ": " + row.from + "/" + row.sku + " has " +
                             std::to_string(have) + ", need " + std::to_string(row.qty)));
        }
        set_balance(balances, row.from, row.sku, have - row.qty);
        return;
    }

    std::int64_t have = get_balance(balances, row.from, row.sku);
    std::int64_t after = get_balance(balances, row.to, row.sku) + row.qty;
    if (have < row.qty) {
        throw std::runtime_error(line_err(
            line_no, "event " + row.id + ": " + row.from + "/" + row.sku + " has " +
                         std::to_string(have) + ", need " + std::to_string(row.qty)));
    }
    if (after > max_stock) {
        throw std::runtime_error(line_err(
            line_no, "event " + row.id + ": " + row.to + "/" + row.sku + " would be " +
                         std::to_string(after) + ", limit " + std::to_string(max_stock)));
    }
    set_balance(balances, row.from, row.sku, have - row.qty);
    set_balance(balances, row.to, row.sku, after);
}

class FilePublisher : public ReportPublisher {
public:
    void publish(const std::filesystem::path& dest, std::string_view json) override {
        std::filesystem::path tmp = pick_tmp_name(dest);

        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            throw std::runtime_error("cannot create temp file " + tmp.string());
        }
        out.write(json.data(), static_cast<std::streamsize>(json.size()));
        out.close();
        if (!out) {
            cleanup(tmp);
            throw std::runtime_error("write failed for " + tmp.string());
        }

        std::error_code ec;
        std::filesystem::rename(tmp, dest, ec);
        if (ec) {
            cleanup(tmp);
            throw std::runtime_error("rename failed: " + ec.message());
        }
    }

private:
    static std::filesystem::path pick_tmp_name(const std::filesystem::path& dest) {
        for (int i = 0; i < 100; ++i) {
            std::filesystem::path candidate = dest;
            candidate += ".tmp" + std::to_string(i);
            std::error_code ec;
            if (!std::filesystem::exists(candidate, ec)) {
                return candidate;
            }
        }
        throw std::runtime_error("no free temp name near " + dest.string());
    }

    static void cleanup(const std::filesystem::path& tmp) {
        std::error_code ec;
        std::filesystem::remove(tmp, ec);
    }
};

}  // namespace

Config read_config(std::istream& input) {
    std::string text;
    char c = 0;
    while (input.get(c)) {
        text.push_back(c);
    }
    if (input.bad()) {
        throw std::runtime_error("cannot read config");
    }

    std::size_t i = 0;
    std::size_t n = text.size();
    auto skip_ws = [&]() {
        while (i < n && is_space(text[i])) {
            ++i;
        }
    };

    skip_ws();
    if (i == n || text[i] != '{') {
        throw std::runtime_error("expected '{'");
    }
    ++i;

    skip_ws();
    const std::string field = "\"max_stock\"";
    if (text.compare(i, field.size(), field) != 0) {
        throw std::runtime_error("expected \"max_stock\"");
    }
    i += field.size();

    skip_ws();
    if (i == n || text[i] != ':') {
        throw std::runtime_error("expected ':' after max_stock");
    }
    ++i;

    skip_ws();
    std::size_t start = i;
    while (i < n && is_digit(text[i])) {
        ++i;
    }
    std::string digits = text.substr(start, i - start);

    Config cfg{0};
    if (!parse_amount(digits, cfg.max_stock)) {
        throw std::runtime_error("bad max_stock \"" + digits + "\"");
    }

    skip_ws();
    if (i == n || text[i] != '}') {
        throw std::runtime_error("expected '}' after max_stock");
    }
    ++i;

    skip_ws();
    if (i != n) {
        throw std::runtime_error("trailing data after '}'");
    }
    return cfg;
}

Report replay(std::istream& csv, const Config& config) {
    std::unordered_map<std::string, StockEntry> balances;
    std::unordered_map<std::string, Row> seen;
    Report report;

    std::string line;
    if (!std::getline(csv, line)) {
        throw std::runtime_error(line_err(1, "missing header"));
    }
    if (!line.empty() && line.back() == '\r') {
        line.pop_back();
    }
    if (line != HEADER) {
        throw std::runtime_error(line_err(1, std::string("expected header \"") + HEADER + "\""));
    }

    std::size_t line_no = 1;
    while (std::getline(csv, line)) {
        ++line_no;
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        if (line.empty()) {
            throw std::runtime_error(line_err(line_no, "empty line"));
        }

        Row row = parse_row(line, line_no);

        auto it = seen.find(row.id);
        if (it != seen.end()) {
            if (!same_payload(it->second, row)) {
                throw std::runtime_error(line_err(line_no, "event " + row.id + " conflict"));
            }
            ++report.duplicates;
            continue;
        }

        apply_row(balances, row, config.max_stock, line_no);
        seen.emplace(row.id, row);
        ++report.applied;
    }
    if (csv.bad()) {
        throw std::runtime_error(line_err(line_no, "read error"));
    }

    report.stock.reserve(balances.size());
    for (const auto& [key, entry] : balances) {
        if (entry.qty > 0) {
            report.stock.push_back(entry);
            report.total_units += entry.qty;
        }
    }

    std::sort(report.stock.begin(), report.stock.end(),
              [](const StockEntry& a, const StockEntry& b) {
                  if (a.warehouse != b.warehouse) {
                      return a.warehouse < b.warehouse;
                  }
                  return a.sku < b.sku;
              });
    return report;
}

std::string render_json(const Report& report) {
    std::string out;
    out += "{\n";
    out += "  \"applied\": " + std::to_string(report.applied) + ",\n";
    out += "  \"duplicates\": " + std::to_string(report.duplicates) + ",\n";
    out += "  \"total_units\": " + std::to_string(report.total_units) + ",\n";
    if (report.stock.empty()) {
        out += "  \"stock\": []\n";
    } else {
        out += "  \"stock\": [\n";
        for (std::size_t i = 0; i < report.stock.size(); ++i) {
            const auto& e = report.stock[i];
            out += "    {\"warehouse\": \"" + e.warehouse + "\", \"sku\": \"" + e.sku +
                   "\", \"qty\": " + std::to_string(e.qty) + "}";
            out += (i + 1 == report.stock.size()) ? "\n" : ",\n";
        }
        out += "  ]\n";
    }
    out += "}\n";
    return out;
}

int run_with_publisher(const std::filesystem::path& config_path,
                       const std::filesystem::path& events_path,
                       const std::filesystem::path& report_path,
                       ReportPublisher& publisher,
                       std::ostream& errors) {
    Config cfg{0};
    {
        std::ifstream f(config_path, std::ios::binary);
        if (!f) {
            errors << "inventory: " << config_path.string() << ": cannot open file\n";
            return 1;
        }
        try {
            cfg = read_config(f);
        } catch (const std::exception& e) {
            errors << "inventory: " << config_path.string() << ": " << e.what() << '\n';
            return 1;
        }
    }

    Report report;
    {
        std::ifstream f(events_path, std::ios::binary);
        if (!f) {
            errors << "inventory: " << events_path.string() << ": cannot open file\n";
            return 1;
        }
        try {
            report = replay(f, cfg);
        } catch (const std::exception& e) {
            errors << "inventory: " << events_path.string() << ": " << e.what() << '\n';
            return 1;
        }
    }

    try {
        publisher.publish(report_path, render_json(report));
    } catch (const std::exception& e) {
        errors << "inventory: " << report_path.string() << ": " << e.what() << '\n';
        return 1;
    }
    return 0;
}

int run(const std::filesystem::path& config_path,
        const std::filesystem::path& events_path,
        const std::filesystem::path& report_path,
        std::ostream& errors) {
    FilePublisher pub;
    return run_with_publisher(config_path, events_path, report_path, pub, errors);
}

}  // namespace inventory
