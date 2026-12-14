#include "NativeAgentSample.h"
#include "Modules/ModuleManager.h"
#include "Components/StaticMeshComponent.h"
#include "AIController.h"
#include "BehaviorTree/BehaviorTree.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "BehaviorTree/Composites/BTComposite_Sequence.h"
#include "BTTask_NativeAgentMove.h"
#include "UObject/ConstructorHelpers.h"
#include "Kismet/GameplayStatics.h"
#include "Engine/World.h"
#include "Async/Async.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Misc/FileHelper.h"
#include "HAL/FileManager.h"
#include "HAL/PlatformMisc.h"
#include "HAL/PlatformTime.h"
#include "Dom/JsonObject.h"
#include "Serialization/JsonSerializer.h"
IMPLEMENT_PRIMARY_GAME_MODULE(FDefaultGameModuleImpl, NativeAgentSample, "NativeAgentSample");
DEFINE_LOG_CATEGORY_STATIC(LogNativeAgentSample, Log, All);
int32 ANativeAgentSampleGameMode::TravelCount = 0;
int32 ANativeAgentSampleGameMode::ChecksBeforeTravel = 0;
bool ANativeAgentSampleGameMode::PassedBeforeTravel = true;
TArray<TSharedPtr<FJsonValue>> ANativeAgentSampleGameMode::RowsBeforeTravel;

ANativeAgentSamplePawn::ANativeAgentSamplePawn()
{
    auto Mesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("ExistingActorBody")); RootComponent = Mesh;
    static ConstructorHelpers::FObjectFinder<UStaticMesh> Cube(TEXT("/Engine/BasicShapes/Cube.Cube"));
    Mesh->SetStaticMesh(Cube.Object); Mesh->SetMobility(EComponentMobility::Movable); Mesh->SetWorldScale3D(FVector(0.3)); Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Agent = CreateDefaultSubobject<UNativeAgentComponent>(TEXT("NativeAgent")); Agent->SpeedCmPerSecond = 600;
    AIControllerClass = AAIController::StaticClass(); AutoPossessAI = EAutoPossessAI::Disabled;
}
ANativeAgentSampleSwitch::ANativeAgentSampleSwitch()
{
    auto Mesh = CreateDefaultSubobject<UStaticMeshComponent>(TEXT("SwitchBody")); RootComponent = Mesh;
    static ConstructorHelpers::FObjectFinder<UStaticMesh> Cube(TEXT("/Engine/BasicShapes/Cube.Cube"));
    Mesh->SetStaticMesh(Cube.Object); Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision); Mesh->SetWorldScale3D(FVector(0.5));
}
bool ANativeAgentSampleSwitch::NativeAgentInteract_Implementation(AActor* InstigatorActor)
{
    if (!IsInGameThread() || !IsValid(InstigatorActor) || FVector::Dist(InstigatorActor->GetActorLocation(), GetActorLocation()) > 500) return false;
    ++Interactions; return true;
}
ANativeAgentSampleGameMode::ANativeAgentSampleGameMode() { PrimaryActorTick.bCanEverTick = true; PrimaryActorTick.bTickEvenWhenPaused = true; DefaultPawnClass = nullptr; }
void ANativeAgentSampleGameMode::Expect(bool Condition, const FString& Name)
{
    bPassed &= Condition; auto Row = MakeShared<FJsonObject>(); Row->SetStringField(TEXT("name"), Name); Row->SetBoolField(TEXT("passed"), Condition);
    Checks.Add(MakeShared<FJsonValueObject>(Row));
    UE_LOG(LogNativeAgentSample, Display, TEXT("N18_CHECK %s %s"), Condition ? TEXT("PASS") : TEXT("FAIL"), *Name);
}
void ANativeAgentSampleGameMode::Advance(int32 NewStage) { Stage = NewStage; StageTime = GetWorld()->GetTimeSeconds(); }
void ANativeAgentSampleGameMode::BeginPlay()
{
    Super::BeginPlay(); Started = GetWorld()->GetTimeSeconds(); StageTime = Started;
    Pawn = GetWorld()->SpawnActor<ANativeAgentSamplePawn>(FVector(50,0,100), FRotator::ZeroRotator);
    Switch = GetWorld()->SpawnActor<ANativeAgentSampleSwitch>(FVector(250,100,100), FRotator::ZeroRotator);
    if (!Pawn || !Switch) { Expect(false, TEXT("spawn real UE actors")); Finish(); return; }
    Pawn->Agent->InteractionTarget = Switch;
    Expect(Pawn->Agent->IsConnected(), TEXT("shared core connected on existing actor"));
    Expect(Pawn->GetActorLocation().Equals(FVector(50,0,100)) && Switch->Interactions == 7, TEXT("attach preserves position and existing game state"));
    if (TravelCount > 0)
    {
        na_agent_info Info{}; Info.struct_size = sizeof(Info);
        Expect(FNativeAgentRuntimeModule::Get().RuntimeCount() == 1, TEXT("world travel drained old runtime before new world"));
        Expect(Pawn->Agent->MoveToLocation(FVector(200,0,100)), TEXT("new world accepts fresh action"));
        Advance(20); return;
    }
    RowsBeforeTravel.Reset();
    auto Component = Pawn->Agent.Get();
    const bool WrongAccepted = Async(EAsyncExecution::ThreadPool, [Component]() { return Component->MoveToLocation(FVector(999,0,100)); }).Get();
    Expect(!WrongAccepted && Component->LastError() == NA_WRONG_THREAD, TEXT("worker thread rejected before UObject access"));
    Expect(!Component->MoveToLocation(FVector(1e12,0,0)) && Component->LastError() == NA_INVALID_ARGUMENT && Pawn->GetActorLocation().Equals(FVector(50,0,100)),TEXT("out-of-range vector rejected without game effect"));
    Expect(Component->StartLocalMove(FVector(200,0,100)), TEXT("local core policy loaded without LLM"));
    Advance(1);
}
void ANativeAgentSampleGameMode::Tick(float DeltaSeconds)
{
    Super::Tick(DeltaSeconds); if (bDone || !Pawn) return;
    auto C = Pawn->Agent; const double Elapsed = GetWorld()->GetTimeSeconds() - StageTime;
    if (GetWorld()->GetTimeSeconds() - Started > 20) { Expect(false,TEXT("scenario deadline")); Finish(); return; }
    if (GFrameCounter % 60 == 0) UE_LOG(LogNativeAgentSample,Display,TEXT("N18_PROGRESS stage=%d action=%d status=%d position=%s"),Stage,C->ActionState(),C->LastError(),*Pawn->GetActorLocation().ToString());
    switch (Stage)
    {
    case 1:
        if (C->ActionState() != NA_SUCCEEDED || !Pawn->GetActorLocation().Equals(FVector(200,0,100),0.2)) break;
        Expect(true,TEXT("local core policy actually moved actor 150cm"));
        Expect(C->Interact() && Switch->Interactions == 8,TEXT("real UE interface interaction confirmed by host"));
        Expect(C->RepeatLastAction() && Switch->Interactions == 8,TEXT("duplicate action returns original without duplicate effect"));
        C->InteractionTarget = nullptr;
        Expect(!C->Interact() && C->ActionState() == NA_FAILED && Switch->Interactions == 8,TEXT("missing interaction capability fails without effect"));
        C->InteractionTarget = Switch;
        Expect(C->SetAgentPaused(true),TEXT("pause confirmed"));
        Expect(!C->MoveToLocation(FVector(1000,0,100)) && C->LastError() == NA_PAUSED,TEXT("paused action rejected"));
        StoppedAt = Pawn->GetActorLocation(); Advance(2); break;
    case 2:
        if (Elapsed < 0.1) break;
        Expect(Pawn->GetActorLocation().Equals(StoppedAt),TEXT("paused frames produce no movement"));
        Expect(C->SetAgentPaused(false) && C->MoveToLocation(FVector(1000,0,100)),TEXT("resume starts fresh movement"));
        Advance(3); break;
    case 3:
        if (FVector::Dist(Pawn->GetActorLocation(),StoppedAt) < 20) break;
        Expect(C->Interrupt() && C->ActionState() == NA_CANCELLED,TEXT("mid-move cancellation host-confirmed"));
        StoppedAt = Pawn->GetActorLocation(); Advance(4); break;
    case 4:
    {
        if (Elapsed < 0.15) break;
        Expect(Pawn->GetActorLocation().Equals(StoppedAt),TEXT("no effects after cancellation"));
        OldRuntime = C->RuntimeHandle(); OldAgent = C->AgentHandle();
        Expect(C->MoveToLocation(FVector(1000,0,100)) && C->Reconnect(),TEXT("disconnect mid-move drains and reconnects"));
        Expect(Pawn->GetActorLocation().Equals(StoppedAt),TEXT("reconnect preserves authoritative actor state"));
        {
            na_agent_info Info{}; Info.struct_size = sizeof(Info);
            const auto A = FNativeAgentRuntimeModule::Get().Api();
            Expect(A->na_agent_get_info(OldRuntime,OldAgent,&Info) == NA_INVALID_HANDLE,TEXT("old runtime and agent handles rejected"));
            Expect(C->AgentHandle() != OldAgent,TEXT("reconnect creates new identity"));
        }
        Controller = GetWorld()->SpawnActor<AAIController>(); Controller->Possess(Pawn);
        Tree = NewObject<UBehaviorTree>(this); auto Root = NewObject<UBTComposite_Sequence>(Tree); Tree->RootNode = Root;
        {
            auto Task = NewObject<UBTTask_NativeAgentMove>(Tree); Task->DestinationCm = FVector(450,0,100);
            FBTCompositeChild Child; Child.ChildTask = Task; Root->Children.Add(Child);
        }
        Expect(Controller->RunBehaviorTree(Tree),TEXT("actual UE behavior tree started")); Advance(5); break;
    }
    case 5:
        if (C->ActionState() != NA_SUCCEEDED || !Pawn->GetActorLocation().Equals(FVector(450,0,100),0.2)) break;
        Expect(true,TEXT("UE behavior tree task completed shared-core movement"));
        if (auto BT = Cast<UBehaviorTreeComponent>(Controller->GetBrainComponent())) BT->StopTree(EBTStopMode::Forced);
        {
            na_debug_agent_state Debug{}; Expect(C->ReadDebug(Debug) && Debug.identity.world_generation && Debug.observation_sequence,TEXT("N17 live query available in UE"));
            FString Dir; FParse::Value(FCommandLine::Get(),TEXT("NativeAgentEvidence="),Dir);
            if (Dir.IsEmpty()) Dir = FPaths::ProjectSavedDir()/TEXT("N18");
            Expect(C->ExportTrace(Dir/TEXT("trace.json")),TEXT("numeric trace exported"));
        }
        OldRuntime = C->RuntimeHandle(); OldAgent = C->AgentHandle();
        Expect(C->MoveToLocation(FVector(900,0,100)),TEXT("action active before actor destruction"));
        Pawn->Destroy();
        {
            na_agent_info Info{}; Info.struct_size = sizeof(Info);
            Expect(FNativeAgentRuntimeModule::Get().Api()->na_agent_get_info(OldRuntime,OldAgent,&Info) == NA_INVALID_HANDLE,TEXT("actor EndPlay invalidates core handles"));
            Expect(FNativeAgentRuntimeModule::Get().RuntimeCount() == 0,TEXT("actor destruction drains every runtime"));
        }
        Pawn = GetWorld()->SpawnActor<ANativeAgentSamplePawn>(FVector(50,0,100), FRotator::ZeroRotator);
        Expect(Pawn && Pawn->Agent->MoveToLocation(FVector(800,0,100)),TEXT("active bound actor exists during world transition"));
        RowsBeforeTravel = Checks;
        ChecksBeforeTravel = Checks.Num(); PassedBeforeTravel = bPassed; TravelCount = 1;
        UGameplayStatics::OpenLevel(this,TEXT("NativeAgentMap")); break;
    case 20:
        if (C->ActionState() != NA_SUCCEEDED || !Pawn->GetActorLocation().Equals(FVector(200,0,100),0.2)) break;
        Expect(true,TEXT("fresh action completes after world travel"));
        Expect(C->MoveToLocation(FVector(1000,0,100)),TEXT("active move before actual world pause"));
        StoppedAt = Pawn->GetActorLocation();
        Expect(UGameplayStatics::SetGamePaused(this,true),TEXT("actual Unreal world paused"));
        RealPausedAt = FPlatformTime::Seconds(); Advance(21); break;
    case 21:
        if (FPlatformTime::Seconds() - RealPausedAt < 0.1) break;
        Expect(C->ActionState() == NA_CANCELLED && Pawn->GetActorLocation().Equals(StoppedAt),TEXT("paused world ticks stop and confirm active action"));
        Expect(C->SetAgentPaused(true),TEXT("manual pause can coexist with world pause"));
        Expect(UGameplayStatics::SetGamePaused(this,false),TEXT("actual Unreal world resumed"));
        Advance(22); break;
    case 22:
        if (Elapsed < 0.1) break;
        Expect(!C->MoveToLocation(FVector(300,0,100)) && C->LastError() == NA_PAUSED,TEXT("world resume preserves explicit manual pause"));
        Expect(C->SetAgentPaused(false) && C->MoveToLocation(FVector(300,0,100)),TEXT("fresh move after both pause sources cleared")); Advance(23); break;
    case 23:
        if (C->ActionState() != NA_SUCCEEDED || !Pawn->GetActorLocation().Equals(FVector(300,0,100),0.2)) break;
        Expect(C->Disconnect() && FNativeAgentRuntimeModule::Get().RuntimeCount() == 0,TEXT("final shutdown has zero live runtimes"));
        bPassed &= PassedBeforeTravel; Finish(); break;
    }
}
void ANativeAgentSampleGameMode::Finish()
{
    bDone = true; auto Result = MakeShared<FJsonObject>(); Result->SetStringField(TEXT("task"),TEXT("N18"));
    Result->SetStringField(TEXT("status"),bPassed ? TEXT("passed") : TEXT("failed"));
    Result->SetStringField(TEXT("world_type"),GetWorld()->WorldType == EWorldType::PIE ? TEXT("PIE") : TEXT("Game"));
    Result->SetBoolField(TEXT("requires_cooked_data"),FPlatformProperties::RequiresCookedData());
    Result->SetNumberField(TEXT("checks_before_travel"),ChecksBeforeTravel); Result->SetArrayField(TEXT("checks_before_travel_rows"),RowsBeforeTravel); Result->SetArrayField(TEXT("checks"),Checks);
    Result->SetNumberField(TEXT("live_runtimes"),FNativeAgentRuntimeModule::Get().RuntimeCount());
    Result->SetNumberField(TEXT("final_stage"),Stage);
    if (Pawn && Pawn->Agent)
    {
        Result->SetNumberField(TEXT("last_error"),Pawn->Agent->LastError());
        Result->SetNumberField(TEXT("action_state"),Pawn->Agent->ActionState());
        Result->SetStringField(TEXT("position_cm"),Pawn->GetActorLocation().ToString());
    }
    FString Json; auto Writer = TJsonWriterFactory<>::Create(&Json); FJsonSerializer::Serialize(Result,Writer);
    FString Dir; FParse::Value(FCommandLine::Get(),TEXT("NativeAgentEvidence="),Dir); if (Dir.IsEmpty()) Dir = FPaths::ProjectSavedDir()/TEXT("N18");
    IFileManager::Get().MakeDirectory(*Dir,true); FFileHelper::SaveStringToFile(Json,*(Dir/TEXT("result.json")),FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM);
    if (Pawn && Pawn->Agent->IsConnected()) Pawn->Agent->ExportTrace(Dir/TEXT("failure-trace.json"));
    UE_LOG(LogNativeAgentSample,Display,TEXT("N18_RESULT %s"),bPassed ? TEXT("passed") : TEXT("failed"));
    if (FParse::Param(FCommandLine::Get(),TEXT("NativeAgentAutoExit"))) FPlatformMisc::RequestExitWithStatus(false,bPassed ? 0 : 1);
}
