#include "rce/source_preparation.hpp"

#include <algorithm>
#include <map>
#include <stdexcept>
#include <utility>

namespace rce {
namespace {
struct Limit { std::string reason; };
void charge(std::size_t& used,std::size_t amount,std::size_t cap,const char* reason) {
    if(used>cap||amount>cap-used)throw Limit{reason};
    used+=amount;
}
std::string part(const std::string& value) {
    return std::to_string(value.size())+":"+value;
}
std::string binding(const std::string& table,const std::string& field) {
    return "field:"+part(table)+part(field);
}
SourcePreparationResult incomplete(std::string reason) {
    SourcePreparationResult out;out.reason=std::move(reason);
    out.profile.reason=out.reason;
    out.identity.status=IdentityDiscoveryStatus::incomplete;out.identity.reason=out.reason;
    out.structure.status=InterpretationStatus::incomplete;out.structure.reason=out.reason;
    return out;
}
}
SourcePreparationResult prepare_sources(const std::vector<SourceProfileTable>& tables,const SourcePreparationOptions& options) {
    SourcePreparationResult out;
    out.profile=profile_sources(tables,options.profile);
    if(!out.profile.complete)return incomplete("profile:"+out.profile.reason);
    // Full row populations are preserved even when all cells in a row are
    // excluded. Literal values use raw source bytes, never parsed numeric values.
    std::map<std::string,IdentityTableSnapshot> snapshots;
    for(const auto& table:tables) {
        auto& snapshot=snapshots[table.table_id];snapshot.table_id=table.table_id;
        for(const auto& row:table.rows)snapshot.row_ids.push_back(row.row_id);
        std::sort(snapshot.row_ids.begin(),snapshot.row_ids.end());
    }
    for(const auto& field:out.profile.fields) {
        IdentityFieldSnapshot snapshot; snapshot.field_id=field.field_id;
        for(const auto& fact:field.cells) {
            const auto& cell=fact.source;
            if((cell.storage==SourceCellStorage::text||cell.storage==SourceCellStorage::number)&&!cell.raw.empty())
                snapshot.values.push_back({cell.row_id,cell.raw});
        }
        if(!snapshot.values.empty())snapshots.at(field.table_id).fields.push_back(std::move(snapshot));
    }
    std::vector<IdentityTableSnapshot> identity_input;
    for(auto& [id,snapshot]:snapshots){(void)id;identity_input.push_back(std::move(snapshot));}
    out.identity=discover_identity_relations(identity_input,options.identity);
    if(out.identity.status!=IdentityDiscoveryStatus::complete)return incomplete("identity:"+out.identity.reason);
    try {
        InterpretationProblem problem;
        std::map<std::pair<std::string,std::string>,std::string> fields;
        std::size_t bytes=0,edges=0,provenance=0;
        const auto append=[&](InterpretationNode node) {
            if(problem.nodes.size()>=options.structure.max_nodes)throw Limit{"node_limit"};
            charge(edges,node.inputs.size(),options.structure.max_input_edges,"edge_limit");
            charge(provenance,node.provenance.size(),options.structure.max_provenance_entries,"provenance_limit");
            const auto text=[&](const std::string& value){charge(bytes,value.size(),options.structure.max_string_bytes,"string_byte_limit");};
            text(node.id);text(node.type.currency);text(node.type.unit);text(node.type.name_space);
            text(node.scope.entity);text(node.scope.account);text(node.scope.grain);text(node.source_binding);
            for(const auto& input:node.inputs)text(input);
            for(const auto& entry:node.provenance)text(entry);
            problem.nodes.push_back(std::move(node));
        };
        const auto field_node=[&](const std::string& table,const std::string& field) {
            const auto key=std::make_pair(table,field);
            const auto found=fields.find(key);
            if(found!=fields.end())return found->second;
            const auto id=binding(table,field);
            InterpretationNode node;node.id=id;node.operation=InterpretationOp::source;
            node.type={InterpretationKind::identity,"","","raw_source_literal"};
            node.source_binding=id;node.provenance={id};
            append(std::move(node));fields.emplace(key,id);return id;
        };
        for(std::size_t index=0;index<out.identity.relations.size();++index) {
            const auto& relation=out.identity.relations[index];
            if(relation.shared_values==0)continue;
            const auto left=field_node(relation.left_table_id,relation.left_field_id);
            const auto right=field_node(relation.right_table_id,relation.right_field_id);
            InterpretationNode node;node.id="overlap:"+std::to_string(index);
            node.operation=InterpretationOp::identity_equal;node.inputs={left,right};
            node.type={InterpretationKind::predicate,"","",""};
            node.provenance={left,right};
            out.literal_relations.push_back({index,node.id});append(std::move(node));
        }
        out.structure=enumerate_interpretations(problem,options.structure);
        if(out.structure.status!=InterpretationStatus::complete)return incomplete("structure:"+out.structure.reason);
        std::map<std::string,std::string> canonical;
        for(const auto& alias:out.structure.aliases)canonical.emplace(alias.source_id,alias.canonical_id);
        for(auto& relation:out.literal_relations)relation.predicate_root=canonical.at(relation.predicate_root);
    }catch(const Limit& limit){return incomplete("structure_build:"+limit.reason);}
    out.complete=true;return out;
}
} // namespace rce
