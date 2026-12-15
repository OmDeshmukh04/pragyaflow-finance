#include "rce/joint.hpp"
#include "rce/shrink.hpp"

#include <algorithm>
#include <bit>
#include <functional>
#include <iostream>
#include <iterator>
#include <random>
#include <set>
#include <sstream>
#include <stdexcept>

namespace {
using Family = std::set<rce::Bundle>;
void check(bool ok, const std::string& why) {
    if (!ok) throw std::runtime_error("eligibility oracle: " + why);
}
// Tiny fully known fixtures; expected answers never call production predicate,
// amount, candidate, or packing evaluators.
struct Row {
    bool left;
    std::string id, ref, alternate, status;
    std::int32_t day, other_day;
    std::int64_t net, fee;
};
std::string reference(const Row& r, const std::string& field) { return field=="ref" ? r.ref : r.alternate; }
std::int64_t day(const Row& r, const std::string& field) { return field=="date" ? r.day : r.other_day; }
bool allowed(const Row& a, const Row& b, const rce::EligibilityPlan& p) {
    if (p.reference && reference(a,p.reference->left_field)!=reference(b,p.reference->right_field)) return false;
    if (p.date) {
        const auto lag=day(b,p.date->right_field)-day(a,p.date->left_field);
        if(lag<p.date->min_days || lag>p.date->max_days) return false;
    }
    if(p.left_status && std::find(p.left_status->allowed_values.begin(),p.left_status->allowed_values.end(),a.status)
       ==p.left_status->allowed_values.end()) return false;
    if(p.right_status && std::find(p.right_status->allowed_values.begin(),p.right_status->allowed_values.end(),b.status)
       ==p.right_status->allowed_values.end()) return false;
    return true;
}
std::int64_t money(const Row& row, const rce::AmountExpression& e) {
    return (e.field=="net" ? row.net : row.net+row.fee) - (e.fee_field.empty() ? 0 : row.fee);
}
Family candidates(const std::vector<Row>& a, const std::vector<Row>& b,
                  const rce::JointWorld& w, const rce::JointOptions& o) {
    Family result;
    for(unsigned x=1; x<(1U<<a.size()); ++x) for(unsigned y=1; y<(1U<<b.size()); ++y) {
        const auto nx=static_cast<std::size_t>(std::popcount(x)), ny=static_cast<std::size_t>(std::popcount(y));
        if(!((o.allow_left_anchor && nx==1 && ny<=o.subset.max_group_size) ||
             (o.allow_right_anchor && ny==1 && nx<=o.subset.max_group_size))) continue;
        bool eligible=true;
        for(std::size_t i=0;i<a.size();++i) if(x&(1U<<i))
            for(std::size_t j=0;j<b.size();++j) if(y&(1U<<j))
                if(!allowed(a[i],b[j],w.eligibility)) eligible=false;
        std::int64_t left=0,right=0;
        rce::Bundle group;
        for(std::size_t i=0;i<a.size();++i) if(x&(1U<<i)) {
            left+=money(a[i],w.left_expression);group.records.push_back(static_cast<std::uint32_t>(i));
        }
        for(std::size_t j=0;j<b.size();++j) if(y&(1U<<j)) {
            right+=money(b[j],w.right_expression);group.records.push_back(static_cast<std::uint32_t>(a.size()+j));
        }
        if(eligible && left==right) result.insert(group);
    }
    return result;
}
struct Optimal { int score=-1; Family possible,forced; };
Optimal optimum(const Family& family) {
    const std::vector<rce::Bundle> groups(family.begin(),family.end());
    std::vector<unsigned> masks;
    for(const auto& g:groups) { unsigned mask=0;for(auto id:g.records)mask|=1U<<id;masks.push_back(mask); }
    Optimal best;Family selected;
    const std::function<void(std::size_t,unsigned)> visit=[&](std::size_t i,unsigned used) {
        if(i==groups.size()) {
            const auto score=std::popcount(used);
            if(score>best.score) best={score,selected,selected};
            else if(score==best.score) {
                best.possible.insert(selected.begin(),selected.end());
                Family intersection;
                std::set_intersection(best.forced.begin(),best.forced.end(),selected.begin(),selected.end(),
                                      std::inserter(intersection,intersection.end()));
                best.forced=std::move(intersection);
            }
            return;
        }
        visit(i+1,used);
        if(!(used&masks[i])) {selected.insert(groups[i]);visit(i+1,used|masks[i]);selected.erase(groups[i]);}
    };
    visit(0,0);return best;
}
rce::EligibilityFacts facts(const Row& row) {
    return {{{"ref",row.ref},{"alternate",row.alternate}},{{"date",row.day},{"other",row.other_day}},
            {{"status",row.status}}};
}
void verify(const std::vector<Row>& rows, rce::JointOptions o) {
    std::vector<Row> a,b;
    for(const auto& row:rows) (row.left?a:b).push_back(row);
    for(auto* side:{&a,&b}) std::sort(side->begin(),side->end(),[](const auto& x,const auto& y){return x.id<y.id;});
    std::vector<rce::AmountRecord> left,right;
    for(const auto& row:rows) {
        (row.left?left:right).push_back({row.id,"scope",{{"net",{row.net,"USD",2}},
            {"gross",{row.net+row.fee,"USD",2}},{"fee",{row.fee,"USD",2}}}});
        (row.left?o.left_evidence:o.right_evidence)[row.id]=facts(row);
    }
    const auto actual=rce::solve_joint(left,right,o);
    check(actual.complete,"known world incomplete");
    // Grammar is deliberately unique, four right amount expressions, one left.
    check(actual.worlds.size()==o.eligibility_plans.size()*4,"Cartesian plan family truncated");
    std::set<std::pair<rce::AmountExpression,rce::EligibilityPlan>> plans;
    const std::set<rce::AmountExpression> expected_amounts{{"net",""},{"gross",""},{"net","fee"},{"gross","fee"}};
    Family possible,forced;bool first=true;
    std::map<rce::Bundle,std::set<std::string>> support;
    for(const auto& w:actual.worlds) {
        check(w.status=="retained" && w.complete && w.solution,"unlabelled rule refuted or omitted");
        check(w.left_expression==rce::AmountExpression{"net",""} && expected_amounts.contains(w.right_expression),
              "undeclared amount expression");
        check(std::find(o.eligibility_plans.begin(),o.eligibility_plans.end(),w.eligibility)!=o.eligibility_plans.end(),
              "undeclared policy");
        check(plans.emplace(w.right_expression,w.eligibility).second,"duplicate plan");
        const auto eligible=candidates(a,b,w,o);const auto best=optimum(eligible);
        check(Family(w.candidates.begin(),w.candidates.end())==eligible,"eligible subset mismatch");
        check(w.solution->covered_records==static_cast<unsigned>(best.score) &&
              Family(w.solution->possible.begin(),w.solution->possible.end())==best.possible &&
              Family(w.solution->forced.begin(),w.solution->forced.end())==best.forced,"all-optimum mismatch");
        possible.insert(best.possible.begin(),best.possible.end());
        if(first) {forced=best.forced;first=false;}
        else { Family intersection;std::set_intersection(forced.begin(),forced.end(),best.forced.begin(),best.forced.end(),
            std::inserter(intersection,intersection.end()));forced=std::move(intersection); }
        for(const auto& g:best.possible) support[g].insert(w.plan_id);
    }
    check(Family(actual.possible.begin(),actual.possible.end())==possible &&
          Family(actual.forced.begin(),actual.forced.end())==forced,"cross-policy classification mismatch");
    for(const auto& e:actual.explanations)
        check(std::set<std::string>(e.supporting_plans.begin(),e.supporting_plans.end())==support[e.relationship] &&
              e.relationship_forced==forced.contains(e.relationship),"explanation identity mismatch");
}
}

void test_eligibility_oracle() {
    std::mt19937 rng(471'827);
    for(unsigned trial=0;trial<200;++trial) {
        std::vector<Row> rows;
        for(unsigned side=0;side<2;++side) {
            const auto count=rng()%4;
            for(unsigned i=0;i<count;++i) rows.push_back({side==0,"id"+std::to_string(i),
                "ref"+std::to_string(rng()%2),"ref"+std::to_string(rng()%2),rng()%3==0?"pending":"booked",
                static_cast<std::int32_t>(100+rng()%5),static_cast<std::int32_t>(100+rng()%5),
                static_cast<std::int64_t>(4+rng()%8),static_cast<std::int64_t>(rng()%3)});
        }
        std::shuffle(rows.begin(),rows.end(),rng);
        rce::JointOptions o;o.left_fields={"net"};o.right_fields={"gross","net"};o.right_fee_fields={"fee"};
        rce::EligibilityPlan reference,alternate,date,status,combined;
        reference.reference=rce::ReferencePredicate{"ref","ref"};
        alternate.reference=rce::ReferencePredicate{"ref","alternate"};
        date.date=rce::DatePredicate{"date","other",-1,2};
        status.left_status=rce::StatusPredicate{"status",{"booked"}};
        status.right_status=rce::StatusPredicate{"status",{"booked"}};
        combined=reference;combined.date=date.date;combined.left_status=status.left_status;combined.right_status=status.right_status;
        o.eligibility_plans={{},reference,alternate,date,status,combined};
        std::shuffle(o.eligibility_plans.begin(),o.eligibility_plans.end(),rng);
        o.subset.max_group_size=1+rng()%3;o.enable_cache=trial%2==0;
        o.allow_left_anchor=trial%3!=1;o.allow_right_anchor=trial%3!=2;
        try {verify(rows,o);} catch(const std::exception& original) {
            const auto small=rce::testing::shrink_failure(rows,[&](const auto& reduced) {
                try {verify(reduced,o);} catch(const std::exception&) {return true;}return false;
            },500);
            std::ostringstream error;error<<original.what()<<" seed=471827 trial="<<trial<<" rows="<<small.items.size();
            for(const auto& row:small.items) error<<" ["<<row.left<<','<<row.id<<','<<row.net<<','<<row.fee<<','
                <<row.ref<<','<<row.alternate<<','<<row.day<<','<<row.other_day<<','<<row.status<<']';
            throw std::runtime_error(error.str());
        }
    }
    std::cout<<"eligibility oracle: 200 seeded amount x policy worlds passed\n";
}
