#include "rce/identity_discovery.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {
struct Limit {
    std::string reason;
};

struct IndexedField {
    IdentityFieldProfile profile;
    std::map<std::string, std::vector<std::string>> values;
};

struct IndexedTable {
    std::string id;
    std::vector<IndexedField> fields;
};

bool blank_id(const std::string& value) {
    return value.find_first_not_of(" \t\r\n\f\v") == std::string::npos;
}

void add_bounded(std::size_t& total, std::size_t amount, std::size_t cap, const char* reason) {
    if (total > cap || amount > cap - total) throw Limit{reason};
    total += amount;
}

void charge(std::size_t& total, std::size_t cap, const char* reason) {
    if (total >= cap) throw Limit{reason};
    ++total;
}

void require_unique_ids(const std::vector<std::string>& ids, const char* kind) {
    std::set<std::string> unique;
    for (const auto& id : ids) {
        if (blank_id(id)) throw std::invalid_argument(std::string("blank ") + kind + " id");
        if (!unique.insert(id).second) throw std::invalid_argument(std::string("duplicate ") + kind + " id");
    }
}
} // namespace

IdentityDiscoveryResult discover_identity_relations(
    const std::vector<IdentityTableSnapshot>& input, const IdentityDiscoveryOptions& options) {
    IdentityDiscoveryResult result;
    try {
        if (input.size() > options.max_tables) throw Limit{"table_limit"};
        result.tables_seen = input.size();

        const auto source_text=[&](const std::string& value) {
            add_bounded(result.source_text_bytes,value.size(),options.max_text_bytes,"source_text_limit");
        };
        const auto retained_text=[&](const std::string& value) {
            add_bounded(result.retained_text_bytes,value.size(),options.max_output_text_bytes,"output_text_limit");
        };
        std::set<std::string> table_ids;
        std::size_t total_rows = 0;
        std::size_t total_fields = 0;
        std::size_t total_observations = 0;
        for (const auto& table : input) {
            source_text(table.table_id);
            for(const auto& id:table.row_ids)source_text(id);
            if (blank_id(table.table_id)) throw std::invalid_argument("blank table id");
            if (!table_ids.insert(table.table_id).second) throw std::invalid_argument("duplicate table id");

            add_bounded(total_rows, table.row_ids.size(), options.max_rows, "row_limit");
            require_unique_ids(table.row_ids, "row");
            add_bounded(total_fields, table.fields.size(), options.max_fields, "field_limit");

            const std::set<std::string> row_ids(table.row_ids.begin(), table.row_ids.end());
            std::set<std::string> field_ids;
            for (const auto& field : table.fields) {
                source_text(field.field_id);
                if (blank_id(field.field_id)) throw std::invalid_argument("blank field id");
                if (!field_ids.insert(field.field_id).second) {
                    throw std::invalid_argument("duplicate field id within table");
                }

                add_bounded(total_observations, field.values.size(), options.max_observations, "observation_limit");
                std::set<std::string> observed_rows;
                for (const auto& observation : field.values) {
                    source_text(observation.row_id);source_text(observation.value);
                    if (!row_ids.contains(observation.row_id)) {
                        throw std::invalid_argument("field observation references unknown row");
                    }
                    if (!observed_rows.insert(observation.row_id).second) {
                        throw std::invalid_argument("duplicate observation for field row");
                    }
                }
            }
        }

        result.rows_seen = total_rows;
        result.fields_profiled = total_fields;
        result.observations_seen = total_observations;

        std::vector<const IdentityTableSnapshot*> ordered_tables;
        ordered_tables.reserve(input.size());
        for (const auto& table : input) ordered_tables.push_back(&table);
        std::sort(ordered_tables.begin(), ordered_tables.end(), [](const auto* left, const auto* right) {
            return left->table_id < right->table_id;
        });

        std::vector<IndexedTable> indexes;
        indexes.reserve(ordered_tables.size());
        for (const auto* source : ordered_tables) {
            IndexedTable table;
            table.id = source->table_id;

            std::vector<const IdentityFieldSnapshot*> ordered_fields;
            ordered_fields.reserve(source->fields.size());
            for (const auto& field : source->fields) ordered_fields.push_back(&field);
            std::sort(ordered_fields.begin(), ordered_fields.end(), [](const auto* left, const auto* right) {
                return left->field_id < right->field_id;
            });

            for (const auto* source_field : ordered_fields) {
                IndexedField field;
                field.profile.table_id = source->table_id;
                field.profile.field_id = source_field->field_id;
                field.profile.rows = source->row_ids.size();

                for (const auto& observation : source_field->values) {
                    if (!observation.value.empty()) {
                        field.values[observation.value].push_back(observation.row_id);
                    }
                }

                for (auto& [literal, row_ids] : field.values) {
                    (void)literal;
                    std::sort(row_ids.begin(), row_ids.end());
                    field.profile.known_rows += row_ids.size();
                    if (row_ids.size() > 1) {
                        ++field.profile.duplicate_values;
                        field.profile.duplicate_rows += row_ids.size() - 1;
                    }
                }

                field.profile.missing_rows = field.profile.rows - field.profile.known_rows;
                field.profile.distinct_values = field.values.size();
                retained_text(field.profile.table_id);retained_text(field.profile.field_id);
                result.profiles.push_back(field.profile);
                table.fields.push_back(std::move(field));
            }
            indexes.push_back(std::move(table));
        }

        for (std::size_t left_table = 0; left_table < indexes.size(); ++left_table) {
            for (std::size_t right_table = left_table + 1; right_table < indexes.size(); ++right_table) {
                const auto& left = indexes[left_table];
                const auto& right = indexes[right_table];
                for (const auto& left_field : left.fields) {
                    for (const auto& right_field : right.fields) {
                        charge(result.field_pair_checks, options.max_field_pairs, "field_pair_limit");

                        retained_text(left.id);retained_text(left_field.profile.field_id);
                        retained_text(right.id);retained_text(right_field.profile.field_id);
                        IdentityFieldRelation relation;
                        relation.left_table_id = left.id;
                        relation.left_field_id = left_field.profile.field_id;
                        relation.right_table_id = right.id;
                        relation.right_field_id = right_field.profile.field_id;

                        auto left_value = left_field.values.begin();
                        auto right_value = right_field.values.begin();
                        while (left_value != left_field.values.end() && right_value != right_field.values.end()) {
                            charge(result.index_comparisons, options.max_comparison_steps, "comparison_limit");

                            if (left_value->first < right_value->first) {
                                ++left_value;
                                continue;
                            }
                            if (right_value->first < left_value->first) {
                                ++right_value;
                                continue;
                            }

                            charge(result.shared_values_retained, options.max_shared_values, "shared_value_limit");
                            add_bounded(result.row_memberships_retained, left_value->second.size(),
                                options.max_retained_memberships, "membership_limit");
                            add_bounded(result.row_memberships_retained, right_value->second.size(),
                                options.max_retained_memberships, "membership_limit");

                            ++relation.shared_values;
                            relation.shared_left_rows += left_value->second.size();
                            relation.shared_right_rows += right_value->second.size();
                            if (left_value->second.size() == 1 && right_value->second.size() == 1) {
                                ++relation.one_to_one_values;
                            } else {
                                ++relation.non_unique_values;
                            }
                            retained_text(left_value->first);
                            for(const auto& id:left_value->second)retained_text(id);
                            for(const auto& id:right_value->second)retained_text(id);
                            relation.overlaps.push_back(
                                {left_value->first, left_value->second, right_value->second});
                            ++left_value;
                            ++right_value;
                        }
                        result.relations.push_back(std::move(relation));
                    }
                }
            }
        }
    } catch (const Limit& limit) {
        result.status = IdentityDiscoveryStatus::incomplete;
        result.reason = limit.reason;
        result.relations.clear();
    }
    return result;
}
} // namespace rce
