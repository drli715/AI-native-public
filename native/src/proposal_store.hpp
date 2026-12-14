#pragma once
#include "learning_internal.hpp"
#include "memory_store.hpp"
#include <string>
namespace native_agent::learning {
struct ProposalItem {
    na_memory_proposal proposal{};
    double before=0;
    std::uint32_t before_has=0,state=0;
    std::uint64_t previous_head=0,revoke_expected=0;
};
struct ProposalLedger {
    std::uint32_t magic=0x314c504e,count=0,has_value=0,reserved=0;
    double value=0;
    std::uint64_t head=0;
    ProposalItem items[8]{};
};
static_assert(sizeof(ProposalLedger)<=1024,"one atomic N07 record");
inline std::string proposal_key(unsigned id){return "n14."+std::to_string(id);}
inline storage::Code load(storage::MemoryStore& store,const storage::Principal& p,unsigned id,ProposalLedger& ledger,storage::Value& current){
    auto rc=store.get(p,storage::Scope::actor,proposal_key(id),current);
    if(rc==storage::Code::not_found)return storage::Code::ok;
    if(rc!=storage::Code::ok)return rc;
    if(current.bytes.size()!=sizeof(ledger))return storage::Code::corrupt;
    std::memcpy(&ledger,current.bytes.data(),sizeof(ledger));
    if(ledger.magic!=0x314c504e||!ledger.count||ledger.count>8||ledger.has_value>1||!finite(ledger.value))return storage::Code::corrupt;
    return storage::Code::ok;
}
inline void review_output(const ProposalLedger& l,const storage::Value& v,std::uint64_t id,unsigned state,bool duplicate,na_memory_review& out){
    out={sizeof(out),state,duplicate?1u:0u,l.has_value,v.version,v.sequence,id,l.value};
}
inline storage::WriteResult save(storage::MemoryStore& store,const storage::Principal& p,unsigned id,const ProposalLedger& l,std::uint64_t expected){
    const auto* data=reinterpret_cast<const std::uint8_t*>(&l);
    return store.put(p,storage::Scope::actor,proposal_key(id),{data,data+sizeof(l)},expected,storage::Tier::critical);
}
}
