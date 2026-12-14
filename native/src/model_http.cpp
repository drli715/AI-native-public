#include "model_internal.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winhttp.h>
#include <chrono>
#include <stdexcept>
namespace native_agent::models {
namespace {
struct Handle {
    HINTERNET value=nullptr;
    explicit Handle(HINTERNET v):value(v) {}
    ~Handle() {if(value)WinHttpCloseHandle(value);}
    Handle(const Handle&)=delete;Handle& operator=(const Handle&)=delete;
};
class Https final:public Transport {
public:
    Reply send(unsigned provider,const std::string& key,const std::string& body,Signal& signal) override {
        Reply out;
        Handle session(WinHttpOpen(L"NativeAgent/0.12",WINHTTP_ACCESS_TYPE_NO_PROXY,WINHTTP_NO_PROXY_NAME,WINHTTP_NO_PROXY_BYPASS,0));if(!session.value)return out;
        WinHttpSetTimeouts(session.value,35000,35000,35000,35000);
        Handle connection(WinHttpConnect(session.value,provider==1?L"api.xiaomimimo.com":L"maas.qianwenaiapi.com",443,0));if(!connection.value)return out;
        Handle request(WinHttpOpenRequest(connection.value,L"POST",provider==1?L"/v1/chat/completions":L"/compatible-mode/v1/chat/completions",nullptr,WINHTTP_NO_REFERER,WINHTTP_DEFAULT_ACCEPT_TYPES,WINHTTP_FLAG_SECURE));if(!request.value)return out;
        DWORD disable=WINHTTP_DISABLE_REDIRECTS|WINHTTP_DISABLE_AUTHENTICATION|WINHTTP_DISABLE_COOKIES;
        if(!WinHttpSetOption(request.value,WINHTTP_OPTION_DISABLE_FEATURE,&disable,sizeof(disable)))return out;
        DWORD tls=WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;if(!WinHttpSetOption(session.value,WINHTTP_OPTION_SECURE_PROTOCOLS,&tls,sizeof(tls)))return out;
        std::wstring header=L"Content-Type: application/json\r\n";header+=provider==1?L"api-key: ":L"Authorization: Bearer ";for(auto c:key)header+=static_cast<wchar_t>(c);header+=L"\r\n";
        if(!WinHttpAddRequestHeaders(request.value,header.c_str(),static_cast<DWORD>(header.size()),WINHTTP_ADDREQ_FLAG_ADD|WINHTTP_ADDREQ_FLAG_REPLACE))return out;
        for(std::size_t i=0;i<header.size();++i)static_cast<volatile wchar_t*>(header.data())[i]=0;
        header.clear();
        std::mutex timer_mutex;std::condition_variable timer_cv;bool done=false;
        const auto h=request.value;
        std::thread timer([&]{std::unique_lock<std::mutex> lock(timer_mutex);while(!done){if(signal.cancel||now()>=signal.deadline){if(request.value){WinHttpCloseHandle(request.value);request.value=nullptr;}return;}timer_cv.wait_for(lock,std::chrono::milliseconds(2));}});
        // All calls below use this immutable local value. The watchdog may close
        // it to interrupt a blocked WinHTTP operation; it never frees user data.
        try {
            out.sent=true; // conservative: transmission may have started even if SendRequest reports failure
            bool ok=WinHttpSendRequest(h,WINHTTP_NO_ADDITIONAL_HEADERS,0,const_cast<char*>(body.data()),static_cast<DWORD>(body.size()),static_cast<DWORD>(body.size()),0)!=0;
            if(ok)ok=WinHttpReceiveResponse(h,nullptr)!=0;
            DWORD status=0,bytes=sizeof(status);
            if(ok)ok=WinHttpQueryHeaders(h,WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,WINHTTP_HEADER_NAME_BY_INDEX,&status,&bytes,WINHTTP_NO_HEADER_INDEX)!=0;
            if(ok) {
                out.http=status;
                if(status!=200)out.status=status==401||status==403?NA_PERMISSION_DENIED:(status==404?NA_UNKNOWN_CAPABILITY:(status==429?NA_BACKPRESSURE:NA_IO_ERROR));
                else {
                    out.status=NA_OK;
                    for(;;) {
                        char buffer[2048];DWORD read=0;
                        if(!WinHttpReadData(h,buffer,sizeof(buffer),&read)){out.status=NA_IO_ERROR;break;}
                        if(!read)break;
                        if(out.body.size()+read>16384){out.status=NA_CAPACITY_EXCEEDED;break;}
                        out.body.append(buffer,read);
                    }
                }
            }
        } catch(...) {out.status=NA_INTERNAL_ERROR;}
        {std::lock_guard<std::mutex> lock(timer_mutex);done=true;}timer_cv.notify_one();timer.join();
        if(signal.cancel)out.status=NA_OPERATION_CANCELLED;else if(now()>=signal.deadline)out.status=NA_DEADLINE_EXCEEDED;
        return out;
    }
};
}
std::unique_ptr<Transport> https_transport() {return std::make_unique<Https>();}
}
