#include "native_agent/debug.h"
#include <stdio.h>
_Static_assert(sizeof(na_trace_event)==176,"event layout");
_Static_assert(sizeof(na_trace_page)==5672,"page layout");
_Static_assert(sizeof(na_debug_agent_state)==272,"state layout");
#define REQUIRE(x) do{if(!(x))return __LINE__;}while(0)
int main(void){
 na_runtime_config c={sizeof(c),1,15,2};na_handle rt=0;na_debug_config d={sizeof(d),8,127,0};
 REQUIRE(na_runtime_create(&c,&rt)==NA_OK);
#ifdef NA_TEST_DEBUG
 na_trace_query q={sizeof(q),0,0,0};na_trace_page page={0};na_trace_stats stats={0};
 page.struct_size=sizeof(page);stats.struct_size=sizeof(stats);
 REQUIRE(na_debug_open(rt,&d)==NA_OK);REQUIRE(na_trace_read(rt,&q,&page)==NA_OK&&page.count==0);
 REQUIRE(na_trace_get_stats(rt,&stats)==NA_OK&&stats.capacity==8);
 REQUIRE(na_debug_goal(rt,0,17)==NA_INVALID_HANDLE);REQUIRE(na_debug_close(rt)==NA_OK);
#else
 REQUIRE(na_debug_open(rt,&d)==NA_UNSUPPORTED);
#endif
 REQUIRE(na_runtime_destroy(rt)==NA_OK);puts("C debug layouts, empty page, metrics and lifecycle passed");return 0;
}
