#include "Modules/ModuleManager.h"
#include "Interfaces/IPluginManager.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "EngineUtils.h"
#include "FGBlueprintSubsystem.h"
#include "FGPlayerController.h"
#include "FGSaveSession.h"
#include "FGSaveSystem.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Misc/SecureHash.h"
#include "UI/FGGameUI.h"
#include "UObject/UnrealType.h"
DEFINE_LOG_CATEGORY_STATIC(LogSaveCheck, Log, All);

FTickerDelegate MakeViewCheck(FString OutputDir, bool bCustomKeys);
FTickerDelegate MakeBuildCheck(FString Mode);
FTickerDelegate MakePlanningBlueprintCheck();
FTickerDelegate MakeBuildingPlanCheck(FString Snapshot, FString OutputSlot, bool bReload);
FTickerDelegate MakeBeltPlanCheck(FString Snapshot, FString OutputSlot, bool bReload, bool bStraight, bool bJunctions);
FTickerDelegate MakeBuildInterceptionCheck(FString Target, bool bIntercept);
FTickerDelegate MakePlanningModeCheck(FString Frames, bool bRestart);
FTickerDelegate MakePlanningPipeCheck(FString Frames, bool bSeed);
FTickerDelegate MakePipeFloorCheck(FString Frames, FString OutputSlot, bool bSeed, bool bWithoutHole, bool bDirect, bool bReload, bool bJunction);
FTickerDelegate MakePlanningZoopCheck();
FTickerDelegate MakeKeybindingCheck(FString Mode);
FTickerDelegate MakeMenuCheck(FString OutputDir);
FTickerDelegate MakeLocalizationCheck(FString Directory, TArray<FString> Languages, bool bKeepLanguage,
    bool bEngineLanguage, bool bMenuOnly, bool bWorkshopTitle);
FTickerDelegate MakeLocalizationCountsCheck(FString Directory);
FTickerDelegate MakeLocalizationSettingsCheck(FString Directory, bool bPlanningMode = false, bool bRebindPlanning = false);
FTickerDelegate MakePlanActionsCheck(FString Mode);
FTickerDelegate MakeEditingCheck(FString Mode, FString Slot, FString MoveSlot, FString Frames, int32 ExpectedCount);
FTickerDelegate MakeAlignmentCheck(FString Frames, bool bGuide);
FTickerDelegate MakePlacementSupportCheck(FString Directory, FString OutputSlot, bool bReload);
FTickerDelegate MakePlacementConflictCheck(FString Directory);
FTickerDelegate MakePlacementPerformanceCheck(FString Directory, int32 Plans);
FTickerDelegate MakeProjectionPerformanceCheck(FString Output, int32 ExpectedPlans, double WindowSeconds,
    int32 Cycles, FString ReloadSlot, bool bCaptureFrames);
FTickerDelegate MakeProjectionMemoryCheck(double SettleSeconds, double WindowSeconds, int32 Cycles, int32 Rounds, bool bTrace, bool bIdle);
FTickerDelegate MakeProjectionFixture(FString Slot, int32 Count);
FTickerDelegate MakeVanillaReuseFixture(FString Slot, int32 Count);
FTickerDelegate MakeRoofStackCheck(FString Directory, bool bPlanningControls = false);

class FSaveCheck : public IModuleInterface
{
    FTSTicker::FDelegateHandle Handle;
    int32 Frames = 0;
    bool Tick(float)
    {
        if (!GEngine) return true;
        for (const FWorldContext& Context : GEngine->GetWorldContexts())
        {
            UWorld* W=Context.World();
            if (!W || !W->IsGameWorld() || !W->HasBegunPlay() || !W->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
            auto* Save=UFGSaveSession::Get(W);
            if (!Save) continue;
            Save->SetAutoSaveEnabled(false);
            if (++Frames < 6) return true;
            if (FParse::Param(FCommandLine::Get(), TEXT("SaveCheckOpenPauseMenu")))
            {
                auto* Player = Cast<AFGPlayerController>(W->GetFirstPlayerController());
                auto* UI = Player ? Player->GetGameUI() : nullptr;
                if (!UI || !Player->GetPawn()) return true;
                UI->Native_HandlePauseGamePressed();
                UE_LOG(LogSaveCheck, Display, TEXT("Requested stock pause menu. Open=%d"), UI->IsPauseMenuOpen());
                return false;
            }
            TSharedPtr<IPlugin> Plugin=IPluginManager::Get().FindPlugin(TEXT("ShadowArchitect"));
            UE_LOG(LogSaveCheck, Display, TEXT("version=%s enabled=%d"), Plugin ? *Plugin->GetDescriptor().VersionName : TEXT("missing"), Plugin && Plugin->IsEnabled());
            TArray<UFGBlueprintDescriptor*> Descs;
            AFGBlueprintSubsystem::GetBlueprintDescriptors(Descs,W);
            UE_LOG(LogSaveCheck, Display, TEXT("blueprints=%d"),Descs.Num());
            for (auto* D:Descs) if (D) UE_LOG(LogSaveCheck, Display,TEXT("blueprint=%s"),*D->GetBlueprintNameAsString());
            int32 Views=0, Visible=0, Subsystems=0;
            for (TActorIterator<AActor> It(W);It;++It)
            {
                AActor* A=*It;
                const FString Path=A->GetClass()->GetPathName();
                if (Path==TEXT("/Script/ShadowArchitect.ShadowProjection")) { ++Views; if(!A->IsHidden()) ++Visible; }
                if (Path!=TEXT("/Script/ShadowArchitect.ShadowPlanSubsystem")) continue;
                ++Subsystems;
                FArrayProperty* P=FindFProperty<FArrayProperty>(A->GetClass(),TEXT("Plans"));
                if (!P) continue;
                FScriptArrayHelper Items(P,P->ContainerPtrToValuePtr<void>(A));
                for (int32 I=0;I<Items.Num();++I)
                {
                    FString Record;
                    P->Inner->ExportTextItem_Direct(Record,Items.GetRawPtr(I),nullptr,A,PPF_None);
                    UE_LOG(LogSaveCheck, Display,TEXT("plan=%d digest=%s"),I,*FMD5::HashAnsiString(*Record));
                }
            }
            UE_LOG(LogSaveCheck, Display,TEXT("subsystems=%d views=%d visible=%d"),Subsystems,Views,Visible);
            FString Slot;
            if(FParse::Value(FCommandLine::Get(),TEXT("SaveCheckWrite="),Slot) && Slot.StartsWith(TEXT("SAQ_")))
            {
                FString Existing;
                if (UFGSaveSystem::GetAbsolutePathForSaveGame(W,Slot,Existing)) { UE_LOG(LogSaveCheck,Error,TEXT("Test slot already exists")); FPlatformMisc::RequestExit(false); return false; }
                Save->SaveGame(Slot,FOnSaveGameComplete::CreateLambda([](bool Ok,const FText& E,void*){
                    UE_LOG(LogSaveCheck,Display,TEXT("write=%d %s"),Ok,*E.ToString());
                    FPlatformMisc::RequestExit(false);
                }),nullptr);
            }
            else { FPlatformMisc::RequestExit(false); }
            return false;
        }
        return true;
    }
public:
    virtual void StartupModule() override
    {
        if (FParse::Param(FCommandLine::Get(), TEXT("SaveCheckProjectionMemory")))
        {
            double SettleSeconds = 4.0, WindowSeconds = 3.0;
            int32 Cycles = 5;
            int32 Rounds = 1;
            FString Route;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckMemorySettle="), SettleSeconds);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckMemoryWindow="), WindowSeconds);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckMemoryCycles="), Cycles);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckMemoryRounds="), Rounds);
            const bool bTrace = FParse::Value(FCommandLine::Get(), TEXT("SaveCheckMemoryRoute="), Route);
            if (bTrace && Route != TEXT("cycle") && Route != TEXT("idle"))
            {
                UE_LOG(LogSaveCheck, Error, TEXT("SaveCheckMemoryRoute must be cycle or idle"));
                FPlatformMisc::RequestExit(false);
                return;
            }
            if (Rounds < 1 || Rounds > 5 || (Rounds > 1 && Route != TEXT("idle")))
            {
                UE_LOG(LogSaveCheck, Error, TEXT("SaveCheckMemoryRounds must be 1–5 and requires the idle route for repeats"));
                FPlatformMisc::RequestExit(false);
                return;
            }
            const double MinSeconds = bTrace ? 0.5 : 1.0;
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeProjectionMemoryCheck(
                FMath::Clamp(SettleSeconds, MinSeconds, 60.0), FMath::Clamp(WindowSeconds, MinSeconds, 60.0),
                FMath::Clamp(Cycles, 1, 120), Rounds, bTrace, Route == TEXT("idle")), 0.10f);
            return;
        }
        FString ProjectionOutput;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionBench="), ProjectionOutput))
        {
            int32 Plans = 2;
            double Seconds = 5.0;
            int32 Cycles = 1;
            FString ReloadSlot;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionPlans="), Plans);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionSeconds="), Seconds);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionCycles="), Cycles);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionReload="), ReloadSlot);
            const bool bCaptureFrames = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckProjectionFrames"));
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeProjectionPerformanceCheck(MoveTemp(ProjectionOutput),
                Plans, FMath::Clamp(Seconds, 1.0, 120.0), FMath::Clamp(Cycles, 1, 3), MoveTemp(ReloadSlot), bCaptureFrames), 0.1f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionEmptySlot="), ProjectionOutput))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeProjectionFixture(MoveTemp(ProjectionOutput), 0), 0.15f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckVanillaReuseFixture="), ProjectionOutput))
        {
            int32 Count = 0;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionPlans="), Count);
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeVanillaReuseFixture(ProjectionOutput, Count), 0.10f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionFixture="), ProjectionOutput))
        {
            int32 Plans = 0;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckProjectionPlans="), Plans);
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeProjectionFixture(MoveTemp(ProjectionOutput), Plans), 0.15f);
            return;
        }
        FString SupportFrames, SupportSlot;
        const bool bReloadSupport = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPlacementSupportReload"));
        if (bReloadSupport || FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlacementSupport="), SupportFrames))
        {
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckWrite="), SupportSlot);
            Handle = FTSTicker::GetCoreTicker().AddTicker(
                MakePlacementSupportCheck(MoveTemp(SupportFrames), MoveTemp(SupportSlot), bReloadSupport), 0.12f);
            return;
        }
        FString EditingMode;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckEditing="), EditingMode))
        {
            FString Slot, MoveSlot, FramesDirectory;
            int32 ExpectedCount = 1;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckWrite="), Slot);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckMoveWrite="), MoveSlot);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckEditingFrames="), FramesDirectory);
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckEditingExpected="), ExpectedCount);
            if (EditingMode != TEXT("legacy") && EditingMode != TEXT("legacy-map") && EditingMode != TEXT("edit") && EditingMode != TEXT("reload")
                && EditingMode != TEXT("clear"))
            {
                UE_LOG(LogSaveCheck, Error, TEXT("Unknown SaveCheckEditing scenario"));
                FPlatformMisc::RequestExit(false);
                return;
            }
            Handle = FTSTicker::GetCoreTicker().AddTicker(
                MakeEditingCheck(MoveTemp(EditingMode), MoveTemp(Slot), MoveTemp(MoveSlot), MoveTemp(FramesDirectory), ExpectedCount),
                0.16f);
            return;
        }
        FString RoofStackFrames;
        const bool bPlanningControls = FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlanningControls="), RoofStackFrames);
        if (bPlanningControls || FParse::Value(FCommandLine::Get(), TEXT("SaveCheckRoofStack="), RoofStackFrames))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeRoofStackCheck(MoveTemp(RoofStackFrames), bPlanningControls), 0.12f);
            return;
        }
        FString ConflictFrames;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlacementConflict="), ConflictFrames))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakePlacementConflictCheck(MoveTemp(ConflictFrames)), 0.12f);
            return;
        }
        FString PlacementOutput;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlacementPerformance="), PlacementOutput))
        {
            int32 Plans = 50;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlacementPlans="), Plans);
            Handle = FTSTicker::GetCoreTicker().AddTicker(
                MakePlacementPerformanceCheck(MoveTemp(PlacementOutput), Plans));
            return;
        }
        FString AlignmentFrames;
        const bool bAlignmentGuide = FParse::Value(FCommandLine::Get(), TEXT("SaveCheckAlignmentGuide="), AlignmentFrames);
        if (bAlignmentGuide || FParse::Value(FCommandLine::Get(), TEXT("SaveCheckAlignment="), AlignmentFrames))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeAlignmentCheck(MoveTemp(AlignmentFrames), bAlignmentGuide), 0.12f);
            return;
        }
        FString KeybindingScenario;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckKeybindings="), KeybindingScenario))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeKeybindingCheck(MoveTemp(KeybindingScenario)), 0.25f);
            return;
        }
        FString MenuFrames;
        FString PipeFloorFrames;
        if (FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPlanningZoop")))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakePlanningZoopCheck(), 0.12f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPipeFloor="), PipeFloorFrames))
        {
            const bool bSeed = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPipeFloorSeed"));
            const bool bWithoutHole = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPipeFloorNoHole"));
            const bool bDirect = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPipeFloorDirect"));
            const bool bReload = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPipeFloorReload"));
            const bool bJunction = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPipeJunction"));
            FString OutputSlot;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckWrite="), OutputSlot);
            Handle = FTSTicker::GetCoreTicker().AddTicker(
                MakePipeFloorCheck(MoveTemp(PipeFloorFrames), MoveTemp(OutputSlot), bSeed, bWithoutHole, bDirect || bJunction, bReload, bJunction), 0.12f);
            return;
        }
        FString BeltSnapshot;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckBeltPlan="), BeltSnapshot))
        {
            FString OutputSlot;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckWrite="), OutputSlot);
            const bool bReload = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckBeltPlanReload"));
            const bool bStraight = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckBeltPlanStraight"));
            const bool bJunctions = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckBeltPlanJunctions"));
            Handle = FTSTicker::GetCoreTicker().AddTicker(
                MakeBeltPlanCheck(MoveTemp(BeltSnapshot), MoveTemp(OutputSlot), bReload, bStraight, bJunctions), 0.12f);
            return;
        }
        FString BuildingSnapshot;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckBuildingPlan="), BuildingSnapshot))
        {
            FString OutputSlot;
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckWrite="), OutputSlot);
            const bool bReload = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckBuildingPlanReload"));
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeBuildingPlanCheck(MoveTemp(BuildingSnapshot), MoveTemp(OutputSlot), bReload), 0.12f);
            return;
        }
        if (FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPlanningBlueprint")))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakePlanningBlueprintCheck(), 0.12f);
            return;
        }
        const bool bSeedPipeBlueprint = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPlanningPipeSeed"));
        if (bSeedPipeBlueprint || FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlanningPipe="), MenuFrames))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakePlanningPipeCheck(MoveTemp(MenuFrames), bSeedPipeBlueprint), 0.12f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlanningModeSettings="), MenuFrames))
        {
            const bool bRebind = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPlanningModeSettingsRebind"));
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeLocalizationSettingsCheck(MoveTemp(MenuFrames), true, bRebind), 0.15f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlanningMode="), MenuFrames))
        {
            const bool bRestart = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckPlanningModeRestart"));
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakePlanningModeCheck(MoveTemp(MenuFrames), bRestart), 0.12f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckLocalizationSettings="), MenuFrames))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeLocalizationSettingsCheck(MoveTemp(MenuFrames)), 0.15f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckLocalizationCounts="), MenuFrames))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeLocalizationCountsCheck(MoveTemp(MenuFrames)), 0.15f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckLocalization="), MenuFrames))
        {
            FString Requested = TEXT("ru,en,pl");
            FParse::Value(FCommandLine::Get(), TEXT("SaveCheckExpectedLanguages="), Requested, false);
            TArray<FString> Languages;
            Requested.ParseIntoArray(Languages, TEXT(","), true);
            const bool bKeep = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckKeepLanguage"));
            const bool bEngine = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckEngineLanguage"));
            const bool bMenuOnly = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckLocalizationMenuOnly"));
            const bool bWorkshopTitle = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckLocalizationWorkshopTitle"));
            if (Languages.IsEmpty() || (bKeep && (Languages.Num() != 1 || bEngine))
                || Languages.ContainsByPredicate([](const FString& Language)
                    { return Language != TEXT("ru") && Language != TEXT("en") && Language != TEXT("pl"); }))
            {
                UE_LOG(LogSaveCheck, Error, TEXT("Invalid localization test language list or switch mode"));
                FPlatformMisc::RequestExit(false);
                return;
            }
            Handle = FTSTicker::GetCoreTicker().AddTicker(
                MakeLocalizationCheck(MoveTemp(MenuFrames), MoveTemp(Languages), bKeep, bEngine, bMenuOnly, bWorkshopTitle), 0.15f);
            return;
        }
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlanMenu="), MenuFrames))
        {
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeMenuCheck(MoveTemp(MenuFrames)), 0.25f);
            return;
        }
        FString ActionMode;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckPlanActions="), ActionMode))
        {
            if (ActionMode != TEXT("defaults") && ActionMode != TEXT("rebind") && ActionMode != TEXT("custom")
                && ActionMode != TEXT("safety") && ActionMode != TEXT("ui"))
            {
                UE_LOG(LogSaveCheck, Error, TEXT("Unknown SaveCheckPlanActions scenario"));
                FPlatformMisc::RequestExit(false);
                return;
            }
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakePlanActionsCheck(MoveTemp(ActionMode)), 0.25f);
            return;
        }
        FString BuildTarget;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckBuildInterception="), BuildTarget))
        {
            if (BuildTarget != TEXT("foundation") && BuildTarget != TEXT("blueprint") && BuildTarget != TEXT("belt"))
            {
                UE_LOG(LogSaveCheck, Error, TEXT("Unknown SaveCheckBuildInterception target"));
                FPlatformMisc::RequestExit(false);
                return;
            }
            const bool bIntercept = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckBlockConstruction"));
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeBuildInterceptionCheck(MoveTemp(BuildTarget), bIntercept), 0.12f);
            return;
        }
        FString BuildScenario;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckBuild="), BuildScenario))
        {
            if (BuildScenario != TEXT("preview") && BuildScenario != TEXT("confirm") && BuildScenario != TEXT("confirm-replaced")
                && BuildScenario != TEXT("menu-preview") && BuildScenario != TEXT("menu-confirm")
                && !BuildScenario.StartsWith(TEXT("seed:SAQ_")) && !BuildScenario.StartsWith(TEXT("source:")))
            {
                UE_LOG(LogSaveCheck, Error, TEXT("Unknown SaveCheckBuild scenario"));
                FPlatformMisc::RequestExit(false);
                return;
            }
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeBuildCheck(MoveTemp(BuildScenario)), 0.12f);
            return;
        }
        FString ViewFrames;
        if (FParse::Value(FCommandLine::Get(), TEXT("SaveCheckViews="), ViewFrames))
        {
            const bool bCustomKeys = FParse::Param(FCommandLine::Get(), TEXT("SaveCheckCustomKeys"));
            Handle = FTSTicker::GetCoreTicker().AddTicker(MakeViewCheck(MoveTemp(ViewFrames), bCustomKeys), 0.35f);
            return;
        }
        if (FParse::Param(FCommandLine::Get(), TEXT("SaveCheckRun"))
            || FParse::Param(FCommandLine::Get(), TEXT("SaveCheckOpenPauseMenu")))
            Handle = FTSTicker::GetCoreTicker().AddTicker(FTickerDelegate::CreateRaw(this, &FSaveCheck::Tick), 0.6f);
    }
    virtual void ShutdownModule() override { FTSTicker::GetCoreTicker().RemoveTicker(Handle); }
};
IMPLEMENT_MODULE(FSaveCheck, SaveCheck)
