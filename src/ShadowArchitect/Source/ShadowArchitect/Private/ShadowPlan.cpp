#include "ShadowPlan.h"
#include "ShadowProjectionProfile.h"
#include "ShadowBlueprintSource.h"
#include "Command/CommandSender.h"
#include "Components/ActorComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "Equipment/FGBuildGunBuild.h"
#include "FGCharacterPlayer.h"
#include "FGChatManager.h"
#include "FGPlayerController.h"
#include "GameFramework/GameStateBase.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGBlueprintHologram.h"
#include "Hologram/FGConveyorBeltHologram.h"
#include "Hologram/FGPipelineHologram.h"
#include "HAL/PlatformTime.h"
#include "Materials/MaterialInterface.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Modules/ModuleManager.h"
#include "Subsystem/SubsystemActorManager.h"
#include "TimerManager.h"

#define LOCTEXT_NAMESPACE "ShadowPlan"

class FShadowArchitectModule : public IModuleInterface
{
public:
    void StartupModule() override
    {
        InstallBlueprintSourceHooks();
        AShadowPlanSubsystem::InstallPlanConstructionHooks();
        AShadowPlanSubsystem::InstallPlacementSupportHooks();
    }

    void ShutdownModule() override
    {
        AShadowPlanSubsystem::RemovePlacementSupportHooks();
        AShadowPlanSubsystem::RemovePlanConstructionHooks();
        RemoveBlueprintSourceHooks();
    }
};

IMPLEMENT_MODULE(FShadowArchitectModule, ShadowArchitect)
DEFINE_LOG_CATEGORY_STATIC(LogShadowArchitect, Log, All);

UShadowWorldModule::UShadowWorldModule()
{
    bRootModule = true;
    ModSubsystems.Add(AShadowPlanSubsystem::StaticClass());
    mChatCommands.Add(AShadowPlaceCommand::StaticClass());
}

AShadowPlaceCommand::AShadowPlaceCommand()
{
    CommandName = TEXT("shadowplace");
    Usage = FText::AsCultureInvariant(TEXT("/shadowplace"));
    bOnlyUsableByPlayer = true;
}

EExecutionStatus AShadowPlaceCommand::ExecuteCommand_Implementation(UCommandSender* Sender,
    const TArray<FString>& Arguments, const FString& Label)
{
    if (!Arguments.IsEmpty()) return EExecutionStatus::BAD_ARGUMENTS;
    auto* Player = Sender->GetPlayer();
    if (!IsValid(Player) || !Player->IsLocalController() || Player != GetWorld()->GetFirstPlayerController())
    {
        Sender->SendChatMessage(LOCTEXT("LocalHostRequired", "Shadow Architect placement requires the local host player.").ToString());
        return EExecutionStatus::UNCOMPLETED;
    }
    auto* Manager = GetWorld()->GetSubsystem<USubsystemActorManager>();
    auto* Plans = Manager ? Manager->GetSubsystemActor<AShadowPlanSubsystem>() : nullptr;
    FText Result;
    const bool bPlaced = IsValid(Plans) && Plans->TryPlace(Result);
    if (!IsValid(Plans)) Result = LOCTEXT("NotReady", "Shadow Architect is not ready in this world.");
    UE_LOG(LogShadowArchitect, Display, TEXT("/shadowplace: %s"), *Result.BuildSourceString());
    Sender->SendChatMessage(Result.ToString());
    return bPlaced ? EExecutionStatus::COMPLETED : EExecutionStatus::UNCOMPLETED;
}

AShadowPlanSubsystem::AShadowPlanSubsystem()
{
    ReplicationPolicy = ESubsystemReplicationPolicy::SpawnOnServer;
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.bStartWithTickEnabled = false;
    PrimaryActorTick.TickGroup = TG_PostUpdateWork;
}

void AShadowPlanSubsystem::BeginPlay()
{
    Super::BeginPlay();
    if (GetNetMode() == NM_DedicatedServer) return;
    ProxyCube = LoadObject<UStaticMesh>(nullptr, TEXT("/Engine/BasicShapes/Cube.Cube"));
    ShadowMaterial = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/Game/FactoryGame/Equipment/BuildGun/Material/Hologram_Blue_Inst.Hologram_Blue_Inst"));
    if (!ProxyCube || !ShadowMaterial)
        UE_LOG(LogShadowArchitect, Error, TEXT("Projection assets unavailable: Cube=%s Material=%s"),
            *GetNameSafe(ProxyCube.Get()), *GetNameSafe(ShadowMaterial.Get()));
    Restore();
    BindControls();
    SetActorTickEnabled(true);
}

AFGHologram* AShadowPlanSubsystem::CurrentPreview() const
{
    APlayerController* PC = GetWorld()->GetFirstPlayerController();
    AFGCharacterPlayer* Player = PC ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
    AFGBuildGun* Gun = IsValid(Player) ? Player->GetBuildGun() : nullptr;
    auto* State = IsValid(Gun) && Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
    return IsValid(State) ? State->GetHologram() : nullptr;
}

AFGHologram* AShadowPlanSubsystem::ActivePreview() const
{
    AFGHologram* Preview = CurrentPreview();
    return IsValid(Preview) && !Preview->IsHidden() && !Preview->IsDisabled() ? Preview : nullptr;
}

void AShadowPlanSubsystem::Notify(const FText& Text) const
{
    UE_LOG(LogShadowArchitect, Display, TEXT("%s"), *Text.BuildSourceString());
    if (AFGChatManager* Chat = AFGChatManager::Get(GetWorld()))
    {
        FChatMessageStruct Message;
        Message.MessageText = Text;
        Message.MessageType = EFGChatMessageType::CMT_CustomMessage;
        const auto* GameState = GetWorld()->GetGameState();
        Message.ServerTimeStamp = GameState ? GameState->GetServerWorldTimeSeconds() : GetWorld()->GetTimeSeconds();
        Message.MessageSender = FText::AsCultureInvariant(TEXT("Shadow Architect"));
        Message.MessageSenderColor = FLinearColor::Green;
        Chat->AddChatMessageToReceived(Message);
    }
}

bool AShadowPlanSubsystem::ShowPlan(const FShadowPlacement& Plan, FShadowProjectionProfile* Profile)
{
    if (!Plan.Id.IsValid() || !Plan.Transform.IsValid()
        || Plan.SchemaVersion != 1 || Views.Contains(Plan.Id)) return false;
    FActorSpawnParameters Params;
    Params.ObjectFlags |= RF_Transient;
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    auto* View = GetWorld()->SpawnActor<AShadowProjection>(AShadowProjection::StaticClass(), Plan.Transform, Params);
    if (!IsValid(View)) return false;
    if (!BuildView(*View, Plan, ViewMode, Profile))
    {
        View->Destroy();
        return false;
    }
    View->SetActorHiddenInGame(!bVisible);
    Views.Add(Plan.Id, View);
    return true;
}

bool AShadowPlanSubsystem::BuildView(AShadowProjection& View, const FShadowPlacement& Plan, EShadowView Mode,
    FShadowProjectionProfile* Profile) const
{
    if (!ProxyCube) return false;
    switch (Mode)
    {
    case EShadowView::Ghost:
        return ShadowMaterial && View.Build(Plan, *ProxyCube, *ShadowMaterial, Profile);
    case EShadowView::Wireframe:
        return View.BuildWireframe(Plan, *ProxyCube, Profile);
    case EShadowView::Footprint:
        return ShadowMaterial && View.BuildFootprint(Plan, *ProxyCube, *ShadowMaterial, Profile);
    }
    return false;
}

void AShadowPlanSubsystem::Place()
{
    FText Result;
    TryPlace(Result);
    Notify(Result);
}

void AShadowPlanSubsystem::PlaceBuilding(AFGHologram& Preview)
{
    FText Result;
    FShadowPlacement Plan;
    if (CaptureBuilding(Preview, Plan, Result)) AddCapturedPlan(MoveTemp(Plan), Result);
    Notify(Result);
}

void AShadowPlanSubsystem::PlaceSpline(AFGSplineHologram& Preview)
{
    bForwardSplineRelease = false;
    FText Result;
    FShadowPlacement Plan;
    const bool bPipe = Preview.IsA<AFGPipelineHologram>();
    const bool bCaptured = bPipe
        ? CapturePipe(static_cast<AFGPipelineHologram&>(Preview), Plan, Result)
        : CaptureBelt(static_cast<AFGConveyorBeltHologram&>(Preview), Plan, Result);
    if (bCaptured)
    {
        if (!bPipe || ResolvePlannedPipeJoins(Plan)) AddCapturedPlan(MoveTemp(Plan), Result);
        else Result = LOCTEXT("PipeHoleChanged", "A planned pipe floor hole moved or its port is already used. Aim at the hole again.");
    }
    Notify(Result);

    // Finish the native step notification before resetting its live preview for the next belt.
    GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this,
        [this, Spline = TWeakObjectPtr<AFGSplineHologram>(&Preview)]
        {
            auto* Current = Spline.Get();
            if (!Current || PlanningSpline.Get() != Current) return;
            Current->ResetBuildSteps();
            PlanningSpline.Reset();
            ClearPipeSnapTargets();
        }));
}

void AShadowPlanSubsystem::TogglePlanningMode()
{
    if (GetNetMode() != NM_Standalone)
    {
        Notify(NSLOCTEXT("ShadowPlanningMode", "StandaloneOnly", "Planning mode is available in single-player only."));
        return;
    }
    bPlanningMode = !bPlanningMode;
    if (!bPlanningMode)
    {
        if (auto* Spline = PlanningSpline.Get()) Spline->ResetBuildSteps();
        PlanningSpline.Reset();
        bForwardSplineRelease = false;
        ClearPipeSnapTargets();
        ClearHoleFoundationTarget();
    }
    UE_LOG(LogShadowArchitect, Display, TEXT("Planning mode enabled=%d"), bPlanningMode);
}

bool AShadowPlanSubsystem::IsPlanningBuild(const UFGBuildGunStateBuild& State) const
{
    if (!bPlanningMode || GetNetMode() != NM_Standalone || !State.HasAuthority()) return false;
    const auto* Controller = GetWorld()->GetFirstPlayerController();
    const auto* Player = IsValid(Controller) && Controller->IsLocalController()
        ? Cast<AFGCharacterPlayer>(Controller->GetPawn()) : nullptr;
    const auto* Gun = State.GetBuildGun();
    return IsValid(Player) && IsValid(Gun) && Gun == Player->GetBuildGun();
}

bool AShadowPlanSubsystem::TryPlace(FText& Result)
{
    auto* Preview = Cast<AFGBlueprintHologram>(CurrentPreview());
    if (!IsValid(Preview)) { Result = LOCTEXT("SelectBlueprint", "Select a blueprint with the Build Gun first."); return false; }
    if (Preview->IsHidden() || Preview->IsDisabled())
    {
        Result = LOCTEXT("BlueprintPreviewUnavailable", "Aim the Blueprint preview at a surface before placing a plan.");
        return false;
    }
    FShadowPlacement Plan;
    if (!CaptureBlueprint(*Preview, Plan, Result)) return false;
    return AddCapturedPlan(MoveTemp(Plan), Result);
}

bool AShadowPlanSubsystem::AddCapturedPlan(FShadowPlacement Plan, FText& Result)
{
    if (!ShowPlan(Plan))
    {
        Result = LOCTEXT("RenderFailed", "Could not render the snapshot. Check the mesh/material and log.");
        return false;
    }
    SetSelectedPlan(&Plan);
    const FFormatNamedArguments Arguments{
        { TEXT("Blueprint"), FText::AsCultureInvariant(Plan.BlueprintId) },
        { TEXT("Id"), FText::AsCultureInvariant(Selected.ToString()) },
        { TEXT("Count"), Plan.Parts.Num() }
    };
    Result = FText::Format(bVisible
        ? LOCTEXT("Placed", "Placed {Blueprint} [{Id}], {Count} {Count}|plural(zero=objects,one=object,two=objects,few=objects,many=objects,other=objects).")
        : LOCTEXT("PlacedHidden", "Placed {Blueprint} [{Id}], {Count} {Count}|plural(zero=objects,one=object,two=objects,few=objects,many=objects,other=objects). Plans are hidden."),
        Arguments);
    Plans.Add(MoveTemp(Plan));
    return true;
}

void AShadowPlanSubsystem::SelectNext()
{
    if (Plans.IsEmpty()) { Notify(LOCTEXT("NoPlans", "No plans in this world.")); return; }
    const int32 Current = Plans.IndexOfByPredicate([this](const auto& P) { return P.Id == Selected; });
    for (int32 Offset = 1; Offset <= Plans.Num(); ++Offset)
    {
        const auto& Plan = Plans[(Current + Offset) % Plans.Num()];
        if (!Views.FindRef(Plan.Id).IsValid()) continue;
        SelectPlan(Plan);
        return;
    }
    Notify(LOCTEXT("NoRenderablePlan", "No renderable plan to select."));
}

void AShadowPlanSubsystem::SelectPlan(const FShadowPlacement& Plan)
{
    SetSelectedPlan(&Plan);
    Notify(FText::Format(LOCTEXT("Selected", "Selected {Blueprint} [{Id}] at {Position} cm, rotation {Rotation}"),
        FFormatNamedArguments{
            { TEXT("Blueprint"), FText::AsCultureInvariant(Plan.BlueprintId) },
            { TEXT("Id"), FText::AsCultureInvariant(Plan.Id.ToString()) },
            { TEXT("Position"), FText::AsCultureInvariant(Plan.Transform.GetLocation().ToCompactString()) },
            { TEXT("Rotation"), FText::AsCultureInvariant(Plan.Transform.Rotator().ToCompactString()) }
        }));
}

void AShadowPlanSubsystem::SetSelectedPlan(const FShadowPlacement* Plan)
{
    if (Plan) ClosePlanMenu();
    const FGuid Id = Plan ? Plan->Id : FGuid();
    if (Selected == Id) return;

    if (auto* Previous = Views.FindRef(Selected).Get()) Previous->SetSelectionMarker(FBox(ForceInit));
    Selected = Id;
    if (Plan)
        if (auto* View = Views.FindRef(Id).Get()) View->SetSelectionMarker(CalculateFootprint(Plan->Parts));
}

void AShadowPlanSubsystem::MoveSelected()
{
    if (!ConfirmPendingPlanMove()) TryMovePlan(Selected);
}

bool AShadowPlanSubsystem::TryMovePlan(const FGuid& Id)
{
    auto* Plan = Plans.FindByPredicate([&Id](const auto& P) { return P.Id == Id; });
    auto View = Views.FindRef(Id);
    if (!Plan || !View.IsValid()) { Notify(LOCTEXT("SelectPlan", "Select a plan first.")); return false; }
    AFGHologram* Preview = ActivePreview();
    if (!Preview)
    {
        Notify(LOCTEXT("PositionPreview", "Position a Build Gun preview at the new origin first."));
        return false;
    }
    const FTransform Target = Preview->GetActorTransform();
    if (!Target.IsValid() || !View->SetActorTransform(Target))
    {
        Notify(LOCTEXT("MoveFailed", "Cannot move plan."));
        return false;
    }
    if (!Plan->Transform.Equals(Target, 0.01)) DetachExternalPipeJoins(Id);
    Plan->Transform = Target;
    Notify(FText::Format(LOCTEXT("Moved", "Moved {Blueprint} [{Id}] to {Position} cm"),
        FFormatNamedArguments{
            { TEXT("Blueprint"), FText::AsCultureInvariant(Plan->BlueprintId) },
            { TEXT("Id"), FText::AsCultureInvariant(Id.ToString()) },
            { TEXT("Position"), FText::AsCultureInvariant(Target.GetLocation().ToCompactString()) }
        }));
    return true;
}

void AShadowPlanSubsystem::DeleteSelected()
{
    DeletePlan(Selected);
}

void AShadowPlanSubsystem::DeletePlan(const FGuid& Id)
{
    const int32 Index = Plans.IndexOfByPredicate([&Id](const auto& P) { return P.Id == Id; });
    if (!Id.IsValid() || Index == INDEX_NONE) { Notify(LOCTEXT("SelectPlan", "Select a plan first.")); return; }
    if (AlignmentPlan == Id) ClearAlignmentGuide();
    if (auto View = Views.FindRef(Id); View.IsValid()) View->Destroy();
    Views.Remove(Id);
    Plans.RemoveAt(Index);
    DetachExternalPipeJoins(Id);
    Notify(FText::Format(LOCTEXT("Removed", "Removed plan [{Id}]."),
        FFormatNamedArguments{{ TEXT("Id"), FText::AsCultureInvariant(Id.ToString()) }}));
    if (Selected == Id) SetSelectedPlan(nullptr);
}

void AShadowPlanSubsystem::ToggleVisibility()
{
    bVisible = !bVisible;
    if (!bVisible) ClearAlignmentGuide();
    for (const auto& Entry : Views)
        if (Entry.Value.IsValid()) Entry.Value->SetActorHiddenInGame(!bVisible);
    Notify(bVisible ? LOCTEXT("PlansVisible", "Plans visible.") : LOCTEXT("PlansHidden", "Plans hidden."));
}

void AShadowPlanSubsystem::CycleView()
{
    const FText ModeNames[] = {
        LOCTEXT("GhostView", "Ghost"),
        LOCTEXT("WireframeView", "Wireframe"),
        LOCTEXT("FootprintView", "Footprint")
    };
    const int32 NextIndex = (static_cast<int32>(ViewMode) + 1) % UE_ARRAY_COUNT(ModeNames);
    const auto NextMode = static_cast<EShadowView>(NextIndex);
    const FFormatNamedArguments ModeArgument{{ TEXT("Mode"), ModeNames[NextIndex] }};
    FShadowProjectionProfile Profile(TEXT("cycle"), ViewMode, NextMode, Plans.Num(), Views);

    if (ViewMode == EShadowView::Ghost)
    {
        const bool bSuccess = ReuseProjectionMeshesForWireframe(Profile);
        if (bSuccess) ViewMode = NextMode;
        Profile.Finish(ViewMode, bSuccess, bSuccess ? 0 : 1);
        Notify(FText::Format(bSuccess ? LOCTEXT("ViewChanged", "Plan view: {Mode}.")
            : LOCTEXT("ViewFailed", "Could not display plans in {Mode} view."), ModeArgument));
        return;
    }

    struct FViewChange
    {
        AShadowProjection* Actor;
        int32 PreviousComponents;
    };
    TArray<FViewChange> Changes;
    Changes.Reserve(Views.Num());
    for (const FShadowPlacement& Plan : Plans)
    {
        auto* View = Views.FindRef(Plan.Id).Get();
        if (!View) continue;
        Changes.Add({ View, View->GetInstanceComponents().Num() });
        if (!BuildView(*View, Plan, NextMode, Profile.Enabled()))
        {
            Profile.Sample(TEXT("partial"));
            for (const FViewChange& Change : Changes)
                for (int32 Index = Change.Actor->GetInstanceComponents().Num() - 1; Index >= Change.PreviousComponents; --Index)
                    Change.Actor->GetInstanceComponents()[Index]->DestroyComponent();
            Profile.Finish(ViewMode, false, 1);
            Notify(FText::Format(LOCTEXT("ViewFailed", "Could not display plans in {Mode} view."), ModeArgument));
            return;
        }
    }

    // Keep the previous components until every plan can use the new mode.
    Profile.Sample(TEXT("coexist"));
    for (const FViewChange& Change : Changes)
        for (int32 Index = Change.PreviousComponents - 1; Index >= 0; --Index)
            Change.Actor->GetInstanceComponents()[Index]->DestroyComponent();
    ViewMode = NextMode;
    Profile.Finish(ViewMode, true, 0);
    Notify(FText::Format(LOCTEXT("ViewChanged", "Plan view: {Mode}."), ModeArgument));
}

bool AShadowPlanSubsystem::ReuseProjectionMeshesForWireframe(FShadowProjectionProfile& Profile)
{
    if (Views.IsEmpty()) return true;
    UMaterialInterface* Wireframe = nullptr;
    UMaterialInterface* BoxEdges = nullptr;
    if (!LoadShadowWireframeMaterials(Wireframe, BoxEdges, Profile.Enabled())) return false;
    static bool bRejectSecond = FParse::Param(FCommandLine::Get(), TEXT("ShadowTestRejectSecondWireframePlan"));
    TArray<FShadowWireframeChange> Changes;
    for (const auto& Plan : Plans)
    {
        const auto* View = Views.FindRef(Plan.Id).Get();
        if (!View) continue;
        auto* ProxyMaterial = BoxEdges;
        if (bRejectSecond && !Changes.IsEmpty())
        {
            bRejectSecond = false;
            ProxyMaterial = nullptr;
        }
        if (!View->PrepareWireframe(Wireframe, ProxyMaterial, Changes)) return false;
    }

    Profile.Sample(TEXT("prepared"));
    const uint64 Start = Profile.Enabled() ? FPlatformTime::Cycles64() : 0;
    for (const auto& Change : Changes)
    {
        Change.Component->bDisallowNanite = Change.bDisallowNanite;
        for (int32 Slot = 0; Slot < Change.Slots; ++Slot)
            Change.Component->SetMaterial(Slot, Change.Material);
    }
    if (Profile.Enabled())
    {
        Profile.ReuseCycles = FPlatformTime::Cycles64() - Start;
        Profile.ReusedMeshes = Changes.Num();
    }
    return true;
}

void AShadowPlanSubsystem::ClearViews()
{
    ClosePlanMenu();
    CloseClearInView();
    ClearAlignmentGuide();
    for (const auto& Entry : Views)
        if (Entry.Value.IsValid()) Entry.Value->Destroy();
    Views.Reset();
    SetSelectedPlan(nullptr);
}

void AShadowPlanSubsystem::Restore()
{
    FShadowProjectionProfile Profile(TEXT("restore"), ViewMode, ViewMode, Plans.Num(), Views);
    ClearViews();
    Profile.Sample(TEXT("cleared"));
    int32 FailedPlans = 0;
    for (const FShadowPlacement& Plan : Plans)
        if (!ShowPlan(Plan, Profile.Enabled()))
        {
            ++FailedPlans;
            UE_LOG(LogShadowArchitect, Warning, TEXT("Could not display plan %s (schema %d)"),
                *Plan.Id.ToString(), Plan.SchemaVersion);
        }
    Profile.Finish(ViewMode, FailedPlans == 0, FailedPlans);
}

void AShadowPlanSubsystem::PostLoadGame_Implementation(int32 SaveVersion, int32 GameVersion)
{
    if (HasActorBegunPlay() && GetNetMode() != NM_DedicatedServer) Restore();
}

void AShadowPlanSubsystem::EndPlay(const EEndPlayReason::Type Reason)
{
    ClearPipeSnapTargets();
    ClearHoleFoundationTarget();
    PlacementFeedback.Reset();
    GetWorldTimerManager().ClearTimer(InputRetry);
    PlanningControls.Reset();
    DisableInput(GetWorld()->GetFirstPlayerController());
    ClearViews();
    Super::EndPlay(Reason);
}

#undef LOCTEXT_NAMESPACE
