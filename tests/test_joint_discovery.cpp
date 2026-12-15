#include "rce/joint_discovery.hpp"
#include <stdexcept>
#include <string>

namespace {
void require(bool value) { if (!value) throw std::runtime_error("direct discovery acceptance failed"); }
rce::NativeSourceSnapshot fixture(unsigned code) {
    rce::NativeSourceSnapshot s;
    for (const auto* side : {"left", "right"}) {
        s.sources.push_back({side, "sha256", std::string(64, side[0] == 'l' ? 'a' : 'b')});
        rce::NativeSourceTable source;
        source.source_id = side;
        auto& t = source.table; t.table_id = std::string(side) + ":1";
        t.fields = {{"A", "reference", {}}, {"B", "amount", {}}, {"C", "currency", {}}};
        for (unsigned i = 0; i < 2; ++i) {
            const auto value = code % 3; code /= 3;
            const auto row = std::to_string(i + 2);
            t.rows.push_back({row, {}});
            t.fields[0].cells.push_back({row, "A" + row, value == 1 ? "B" : "A", rce::SourceCellStorage::text});
            t.fields[1].cells.push_back({row, "B" + row, value == 2 ? "20.00" : "10.00", rce::SourceCellStorage::text});
            t.fields[2].cells.push_back({row, "C" + row, "USD", rce::SourceCellStorage::text});
        }
        s.tables.push_back(std::move(source));
    }
    return s;
}
}
void test_joint_discovery() {
    // All 81 populations of two records per side under three ref/amount patterns.
    // Expected relationships are independently derived from original cells.
    for (unsigned code = 0; code < 81; ++code) {
        auto s = fixture(code);
        const auto result = rce::discover_reconciliation(s);
        require(result.complete && result.rows.size() == 4);
        std::size_t expected = 0, ambiguous = 0, differences = 0;
        const auto& l = s.tables[0].table; const auto& r = s.tables[1].table;
        for (std::size_t i = 0; i < 2; ++i) for (std::size_t j = 0; j < 2; ++j) {
            if (l.fields[0].cells[i].raw != r.fields[0].cells[j].raw) continue;
            ++expected;
            const bool duplicate = l.fields[0].cells[0].raw == l.fields[0].cells[1].raw ||
                r.fields[0].cells[0].raw == r.fields[0].cells[1].raw;
            if (duplicate) ++ambiguous;
            else if (l.fields[1].cells[i].raw != r.fields[1].cells[j].raw) ++differences;
        }
        require(result.groups.size() == expected);
        std::size_t actual_ambiguous = 0, actual_differences = 0;
        for (const auto& g : result.groups) {
            require(g.status != "supported_balanced");
            actual_ambiguous += g.status == "ambiguous" ? 1U : 0U;
            actual_differences += g.status == "amount_difference" ? 1U : 0U;
        }
        require(actual_ambiguous == ambiguous && actual_differences == differences);
        s.tables[0].table.population_complete = false;
        const auto incomplete = rce::discover_reconciliation(s);
        require(!incomplete.complete && incomplete.groups.empty() && incomplete.rows.empty());
    }
}
#ifdef RCE_DISCOVERY_STANDALONE
int main() { test_joint_discovery(); }
#endif
