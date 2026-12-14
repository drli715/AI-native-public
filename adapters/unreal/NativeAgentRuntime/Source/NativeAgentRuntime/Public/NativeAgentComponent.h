#pragma once
#include "CoreMinimal.h"
#include "Components/ActorComponent.h"
#include "NativeAgentRuntimeModule.h"
#include <atomic>
#include "NativeAgentComponent.generated.h"

UCLASS(ClassGroup=(AI), meta=(BlueprintSpawnableComponent))
class NATIVEAGENTRUNTIME_API UNativeAgentComponent : public UActorComponent
{
    GENERATED_BODY()
public:
    UNativeAgentComponent();
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Native Agent") bool bAutoConnect = true;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Native Agent") float SpeedCmPerSecond = 200.0f;
    UPROPERTY(EditAnywhere, BlueprintReadWrite, Category="Native Agent") TObjectPtr<AActor> InteractionTarget;
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool Connect();
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool Disconnect();
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool Reconnect();
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool MoveToLocation(FVector DestinationCm);
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool Interact();
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool Interrupt();
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool SetAgentPaused(bool bPaused);
    UFUNCTION(BlueprintCallable, Category="Native Agent") bool StartLocalMove(FVector DestinationCm);
    UFUNCTION(BlueprintPure, Category="Native Agent") int32 ActionState() const { return LastActionState; }
    UFUNCTION(BlueprintPure, Category="Native Agent") int32 LastError() const { return LastStatus.load(std::memory_order_relaxed); }
    UFUNCTION(BlueprintPure, Category="Native Agent") bool IsConnected() const { return Runtime != 0; }
    bool RepeatLastAction();
    bool ReadDebug(na_debug_agent_state& State) const;
    bool ExportTrace(const FString& Filename) const;
    na_handle RuntimeHandle() const { return Runtime; }
    na_handle AgentHandle() const { return Agent; }
    virtual void TickComponent(float DeltaTime, ELevelTick TickType, FActorComponentTickFunction* ThisTickFunction) override;
protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type Reason) override;
    virtual void OnUnregister() override;
private:
    const FNativeAgentApi* Api = nullptr;
    na_handle Runtime = 0, Host = 0, Session = 0, Agent = 0, Action = 0;
    na_action LastRequest{};
    na_observation Observation{};
    uint64 EventSequence = 0, Frame = 0, SimNs = 0, ObservationSequence = 0, NextAction = 0, WorldGeneration = 0, PolicyToken = 0;
    std::atomic<int32> LastStatus{NA_OK};
    int32 LastActionState = NA_ACCEPTED;
    bool bMoving = false, bAgentPaused = false, bPolicyActive = false, bManualPaused = false;
    FVector MoveDestination = FVector::ZeroVector;
    bool Guard();
    bool UpdatePause();
    bool Observe();
    bool Event(uint32 Type);
    bool Submit(const char* Capability, const FVector* Destination);
    bool Reply(uint32 State, uint32 Operation);
    void ResolvePolicy(bool bInterrupted = false);
    void TickPolicy();
};
