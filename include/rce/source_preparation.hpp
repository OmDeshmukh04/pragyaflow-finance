#pragma once

#include "rce/identity_discovery.hpp"
#include "rce/interpretation.hpp"
#include "rce/source_profile.hpp"
#include <string>
#include <vector>

namespace rce {
struct SourcePreparationOptions {
    SourceProfileOptions profile;
    IdentityDiscoveryOptions identity;
    InterpretationLimits structure;
};
struct PreparedLiteralRelation {
    std::size_t relation_index = 0;
    // Canonical identity_equal root; namespace means byte-for-byte source
    // literal equality only. It does NOT declare a business identity namespace.
    std::string predicate_root;
    bool operator==(const PreparedLiteralRelation&) const = default;
};
struct SourcePreparationResult {
    bool complete = false;
    bool acceptance_authorized = false;
    std::string reason;
    SourceProfileResult profile;
    IdentityDiscoveryResult identity;
    InterpretationResult structure;
    std::vector<PreparedLiteralRelation> literal_relations;
};
// Profiles the full population, examines exact literal overlap across ALL fields
// containing nonempty text/number cells, and compiles positive field-overlap
// predicates into a shared typed DAG. Header names never exclude candidate fields.
// Dates/booleans/blanks/formulas/errors are not literal identifier observations.
// Whitespace, leading zeroes, signs, locale punctuation and case remain untouched.
// Zero-overlap pairs remain in identity evidence. Positive overlap is evidence
// for testing interpretations, NEVER a match or an inferred financial relation.
// All candidate predicates coexist; the zero-choice structural plan is not a
// selected mapping. Money, entity scope, composite IDs, transformations and
// automatic financial plans are deliberately not inferred by this adapter.
// Any upstream/construction cap clears ALL output (no successful prefix).
SourcePreparationResult prepare_sources(const std::vector<SourceProfileTable>& tables,
                                        const SourcePreparationOptions& options = {});
} // namespace rce
