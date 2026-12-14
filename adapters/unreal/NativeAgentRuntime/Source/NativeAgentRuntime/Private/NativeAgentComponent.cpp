#include "NativeAgentComponent.h"
#include "NativeAgentInteractable.h"
#include "Engine/World.h"
#include "GameFramework/Actor.h"
#include "HAL/PlatformTime.h"
#include "Misc/FileHelper.h"
#include "HAL/FileManager.h"
#include "Misc/Paths.h"
DEFINE_LOG_CATEGORY_STATIC(LogNativeAgentBridge, Log, All);

namespace
{
void Text(char* Out, const char* In) { FCStringAnsi::Strncpy(Out, In, NA_NAME_BYTES); }
}
UNativeAgentComponent::UNativeAgentComponent()
{
    PrimaryComponentTick.bCanEverTick = true;
    PrimaryComponentTick.bTickEvenWhenPaused = true;
}
void UNativeAgentComponent::BeginPlay() { Super::BeginPlay(); if (bAutoConnect) Connect(); }
void UNativeAgentComponent::EndPlay(const EEndPlayReason::Type Reason) { Disconnect(); Super::EndPlay(Reason); }
void UNativeAgentComponent::OnUnregister() { Disconnect(); Super::OnUnregister(); }
bool UNativeAgentComponent::Guard()
{
    if (!IsInGameThread()) { LastStatus = NA_WRONG_THREAD; return false; }
    if (!Runtime || !IsValid(GetOwner())) { LastStatus = NA_DISCONNECTED; return false; }
    return true;
}
bool UNativeAgentComponent::Connect()
{
    if (!IsInGameThread()) { LastStatus = NA_WRONG_THREAD; return false; }
    if (Runtime) return true;
    if (!IsValid(GetOwner()) || !GetWorld() || !GetWorld()->IsGameWorld()) { LastStatus = NA_INVALID_ARGUMENT; return false; }
    auto& Module = FNativeAgentRuntimeModule::Get(); Api = Module.Api();
    if (!Api) { LastStatus = NA_UNSUPPORTED; return false; }
    na_runtime_config Config{sizeof(Config), 1, 15, 1};
    LastStatus = Api->na_runtime_create(&Config, &Runtime); if (LastStatus) return false;
    Module.Retain();
    WorldGeneration = FPlatformTime::Cycles64(); if (!WorldGeneration) WorldGeneration = 1;
    Frame = SimNs = EventSequence = ObservationSequence = NextAction = PolicyToken = 0;
    bAgentPaused = bPolicyActive = bMoving = bManualPaused = false;
    na_host_config C{}; C.struct_size = sizeof(C); C.entity_count = 1;
    C.entities[0] = {static_cast<uint64>(GetOwner()->GetUniqueID()) + 1, WorldGeneration};
    auto& M = C.manifest; M.struct_size = sizeof(M); M.schema_major = 1;
    M.directions = NA_GAMER_DIRECTION; M.granted_permissions = NA_PLAYER;
    M.features = NA_HOST_OBSERVE | NA_HOST_RESULTS | NA_HOST_QUERY | NA_HOST_CANCEL | NA_HOST_IDEMPOTENT | NA_HOST_LIFECYCLE;
    M.transport_kind = 1; M.observation_thread = NA_HOST_MAIN_THREAD;
    M.host_id = static_cast<uint64>(GetWorld()->GetUniqueID()) + 1;
    M.instance_id = static_cast<uint64>(GetUniqueID()) + 1; M.world_generation = WorldGeneration;
    M.coordinate_scale = 0.01; M.max_observation_age_ns = 1000000000ULL;
    Text(M.adapter_id, "ue.actor.v1"); Text(M.game_build, "NativeAgentUE-0.18.0"); Text(M.host_protocol, "ue-cabi-1");
    Text(M.coordinate_frame, "ue.left.xyz.cm"); Text(M.observe_command, "actor.observe");
    M.observation_count = 1; Text(M.observations[0].source, "actor.position"); Text(M.observations[0].target, "position");
    M.observations[0].kind = NA_VECTOR3; M.observations[0].permissions = NA_PLAYER; M.observations[0].required = 1;
    M.mapping_count = 2;
    for (uint32 I = 0; I < 2; ++I)
    {
        auto& Mapping = M.mappings[I]; auto& Cap = Mapping.capability;
        Mapping.directions = NA_GAMER_DIRECTION; Cap.struct_size = sizeof(Cap); Cap.required_permissions = NA_PLAYER;
        Cap.execution_thread = NA_HOST_MAIN_THREAD; Cap.idempotency = NA_IDEMPOTENT; Cap.supports_query = 1;
        Text(Cap.name, I == 0 ? "actor.move" : "actor.interact"); Text(Mapping.execute_command, Cap.name);
        Text(Mapping.query_command, "actor.query"); Text(Mapping.cancel_command, "actor.cancel");
    }
    auto& Move = M.mappings[0]; Move.capability.parameter_count = 1;
    Text(Move.capability.parameters[0].name, "destination"); Move.capability.parameters[0].kind = NA_VECTOR3;
    Move.capability.parameters[0].real_min = -100000.0; Move.capability.parameters[0].real_max = 100000.0;
    Move.capability.parameters[0].required = 1; Text(Move.argument_names[0], "destination_cm");
    M.requirement_count = 2;
    for (uint32 I = 0; I < 2; ++I) { Text(M.requirements[I].capability, M.mappings[I].capability.name); M.requirements[I].directions = NA_GAMER_DIRECTION; }
    na_adapter_report Report{}; Report.struct_size = sizeof(Report);
    LastStatus = Api->na_adapter_preflight(&M, NA_GAMER_DIRECTION, &Report);
    if (!LastStatus) LastStatus = Api->na_host_attach(Runtime, &C, &Host);
    na_session_config S{sizeof(S), NA_GAMER_DIRECTION, NA_PLAYER, 0, 1};
    if (!LastStatus) LastStatus = Api->na_session_create(Runtime, Host, &S, &Session);
    na_agent_binding B{sizeof(B), NA_PLAYER, C.entities[0].entity_id, WorldGeneration};
    if (!LastStatus) LastStatus = Api->na_agent_bind(Runtime, Session, &B, &Agent);
    na_debug_config D{sizeof(D), 1024, 127, 0};
    if (!LastStatus) LastStatus = Api->na_debug_open(Runtime, &D);
    if (!LastStatus && Observe()) return true;
    const int32 Failure = LastStatus; Disconnect(); LastStatus = Failure; return false;
}
bool UNativeAgentComponent::Event(uint32 Type)
{
    na_host_event_data E{}; E.struct_size = sizeof(E); E.type = Type; E.sequence = ++EventSequence;
    E.world_generation = WorldGeneration;
    if (Type == NA_HOST_FRAME) { E.host_tick = Frame; E.simulation_ns = SimNs; }
    LastStatus = Api->na_host_event(Runtime, Host, &E); return LastStatus == NA_OK;
}
bool UNativeAgentComponent::Observe()
{
    na_agent_info Info{}; Info.struct_size = sizeof(Info);
    LastStatus = Api->na_agent_get_info(Runtime, Agent, &Info); if (LastStatus) return false;
    Observation = {}; Observation.struct_size = sizeof(Observation); Observation.protocol = {1,0,0,0};
    Observation.identity = Info.identity; Observation.sequence = ++ObservationSequence;
    Observation.host_tick = Frame; Observation.simulation_ns = SimNs; Observation.permissions = NA_PLAYER;
    Api->na_monotonic_ns(&Observation.sampled_monotonic_ns);
    Observation.state_count = 1; Text(Observation.state[0].name, "position"); Observation.state[0].value.kind = NA_VECTOR3;
    const FVector P = GetOwner()->GetActorLocation() * 0.01;
    Observation.state[0].value.vector = {P.X,P.Y,P.Z};
    LastStatus = Api->na_agent_observe(Runtime, Agent, &Observation); return !LastStatus;
}
bool UNativeAgentComponent::Submit(const char* Capability, const FVector* Destination)
{
    if (!Guard()) return false;
    if (bAgentPaused || GetWorld()->IsPaused()) { LastStatus = NA_PAUSED; return false; }
    if (bMoving) { LastStatus = NA_BUSY; return false; }
    if (Destination && (Destination->ContainsNaN() || !FMath::IsFinite(SpeedCmPerSecond) || SpeedCmPerSecond <= 0)) { LastStatus = NA_INVALID_ARGUMENT; return false; }
    if (!Observe()) return false;
    if (Action) { LastStatus = Api->na_action_release(Runtime, Action); if (LastStatus) return false; Action = 0; }
    LastRequest = {}; LastRequest.struct_size = sizeof(LastRequest); LastRequest.protocol = {1,0,0,0};
    LastRequest.identity = Observation.identity; LastRequest.action_id = ++NextAction;
    LastRequest.observation_sequence = Observation.sequence; LastRequest.valid_until_tick = MAX_uint64;
    Text(LastRequest.capability, Capability); uint64 Now = 0; Api->na_monotonic_ns(&Now);
    LastRequest.deadline_monotonic_ns = Now + 30000000000ULL;
    if (Destination)
    {
        LastRequest.parameter_count = 1; Text(LastRequest.parameters[0].name, "destination");
        auto& Value = LastRequest.parameters[0].value; Value.kind = NA_VECTOR3;
        Value.vector = {Destination->X * 0.01, Destination->Y * 0.01, Destination->Z * 0.01};
    }
    LastStatus = Api->na_action_submit(Runtime, Agent, &LastRequest, &Action);
    if (LastStatus) { UE_LOG(LogNativeAgentBridge,Warning,TEXT("Action submit rejected: %d"),LastError()); return false; }
    na_dispatch Dispatch{}; Dispatch.struct_size = sizeof(Dispatch);
    LastStatus = Api->na_action_prepare(Runtime, Action, NA_ADAPTER_EXECUTE, Now + 30000000000ULL, &Dispatch);
    if (LastStatus) { UE_LOG(LogNativeAgentBridge,Warning,TEXT("Action prepare rejected: %d"),LastError()); return false; }
    uint32 State = NA_FAILED;
    if (Destination)
    {
        const auto& V = Dispatch.packet.parameters[0].value.vector;
        MoveDestination = FVector(V.x,V.y,V.z); bMoving = true; State = NA_RUNNING;
        UE_LOG(LogNativeAgentBridge,Display,TEXT("Move admitted; destination %s"),*MoveDestination.ToString());
    }
    else if (IsValid(InteractionTarget) && InteractionTarget->GetClass()->ImplementsInterface(UNativeAgentInteractable::StaticClass()))
        State = INativeAgentInteractable::Execute_NativeAgentInteract(InteractionTarget, GetOwner()) ? NA_SUCCEEDED : NA_FAILED;
    na_command_reply ReplyData{}; ReplyData.struct_size = sizeof(ReplyData); ReplyData.identity = Dispatch.packet.identity;
    ReplyData.request_id = Dispatch.packet.request_id; ReplyData.action_id = Dispatch.packet.action_id;
    ReplyData.confirmed = 1; ReplyData.state = State;
    na_action_info Info{}; Info.struct_size = sizeof(Info);
    LastStatus = Api->na_action_complete(Runtime, Dispatch.lease, &ReplyData, &Info);
    LastActionState = Info.state;
    if (LastStatus) bMoving = false;
    return LastStatus == NA_OK && State != NA_FAILED;
}
bool UNativeAgentComponent::MoveToLocation(FVector DestinationCm) { return Submit("actor.move", &DestinationCm); }
bool UNativeAgentComponent::Interact() { return Submit("actor.interact", nullptr); }
bool UNativeAgentComponent::Reply(uint32 State, uint32 Operation)
{
    na_dispatch D{}; D.struct_size = sizeof(D); uint64 Now = 0; Api->na_monotonic_ns(&Now);
    LastStatus = Api->na_action_prepare(Runtime, Action, Operation, Now + 1000000000ULL, &D); if (LastStatus) return false;
    na_command_reply R{}; R.struct_size = sizeof(R); R.identity = D.packet.identity;
    R.request_id = D.packet.request_id; R.action_id = D.packet.action_id; R.confirmed = 1; R.state = State;
    na_action_info I{}; I.struct_size = sizeof(I);
    LastStatus = Api->na_action_complete(Runtime, D.lease, &R, &I); LastActionState = I.state; return !LastStatus;
}
bool UNativeAgentComponent::RepeatLastAction()
{
    if (!Guard() || !Action) return false;
    na_handle Repeated = 0; LastStatus = Api->na_action_submit(Runtime, Agent, &LastRequest, &Repeated);
    return LastStatus == NA_OK && Repeated == Action;
}
void UNativeAgentComponent::ResolvePolicy(bool bInterrupted)
{
    if (!bPolicyActive) return;
    if (bInterrupted) Api->na_policy_interrupt(Runtime, Agent);
    if (PolicyToken) Api->na_policy_resolve(Runtime, Agent, PolicyToken, bInterrupted ? NA_POLICY_INTERRUPTED : (LastActionState == NA_SUCCEEDED ? NA_POLICY_SUCCEEDED : NA_POLICY_FAILED));
    PolicyToken = 0;
    if (bInterrupted) { Api->na_policy_clear(Runtime, Agent); bPolicyActive = false; }
}
bool UNativeAgentComponent::Interrupt()
{
    if (!Guard()) return false;
    if (bMoving)
    {
        bMoving = false; // Stop the actual host effect before confirming cancellation.
        LastStatus = Api->na_action_cancel(Runtime, Action);
        if (LastStatus || !Reply(NA_CANCELLED, NA_ADAPTER_CANCEL)) return false;
    }
    ResolvePolicy(true); return true;
}
bool UNativeAgentComponent::SetAgentPaused(bool bPaused)
{
    if (!Guard()) return false;
    bManualPaused = bPaused;
    return UpdatePause();
}
bool UNativeAgentComponent::UpdatePause()
{
    const bool bPaused = bManualPaused || GetWorld()->IsPaused();
    if (bPaused == bAgentPaused) return true;
    if (bPaused && !Interrupt()) return false;
    if (!Event(bPaused ? NA_HOST_PAUSE : NA_HOST_RESUME)) return false;
    bAgentPaused = bPaused; return true;
}
bool UNativeAgentComponent::StartLocalMove(FVector DestinationCm)
{
    if (!Guard() || !Interrupt()) return false;
    if (DestinationCm.ContainsNaN()) { LastStatus = NA_INVALID_ARGUMENT; return false; }
    na_policy_graph Graph{}; Graph.struct_size = sizeof(Graph); Graph.version = 1; Graph.node_count = 1;
    auto& N = Graph.nodes[0]; N.kind = NA_POLICY_ACTION; N.timeout_ns = 30000000000ULL; Text(N.key, "actor.move");
    N.parameter_count = 1; Text(N.parameters[0].name, "destination"); N.parameters[0].value.kind = NA_VECTOR3;
    N.parameters[0].value.vector = {DestinationCm.X * 0.01,DestinationCm.Y * 0.01,DestinationCm.Z * 0.01};
    LastStatus = Api->na_policy_load(Runtime, Agent, &Graph); bPolicyActive = LastStatus == NA_OK;
    return bPolicyActive;
}
void UNativeAgentComponent::TickPolicy()
{
    if (!bPolicyActive) return;
    na_policy_tick_input Input{}; Input.struct_size = sizeof(Input); Input.max_visits = 32; Input.budget_ns = 1000000; Input.observation = Observation;
    na_policy_state State{}; State.struct_size = sizeof(State);
    LastStatus = Api->na_policy_tick(Runtime, Agent, &Input, &State);
    if (LastStatus || State.cancel_requested) { Interrupt(); return; }
    if (State.state != NA_POLICY_RUNNING) { Api->na_policy_clear(Runtime, Agent); bPolicyActive = false; return; }
    if (State.token && State.token != PolicyToken)
    {
        PolicyToken = State.token;
        if (State.request_kind != NA_POLICY_ACTION || State.parameter_count != 1 || FCStringAnsi::Strcmp(State.key,"actor.move"))
        { LastActionState = NA_FAILED; ResolvePolicy(); return; }
        const auto& V = State.parameters[0].value.vector;
        if (!MoveToLocation(FVector(V.x,V.y,V.z) * 100.0)) { LastActionState = NA_FAILED; ResolvePolicy(); }
    }
}
void UNativeAgentComponent::TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* TickFunction)
{
    Super::TickComponent(DeltaTime, TickType, TickFunction);
    if (!Runtime || !Guard()) return;
    if (!UpdatePause()) return;
    if (bAgentPaused) return;
    ++Frame; SimNs += static_cast<uint64>(FMath::Max(0.0f, DeltaTime) * 1000000000.0);
    if (!Event(NA_HOST_FRAME) || !Observe()) return;
    if (bMoving)
    {
        na_action_info Info{}; Info.struct_size = sizeof(Info);
        LastStatus = Api->na_action_get(Runtime, Action, &Info);
        if (LastStatus || Info.validity_status || Info.state == NA_OUTCOME_UNKNOWN) { bMoving = false; ResolvePolicy(true); return; }
        uint64 Now = 0; Api->na_monotonic_ns(&Now);
        if (Now >= LastRequest.deadline_monotonic_ns)
        {
            bMoving = false; Reply(NA_FAILED, NA_ADAPTER_QUERY); ResolvePolicy(true); LastStatus = NA_DEADLINE_EXCEEDED; return;
        }
        const FVector Next = FMath::VInterpConstantTo(GetOwner()->GetActorLocation(), MoveDestination, DeltaTime, SpeedCmPerSecond);
        FHitResult Hit; const bool bMoved = GetOwner()->SetActorLocation(Next, true, &Hit);
        if (!bMoved || Hit.bBlockingHit || GetOwner()->GetActorLocation().Equals(MoveDestination, 0.1))
        {
            UE_LOG(LogNativeAgentBridge,Display,TEXT("Move host result: moved=%d blocking=%d position=%s"),bMoved,Hit.bBlockingHit,*GetOwner()->GetActorLocation().ToString());
            bMoving = false;
            Reply(bMoved && !Hit.bBlockingHit ? NA_SUCCEEDED : NA_FAILED, NA_ADAPTER_QUERY); ResolvePolicy();
        }
    }
    TickPolicy();
}
bool UNativeAgentComponent::Disconnect()
{
    if (!IsInGameThread()) { LastStatus = NA_WRONG_THREAD; return false; }
    if (!Runtime) return true;
    // Interrupted policies and action acknowledgements are drained before retiring handles.
    Interrupt();
    if (Action) { Api->na_action_release(Runtime, Action); Action = 0; }
    if (Agent) { Api->na_policy_clear(Runtime, Agent); Api->na_agent_unbind(Runtime, Agent); Agent = 0; }
    if (Session) { Api->na_session_destroy(Runtime, Session); Session = 0; }
    if (Host) { Event(NA_HOST_DISCONNECTED); Api->na_host_detach(Runtime, Host); Host = 0; }
    Api->na_debug_close(Runtime);
    LastStatus = Api->na_runtime_destroy(Runtime);
    if (LastStatus) return false;
    Runtime = 0; Api = nullptr; FNativeAgentRuntimeModule::Get().Release(); return true;
}
bool UNativeAgentComponent::Reconnect() { return Disconnect() && Connect(); }
bool UNativeAgentComponent::ReadDebug(na_debug_agent_state& State) const
{
    if (!IsInGameThread() || !Runtime) return false;
    State = {}; State.struct_size = sizeof(State); return Api->na_debug_agent(Runtime, Agent, &State) == NA_OK;
}
bool UNativeAgentComponent::ExportTrace(const FString& Filename) const
{
    if (!IsInGameThread() || !Runtime) return false;
    FString Json = TEXT("{\"format\":\"native-agent-ue-trace-v1\",\"observational_only\":true,\"events\":[");
    na_trace_query Q{}; Q.struct_size = sizeof(Q); bool First = true;
    for (int32 PageIndex = 0; PageIndex < 33; ++PageIndex)
    {
        na_trace_page P{}; P.struct_size = sizeof(P);
        if (Api->na_trace_read(Runtime, &Q, &P) != NA_OK) return false;
        for (uint32 I = 0; I < P.count; ++I)
        {
            const auto& E = P.events[I]; if (!First) Json += TEXT(","); First = false;
            Json += FString::Printf(TEXT("{\"sequence\":%llu,\"operation\":%u,\"stage\":%u,\"status\":%u,\"state\":%u,\"agent\":%llu,\"world\":%llu,\"action_id\":%llu,\"duration_ns\":%llu}"),
                static_cast<uint64>(E.sequence), E.operation,E.stage,E.status,E.state,static_cast<uint64>(E.agent),static_cast<uint64>(E.identity.world_generation),static_cast<uint64>(E.action_id),static_cast<uint64>(E.duration_ns));
        }
        if (!P.count || P.next_sequence <= Q.after_sequence) break;
        Q.after_sequence = P.next_sequence;
    }
    Json += TEXT("]}"); IFileManager::Get().MakeDirectory(*FPaths::GetPath(Filename), true);
    return FFileHelper::SaveStringToFile(Json, *Filename, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
}
