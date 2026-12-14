#pragma once
#include "native_agent/c_api.h"
#include <cstring>
#include <cstdint>
#include <stdexcept>
#include <type_traits>
#include <vector>
namespace native_agent::snapshot {
using Bytes=std::vector<unsigned char>;
struct Invalid { na_status code; };
struct Writer {
    Bytes bytes;
    template<class T> void pod(const T& t) { static_assert(std::is_trivially_copyable_v<T>);const auto* p=reinterpret_cast<const unsigned char*>(&t);bytes.insert(bytes.end(),p,p+sizeof(t)); }
    void blob(const Bytes& b) { if(b.size()>2097152)throw Invalid{NA_CAPACITY_EXCEEDED};pod(static_cast<std::uint32_t>(b.size()));bytes.insert(bytes.end(),b.begin(),b.end()); }
};
struct Reader {
    const Bytes& bytes;std::size_t position=0;
    template<class T> T pod() { static_assert(std::is_trivially_copyable_v<T>);if(position>bytes.size()||sizeof(T)>bytes.size()-position)throw Invalid{NA_CORRUPT_DATA};T t;std::memcpy(&t,bytes.data()+position,sizeof(t));position+=sizeof(t);return t; }
    Bytes blob() { auto n=pod<std::uint32_t>();if(n>2097152||n>bytes.size()-position)throw Invalid{NA_CORRUPT_DATA};Bytes b(bytes.begin()+position,bytes.begin()+position+n);position+=n;return b; }
    void end() { if(position!=bytes.size())throw Invalid{NA_CORRUPT_DATA}; }
};
inline std::uint64_t hash(const void* data,std::size_t size) { std::uint64_t h=14695981039346656037ULL;auto p=static_cast<const unsigned char*>(data);for(std::size_t i=0;i<size;++i){h^=p[i];h*=1099511628211ULL;}return h; }
}
