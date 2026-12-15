#include "rce/resource_graph.hpp"

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <tuple>
#include <utility>

namespace rce {
namespace {
struct Limit { const char* reason; };
struct BadWitness { std::string reason; };
struct Budget {
    ResourceVerificationLimits limits;
    std::size_t operations = 0, references = 0, bytes = 0, output_bytes = 0;
    void add(std::size_t& value, std::size_t count, std::size_t maximum, const char* why) {
        if (count > maximum - value) throw Limit{why};
        value += count;
    }
    void tick() { add(operations, 1, limits.max_operations, "operation_limit"); }
    void text(const std::string& value) { add(bytes, value.size(), limits.max_text_bytes, "text_limit"); }
    void output(const std::string& value) { add(output_bytes, value.size(), limits.max_output_text_bytes, "output_text_limit"); }
    void refs(std::size_t count) { add(references, count, limits.max_references, "reference_limit"); }
};
bool blank(const std::string& value) {
    return value.empty() || std::all_of(value.begin(), value.end(), [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    });
}
void require_graph(bool condition, const char* why) {
    if (!condition) throw std::invalid_argument(why);
}
void require_witness(bool condition, const char* why) {
    if (!condition) throw BadWitness{why};
}
bool same_money_type(const Money& a, const Money& b) {
    return a.currency == b.currency && a.scale == b.scale;
}
void direction_ok(ResourceDirection direction) {
    require_graph(direction == ResourceDirection::positive || direction == ResourceDirection::negative,
                  "unknown resource direction");
}
void preflight(const ResourceGraph& graph, const std::vector<ResourceClaim>& claims, Budget& budget) {
    const auto& lim = budget.limits;
    if (graph.observations.size() > lim.max_observations) throw Limit{"observation_limit"};
    if (graph.links.size() > lim.max_links) throw Limit{"link_limit"};
    if (graph.pools.size() > lim.max_pools) throw Limit{"pool_limit"};
    if (graph.resources.size() > lim.max_resources) throw Limit{"resource_limit"};
    if (claims.size() > lim.max_claims) throw Limit{"claim_limit"};
    const auto refs = [&](const auto& list) {
        budget.refs(list.size());
        for (const auto& value : list) { budget.tick(); budget.text(value); }
    };
    for (const auto& obs : graph.observations) {
        budget.tick();
        budget.text(obs.observation_id); budget.text(obs.source_id); budget.text(obs.table_id);
        budget.text(obs.row_id); budget.text(obs.field_id); budget.text(obs.raw_value);
    }
    for (const auto& link : graph.links) { budget.tick(); budget.text(link.link_id); refs(link.observations); }
    for (const auto& pool : graph.pools) {
        budget.tick(); budget.text(pool.pool_id); budget.text(pool.scope); budget.text(pool.economic_role);
        budget.text(pool.capacity.currency); refs(pool.origin_observations);
    }
    for (const auto& resource : graph.resources) {
        budget.tick(); budget.text(resource.resource_id); budget.text(resource.scope);
        budget.text(resource.economic_role); budget.text(resource.capacity.currency); refs(resource.lineage);
        budget.refs(resource.backing.size());
        for (const auto& backing : resource.backing) { budget.tick(); budget.text(backing.pool_id); }
    }
    for (const auto& claim : claims) {
        budget.tick(); budget.text(claim.claim_id); budget.text(claim.scope);
        refs(claim.observations); refs(claim.evidence_links);
        budget.refs(claim.consumption.size()); budget.refs(claim.equations.size());
        for (const auto& consumption : claim.consumption) {
            budget.tick(); budget.text(consumption.resource_id); budget.refs(consumption.draws.size());
            for (const auto& draw : consumption.draws) { budget.tick(); budget.text(draw.pool_id); }
        }
        for (const auto& equation : claim.equations) {
            budget.tick(); budget.text(equation.equation_id); budget.text(equation.declared_residual.currency);
            budget.refs(equation.terms.size());
            for (const auto& term : equation.terms) { budget.tick(); budget.text(term.resource_id); }
        }
    }
}
// Cancel opposite signed terms before summing. This accepts exact int64 residuals
// even when either unsigned subtotal exceeds int64 (or uint64). No binary float,
// compiler-specific wide integer or order-dependent intermediate overflow.
std::int64_t exact_residual(std::vector<std::int64_t> positive,
                            std::vector<std::int64_t> negative, Budget& budget) {
    std::sort(positive.begin(), positive.end());
    std::sort(negative.begin(), negative.end());
    std::size_t p = 0, n = 0;
    while (p < positive.size() && n < negative.size()) {
        budget.tick();
        const auto cancel = std::min(positive[p], negative[n]);
        positive[p] -= cancel; negative[n] -= cancel;
        if (positive[p] == 0) ++p;
        if (negative[n] == 0) ++n;
    }
    const bool minus = n < negative.size();
    const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    const auto limit = maximum + static_cast<std::uint64_t>(minus);
    std::uint64_t total = 0;
    const auto& remaining = minus ? negative : positive;
    for (std::size_t i = minus ? n : p; i < remaining.size(); ++i) {
        budget.tick();
        const auto value = static_cast<std::uint64_t>(remaining[i]);
        require_witness(value <= limit - total, "equation_residual_overflow");
        total += value;
    }
    if (minus && total == maximum + 1) return std::numeric_limits<std::int64_t>::min();
    const auto magnitude = static_cast<std::int64_t>(total);
    return minus ? -magnitude : magnitude;
}
} // namespace

ResourceVerificationResult verify_resource_witness(const ResourceGraph& graph,
        const std::vector<ResourceClaim>& claims, ResourceVerificationLimits limits) {
    ResourceVerificationResult result;
    Budget budget{limits};
    try {
        preflight(graph, claims, budget);
        std::map<std::string, const SourceObservation*> observations;
        std::set<std::tuple<std::string, std::string, std::string, std::string>> cells;
        for (const auto& obs : graph.observations) {
            budget.tick();
            require_graph(!blank(obs.observation_id) && !blank(obs.source_id) && !blank(obs.table_id) &&
                          !blank(obs.row_id) && !blank(obs.field_id), "blank observation lineage");
            require_graph(observations.emplace(obs.observation_id, &obs).second, "duplicate observation ID");
            require_graph(cells.emplace(obs.source_id, obs.table_id, obs.row_id, obs.field_id).second,
                          "duplicate physical observation cell");
        }
        const auto known_lineage = [&](const std::vector<std::string>& ids) {
            std::set<std::string> seen;
            for (const auto& id : ids) {
                budget.tick();
                require_graph(observations.contains(id), "unknown source observation in lineage");
                require_graph(seen.insert(id).second, "duplicate observation in lineage");
            }
            return seen;
        };
        std::map<std::string, const ResourceEvidenceLink*> links;
        for (const auto& link : graph.links) {
            budget.tick();
            require_graph(!blank(link.link_id), "blank evidence link ID");
            require_graph(links.emplace(link.link_id, &link).second, "duplicate evidence link ID");
            switch (link.kind) {
                case EvidenceLinkKind::identity: case EvidenceLinkKind::containment:
                case EvidenceLinkKind::bridge: case EvidenceLinkKind::event_order:
                case EvidenceLinkKind::support: break;
                default: throw std::invalid_argument("unknown evidence link kind");
            }
            require_graph(!link.observations.empty(), "evidence link requires source observations");
            static_cast<void>(known_lineage(link.observations));
        }
        std::map<std::string, const CapacityPool*> pools;
        std::set<std::string> pool_origins;
        for (const auto& pool : graph.pools) {
            budget.tick();
            require_graph(!blank(pool.pool_id) && !blank(pool.scope) && !blank(pool.economic_role),
                          "blank pool declaration");
            validate_money(pool.capacity); direction_ok(pool.direction);
            require_graph(pool.capacity.units > 0, "pool capacity must be positive");
            require_graph(pools.emplace(pool.pool_id, &pool).second, "duplicate capacity pool ID");
            require_graph(!pool.origin_observations.empty(), "pool capacity requires origin lineage");
            static_cast<void>(known_lineage(pool.origin_observations));
            for (const auto& id : pool.origin_observations) {
                budget.tick();
                require_graph(pool_origins.insert(id).second,
                              "capacity origin belongs to multiple pools; represent aliases using shared backing");
            }
        }
        std::map<std::string, const FinancialResource*> resources;
        std::map<std::pair<std::string, std::string>, std::int64_t> backing_limits, backing_spent;
        for (const auto& resource : graph.resources) {
            budget.tick();
            require_graph(!blank(resource.resource_id) && !blank(resource.scope) && !blank(resource.economic_role),
                          "blank resource declaration");
            validate_money(resource.capacity); direction_ok(resource.direction);
            require_graph(resource.capacity.units > 0, "resource capacity must be positive");
            require_graph(resources.emplace(resource.resource_id, &resource).second, "duplicate resource ID");
            const auto lineage = known_lineage(resource.lineage);
            require_graph(!resource.backing.empty(), "resource capacity requires explicit pool backing");
            std::int64_t backed = 0;
            for (const auto& backing : resource.backing) {
                budget.tick();
                const auto pool_it = pools.find(backing.pool_id);
                require_graph(pool_it != pools.end(), "unknown capacity pool in resource backing");
                const auto& pool = *pool_it->second;
                require_graph(backing.limit_units > 0 && backing.limit_units <= pool.capacity.units,
                              "invalid resource backing limit");
                require_graph(same_money_type(resource.capacity, pool.capacity) && resource.scope == pool.scope &&
                              resource.direction == pool.direction && resource.economic_role == pool.economic_role,
                              "resource and backing pool types differ");
                const auto key = std::make_pair(resource.resource_id, backing.pool_id);
                require_graph(backing_limits.emplace(key, backing.limit_units).second, "duplicate resource backing pool");
                backing_spent.emplace(key, 0);
                // Saturation is only a feasibility check, never an accounting sum.
                backed += std::min(backing.limit_units, resource.capacity.units - backed);
                for (const auto& id : pool.origin_observations) {
                    budget.tick(); require_graph(lineage.contains(id), "resource omits backing origin lineage");
                }
            }
            require_graph(backed == resource.capacity.units, "resource exceeds total declared backing");
        }
        if (!graph.source_population_complete) throw Limit{"source_population_incomplete"};
        std::map<std::string, const ResourceClaim*> ordered_claims;
        for (const auto& claim : claims) {
            budget.tick();
            require_witness(!blank(claim.claim_id) && !blank(claim.scope), "blank_claim_declaration");
            require_witness(ordered_claims.emplace(claim.claim_id, &claim).second, "duplicate_claim_id");
        }
        std::map<std::string, std::int64_t> pool_spent, resource_spent;
        for (const auto& [id, pool] : pools) { static_cast<void>(pool); pool_spent.emplace(id, 0); }
        for (const auto& [id, resource] : resources) { static_cast<void>(resource); resource_spent.emplace(id, 0); }
        std::set<std::string> all_evidence;
        for (const auto& [claim_id, claim_pointer] : ordered_claims) {
            budget.tick();
            const auto& claim = *claim_pointer;
            std::set<std::string> evidence, selected_links;
            for (const auto& id : claim.observations) {
                budget.tick();
                require_witness(observations.contains(id), "unknown_claim_observation");
                require_witness(evidence.insert(id).second, "duplicate_claim_observation");
            }
            for (const auto& id : claim.evidence_links) {
                budget.tick();
                require_witness(selected_links.insert(id).second, "duplicate_claim_evidence_link");
                const auto found = links.find(id);
                require_witness(found != links.end(), "unknown_claim_evidence_link");
                for (const auto& observation : found->second->observations) { budget.tick(); evidence.insert(observation); }
            }
            for (const auto& id : evidence) { budget.tick(); all_evidence.insert(id); }
            std::map<std::string, std::int64_t> amounts;
            const Money* claim_unit = nullptr;
            for (const auto& spend : claim.consumption) {
                budget.tick();
                const auto resource_it = resources.find(spend.resource_id);
                require_witness(resource_it != resources.end(), "unknown_claim_resource");
                const auto& resource = *resource_it->second;
                require_witness(resource.scope == claim.scope, "claim_resource_scope_mismatch");
                require_witness(claim_unit == nullptr || same_money_type(*claim_unit, resource.capacity),
                                "claim_currency_or_scale_mismatch");
                claim_unit = &resource.capacity;
                require_witness(!amounts.contains(spend.resource_id), "duplicate_claim_resource");
                for (const auto& id : resource.lineage) { budget.tick(); require_witness(evidence.contains(id), "claim_missing_resource_lineage"); }
                require_witness(!spend.draws.empty(), "resource_consumption_requires_pool_draws");
                std::set<std::string> used_pools;
                std::int64_t amount = 0;
                for (const auto& draw : spend.draws) {
                    budget.tick();
                    require_witness(used_pools.insert(draw.pool_id).second, "duplicate_resource_pool_draw");
                    const auto key = std::make_pair(spend.resource_id, draw.pool_id);
                    const auto backing = backing_limits.find(key);
                    require_witness(backing != backing_limits.end(), "draw_pool_not_resource_backing");
                    require_witness(draw.units >= 0, "negative_pool_draw");
                    require_witness(draw.units <= resource.capacity.units - amount, "resource_draw_total_exceeds_capacity");
                    require_witness(draw.units <= backing->second - backing_spent.at(key), "resource_backing_overconsumed");
                    require_witness(draw.units <= pools.at(draw.pool_id)->capacity.units - pool_spent.at(draw.pool_id),
                                    "pool_overconsumed");
                    amount += draw.units; backing_spent.at(key) += draw.units; pool_spent.at(draw.pool_id) += draw.units;
                }
                require_witness(amount <= resource.capacity.units - resource_spent.at(spend.resource_id), "resource_overconsumed");
                resource_spent.at(spend.resource_id) += amount;
                amounts.emplace(spend.resource_id, amount);
            }
            std::map<std::string, const ResourceEquation*> equations;
            for (const auto& equation : claim.equations) {
                budget.tick();
                require_witness(!blank(equation.equation_id), "blank_equation_id");
                require_witness(equations.emplace(equation.equation_id, &equation).second, "duplicate_equation_id");
            }
            for (const auto& [id, equation_pointer] : equations) {
                budget.tick();
                const auto& equation = *equation_pointer;
                try { validate_money(equation.declared_residual); }
                catch (const std::invalid_argument&) { throw BadWitness{"invalid_equation_money_type"}; }
                require_witness(!equation.terms.empty(), "equation_requires_terms");
                std::set<std::string> terms;
                std::vector<std::int64_t> positive, negative;
                for (const auto& term : equation.terms) {
                    budget.tick();
                    require_witness(terms.insert(term.resource_id).second, "duplicate_equation_resource");
                    require_witness(amounts.contains(term.resource_id), "equation_resource_not_consumed_in_claim");
                    require_witness(term.coefficient == 1 || term.coefficient == -1, "unsupported_equation_coefficient");
                    require_witness(same_money_type(resources.at(term.resource_id)->capacity, equation.declared_residual),
                                    "equation_currency_or_scale_mismatch");
                    (term.coefficient == 1 ? positive : negative).push_back(amounts.at(term.resource_id));
                }
                const auto residual = exact_residual(std::move(positive), std::move(negative), budget);
                require_witness(residual == equation.declared_residual.units, "incorrect_declared_equation_residual");
                budget.output(claim_id); budget.output(id); budget.output(equation.declared_residual.currency);
                result.equations.push_back({claim_id, id, equation.declared_residual});
            }
        }
        for (const auto& [id, pool] : pools) {
            budget.tick();
            const auto used = pool_spent.at(id);
            budget.output(id); budget.output(pool->capacity.currency); budget.output(pool->capacity.currency);
            result.pools.push_back({id, {used, pool->capacity.currency, pool->capacity.scale},
                {pool->capacity.units - used, pool->capacity.currency, pool->capacity.scale}});
        }
        for (const auto& [id, resource] : resources) {
            budget.tick();
            const auto used = resource_spent.at(id), remaining = resource->capacity.units - used;
            std::int64_t available = 0;
            for (const auto& backing : resource->backing) {
                budget.tick();
                const auto key = std::make_pair(id, backing.pool_id);
                const auto pool_remaining = pools.at(backing.pool_id)->capacity.units - pool_spent.at(backing.pool_id);
                const auto backing_remaining = backing.limit_units - backing_spent.at(key);
                available += std::min({remaining - available, pool_remaining, backing_remaining});
            }
            const auto& currency = resource->capacity.currency;
            const auto scale = resource->capacity.scale;
            budget.output(id); budget.output(currency); budget.output(currency); budget.output(currency);
            result.resources.push_back({id, {used, currency, scale}, {remaining, currency, scale}, {available, currency, scale}});
        }
        for (const auto& id : all_evidence) budget.output(id);
        result.evidence_observations.assign(all_evidence.begin(), all_evidence.end());
        result.status = ResourceVerificationStatus::verified;
        result.reason = "declared_witness_feasible";
    } catch (const Limit& limited) {
        result = {}; result.reason = limited.reason;
    } catch (const BadWitness& invalid) {
        result = {}; result.status = ResourceVerificationStatus::invalid; result.reason = invalid.reason;
    }
    result.operations = budget.operations;
    result.retained_text_bytes = budget.output_bytes;
    return result;
}
} // namespace rce
