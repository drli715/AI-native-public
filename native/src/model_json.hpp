#pragma once
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
namespace native_agent::models::json {
struct Value {
    enum Kind { null,boolean,number,string,array,object } kind=null;
    std::string text; double numeric=0; std::vector<Value> items; std::map<std::string,Value> fields;
    const Value& at(const char* key) const { return fields.at(key); }
    std::uint32_t integer() const {
        if(kind!=number||numeric<0||numeric>10000000||std::floor(numeric)!=numeric) throw std::invalid_argument("number");
        return static_cast<std::uint32_t>(numeric);
    }
};
class Parser {
    const std::string& s_; std::size_t p_=0,nodes_=0;
    [[noreturn]] void bad() const { throw std::invalid_argument("bounded JSON"); }
    void ws() { while(p_<s_.size()&&(s_[p_]==' '||s_[p_]=='\n'||s_[p_]=='\r'||s_[p_]=='\t')) ++p_; }
    char take() { if(p_==s_.size()) bad(); return s_[p_++]; }
    unsigned hex() { unsigned v=0; for(unsigned i=0;i<4;++i) { const auto c=take(); v<<=4; if(c>='0'&&c<='9') v+=c-'0'; else if(c>='a'&&c<='f') v+=10+c-'a'; else if(c>='A'&&c<='F') v+=10+c-'A'; else bad(); } return v; }
    std::string str() {
        if(take()!='"') bad();
        std::string out;
        for(;;) {
            auto c=static_cast<unsigned char>(take()); if(c=='"') return out;
            if(c<32||out.size()>=8192) bad();
            if(c!='\\') { out+=static_cast<char>(c); continue; }
            c=static_cast<unsigned char>(take());
            switch(c) {
            case '"':case '\\':case '/':out+=static_cast<char>(c);break;
            case 'b':out+='\b';break;case 'f':out+='\f';break;case 'n':out+='\n';break;case 'r':out+='\r';break;case 't':out+='\t';break;
            case 'u': {
                unsigned v=hex(); if(v>=0xd800&&v<=0xdbff) { if(take()!='\\'||take()!='u') bad(); auto low=hex(); if(low<0xdc00||low>0xdfff) bad(); v=0x10000+((v-0xd800)<<10)+(low-0xdc00); }
                else if(v>=0xdc00&&v<=0xdfff) bad();
                if(v<128) out+=static_cast<char>(v);
                else if(v<2048) { out+=static_cast<char>(0xc0|(v>>6));out+=static_cast<char>(0x80|(v&63)); }
                else if(v<65536) { out+=static_cast<char>(0xe0|(v>>12));out+=static_cast<char>(0x80|((v>>6)&63));out+=static_cast<char>(0x80|(v&63)); }
                else { out+=static_cast<char>(0xf0|(v>>18));out+=static_cast<char>(0x80|((v>>12)&63));out+=static_cast<char>(0x80|((v>>6)&63));out+=static_cast<char>(0x80|(v&63)); }
                break;
            }
            default:bad();
            }
        }
    }
    Value read(unsigned depth) {
        ws(); if(++nodes_>1024||depth>16||p_==s_.size()) bad(); Value v; char c=s_[p_];
        if(c=='"') { v.kind=Value::string; v.text=str(); }
        else if(c=='{'||c=='[') {
            ++p_; bool obj=c=='{'; v.kind=obj?Value::object:Value::array; char end=obj?'}':']'; ws();
            if(p_<s_.size()&&s_[p_]==end) { ++p_; return v; }
            for(;;) {
                ws(); std::string key; if(obj) { key=str();ws();if(take()!=':') bad(); }
                auto child=read(depth+1);
                if(obj) { if(!v.fields.emplace(key,std::move(child)).second) bad(); } else v.items.push_back(std::move(child));
                ws(); c=take(); if(c==end) break; if(c!=',') bad();
            }
        } else if(c=='n'||c=='t'||c=='f') {
            const std::string literal=c=='n'?"null":(c=='t'?"true":"false");
            if(s_.compare(p_,literal.size(),literal)) bad();
            p_+=literal.size(); v.kind=c=='n'?Value::null:Value::boolean;
        } else {
            const auto begin=p_; if(c=='-') ++p_; if(p_==s_.size()) bad();
            if(s_[p_]=='0') ++p_; else { if(s_[p_]<'1'||s_[p_]>'9') bad(); while(p_<s_.size()&&std::isdigit(static_cast<unsigned char>(s_[p_]))) ++p_; }
            if(p_<s_.size()&&s_[p_]=='.') { ++p_;auto b=p_;while(p_<s_.size()&&std::isdigit(static_cast<unsigned char>(s_[p_])))++p_;if(b==p_)bad(); }
            if(p_<s_.size()&&(s_[p_]=='e'||s_[p_]=='E')) { ++p_;if(p_<s_.size()&&(s_[p_]=='-'||s_[p_]=='+'))++p_;auto b=p_;while(p_<s_.size()&&std::isdigit(static_cast<unsigned char>(s_[p_])))++p_;if(b==p_)bad(); }
            v.kind=Value::number;v.text=s_.substr(begin,p_-begin);v.numeric=std::strtod(v.text.c_str(),nullptr);if(!std::isfinite(v.numeric))bad();
        }
        return v;
    }
public:
    explicit Parser(const std::string& s):s_(s) {}
    Value parse() { if(s_.size()>16384) bad();auto v=read(0);ws();if(p_!=s_.size())bad();return v; }
};
inline std::string quote(const std::string& s) {
    std::string v="\"";for(unsigned char c:s) { if(c=='"'||c=='\\')v+='\\';if(c<32)throw std::invalid_argument("text");v+=static_cast<char>(c); }return v+'"';
}
}
