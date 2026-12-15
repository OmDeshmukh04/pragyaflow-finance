#include "rce/document_completeness.hpp"

#include <algorithm>
#include <array>
#include <set>
#include <stdexcept>

namespace rce {
namespace {
constexpr std::array<std::uint32_t, 64> round_constants{
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};
std::uint32_t rotr(std::uint32_t x, unsigned n) { return (x >> n) | (x << (32U - n)); }
void compress(std::array<std::uint32_t, 8>& h, const unsigned char* block) {
    std::array<std::uint32_t, 64> w{};
    for (std::size_t i = 0; i < 16; ++i)
        w[i] = (static_cast<std::uint32_t>(block[4 * i]) << 24) | (static_cast<std::uint32_t>(block[4 * i + 1]) << 16) |
               (static_cast<std::uint32_t>(block[4 * i + 2]) << 8) | static_cast<std::uint32_t>(block[4 * i + 3]);
    for (std::size_t i = 16; i < 64; ++i) {
        const auto s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
        const auto s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    auto a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], k = h[7];
    for (std::size_t i = 0; i < 64; ++i) {
        const auto t1 = k + (rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25)) + ((e & f) ^ (~e & g)) + round_constants[i] + w[i];
        const auto t2 = (rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));
        k = g; g = f; f = e; e = d + t1; d = c; c = b; b = a; a = t1 + t2;
    }
    h[0] += a; h[1] += b; h[2] += c; h[3] += d; h[4] += e; h[5] += f; h[6] += g; h[7] += k;
}

std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
bool blank(std::string_view s) { return s.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos; }
[[noreturn]] void reject(const std::string& why) { throw std::invalid_argument("document completeness: " + why); }
bool usable(const SourceProfileCell* c) {
    return c && (c->storage == SourceCellStorage::text || c->storage == SourceCellStorage::number) && !blank(c->raw);
}
struct ScanLimit { std::string reason; };
struct ScanBudget {
    const CompletenessLimits& limits;
    std::size_t steps = 0, witness_bytes = 0;
    static void charge(std::size_t& used, std::size_t add, std::size_t cap, const char* reason) {
        if (used > cap || add > cap - used) throw ScanLimit{reason};
        used += add;
    }
    void step() { charge(steps, 1, limits.max_scan_steps, "scan_work_limit"); }
    void text(std::string_view s) { charge(witness_bytes, s.size(), limits.max_witness_bytes, "witness_byte_limit"); }
    void input(const CompletenessWitness& w) {
        if (w.filters.size() > limits.max_filters) throw ScanLimit{"filter_limit"};
        if (w.member_rows.size() > limits.max_rows) throw ScanLimit{"claimed_row_limit"};
        text(w.table_id); text(w.source_id); text(w.content_hash); text(w.key_field); text(w.key_value);
        text(w.scope_field); text(w.scope_value); text(w.population_digest);
        if (w.declared_scope) {
            text(w.declared_scope->table_id); text(w.declared_scope->entity);
            text(w.declared_scope->account); text(w.declared_scope->declared_by);
        }
        for (const auto& f : w.filters) { text(f.field_id); text(f.raw_value); text(f.declared_by); }
        for (const auto& row : w.member_rows) text(row);
    }
};

// Exact rescan of the frozen population; never trusts a DocumentGroup.
std::vector<std::string> rescan(const SourceSnapshotIndex& index, const CompletenessWitness& w, ScanBudget& budget) {
    std::vector<std::string> members;
    for (const auto& row : index.table(w.table_id)->rows) {
        budget.step();
        const auto* key = index.cell(w.table_id, w.key_field, row);
        if (!usable(key) || key->raw != w.key_value) continue;
        if (!w.scope_field.empty()) {
            budget.step();
            const auto* scope = index.cell(w.table_id, w.scope_field, row);
            if (!usable(scope) || scope->raw != w.scope_value) continue;
        }
        bool kept = true;
        for (const auto& f : w.filters) {
            budget.step();
            const auto* c = index.cell(w.table_id, f.field_id, row);
            if (!usable(c) || c->raw != f.raw_value) { kept = false; break; }
        }
        if (kept) { budget.text(row); members.push_back(row); }
    }
    return members;
}

std::string population_digest(const SourceSnapshotIndex& index, const CompletenessWitness& w, ScanBudget& budget) {
    const auto& t = *index.table(w.table_id);
    std::string out;
    const auto append = [&](std::string_view s) {
        if (out.size() > budget.limits.max_digest_bytes || s.size() > budget.limits.max_digest_bytes - out.size())
            throw ScanLimit{"digest_byte_limit"};
        out.append(s);
    };
    const auto atom = [&](std::string_view s) { append(std::to_string(s.size())); append(":"); append(s); };
    append("rce-completeness-digest-v2");
    atom(w.table_id); atom(w.source_id); atom(w.content_hash);
    atom(w.key_field); atom(w.key_value); atom(w.scope_field); atom(w.scope_value);
    append(w.declared_scope ? "declared" : "no-declared-scope");
    if (w.declared_scope) {
        atom(w.declared_scope->table_id); atom(w.declared_scope->entity);
        atom(w.declared_scope->account); atom(w.declared_scope->declared_by);
    }
    std::vector<const DocumentFilter*> filters;
    for (const auto& f : w.filters) filters.push_back(&f);
    std::sort(filters.begin(), filters.end(), [](const auto* a, const auto* b) {
        return std::tie(a->field_id, a->raw_value, a->declared_by) < std::tie(b->field_id, b->raw_value, b->declared_by);
    });
    append("filters"); atom(std::to_string(filters.size()));
    for (const auto* f : filters) { atom(f->field_id); atom(f->raw_value); atom(f->declared_by); }
    append("rows"); atom(std::to_string(t.rows.size()));
    for (const auto& row : t.rows) { budget.step(); atom(row); }
    std::set<std::string> fields{w.key_field};
    if (!w.scope_field.empty()) fields.insert(w.scope_field);
    for (const auto& f : w.filters) fields.insert(f.field_id);
    for (const auto& field : fields) {
        append("field"); atom(field);
        for (const auto& row : t.rows) {
            budget.step();
            if (const auto* c = index.cell(w.table_id, field, row)) {
                append("cell"); atom(row); atom(c->cell_id);
                atom(std::to_string(static_cast<int>(c->storage))); atom(c->raw);
            }
        }
    }
    return sha256_hex(out);
}

bool fields_exist(const SourceSnapshotIndex::Table& t, const CompletenessWitness& w) {
    if (!t.fields.contains(w.key_field)) return false;
    if (!w.scope_field.empty() && !t.fields.contains(w.scope_field)) return false;
    return std::all_of(w.filters.begin(), w.filters.end(), [&](const DocumentFilter& f) { return t.fields.contains(f.field_id); });
}
}  // namespace

std::string sha256_hex(std::string_view data) {
    std::array<std::uint32_t, 8> h{0x6a09e667U, 0xbb67ae85U, 0x3c6ef372U, 0xa54ff53aU,
                                   0x510e527fU, 0x9b05688cU, 0x1f83d9abU, 0x5be0cd19U};
    const auto* bytes = reinterpret_cast<const unsigned char*>(data.data());
    const auto full = data.size() / 64;
    for (std::size_t i = 0; i < full; ++i) compress(h, bytes + 64 * i);
    std::array<unsigned char, 128> tail{};
    const auto rest = data.size() % 64;
    if (rest != 0) std::copy(bytes + 64 * full, bytes + data.size(), tail.begin());
    tail[rest] = 0x80;
    const std::size_t blocks = rest < 56 ? 1 : 2;
    const auto bits = static_cast<std::uint64_t>(data.size()) * 8U;
    for (std::size_t i = 0; i < 8; ++i)
        tail[blocks * 64 - 1 - i] = static_cast<unsigned char>((bits >> (8 * i)) & 0xffU);
    for (std::size_t i = 0; i < blocks; ++i) compress(h, tail.data() + 64 * i);
    static const char* digits = "0123456789abcdef";
    std::string hex;
    for (const auto word : h)
        for (int shift = 28; shift >= 0; shift -= 4) hex.push_back(digits[(word >> shift) & 0xfU]);
    return hex;
}

CompletenessWitness make_completeness_witness(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                                              const TableInterpretationPlan& plan, const DocumentGroup& document,
                                              const std::vector<DocumentFilter>& filters, const CompletenessLimits& limits) {
    validate_table_interpretation_plan(space, plan);
    const auto grain = std::find_if(space.grains.begin(), space.grains.end(), [&](const auto& g) { return g.id == plan.grain; });
    const auto scope = std::find_if(space.scopes.begin(), space.scopes.end(), [&](const auto& s) { return s.id == plan.scope; });
    if (grain->kind == GrainModelKind::rows) reject("row grain has no document key to witness");
    const auto* entry = index.table(space.table_id);
    if (!entry) reject("unknown table");
    if (blank(document.key_value)) reject("blank document key");
    if (scope->kind == ScopeModelKind::declared) {
        if (!entry->scope || document.scope_value != enc(entry->scope->entity) + enc(entry->scope->account))
            reject("document declared scope differs from snapshot");
    } else if (scope->kind == ScopeModelKind::unspecified && !document.scope_value.empty()) {
        reject("document supplies scope under an unspecified scope plan");
    } else if (scope->kind == ScopeModelKind::field && blank(document.scope_value)) {
        reject("blank document scope");
    }
    CompletenessWitness w;
    w.table_id = space.table_id;
    w.source_id = entry->source->source_id;
    w.content_hash = entry->source->content_hash;
    w.key_field = grain->key_field;
    w.key_value = document.key_value;
    if (scope->kind == ScopeModelKind::field) { w.scope_field = scope->field; w.scope_value = document.scope_value; }
    if (scope->kind == ScopeModelKind::declared) w.declared_scope = *entry->scope;
    if (filters.size() > limits.max_filters) return w;
    // Bound copying untrusted filter text before storing it in a witness.
    std::size_t filter_bytes = 0;
    try {
        for (const auto& f : filters) {
            for (const auto* text : {&f.field_id, &f.raw_value, &f.declared_by})
                ScanBudget::charge(filter_bytes, text->size(), limits.max_witness_bytes, "witness_byte_limit");
        }
    } catch (const ScanLimit&) { return w; }
    w.filters = filters;
    if (!fields_exist(*entry, w)) reject("witness names a field absent from the table");
    if (!entry->table->table.population_complete || entry->rows.size() > limits.max_rows) return w;
    try {
        ScanBudget budget{limits}; budget.input(w);
        w.population_digest = population_digest(index, w, budget);
        w.member_rows = rescan(index, w, budget);
    } catch (const ScanLimit&) {
        w.member_rows.clear(); w.population_digest.clear();
    }
    return w;
}

CompletenessResult verify_completeness_witness(const SourceSnapshotIndex& index, const CompletenessWitness& w,
                                               const CompletenessLimits& limits) {
    CompletenessResult r;
    const auto result = [&](CompletenessVerdict v, std::string why) {
        r.verdict = v; r.reason = std::move(why);
        return r;
    };
    const auto* entry = index.table(w.table_id);
    if (w.version != 2) return result(CompletenessVerdict::source_mismatch, "unsupported_witness_version");
    if (!entry || entry->source->source_id != w.source_id || entry->source->content_hash != w.content_hash)
        return result(CompletenessVerdict::source_mismatch, "source_identity_differs");
    try {
        ScanBudget budget{limits}; budget.input(w);
        if (!fields_exist(*entry, w)) return result(CompletenessVerdict::source_mismatch, "unknown_witness_field");
        if (blank(w.key_value) || (!w.scope_field.empty() && blank(w.scope_value)) ||
            (w.scope_field.empty() && !w.scope_value.empty()) || (w.declared_scope && !w.scope_field.empty()))
            return result(CompletenessVerdict::source_mismatch, "invalid_witness_scope_or_key");
        if (w.declared_scope && (!entry->scope || *w.declared_scope != *entry->scope))
            return result(CompletenessVerdict::source_mismatch, "declared_scope_differs");
        if (!entry->table->table.population_complete) return result(CompletenessVerdict::incomplete_scan, "source_population_incomplete");
        if (entry->rows.size() > limits.max_rows) return result(CompletenessVerdict::incomplete_scan, "scan_row_limit");
        for (const auto& f : w.filters)
            if (blank(f.declared_by)) return result(CompletenessVerdict::untrusted_filter, "filter_without_provenance");
        const auto digest = population_digest(index, w, budget);
        const std::set<std::string> claimed(w.member_rows.begin(), w.member_rows.end());
        if (claimed.size() != w.member_rows.size()) return result(CompletenessVerdict::duplicate_member, "claimed_row_repeated");
        r.rescanned_members = rescan(index, w, budget);
        const std::set<std::string> expected(r.rescanned_members.begin(), r.rescanned_members.end());
        for (const auto& row : claimed)
            if (!expected.contains(row)) return result(CompletenessVerdict::extra_member, "claimed_row_not_in_document");
        for (const auto& row : expected)
            if (!claimed.contains(row)) return result(CompletenessVerdict::omitted_member, "document_row_missing_from_claim");
        if (expected.empty()) return result(CompletenessVerdict::empty_document, "no_document_members");
        if (digest != w.population_digest) return result(CompletenessVerdict::population_changed, "membership_population_digest_differs");
        return result(CompletenessVerdict::complete, "");
    } catch (const ScanLimit& e) {
        r.rescanned_members.clear();
        return result(CompletenessVerdict::incomplete_scan, e.reason);
    }
}

} // namespace rce
