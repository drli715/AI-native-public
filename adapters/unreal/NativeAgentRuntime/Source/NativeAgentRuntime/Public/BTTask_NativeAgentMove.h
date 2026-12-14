#pragma once
#include "CoreMinimal.h"
#include "BehaviorTree/BTTaskNode.h"
#include "NativeAgentComponent.h"
#include "BTTask_NativeAgentMove.generated.h"
UCLASS()
class NATIVEAGENTRUNTIME_API UBTTask_NativeAgentMove : public UBTTaskNode
{
    GENERATED_BODY()
public:
    UBTTask_NativeAgentMove();
    UPROPERTY(EditAnywhere, Category="Native Agent") FVector DestinationCm = FVector(200,0,100);
    virtual EBTNodeResult::Type ExecuteTask(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory) override;
    virtual EBTNodeResult::Type AbortTask(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory) override;
    virtual void TickTask(UBehaviorTreeComponent& OwnerComp, uint8* NodeMemory, float DeltaSeconds) override;
private:
    TWeakObjectPtr<UNativeAgentComponent> AgentComponent;
};
