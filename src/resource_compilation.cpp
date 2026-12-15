#include "rce/resource_compilation.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>

namespace rce {
namespace {
std::string enc(const std::string& s) { return std::to_string(s.size()) + ":" + s; }
bool blank(std::string_view s) { return s.find_first_not_of(" \t\r\n\f\v") == std::string_view::npos; }
[[noreturn]] void reject(const std::string& why) { throw std::invalid_argument("resource compilation: " + why); }

CompiledDocumentStatus document_status(BindingStatus s) {
    switch (s) {
    case BindingStatus::bound: return CompiledDocumentStatus::compiled;
    case BindingStatus::unresolved: return CompiledDocumentStatus::unresolved;
    case BindingStatus::invalid: return CompiledDocumentStatus::invalid;
    case BindingStatus::incomplete: break;
    }
    return CompiledDocumentStatus::incomplete;
}
CompiledDocumentStatus document_status(SourceAmountStatus s) {
    switch (s) {
    case SourceAmountStatus::exact: return CompiledDocumentStatus::compiled;
    case SourceAmountStatus::unresolved: return CompiledDocumentStatus::unresolved;
    case SourceAmountStatus::invalid: return CompiledDocumentStatus::invalid;
    case SourceAmountStatus::incomplete: break;
    }
    return CompiledDocumentStatus::incomplete;
}

struct Builder {
    const SourceSnapshotIndex& index;
    std::map<std::string, SourceObservation> observations;
    std::map<std::string, CapacityPool> pools;
    std::map<std::string, FinancialResource> resources;

    // Physical observation for a present cell; nullopt for an absent position.
    std::optional<std::string> observe(const SourceCellRef& ref) {
        if (ref.cell_id.empty()) return std::nullopt;
        const auto* entry = index.table(ref.table_id);
        const auto* cell = index.cell(ref.table_id, ref.field_id, ref.row_id);
        if (!entry || !cell) return std::nullopt;
        const auto id = "obs|" + entry->source->content_hash + "|" + enc(ref.table_id) + enc(ref.field_id) +
                        enc(ref.row_id) + enc(ref.cell_id);
        observations.emplace(id, SourceObservation{id, entry->source->source_id, ref.table_id, ref.row_id, ref.field_id, cell->raw});
        return id;
    }
};

struct RowPool {
    std::string pool_id;
    ResourceDirection direction = ResourceDirection::positive;
    std::int64_t capacity = 0;
};
// Capacity magnitude of a signed exact amount; int64 minimum has no int64 magnitude.
std::optional<std::int64_t> magnitude(std::int64_t units) {
    if (units == std::numeric_limits<std::int64_t>::min()) return std::nullopt;
    return units < 0 ? -units : units;
}

std::string scope_string(const SourceSnapshotIndex& index, const TableInterpretationSpace& space, const ScopeModel& scope,
                         const DocumentGroup& d, bool rows_grain, bool& missing) {
    missing = false;
    if (scope.kind == ScopeModelKind::declared) {
        const auto* entry = index.table(space.table_id);
        if (!entry || !entry->scope || blank(entry->scope->entity) || blank(entry->scope->account)) { missing = true; return {}; }
        return "declared|" + enc(entry->scope->entity) + enc(entry->scope->account);
    }
    if (scope.kind == ScopeModelKind::field) {
        if (!rows_grain) return "observed|" + enc(d.scope_value);
        const auto* c = index.cell(space.table_id, scope.field, d.rows.front());
        if (!c || blank(c->raw) || (c->storage != SourceCellStorage::text && c->storage != SourceCellStorage::number)) {
            missing = true;
            return {};
        }
        return "observed|" + enc(c->raw);
    }
    return "unspecified|" + enc(space.table_id);
}

template<class T> std::vector<T> values(std::map<std::string, T>& m) {
    std::vector<T> out;
    for (auto& [id, v] : m) out.push_back(std::move(v));
    return out;
}
}  // namespace

ResourceCompilationResult compile_table_resources(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                                                  const TableInterpretationPlan& plan, const ResourceCompilationOptions& options) {
    if (blank(options.economic_role) || blank(options.declared_by)) reject("economic role and its provenance are required");
    if(options.capacity_scale&&*options.capacity_scale>8)reject("capacity scale must be 0..8");
    const auto grouping = group_documents(index, space, plan, options.grouping);  // validates the plan
    ResourceCompilationResult out;
    if (grouping.status != BindingStatus::bound) {
        out.status = grouping.status;
        out.reason = grouping.reason;
        return out;
    }
    out.ungrouped_rows = grouping.ungrouped_rows;
    const auto& scope = *std::find_if(space.scopes.begin(), space.scopes.end(), [&](const auto& s) { return s.id == plan.scope; });
    const auto& grain = *std::find_if(space.grains.begin(), space.grains.end(), [&](const auto& g) { return g.id == plan.grain; });
    const auto& currency = *std::find_if(space.currencies.begin(), space.currencies.end(), [&](const auto& c) { return c.id == plan.currency; });
    Builder b{index, {}, {}, {}};
    const auto evaluate=[&](const SourceAmountExpression& expression) {
        if(!options.capacity_scale)return evaluate_source_amount(index,expression,options.amount_limits);
        auto scaled=expression;scaled.scale=*options.capacity_scale;
        return evaluate_source_amount(index,scaled,options.amount_limits);
    };

    // Pool for one row's exact amount; returns nullopt for zero, and records
    // origins (nonzero present cells) and supporting cells (blank/zero/currency).
    const auto row_pool = [&](const SourceAmountResult& r, const std::string& row, const std::string& pool_scope,
                              std::vector<std::string>& supporting, std::string& failure) -> std::optional<RowPool> {
        std::vector<std::string> origins;
        for (const auto& t : r.terms) {
            if (const auto id = b.observe(t.cell)) (t.present && t.parsed_units != 0 ? origins : supporting).push_back(*id);
            if (t.currency_cell)
                if (const auto id = b.observe(*t.currency_cell)) supporting.push_back(*id);
        }
        if (r.amount->units == 0) return std::nullopt;
        const auto m = magnitude(r.amount->units);
        if (!m) { failure = "capacity_overflow"; return std::nullopt; }
        RowPool p{"pool|" + enc(space.table_id) + "|row|" + enc(row),
                  r.amount->units < 0 ? ResourceDirection::negative : ResourceDirection::positive, *m};
        b.pools.emplace(p.pool_id, CapacityPool{p.pool_id, pool_scope, options.economic_role,
                        {p.capacity, r.amount->currency, r.amount->scale}, p.direction, origins});
        return p;
    };

    for (const auto& d : grouping.documents) {
        CompiledDocument cd;
        cd.document_id = d.document_id;
        bool missing_scope = false;
        cd.scope = scope_string(index, space, scope, d, grain.kind == GrainModelKind::rows, missing_scope);
        const auto finish = [&](CompiledDocumentStatus s, std::string why) {
            cd.status = s; cd.reason = std::move(why);
            std::sort(cd.supporting_observations.begin(), cd.supporting_observations.end());
            cd.supporting_observations.erase(std::unique(cd.supporting_observations.begin(), cd.supporting_observations.end()),
                                             cd.supporting_observations.end());
            out.documents.push_back(std::move(cd));
        };
        if (d.amount.status != BindingStatus::bound) { finish(document_status(d.amount.status), d.amount.reason); continue; }
        if (missing_scope) { finish(CompiledDocumentStatus::unresolved, "missing_scope_value"); continue; }
        const auto total = evaluate(*d.amount.expression);
        if (total.status != SourceAmountStatus::exact) { finish(document_status(total.status), total.reason); continue; }
        cd.amount = total.amount;

        std::vector<RowPool> backing;
        std::string failure;
        bool mixed = false;
        if (grain.kind == GrainModelKind::header_total) {
            // One capacity, every repeated total cell an origin of it.
            std::vector<std::string> origins;
            for (const auto& row : d.rows) {
                const auto* c = index.cell(space.table_id, grain.total_field, row);
                if (const auto id = b.observe({space.table_id, grain.total_field, row, c ? c->cell_id : ""})) origins.push_back(*id);
                if (currency.kind == CurrencyModelKind::observed_field) {
                    const auto* cc = index.cell(space.table_id, currency.field, row);
                    if (const auto id = b.observe({space.table_id, currency.field, row, cc ? cc->cell_id : ""}))
                        cd.supporting_observations.push_back(*id);
                }
            }
            if (total.amount->units != 0) {
                const auto m = magnitude(total.amount->units);
                if (!m) { finish(CompiledDocumentStatus::invalid, "capacity_overflow"); continue; }
                RowPool p{"pool|" + enc(space.table_id) + "|" + d.document_id,
                          total.amount->units < 0 ? ResourceDirection::negative : ResourceDirection::positive, *m};
                b.pools.emplace(p.pool_id, CapacityPool{p.pool_id, cd.scope, options.economic_role,
                                {p.capacity, total.amount->currency, total.amount->scale}, p.direction, origins});
                backing.push_back(p);
            }
        } else {
            // Rows and key lines: each member row is its own capacity origin.
            bool member_failed = false;
            for (const auto& row : d.rows) {
                const auto bound = bind_row_amount(index, space, plan, row);
                const auto r = bound.expression ? evaluate(*bound.expression)
                                                : SourceAmountResult{};
                if (r.status != SourceAmountStatus::exact) {
                    finish(document_status(r.status), r.reason.empty() ? bound.reason : r.reason);
                    member_failed = true;
                    break;
                }
                if (const auto p = row_pool(r, row, cd.scope, cd.supporting_observations, failure)) backing.push_back(*p);
                if (!failure.empty()) break;
            }
            if (member_failed) continue;
            if (!failure.empty()) { finish(CompiledDocumentStatus::invalid, failure); continue; }
        }
        for (const auto& p : backing) {
            cd.pools.push_back(p.pool_id);
            if (p.direction != backing.front().direction) mixed = true;
        }
        if (mixed) { finish(CompiledDocumentStatus::mixed_direction_members, "opposite_direction_members_not_netted"); continue; }
        if (backing.empty()) { finish(CompiledDocumentStatus::zero_amount, "zero_amount_creates_no_capacity"); continue; }
        FinancialResource x;
        x.resource_id = "res|" + enc(space.table_id) + "|" + d.document_id;
        x.scope = cd.scope;
        x.economic_role = options.economic_role;
        x.direction = backing.front().direction;
        std::int64_t capacity = 0;
        bool overflow = false;
        for (const auto& p : backing) {
            if (capacity > std::numeric_limits<std::int64_t>::max() - p.capacity) { overflow = true; break; }
            capacity += p.capacity;
            x.backing.push_back({p.pool_id, p.capacity});
            const auto& origins = b.pools.at(p.pool_id).origin_observations;
            x.lineage.insert(x.lineage.end(), origins.begin(), origins.end());
        }
        if (overflow) { finish(CompiledDocumentStatus::invalid, "capacity_overflow"); continue; }
        x.capacity = {capacity, total.amount->currency, total.amount->scale};
        // Keep one physical supporting observation for every zero-valued member
        // absent from monetary origins. Document eligibility (e.g. date rules)
        // applies to the full witnessed membership even when a row creates no pool.
        std::set<std::pair<std::string,std::string>> member_rows;
        for(const auto& id:x.lineage){const auto& o=b.observations.at(id);member_rows.emplace(o.table_id,o.row_id);}
        for(const auto& id:cd.supporting_observations){
            const auto& o=b.observations.at(id);
            if(member_rows.emplace(o.table_id,o.row_id).second)x.lineage.push_back(id);
        }
        std::sort(x.lineage.begin(), x.lineage.end());
        cd.resource_id = x.resource_id;
        b.resources.emplace(x.resource_id, std::move(x));
        finish(CompiledDocumentStatus::compiled, "");
    }

    // A budget-limited row is an incomplete population, not an excluded row.
    // Never let the later matcher infer uniqueness after dropping that capacity.
    if(std::any_of(out.documents.begin(),out.documents.end(),[](const auto& d){
        return d.status==CompiledDocumentStatus::incomplete;
    })) {
        out={};out.reason="document_compilation_incomplete";return out;
    }
    out.graph.observations = values(b.observations);
    out.graph.pools = values(b.pools);
    out.graph.resources = values(b.resources);
    for (auto& p : out.graph.pools) std::sort(p.origin_observations.begin(), p.origin_observations.end());
    out.graph.source_population_complete = true;
    try {
        const auto check = verify_resource_witness(out.graph, {});
        if (check.status != ResourceVerificationStatus::verified) {
            out = {};
            out.status = BindingStatus::incomplete;
            out.reason = "compiled_graph_check:" + check.reason;
            return out;
        }
    } catch (const std::invalid_argument& e) {
        out = {};
        out.status = BindingStatus::invalid;
        out.reason = std::string("compiled_graph_rejected:") + e.what();
        return out;
    }
    out.status = BindingStatus::bound;
    return out;
}

namespace {
bool same_observations(const std::vector<SourceObservation>& a, const std::vector<SourceObservation>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
        return x.observation_id == y.observation_id && x.source_id == y.source_id && x.table_id == y.table_id &&
               x.row_id == y.row_id && x.field_id == y.field_id && x.raw_value == y.raw_value;
    });
}
bool same_pools(const std::vector<CapacityPool>& a, const std::vector<CapacityPool>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
        return x.pool_id == y.pool_id && x.scope == y.scope && x.economic_role == y.economic_role &&
               x.capacity == y.capacity && x.direction == y.direction && x.origin_observations == y.origin_observations;
    });
}
bool same_resources(const std::vector<FinancialResource>& a, const std::vector<FinancialResource>& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const auto& x, const auto& y) {
        return x.resource_id == y.resource_id && x.scope == y.scope && x.economic_role == y.economic_role &&
               x.capacity == y.capacity && x.direction == y.direction && x.lineage == y.lineage &&
               std::equal(x.backing.begin(), x.backing.end(), y.backing.begin(), y.backing.end(),
                          [](const auto& p, const auto& q) { return p.pool_id == q.pool_id && p.limit_units == q.limit_units; });
    });
}
}  // namespace

CompiledResourceVerification verify_compiled_resources(const SourceSnapshotIndex& index, const TableInterpretationSpace& space,
                                                       const TableInterpretationPlan& plan, const ResourceCompilationOptions& options,
                                                       const ResourceCompilationResult& claimed) {
    CompiledResourceVerification v;
    if (claimed.status != BindingStatus::bound) { v.reason = "claimed_compilation_not_bound"; return v; }
    const auto actual = compile_table_resources(index, space, plan, options);
    if (actual.status != BindingStatus::bound) { v.reason = "recompilation_" + actual.reason; return v; }
    v.verdict = CompiledResourceVerdict::disagrees;
    if (!same_observations(claimed.graph.observations, actual.graph.observations)) v.reason = "observations_differ";
    else if (!same_pools(claimed.graph.pools, actual.graph.pools)) v.reason = "pools_differ";
    else if (!same_resources(claimed.graph.resources, actual.graph.resources)) v.reason = "resources_differ";
    else if (claimed.ungrouped_rows != actual.ungrouped_rows) v.reason = "ungrouped_rows_differ";
    else if (claimed.documents != actual.documents) v.reason = "documents_differ";
    else if (!claimed.graph.links.empty() || claimed.graph.source_population_complete != actual.graph.source_population_complete)
        v.reason = "graph_declarations_differ";
    else v.verdict = CompiledResourceVerdict::agrees;
    return v;
}

}  // namespace rce
