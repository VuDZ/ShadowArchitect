#include "ShadowPlan.h"
#include "ShadowBlueprintSource.h"
#include "Engine/World.h"
#include "Equipment/FGBuildGunBuild.h"
#include "FGBlueprintSubsystem.h"
#include "FGCharacterPlayer.h"
#include "FGConstructDisqualifier.h"
#include "FGPlayerState.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformFileManager.h"
#include "Hologram/FGBlueprintHologram.h"
#include "Hologram/FGConveyorAttachmentHologram.h"
#include "Hologram/FGConveyorBeltHologram.h"
#include "Hologram/FGFoundationHologram.h"
#include "Hologram/FGPassthroughHologram.h"
#include "Hologram/FGPipelineHologram.h"
#include "Patching/NativeHookManager.h"
#include "Subsystem/SubsystemActorManager.h"
#include "TimerManager.h"

#define LOCTEXT_NAMESPACE "ShadowBuildConfirm"

namespace
{
#if !WITH_EDITOR
FDelegateHandle ConstructHook;
FDelegateHandle ConstructedHook;
FDelegateHandle PlanningPressHook;
FDelegateHandle PlanningReleaseHook;
FDelegateHandle PlanningBeltHook;
FDelegateHandle PlanningPipeHook;
FDelegateHandle PlanningZoopHook;
FDelegateHandle PlanningCostHook;

AShadowPlanSubsystem* LocalPlans(UWorld* World)
{
    auto* Manager = World ? World->GetSubsystem<USubsystemActorManager>() : nullptr;
    return Manager ? Manager->GetSubsystemActor<AShadowPlanSubsystem>() : nullptr;
}
#endif
}

void AShadowPlanSubsystem::InstallPlanConstructionHooks()
{
#if !WITH_EDITOR
    PlanningPressHook = SUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFire_Implementation,
        [](auto& Scope, UFGBuildGunStateBuild* State)
        {
            if (!IsInGameThread()) return;
            auto* Plans = LocalPlans(State->GetWorld());
            if (!IsValid(Plans)) return;
            Plans->PlanningPress.Reset();
            Plans->bForwardPlanningRelease = false;
            if (!Plans->IsPlanningBuild(*State)) return;

            Plans->PlanningPress = State;
            if (!CanUsePlanControls(*State->GetWorld()->GetFirstPlayerController()) || Plans->IsPlanMenuOpen() || Plans->ClearInView)
            {
                Scope.Cancel();
                return;
            }
            auto* Preview = State->GetHologram();
            if (auto* Belt = Cast<AFGConveyorBeltHologram>(Preview))
            {
                const int32 End = Belt->GetCurrentBuildStep() == ESplineHologramBuildStep::SHBS_FindStart ? 0 : 1;
                if (!Belt->IsHidden() && !Belt->IsDisabled() && !Belt->IsUpgrade() && PlanningBeltPort(*Belt, End))
                {
                    Plans->PlanningPreview = Belt;
                    Plans->bForwardPlanningRelease = true;
                    return;
                }
                Scope.Cancel();
                Plans->Notify(NSLOCTEXT("ShadowCapture", "BeltNeedsPorts", "Aim at a free conveyor input or output. Built ports and planned splitters or mergers are supported."));
                return;
            }
            if (auto* Pipe = Cast<AFGPipelineHologram>(Preview))
            {
                if (!Pipe->IsHidden() && !Pipe->IsDisabled() && !Pipe->IsUpgrade())
                {
                    Plans->PlanningPreview = Pipe;
                    Plans->bForwardPlanningRelease = true;
                    return;
                }
                Scope.Cancel();
                Plans->Notify(NSLOCTEXT("ShadowCapture", "PipePreviewUnavailable", "Aim the pipe preview at a valid surface or pipe connection."));
                return;
            }
            if (auto* Foundation = Cast<AFGFoundationHologram>(Preview);
                Foundation && Foundation->IsInZoopBuildMode() && !Foundation->IsHidden()
                && !Foundation->IsDisabled() && !Foundation->IsUpgrade())
            {
                Plans->PlanningPreview = Foundation;
                Plans->bForwardPlanningRelease = true;
                return;
            }
            Scope.Cancel();
            if (IsValid(Preview) && Preview == Plans->PlanBuildPreview.Get())
                Plans->Notify(NSLOCTEXT("ShadowPlanningMode", "BuildPlan", "Turn off planning mode to build a saved plan."));
            else if (IsValid(Preview) && !Preview->IsA<AFGBlueprintHologram>())
                Plans->PlaceBuilding(*Preview);
            else
                Plans->Place();
        });
    PlanningReleaseHook = SUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFireRelease_Implementation,
        [](auto& Scope, UFGBuildGunStateBuild* State)
        {
            if (!IsInGameThread()) return;
            auto* Plans = LocalPlans(State->GetWorld());
            if (!IsValid(Plans)) return;
            // A press owned by planning mode must stay consumed even if the mode was toggled before release.
            const bool bPlanningPress = Plans->PlanningPress.Get() == State;
            const bool bActive = Plans->IsPlanningBuild(*State);
            const bool bForward = bActive && bPlanningPress && Plans->bForwardPlanningRelease
                && Plans->PlanningPreview.IsValid() && Plans->PlanningPreview.Get() == State->GetHologram();
            if (bPlanningPress)
            {
                Plans->PlanningPress.Reset();
                Plans->bForwardPlanningRelease = false;
            }
            if (!bForward && (bPlanningPress || bActive)) Scope.Cancel();
        });
    const auto FinishSpline = [](auto& Scope, auto* Preview, bool bRelease)
        {
            if (!IsInGameThread()) return;
            auto* Plans = LocalPlans(Preview->GetWorld());
            if (!IsValid(Plans) || !Plans->IsPlanningMode() || Plans->PlanningPreview.Get() != Preview) return;
            if (!Scope(Preview, bRelease)) return;
            Scope.Override(false);
            Plans->PlaceSpline(*Preview);
        };
    PlanningBeltHook = SUBSCRIBE_UOBJECT_METHOD(AFGConveyorBeltHologram, DoMultiStepPlacement, FinishSpline);
    PlanningPipeHook = SUBSCRIBE_UOBJECT_METHOD(AFGPipelineHologram, DoMultiStepPlacement, FinishSpline);
    PlanningZoopHook = SUBSCRIBE_UOBJECT_METHOD(AFGBuildableHologram, DoMultiStepPlacement,
        [](auto& Scope, AFGBuildableHologram* Preview, bool bRelease)
        {
            if (!IsInGameThread() || !Preview->IsA<AFGFoundationHologram>()) return;
            auto* Plans = LocalPlans(Preview->GetWorld());
            if (!IsValid(Plans) || !Plans->IsPlanningMode() || Plans->PlanningPreview.Get() != Preview) return;
            if (!Scope(Preview, bRelease)) return;
            Scope.Override(false);
            Plans->PlaceBuilding(*Preview);
            Plans->ResetPlanningPreview(*Preview);
        });
    PlanningCostHook = SUBSCRIBE_METHOD_AFTER(AFGHologram::ValidatePlacementAndCost,
        [](AFGHologram* Preview, UFGInventoryComponent*)
        {
            if (!IsInGameThread() || (!Preview->IsA<AFGConveyorBeltHologram>() && !Preview->IsA<AFGPipelineHologram>()
                && !Preview->IsA<AFGConveyorAttachmentHologram>()
                && !Preview->IsA<AFGPassthroughHologram>() && !Preview->IsA<AFGFoundationHologram>())) return;
            auto* Plans = LocalPlans(Preview->GetWorld());
            if (!IsValid(Plans) || !Plans->IsPlanningMode() || Plans->CurrentPreview() != Preview) return;
            TArray<TSubclassOf<UFGConstructDisqualifier>> Reasons;
            Preview->GetConstructDisqualifiers(Reasons);
            if (Reasons.Remove(UFGCDUnaffordable::StaticClass()) == 0) return;
            Preview->ResetConstructDisqualifiers();
            for (const auto& Reason : Reasons) Preview->AddConstructDisqualifier(Reason);
            if (Preview->CanConstruct()) Preview->SetPlacementMaterialState(EHologramMaterialState::HMS_OK);
        });
    ConstructHook = SUBSCRIBE_METHOD(UFGBuildGunStateBuild::Server_ConstructHologram,
        [](auto& Scope, UFGBuildGunStateBuild* State, FNetConstructionID Id, FConstructHologramMessage Message)
        {
            if (!IsInGameThread() || !State->HasAuthority()) return;
            auto* Plans = LocalPlans(State->GetWorld());
            if (!IsValid(Plans)) return;
            if (Plans->IsPlanningBuild(*State))
            {
                Scope.Cancel();
                return;
            }

            auto* Source = State->GetActiveBlueprintDescriptor();
            if (Plans->bConfirmingPlanBuild || (Plans->ClosingBuildState.Get() == State && Plans->ClosingBuildSource.Get() == Source))
            {
                Scope.Cancel();
                return;
            }
            auto* Preview = Plans->PlanBuildPreview.Get();
            if (!Preview || State->GetHologram() != Preview) return;

            FText Error;
            const auto SourceReadLock = Plans->VerifyPlanConstruction(*State, *Preview, Error);
            if (SourceReadLock)
            {
                TGuardValue<bool> Confirming(Plans->bConfirmingPlanBuild, true);
                Plans->bPlanBuildSucceeded = false;
                Scope(State, Id, MoveTemp(Message));
                if (Plans->bPlanBuildSucceeded) Plans->DeletePlan(Plans->PlanBuildId);
            }
            else
            {
                Scope.Cancel();
                Plans->Notify(Error);
            }
            Plans->ClosePlanBuildAfterConfirmation(*State, Source);
        });

    ConstructedHook = SUBSCRIBE_METHOD_AFTER(AFGPlayerState::Native_OnBlueprintConstructed,
        [](AFGPlayerState* PlayerState, const FString& BlueprintName, int32 Count)
        {
            auto* World = PlayerState->GetWorld();
            auto* Plans = LocalPlans(World);
            if (!IsValid(Plans) || !Plans->bConfirmingPlanBuild || Count <= 0) return;
            const auto* Player = World->GetFirstPlayerController();
            if (!IsValid(Player) || Player->GetPlayerState<AFGPlayerState>() != PlayerState) return;
            Plans->bPlanBuildSucceeded = true;
            Plans->Notify(FText::Format(LOCTEXT("Built", "Built {Blueprint} for plan [{Id}] (game count: {Count})."),
                FFormatNamedArguments{
                    { TEXT("Blueprint"), FText::AsCultureInvariant(BlueprintName) },
                    { TEXT("Id"), FText::AsCultureInvariant(Plans->PlanBuildId.ToString()) },
                    { TEXT("Count"), Count }
                }));
        });
#endif
}

void AShadowPlanSubsystem::RemovePlanConstructionHooks()
{
#if !WITH_EDITOR
    UNSUBSCRIBE_METHOD(AFGPlayerState::Native_OnBlueprintConstructed, ConstructedHook);
    UNSUBSCRIBE_METHOD(UFGBuildGunStateBuild::Server_ConstructHologram, ConstructHook);
    UNSUBSCRIBE_METHOD(AFGHologram::ValidatePlacementAndCost, PlanningCostHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGBuildableHologram, DoMultiStepPlacement, PlanningZoopHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGPipelineHologram, DoMultiStepPlacement, PlanningPipeHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGConveyorBeltHologram, DoMultiStepPlacement, PlanningBeltHook);
    UNSUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFireRelease_Implementation, PlanningReleaseHook);
    UNSUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFire_Implementation, PlanningPressHook);
#endif
}

TUniquePtr<IFileHandle> AShadowPlanSubsystem::VerifyPlanConstruction(UFGBuildGunStateBuild& State,
    AFGBlueprintHologram& Preview, FText& Error) const
{
    const auto* Plan = Plans.FindByPredicate([this](const auto& Placement) { return Placement.Id == PlanBuildId; });
    if (!Plan || !Views.FindRef(PlanBuildId).IsValid() || !Preview.GetActorTransform().Equals(Plan->Transform, 0.01))
    {
        Error = LOCTEXT("PositionChanged", "The plan or preview position changed. Open its preview again.");
        return nullptr;
    }
    auto* Gun = State.GetBuildGun();
    const auto* Player = Gun ? Cast<AFGCharacterPlayer>(Gun->GetInstigator()) : nullptr;
    if (!IsValid(Player) || !Player->IsLocallyControlled() || !Gun->IsEquipped()
        || FVector::DistSquared(Plan->Transform.GetLocation(), Player->GetPawnViewLocation())
            > FMath::Square(static_cast<double>(Gun->GetBuildGunRange())))
    {
        Error = LOCTEXT("OutOfRange", "Move within Build Gun range and open the plan preview again.");
        return nullptr;
    }
    auto* Library = AFGBlueprintSubsystem::Get(GetWorld());
    auto* Descriptor = Preview.mBlueprintDescriptor.Get();
    if (!IsValid(Library) || !IsValid(Descriptor))
    {
        Error = LOCTEXT("SourceUnavailable", "The Blueprint library or preview source is unavailable.");
        return nullptr;
    }

    // Construction loads the source again. Keep the verified file open without write or delete sharing.
    const FString Name = AFGBlueprintSubsystem::SanitizeBlueprintFileName(Descriptor->GetBlueprintNameAsString());
    const FString Path = Library->GetSessionBlueprintPath() / (Name + TEXT(".sbp"));
    TUniquePtr<IFileHandle> SourceReadLock(FPlatformFileManager::Get().GetPlatformFile().OpenRead(*Path));
    auto* Resolved = ResolveBlueprintSource(*Library, *Plan, Error);
    if (!Resolved) return nullptr;
    if (!SourceReadLock || Resolved != Descriptor || !HasBlueprintSourceProof(Preview, *Plan))
    {
        Error = LOCTEXT("SourceChanged", "The Blueprint source changed while the preview was open. Open the plan preview again.");
        return nullptr;
    }
    return SourceReadLock;
}

void AShadowPlanSubsystem::ClosePlanBuildAfterConfirmation(UFGBuildGunStateBuild& BuildState, UFGBlueprintDescriptor* BuildSource)
{
    ClosingBuildState = &BuildState;
    ClosingBuildSource = BuildSource;
    const auto PreviousPreview = PlanBuildPreview;
    // The Build Gun still resets and respawns its hologram inside the native confirmation.
    GetWorldTimerManager().SetTimerForNextTick(FTimerDelegate::CreateWeakLambda(this, [this, PreviousPreview]
    {
        auto* State = ClosingBuildState.Get();
        auto* Source = ClosingBuildSource.Get();
        ClosingBuildState.Reset();
        ClosingBuildSource.Reset();
        if (!PlanBuildPreview.HasSameIndexAndSerialNumber(PreviousPreview)) return;
        PlanBuildPreview.Reset();
        PlanBuildId.Invalidate();
        auto* Gun = State ? State->GetBuildGun() : nullptr;
        auto* Player = Gun ? Cast<AFGCharacterPlayer>(Gun->GetInstigator()) : nullptr;
        if (IsValid(Player) && Gun->IsEquipped() && Gun->GetCurrentState() == State
            && State->GetActiveBlueprintDescriptor() == Source) Player->UnequipBuildGun();
    }));
}

#undef LOCTEXT_NAMESPACE
