#include "Modules/ModuleManager.h"
#include "NativeAgentPrepareCommandlet.h"
#include "NativeAgentSample.h"
#include "Tests/AutomationEditorCommon.h"
#include "FileHelpers.h"
#include "Misc/AutomationTest.h"
#include "Engine/World.h"
#include "EngineUtils.h"
#include "HAL/PlatformTime.h"
#include "UObject/SavePackage.h"
#include "UObject/Package.h"
#include "Misc/Paths.h"
IMPLEMENT_MODULE(FDefaultModuleImpl, NativeAgentSampleEditor)
UNativeAgentPrepareCommandlet::UNativeAgentPrepareCommandlet() { IsClient = false; IsEditor = true; IsServer = false; LogToConsole = true; }
int32 UNativeAgentPrepareCommandlet::Main(const FString&)
{
    UPackage* Package = CreatePackage(TEXT("/Game/NativeAgentMap"));
    UWorld* World = UWorld::CreateWorld(EWorldType::Editor,false,TEXT("NativeAgentMap"),Package);
    if (!World) return 1;
    World->SetFlags(RF_Public | RF_Standalone);
    Package->SetPackageFlags(PKG_ContainsMap);
    FSavePackageArgs Args; Args.TopLevelFlags = RF_Public | RF_Standalone; Args.SaveFlags = SAVE_NoError;
    const bool Saved = UPackage::SavePackage(Package,World,*(FPaths::ProjectContentDir()/TEXT("NativeAgentMap.umap")),Args);
    World->DestroyWorld(false);
    return Saved ? 0 : 2;
}
#if WITH_AUTOMATION_TESTS
DEFINE_LATENT_AUTOMATION_COMMAND_ONE_PARAMETER(FNativeAgentWait, FAutomationTestBase*, Test);
bool FNativeAgentWait::Update()
{
    if (!GEditor || !GEditor->PlayWorld) return false;
    for (TActorIterator<ANativeAgentSampleGameMode> It(GEditor->PlayWorld); It; ++It)
    {
        if (!It->bDone) return false;
        Test->TestTrue(TEXT("all PIE runtime assertions"), It->bPassed);
        Test->TestEqual(TEXT("no live core runtimes"),FNativeAgentRuntimeModule::Get().RuntimeCount(),0);
        return true;
    }
    return false;
}
IMPLEMENT_SIMPLE_AUTOMATION_TEST(FNativeAgentPIETest,"NativeAgent.Runtime.PIE",EAutomationTestFlags::EditorContext | EAutomationTestFlags::EngineFilter)
bool FNativeAgentPIETest::RunTest(const FString&)
{
    ANativeAgentSampleGameMode::TravelCount = 0; ANativeAgentSampleGameMode::ChecksBeforeTravel = 0; ANativeAgentSampleGameMode::PassedBeforeTravel = true;
    ADD_LATENT_AUTOMATION_COMMAND(FEditorLoadMap(TEXT("/Game/NativeAgentMap")));
    ADD_LATENT_AUTOMATION_COMMAND(FStartPIECommand(false));
    ADD_LATENT_AUTOMATION_COMMAND(FNativeAgentWait(this));
    ADD_LATENT_AUTOMATION_COMMAND(FEndPlayMapCommand());
    return true;
}
#endif
