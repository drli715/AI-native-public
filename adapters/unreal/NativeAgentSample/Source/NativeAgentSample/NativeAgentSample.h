#pragma once
#include "CoreMinimal.h"
#include "GameFramework/GameModeBase.h"
#include "GameFramework/Pawn.h"
#include "NativeAgentInteractable.h"
#include "NativeAgentComponent.h"
#include "NativeAgentSample.generated.h"

UCLASS()
class NATIVEAGENTSAMPLE_API ANativeAgentSamplePawn : public APawn
{
    GENERATED_BODY()
public:
    ANativeAgentSamplePawn();
    UPROPERTY(VisibleAnywhere) TObjectPtr<UNativeAgentComponent> Agent;
};
UCLASS()
class NATIVEAGENTSAMPLE_API ANativeAgentSampleSwitch : public AActor, public INativeAgentInteractable
{
    GENERATED_BODY()
public:
    ANativeAgentSampleSwitch();
    int32 Interactions = 7;
    virtual bool NativeAgentInteract_Implementation(AActor* InstigatorActor) override;
};
UCLASS()
class NATIVEAGENTSAMPLE_API ANativeAgentSampleGameMode : public AGameModeBase
{
    GENERATED_BODY()
public:
    ANativeAgentSampleGameMode();
    virtual void BeginPlay() override;
    virtual void Tick(float DeltaSeconds) override;
    bool bDone = false, bPassed = true;
    static int32 TravelCount;
    static int32 ChecksBeforeTravel;
    static bool PassedBeforeTravel;
    static TArray<TSharedPtr<class FJsonValue>> RowsBeforeTravel;
private:
    UPROPERTY() TObjectPtr<ANativeAgentSamplePawn> Pawn;
    UPROPERTY() TObjectPtr<ANativeAgentSampleSwitch> Switch;
    UPROPERTY() TObjectPtr<class AAIController> Controller;
    UPROPERTY() TObjectPtr<class UBehaviorTree> Tree;
    TArray<TSharedPtr<class FJsonValue>> Checks;
    int32 Stage = 0;
    double StageTime = 0, Started = 0, RealPausedAt = 0;
    FVector StoppedAt = FVector::ZeroVector;
    na_handle OldRuntime = 0, OldAgent = 0;
    void Expect(bool Condition, const FString& Name);
    void Advance(int32 NewStage);
    void Finish();
};
