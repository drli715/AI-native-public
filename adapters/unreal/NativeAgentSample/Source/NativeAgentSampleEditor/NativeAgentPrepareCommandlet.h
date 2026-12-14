#pragma once
#include "CoreMinimal.h"
#include "Commandlets/Commandlet.h"
#include "NativeAgentPrepareCommandlet.generated.h"
UCLASS()
class UNativeAgentPrepareCommandlet : public UCommandlet
{
    GENERATED_BODY()
public:
    UNativeAgentPrepareCommandlet();
    virtual int32 Main(const FString& Params) override;
};
