#include "BTTask_NativeAgentMove.h"
#include "BehaviorTree/BehaviorTreeComponent.h"
#include "AIController.h"
UBTTask_NativeAgentMove::UBTTask_NativeAgentMove() { NodeName = TEXT("Native Agent Move (C ABI)"); bCreateNodeInstance = true; bNotifyTick = true; }
EBTNodeResult::Type UBTTask_NativeAgentMove::ExecuteTask(UBehaviorTreeComponent& OwnerComp, uint8*)
{
    const auto Controller = OwnerComp.GetAIOwner();
    AgentComponent = Controller && Controller->GetPawn() ? Controller->GetPawn()->FindComponentByClass<UNativeAgentComponent>() : nullptr;
    return AgentComponent.IsValid() && AgentComponent->MoveToLocation(DestinationCm) ? EBTNodeResult::InProgress : EBTNodeResult::Failed;
}
void UBTTask_NativeAgentMove::TickTask(UBehaviorTreeComponent& OwnerComp, uint8*, float)
{
    if (!AgentComponent.IsValid()) { FinishLatentTask(OwnerComp, EBTNodeResult::Failed); return; }
    const int32 State = AgentComponent->ActionState();
    if (State == NA_SUCCEEDED) FinishLatentTask(OwnerComp, EBTNodeResult::Succeeded);
    else if (State == NA_FAILED || State == NA_CANCELLED || State == NA_OUTCOME_UNKNOWN) FinishLatentTask(OwnerComp, EBTNodeResult::Failed);
}
EBTNodeResult::Type UBTTask_NativeAgentMove::AbortTask(UBehaviorTreeComponent&, uint8*)
{
    return !AgentComponent.IsValid() || AgentComponent->Interrupt() ? EBTNodeResult::Aborted : EBTNodeResult::InProgress;
}
