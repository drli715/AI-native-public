#include "native_agent/model.h"
extern "C" {
na_status NA_CALL na_model_open(const na_model_config*,na_handle* out) noexcept {if(out)*out=0;return NA_UNSUPPORTED;}
na_status NA_CALL na_model_submit(na_handle,const na_model_request*,const uint8_t*,uint32_t,na_handle* out) noexcept {if(out)*out=0;return NA_UNSUPPORTED;}
na_status NA_CALL na_model_get(na_handle,na_handle,na_model_result* out) noexcept {if(out&&out->struct_size>=sizeof(*out)){*out={};out->struct_size=sizeof(*out);}return NA_UNSUPPORTED;}
na_status NA_CALL na_model_cancel(na_handle,na_handle) noexcept {return NA_UNSUPPORTED;}
na_status NA_CALL na_model_release(na_handle,na_handle) noexcept {return NA_UNSUPPORTED;}
na_status NA_CALL na_model_get_info(na_handle,na_model_info* out) noexcept {if(out&&out->struct_size>=sizeof(*out)){*out={};out->struct_size=sizeof(*out);}return NA_UNSUPPORTED;}
na_status NA_CALL na_model_close(na_handle) noexcept {return NA_UNSUPPORTED;}
}
