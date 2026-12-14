#pragma once
#include "snapshot.hpp"
namespace native_agent::learning {
na_status save_weights(na_handle,snapshot::Bytes&);
na_status restore_weights(const snapshot::Bytes&,na_handle&);
}
