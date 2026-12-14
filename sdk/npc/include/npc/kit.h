#ifndef NPC_KIT_H
#define NPC_KIT_H
#include <stdint.h>
#if defined(_WIN32) && defined(NPC_BUILD)
#define NPC_API __declspec(dllexport)
#elif defined(_WIN32)
#define NPC_API __declspec(dllimport)
#else
#define NPC_API
#endif
#ifdef __cplusplus
extern "C" {
#endif
enum npc_role { NPC_GUARD=1,NPC_MERCHANT=2,NPC_MEDIC=3,NPC_VISITOR=4 };
enum npc_kind { NPC_IDLE=0,NPC_MOVE=1,NPC_TRADE=2,NPC_HEAL=3,NPC_CANCEL=4 };
enum npc_event_kind { NPC_PRIVATE=1,NPC_PUBLIC=2,NPC_HELPED=3 };
typedef struct npc_profile {uint64_t id;uint32_t role,reserved;double home_x,home_z;} npc_profile;
typedef struct npc_config {uint32_t size,version,permissions,features;uint64_t instance,world,campaign,action_limit;npc_profile actors[4];char directory[512];} npc_config;
typedef struct npc_event {uint32_t size,kind;uint64_t world,recipient,source,id,expected_version;int32_t value;uint32_t reserved;} npc_event;
typedef struct npc_memory {uint32_t size,role;uint64_t id,version,last_event,actions;int32_t private_code,public_code,trust[4];} npc_memory;
typedef struct npc_observation {uint32_t size,danger;uint64_t world,tick;double x[4],z[4];} npc_observation;
typedef struct npc_decision {uint32_t size,kind;uint64_t actor,action,world;double x,z;} npc_decision;
typedef struct npc_stats {uint32_t size,live_dialogues;uint64_t runtime,tick,actions,cancels,events,entries,journal_bytes,checkpoint_bytes,trace_events;} npc_stats;
typedef struct npc_dialogue {uint32_t size,state,result_status,line;uint64_t actor,ticket,request_ns,cost_micro_cny;} npc_dialogue;
typedef struct npc_dialogue_stats {uint32_t size,provider,admitted,transmitted,live_tasks,reserved;uint64_t cost_micro_cny,reserved_micro_cny,limit_micro_cny;} npc_dialogue_stats;
NPC_API uint32_t npc_version(void);
NPC_API uint32_t npc_preflight(const npc_config*,char*,uint32_t);
NPC_API uint32_t npc_open(const npc_config*,uint64_t*);
/* Trusted host event ingress, not player memory-write permission. */
NPC_API uint32_t npc_remember(uint64_t,const npc_event*);
NPC_API uint32_t npc_recall(uint64_t,uint64_t requester,uint64_t owner,npc_memory*);
NPC_API uint32_t npc_tick(uint64_t,const npc_observation*,npc_decision out[4]);
NPC_API uint32_t npc_feedback(uint64_t,uint64_t actor,uint64_t action,uint32_t state);
NPC_API uint32_t npc_interrupt(uint64_t,uint64_t actor,uint32_t hold);
NPC_API uint32_t npc_checkpoint(uint64_t);
/* Provider 1 MiMo / 2 Qwen only. Credential path, never credential value. */
NPC_API uint32_t npc_dialogue_open(uint64_t,uint32_t,const char* credential_file,uint32_t timeout_ms);
NPC_API uint32_t npc_dialogue_start(uint64_t,uint64_t actor,uint64_t* ticket);
NPC_API uint32_t npc_dialogue_poll(uint64_t,uint64_t ticket,npc_dialogue*);
NPC_API uint32_t npc_dialogue_cancel(uint64_t,uint64_t ticket);
NPC_API uint32_t npc_dialogue_release(uint64_t,uint64_t ticket);
NPC_API uint32_t npc_dialogue_get_stats(uint64_t,npc_dialogue_stats*);
NPC_API uint32_t npc_get_stats(uint64_t,npc_stats*);
NPC_API uint32_t npc_export(uint64_t,const char* trusted_path);
NPC_API uint32_t npc_close(uint64_t);
#ifdef __cplusplus
}
#endif
#endif
