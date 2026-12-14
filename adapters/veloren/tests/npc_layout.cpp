#include "../../../sdk/veloren/npc.h"
#include <cstdio>
#define FIELD(T,F) std::printf("VN_FIELD,%s,%s,%zu\n",#T,#F,offsetof(T,F))
#define LAYOUT(T) std::printf("VN_LAYOUT,%s,%zu,%zu\n",#T,sizeof(T),alignof(T))
int main(){
    LAYOUT(VnView);FIELD(VnView,size);FIELD(VnView,version);FIELD(VnView,role);FIELD(VnView,flags);FIELD(VnView,world);FIELD(VnView,character);FIELD(VnView,uid);FIELD(VnView,tick);FIELD(VnView,now_ns);FIELD(VnView,sampled_ns);FIELD(VnView,peer_uid);FIELD(VnView,food);FIELD(VnView,potions);FIELD(VnView,position);FIELD(VnView,home);FIELD(VnView,peer);FIELD(VnView,health);FIELD(VnView,roster);
    LAYOUT(VnEvent);FIELD(VnEvent,size);FIELD(VnEvent,kind);FIELD(VnEvent,id);FIELD(VnEvent,world);FIELD(VnEvent,character);FIELD(VnEvent,source_role);FIELD(VnEvent,source_character);FIELD(VnEvent,recipient_role);FIELD(VnEvent,value);FIELD(VnEvent,deadline);
    LAYOUT(VnMemory);FIELD(VnMemory,w);
    LAYOUT(VnCommand);FIELD(VnCommand,size);FIELD(VnCommand,kind);FIELD(VnCommand,id);FIELD(VnCommand,peer);FIELD(VnCommand,direction);
}
