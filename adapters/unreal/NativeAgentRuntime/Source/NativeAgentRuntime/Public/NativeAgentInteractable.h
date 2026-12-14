#pragma once
#include "CoreMinimal.h"
#include "UObject/Interface.h"
#include "NativeAgentInteractable.generated.h"
UINTERFACE(BlueprintType)
class NATIVEAGENTRUNTIME_API UNativeAgentInteractable : public UInterface { GENERATED_BODY() };
class NATIVEAGENTRUNTIME_API INativeAgentInteractable
{
    GENERATED_BODY()
public:
    // Host owns the effect and confirms whether it happened. Runs only on the game thread.
    UFUNCTION(BlueprintNativeEvent, BlueprintCallable, Category="Native Agent")
    bool NativeAgentInteract(AActor* InstigatorActor);
};
