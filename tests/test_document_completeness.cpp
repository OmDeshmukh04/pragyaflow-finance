#include "rce/document_completeness.hpp"

#include <algorithm>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Acceptance for docsclaude.md U2A/U3A task 9. Expected members are written by
// hand from the fixture; SHA-256 vectors are the FIPS 180-4 examples.
namespace {
using namespace rce;
void require(bool yes, const std::string& why) {
    if (!yes) throw std::runtime_error("document completeness: " + why);
}
template<class Action> void rejects(Action action, const std::string& why) {
    bool rejected = false;
    try { action(); } catch (const std::invalid_argument&) { rejected = true; }
    require(rejected, why);
}
std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
const std::string western = "locale:western_dot";
std::string field_alt(const std::string& f) { return "field|" + enc(f) + "|" + western; }

struct Col { std::string id, header; std::vector<std::string> values; };
SourceProfileTable table(const std::string& id, const std::string& prefix, const std::vector<Col>& cols) {
    SourceProfileTable t;
    t.table_id = id;
    const auto rows = cols.front().values.size();
    for (std::size_t i = 0; i < rows; ++i) t.rows.push_back({prefix + std::to_string(i + 1), std::nullopt});
    for (const auto& c : cols) {
        SourceProfileField f{c.id, c.header, {}};
        for (std::size_t i = 0; i < rows; ++i) {
            const auto row = prefix + std::to_string(i + 1);
            f.cells.push_back({row, c.id + "-" + row, c.values.at(i), SourceCellStorage::text});
        }
        t.fields.push_back(std::move(f));
    }
    return t;
}
NativeSourceSnapshot fixture() {
    NativeSourceSnapshot s;
    s.sources = {{"erp-file", "sha256", std::string(64, 'b')}};
    s.tables = {
        {"erp-file", table("invoices", "i", {
            {"doc", "Invoice No", {"INV1", "INV1", "INV2", "INV2", "INV3"}},
            {"total", "col t", {"100.00", "100.00", "250.00", "250.00", "75.00"}},
            {"line", "col l", {"60.00", "40.00", "200.00", "50.00", "75.00"}},
            {"status", "Status", {"posted", "posted", "posted", "draft", "posted"}},
            {"ccy", "col c", {"INR", "INR", "INR", "INR", "INR"}}})},
        {"erp-file", table("dup", "k", {
            {"inv", "Invoice", {"1001", "1001", "1002"}},
            {"cust", "Customer", {"A", "B", "A"}},
            {"amt", "x", {"100.00", "100.00", "50.00"}},
            {"ccy", "y", {"INR", "INR", "INR"}}})},
    };
    return s;
}
TableInterpretationSpace space(const FinancialInterpretationResult& r, const std::string& id) {
    for (const auto& t : r.tables) if (t.table_id == id) return t;
    throw std::runtime_error("document completeness: missing table " + id);
}
TableInterpretationPlan plan(const std::string& t, const std::string& amount, const std::string& scope, const std::string& grain) {
    return {t, amount, "observed|" + enc("ccy"), scope, grain, "unresolved"};
}
DocumentGroup document(const SourceSnapshotIndex& index, const TableInterpretationSpace& s, const TableInterpretationPlan& p,
                       const std::string& key, const std::string& scope = "") {
    for (const auto& d : group_documents(index, s, p).documents)
        if (d.key_value == key && d.scope_value == scope) return d;
    throw std::runtime_error("document completeness: missing document " + key);
}
NativeSourceSnapshot with_cell(NativeSourceSnapshot s, std::size_t field, std::size_t row, const std::string& raw) {
    s.tables[0].table.fields[field].cells[row].raw = raw;
    return s;
}

void sha256_vectors() {
    require(sha256_hex("") == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", "empty message");
    require(sha256_hex("abc") == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad", "abc");
    require(sha256_hex("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq") ==
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1", "two-block message");
    require(sha256_hex(std::string(1000000, 'a')) == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0",
            "one million a");
}

void complete_and_tampered_claims(const NativeSourceSnapshot& s, const SourceSnapshotIndex& index, const TableInterpretationSpace& inv) {
    const auto p = plan("invoices", field_alt("line"), "unspecified", "key_lines|" + enc("doc"));
    const auto w = make_completeness_witness(index, inv, p, document(index, inv, p, "INV1"));
    require(w.table_id == "invoices" && w.source_id == "erp-file" && w.content_hash == std::string(64, 'b') &&
            w.key_field == "doc" && w.key_value == "INV1" && w.scope_field.empty() &&
            w.member_rows == std::vector<std::string>{"i1", "i2"} && w.population_digest.size() == 64, "witness contents");
    const auto ok = verify_completeness_witness(index, w);
    require(ok.verdict == CompletenessVerdict::complete && !ok.acceptance_authorized &&
            ok.rescanned_members == std::vector<std::string>{"i1", "i2"}, "full rescan agrees");
    auto bad = w; bad.member_rows = {"i1"};
    require(verify_completeness_witness(index, bad).verdict == CompletenessVerdict::omitted_member, "one omitted member detected");
    bad = w; bad.member_rows = {"i1", "i1", "i2"};
    require(verify_completeness_witness(index, bad).verdict == CompletenessVerdict::duplicate_member, "duplicate member detected");
    bad = w; bad.member_rows = {"i1", "i2", "i3"};
    require(verify_completeness_witness(index, bad).verdict == CompletenessVerdict::extra_member, "extra member detected");
    bad = w; bad.content_hash = std::string(64, 'c');
    require(verify_completeness_witness(index, bad).verdict == CompletenessVerdict::source_mismatch, "content hash bound");
    bad = w; bad.source_id = "other";
    require(verify_completeness_witness(index, bad).verdict == CompletenessVerdict::source_mismatch, "source bound");
    bad = w; bad.table_id = "nope";
    require(verify_completeness_witness(index, bad).verdict == CompletenessVerdict::source_mismatch, "table bound");

    const auto header = plan("invoices", field_alt("total"), "unspecified", "header_total|" + enc("doc") + "|" + enc("total"));
    const auto hw = make_completeness_witness(index, inv, header, document(index, inv, header, "INV1"));
    require(hw.member_rows == std::vector<std::string>{"i1", "i2"} &&
            verify_completeness_witness(index, hw).verdict == CompletenessVerdict::complete, "header-total document witness");
    rejects([&] { make_completeness_witness(index, inv, plan("invoices", field_alt("line"), "unspecified", "rows"),
                                            group_documents(index, inv, plan("invoices", field_alt("line"), "unspecified", "rows")).documents[0]); },
            "row grain has no document key");

    const auto grown_snapshot = with_cell(s, 0, 4, "INV1");
    const SourceSnapshotIndex grown(grown_snapshot);
    const auto g = verify_completeness_witness(grown, w);
    require(g.verdict == CompletenessVerdict::omitted_member &&
            g.rescanned_members == std::vector<std::string>{"i1", "i2", "i5"}, "a new member in the source is found by rescan");
    const auto rekeyed_snapshot = with_cell(s, 0, 2, "INV2b");
    const SourceSnapshotIndex rekeyed(rekeyed_snapshot);
    require(verify_completeness_witness(rekeyed, w).verdict == CompletenessVerdict::population_changed,
            "any change to membership-relevant cells invalidates the witness");
    const auto repriced_snapshot = with_cell(s, 2, 0, "61.00");
    const SourceSnapshotIndex repriced(repriced_snapshot);
    require(verify_completeness_witness(repriced, w).verdict == CompletenessVerdict::complete,
            "amount edits are not membership; source_money re-verifies amounts separately");

    auto partial = s; partial.tables[0].table.population_complete = false;
    const SourceSnapshotIndex incomplete(partial);
    const auto none = verify_completeness_witness(incomplete, w);
    require(none.verdict == CompletenessVerdict::incomplete_scan && none.reason == "source_population_incomplete" &&
            none.rescanned_members.empty(), "an incomplete scan never proves completeness");
    const auto weak = make_completeness_witness(incomplete, inv, p, document(index, inv, p, "INV1"));
    require(weak.member_rows.empty() && weak.population_digest.empty() &&
            verify_completeness_witness(index, weak).verdict != CompletenessVerdict::complete,
            "a witness made over an incomplete population never verifies");
    CompletenessLimits tight; tight.max_rows = 2;
    require(verify_completeness_witness(index, w, tight).reason == "scan_row_limit", "scan cap is incomplete, not complete");
    tight = {}; tight.max_digest_bytes = 8;
    require(verify_completeness_witness(index, w, tight).verdict == CompletenessVerdict::incomplete_scan, "digest cap");
}

void filters_and_scopes(const SourceSnapshotIndex& index, const TableInterpretationSpace& inv, const TableInterpretationSpace& dup) {
    const auto p = plan("invoices", field_alt("line"), "unspecified", "key_lines|" + enc("doc"));
    const auto inv2 = document(index, inv, p, "INV2");
    const std::vector<DocumentFilter> posted{{"status", "posted", "close-policy-v1"}};
    const auto fw = make_completeness_witness(index, inv, p, inv2, posted);
    require(fw.member_rows == std::vector<std::string>{"i3"} &&
            verify_completeness_witness(index, fw).verdict == CompletenessVerdict::complete, "trusted filter narrows the document");
    auto unfiltered = make_completeness_witness(index, inv, p, inv2);
    unfiltered.member_rows = {"i3"};
    require(verify_completeness_witness(index, unfiltered).verdict == CompletenessVerdict::omitted_member,
            "dropping the draft line without a declared filter is an omission");
    auto untrusted = fw; untrusted.filters[0].declared_by = " ";
    require(verify_completeness_witness(index, untrusted).verdict == CompletenessVerdict::untrusted_filter, "filter needs provenance");
    auto policy_changed = fw; policy_changed.filters[0].declared_by = "different-policy";
    require(verify_completeness_witness(index, policy_changed).verdict == CompletenessVerdict::population_changed,
            "filter declaration itself is bound into digest");
    CompletenessLimits caps; caps.max_scan_steps = 0;
    require(verify_completeness_witness(index, fw, caps).verdict == CompletenessVerdict::incomplete_scan, "work cap");
    caps = {}; caps.max_filters = 0;
    require(verify_completeness_witness(index, fw, caps).verdict == CompletenessVerdict::incomplete_scan, "filter cap");
    caps = {}; caps.max_witness_bytes = 1;
    require(verify_completeness_witness(index, fw, caps).verdict == CompletenessVerdict::incomplete_scan, "witness byte cap");
    rejects([&] { make_completeness_witness(index, inv, p, inv2, {{"nope", "x", "v1"}}); }, "unknown filter field");

    const auto scoped = plan("dup", field_alt("amt"), "field|" + enc("cust"), "key_lines|" + enc("inv"));
    const auto sw = make_completeness_witness(index, dup, scoped, document(index, dup, scoped, "1001", "A"));
    require(sw.scope_field == "cust" && sw.scope_value == "A" && sw.member_rows == std::vector<std::string>{"k1"} &&
            verify_completeness_witness(index, sw).verdict == CompletenessVerdict::complete, "scope-qualified document");
    auto merged = sw; merged.member_rows = {"k1", "k2"};
    require(verify_completeness_witness(index, merged).verdict == CompletenessVerdict::extra_member,
            "another customer's equal invoice number is not a member");
}


void adversarial_declarations(const SourceSnapshotIndex& index, const TableInterpretationSpace& inv) {
    const auto p = plan("invoices", field_alt("line"), "unspecified", "key_lines|" + enc("doc"));
    auto d = document(index, inv, p, "INV1");
    d.key_value = "ABSENT";
    const auto absent = make_completeness_witness(index, inv, p, d);
    require(verify_completeness_witness(index, absent).verdict != CompletenessVerdict::complete,
            "an absent key with no members is not a complete financial document");
    auto unknown = p; unknown.amount = "fabricated";
    rejects([&] { make_completeness_witness(index, inv, unknown, d); }, "unknown amount alternative rejected");
    d = document(index, inv, p, "INV1");
    d.scope_value = "scope-not-in-plan";
    rejects([&] { make_completeness_witness(index, inv, p, d); }, "unused scope declaration rejected");
}
void permutation(const NativeSourceSnapshot& s, const SourceSnapshotIndex& index, const TableInterpretationSpace& inv) {
    auto permuted = s;
    std::reverse(permuted.tables.begin(), permuted.tables.end());
    for (auto& t : permuted.tables) {
        std::reverse(t.table.rows.begin(), t.table.rows.end());
        std::reverse(t.table.fields.begin(), t.table.fields.end());
        for (auto& f : t.table.fields) std::reverse(f.cells.begin(), f.cells.end());
    }
    const SourceSnapshotIndex pi(permuted);
    const auto p = plan("invoices", field_alt("line"), "unspecified", "key_lines|" + enc("doc"));
    require(make_completeness_witness(pi, inv, p, document(index, inv, p, "INV1")) ==
            make_completeness_witness(index, inv, p, document(index, inv, p, "INV1")),
            "witness and digest are independent of input order");
}
}  // namespace

void test_document_completeness() {
    sha256_vectors();
    const auto s = fixture();
    const SourceSnapshotIndex index(s);
    const auto fi = propose_financial_interpretations(index);
    require(fi.complete, "interpretation space: " + fi.reason);
    const auto inv = space(fi, "invoices"), dup = space(fi, "dup");
    complete_and_tampered_claims(s, index, inv);
    filters_and_scopes(index, inv, dup);
    permutation(s, index, inv);
    adversarial_declarations(index, inv);
    std::cout << "document completeness: SHA-256 vectors, exact rescans, omitted/duplicate/extra members, trusted filters, "
                 "scopes, population changes, incomplete scans and permutations passed\n";
}
