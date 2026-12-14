#pragma once
#include <gamer/kit.hpp>
#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
namespace gamer2048 {
using Board=std::array<unsigned,16>;
inline Board slide(const Board& b,unsigned direction,unsigned& gain) {
    Board out{};gain=0;
    for(unsigned line=0;line<4;++line) {
        unsigned indexes[4],cells[4]{},count=0;
        for(unsigned k=0;k<4;++k) { indexes[k]=direction==0?k*4+line:direction==1?line*4+k:direction==2?(3-k)*4+line:line*4+3-k;if(b[indexes[k]]) cells[count++]=b[indexes[k]]; }
        unsigned n=0;
        for(unsigned k=0;k<count;++k) { unsigned v=cells[k];if(k+1<count&&v==cells[k+1]) { ++v;++k;gain+=1u<<v; }out[indexes[n++]]=v; }
    }return out;
}
inline unsigned legal(const Board& b) { unsigned mask=0;for(unsigned d=0;d<4;++d) { unsigned ignored;if(slide(b,d,ignored)!=b) mask|=1u<<d; }return mask; }
class Extension final:public gamer::GameExtension {
public:
    gamer::PlayerView observe(const na_observation& o) const override {
        if(o.permissions!=NA_PLAYER||o.state_count!=6) throw std::runtime_error("player observation scope");
        const char* names[]={"score","legal","moves","episode","maximum","board"};
        for(unsigned i=0;i<6;++i) if(std::strcmp(o.state[i].name,names[i])||o.state[i].value.kind!=(i==5?NA_TEXT:NA_INT)) throw std::runtime_error("observation field schema");
        gamer::PlayerView v;v.score=o.state[0].value.integer;v.legal=o.state[1].value.integer;v.moves=o.state[2].value.integer;v.maximum=o.state[4].value.integer;
        const std::string text=o.state[5].value.text;if(text.size()!=32) throw std::runtime_error("board length");
        auto digit=[](char c)->unsigned { if(c>='0'&&c<='9') return c-'0';if(c>='a'&&c<='f') return c-'a'+10;throw std::runtime_error("board encoding"); };
        for(unsigned i=0;i<16;++i) { v.board[i]=digit(text[i*2])*16+digit(text[i*2+1]);if(v.board[i]>30) throw std::runtime_error("board exponent"); }
        const auto m=*std::max_element(v.board.begin(),v.board.end());if(v.legal!=legal(v.board)||v.maximum!=(m?1u<<m:0)) throw std::runtime_error("inconsistent player observation");return v;
    }
    bool completed(const gamer::Task& t,const gamer::PlayerView& v) const override { return t.goal=="tile"?v.maximum>=t.target:t.goal=="score"?v.score>=t.target:v.moves>=t.target; }
    bool transition(const gamer::PlayerView& a,unsigned d,const gamer::PlayerView& b) const override {
        unsigned gain=0;const auto predicted=slide(a.board,d,gain);if(predicted==a.board||b.moves!=a.moves+1||b.score!=a.score+gain) return false;
        unsigned spawned=0;for(unsigned i=0;i<16;++i) if(predicted[i]!=b.board[i]) { if(predicted[i]||(b.board[i]!=1&&b.board[i]!=2)) return false;++spawned; }return spawned==1;
    }
};
class FirstLegal final:public gamer::Strategy {
public:gamer::Decision choose(const gamer::PlayerView& v) const override { unsigned d=0;while(d<4&&!(v.legal&(1u<<d))) ++d;return {d,1}; }
};
class Greedy final:public gamer::Strategy {
    int empty_weight,gain_weight;
public:
    Greedy(int empty=100,int gain=1):empty_weight(empty),gain_weight(gain) {}
    gamer::Decision choose(const gamer::PlayerView& v) const override {
        long long best=std::numeric_limits<long long>::min();gamer::Decision out{4,0};
        for(unsigned d=0;d<4;++d) if(v.legal&(1u<<d)) { unsigned gain=0;const auto after=slide(v.board,d,gain);++out.evaluations;
            const auto value=static_cast<long long>(std::count(after.begin(),after.end(),0))*empty_weight+static_cast<long long>(gain)*gain_weight;
            if(value>best) { best=value;out.action=d; }
        }return out;
    }
};
inline std::string board_text(const Board& b) { const char* hex="0123456789abcdef";std::string s;for(auto v:b) { s+=hex[v/16];s+=hex[v%16]; }return s; }
}
