#pragma once
#include <cstring>
#include <iostream>
#include <string>
#include <stdexcept>
template<class T>std::string recovery_hex(const T& t){static const char* d="0123456789abcdef";auto p=reinterpret_cast<const unsigned char*>(&t);std::string s(sizeof(t)*2,'0');for(std::size_t i=0;i<sizeof(t);++i){s[i*2]=d[p[i]>>4];s[i*2+1]=d[p[i]&15];}return s;}
inline int recovery_digit(char c){if(c>='0'&&c<='9')return c-'0';if(c>='a'&&c<='f')return c-'a'+10;throw std::runtime_error("invalid hex");}
template<class T>T recovery_unhex(const std::string& s){if(s.size()!=sizeof(T)*2)throw std::runtime_error("wire length");T t{};auto p=reinterpret_cast<unsigned char*>(&t);for(std::size_t i=0;i<sizeof(t);++i)p[i]=static_cast<unsigned char>(recovery_digit(s[i*2])*16+recovery_digit(s[i*2+1]));return t;}
inline void recovery_gate(const std::string& stage){std::cout<<"GATE "<<stage<<std::endl;std::string ack;if(!std::getline(std::cin,ack))throw std::runtime_error("supervisor disconnected");}
