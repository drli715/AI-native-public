#ifndef TEAMMATE_KIT_H
#define TEAMMATE_KIT_H
#include <stdint.h>
#if defined(_WIN32) && defined(TM_BUILD)
#define TM_API __declspec(dllexport)
#elif defined(_WIN32)
#define TM_API __declspec(dllimport)
#else
#define TM_API
#endif
#ifdef __cplusplus
extern "C" {
#endif
/* Extension ABI v1, native-agent status codes, owner-thread calls. */
enum tm_mode { TM_HOLD=0,TM_ASSIST=1,TM_FOLLOW=2,TM_SUPPORT=3,TM_MANUAL=4 };
enum tm_kind { TM_IDLE=0,TM_MOVE=1,TM_INTERACT=2,TM_GUARD=3,TM_CANCEL=4 };
typedef struct tm_config {
    uint32_t size,version,permissions,features;
    uint64_t instance,world,action_limit;
    uint32_t cooperative,reserved;
} tm_config;
typedef struct tm_intent {
    uint32_t size,mode;
    uint64_t world,id,expires_tick;
    double x,z;
} tm_intent;
typedef struct tm_observation {
    uint32_t size,peer_online,resource_available,reserved;
    uint64_t world,tick;
    double self_x,self_z,leader_x,leader_z,resource_x,resource_z,exit_x,exit_z;
} tm_observation;
typedef struct tm_decision {
    uint32_t size,kind,mode,reserved;
    uint64_t world,action_id,intent_id,lease_version,decision_ns;
    double x,z;
} tm_decision;
typedef struct tm_stats {
    uint32_t size,mode,online,paused;
    uint64_t runtime,host,leader,companion,world,actions,cancels,messages,claims,unknown;
    uint64_t intent_id,last_tick,active_action,trace_events;
} tm_stats;
TM_API uint32_t tm_version(void);
TM_API uint32_t tm_preflight(const tm_config*,char* gaps,uint32_t capacity);
TM_API uint32_t tm_open(const tm_config*,uint64_t* handle);
TM_API uint32_t tm_command(uint64_t,const tm_intent*);
TM_API uint32_t tm_step(uint64_t,const tm_observation*,tm_decision*);
/* One outstanding dispatch. CANCEL requires CANCELLED; MOVE accepts RUNNING
 * followed by terminal feedback. Unknown effects block further dispatch. */
TM_API uint32_t tm_feedback(uint64_t,uint64_t action_id,uint32_t state);
TM_API uint32_t tm_presence(uint64_t,uint32_t online);
TM_API uint32_t tm_pause(uint64_t,uint32_t paused);
TM_API uint32_t tm_get_stats(uint64_t,tm_stats*);
TM_API uint32_t tm_export(uint64_t,const char* trusted_path);
TM_API uint32_t tm_close(uint64_t);
#ifdef __cplusplus
}
#endif
#endif
