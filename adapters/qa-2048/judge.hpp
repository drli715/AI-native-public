#pragma once
#include <qa/kit.hpp>
#include <array>
#include <algorithm>
#include <cstring>
#include <stdexcept>
namespace qa2048 {
inline const na_value& value(const na_observation& o,const char* name) {
    for(unsigned i=0;i<o.state_count;++i) if(!std::strcmp(o.state[i].name,name)) return o.state[i].value;
    throw std::runtime_error(std::string("missing observation ")+name);
}
using Board=std::array<unsigned,16>;
inline Board decode(const std::string& text) {
    if(text.size()!=32) throw std::runtime_error("invalid board length");
    Board b{};
    for(unsigned i=0;i<16;++i) {
        auto digit=[](char c)->unsigned { if(c>='0'&&c<='9') return c-'0';if(c>='a'&&c<='f') return c-'a'+10;throw std::runtime_error("invalid board hex"); };
        b[i]=16*digit(text[i*2])+digit(text[i*2+1]);if(b[i]>30) throw std::runtime_error("board exponent out of range");
    }return b;
}
inline std::string encode(const Board& b) { std::string s;const char* digits="0123456789abcdef";for(auto v:b) { s+=digits[v/16];s+=digits[v%16]; }return s; }
// Independent row compaction/merge oracle; does not include or call upstream rules.
inline Board slide(const Board& b,unsigned direction,unsigned& score) {
    Board out{};score=0;
    for(unsigned line=0;line<4;++line) {
        unsigned indexes[4];for(unsigned k=0;k<4;++k) indexes[k]=direction==0?k*4+line:direction==1?line*4+k:direction==2?(3-k)*4+line:line*4+3-k;
        std::vector<unsigned> cells;for(auto index:indexes) if(b[index]) cells.push_back(b[index]);unsigned n=0;
        for(unsigned k=0;k<cells.size();++k) { auto v=cells[k];if(k+1<cells.size()&&v==cells[k+1]) { ++v;++k;score+=1u<<v; }out[indexes[n++]]=v; }
    }return out;
}
inline unsigned legal(const Board& b) { unsigned mask=0;for(unsigned d=0;d<4;++d) { unsigned ignored;if(slide(b,d,ignored)!=b) mask|=1u<<d; }return mask; }
class Judge final:public qa::Judge {
public:
    unsigned choose(const na_observation& o) const override {
        const auto mask=legal(decode(value(o,"board").text));if(!mask) throw std::runtime_error("no legal move before task end");unsigned d=0;while(!(mask&(1u<<d))) ++d;return d;
    }
    qa::Finding compare(const na_observation& a,unsigned d,const na_observation& b) const override {
        const auto before=decode(value(a,"board").text),after=decode(value(b,"board").text);
        auto integer=[&](const char* name,std::int64_t expected)->qa::Finding { const auto actual=value(b,name).integer;return actual==expected?qa::Finding{}:qa::Finding{name,std::to_string(expected),std::to_string(actual)}; };
        if(auto f=integer("moves",value(a,"moves").integer+1)) return f;
        unsigned delta=0;auto moved=slide(before,d,delta);if(moved==before) return {"board","legal slide","unchanged pre-slide"};
        if(auto f=integer("score",value(a,"score").integer+delta)) return f;
        unsigned spawned=0;for(unsigned i=0;i<16;++i) if(moved[i]!=after[i]) { if(moved[i]||!(after[i]==1||after[i]==2)) return {"board",encode(moved)+" + one 2/4 spawn",encode(after)};++spawned; }
        if(spawned!=1) return {"board",encode(moved)+" + one 2/4 spawn",encode(after)};
        if(auto f=integer("legal",legal(after))) return f;
        if(auto f=integer("episode",value(a,"episode").integer)) return f;
        const auto maximum=*std::max_element(after.begin(),after.end());return integer("maximum",maximum?1u<<maximum:0);
    }
};
class Generator final:public qa::CaseGenerator {
public:
    std::vector<qa::Case> generate(unsigned first,unsigned count,unsigned steps,const std::string& scenario) override {
        if(!first||count<1||count>256||steps<1||steps>100||first>2147483000u-count) throw std::invalid_argument("generator bounds");
        std::vector<qa::Case> out;for(unsigned i=0;i<count;++i) out.push_back({"generated-"+std::to_string(first+i),first+i,steps,scenario,3});return out;
    }
};
}
