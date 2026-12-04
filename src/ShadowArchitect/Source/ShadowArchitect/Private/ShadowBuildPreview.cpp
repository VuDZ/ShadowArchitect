#include "ShadowPlan.h"
#include "ShadowBlueprintSource.h"
#include "Engine/World.h"
#include "Equipment/FGBuildGunBuild.h"
#include "FGBlueprintSubsystem.h"
#include "FGCharacterPlayer.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGBlueprintHologram.h"

#define LOCTEXT_NAMESPACE "ShadowBuildPreview"

namespace
{
AFGBlueprintHologram* CurrentBlueprintPreview(const AFGBuildGun& Gun)
{
    const auto* State = Gun.IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun.GetCurrentState()) : nullptr;
    return IsValid(State) ? Cast<AFGBlueprintHologram>(State->GetHologram()) : nullptr;
}
}

void AShadowPlanSubsystem::OpenSelectedBuildPreview()
{
    OpenPlanBuildPreview(Selected);
}

void AShadowPlanSubsystem::OpenPlanBuildPreview(const FGuid& Id)
{
    const auto* Plan = Plans.FindByPredicate([&Id](const auto& Placement) { return Placement.Id == Id; });
    if (!Plan || !Views.FindRef(Id).IsValid())
    {
        Notify(NSLOCTEXT("ShadowPlan", "SelectPlan", "Select a plan first."));
        return;
    }
    if (!Plan->BuildingRecipe.IsNull())
    {
        Notify(LOCTEXT("SingleBuildingPlan", "This is a recipe plan. Turn off planning mode and build it manually with the corresponding recipe."));
        return;
    }
    if (IsPlanningMode())
    {
        Notify(NSLOCTEXT("ShadowPlanningMode", "BuildPlan", "Turn off planning mode to build a saved plan."));
        return;
    }

    APlayerController* PC = GetWorld()->GetFirstPlayerController();
    auto* Player = IsValid(PC) && PC->IsLocalController() ? Cast<AFGCharacterPlayer>(PC->GetPawn()) : nullptr;
    auto* Gun = IsValid(Player) ? Player->GetBuildGun() : nullptr;
    if (!IsValid(Gun) || !Player->CanEquipBuildGun())
    {
        Notify(LOCTEXT("BuildGunUnavailable", "The local player cannot use the Build Gun here."));
        return;
    }

    auto* Library = AFGBlueprintSubsystem::Get(GetWorld());
    FText Error = NSLOCTEXT("ShadowBlueprintSource", "LibraryUnavailable", "The Blueprint library is unavailable.");
    auto* Source = IsValid(Library) ? ResolveBlueprintSource(*Library, *Plan, Error) : nullptr;
    if (!Source)
    {
        Notify(Error);
        return;
    }

    const FTransform Target = Plan->Transform;
    if (FVector::DistSquared(Target.GetLocation(), Player->GetPawnViewLocation())
        > FMath::Square(static_cast<double>(Gun->GetDefaultBuildGunRange())))
    {
        Notify(LOCTEXT("PlanOutOfRange", "Move within Build Gun range of the selected plan."));
        return;
    }

    // Start a fresh hologram. The hotkey would toggle off an already active Blueprint of this name.
    if (Gun->IsEquipped() && (Gun->IsBlueprintDescriptorActive(Source) || IsValid(CurrentBlueprintPreview(*Gun)))
        && !Player->UnequipBuildGun())
    {
        Notify(LOCTEXT("CannotClosePreview", "Could not close the current Blueprint preview."));
        return;
    }
    PlanBuildPreview.Reset();
    PlanBuildId.Invalidate();
    Player->HotKeyBlueprint(Source->GetBlueprintNameAsString());
    auto* Preview = CurrentBlueprintPreview(*Gun);
    if (!IsValid(Preview) || Preview->mBlueprintDescriptor.Get() != Source
        || Preview->mBuildableToNewRoot.Num() != Plan->Parts.Num()
        || !HasBlueprintSourceProof(*Preview, *Plan))
    {
        Player->UnequipBuildGun();
        Notify(LOCTEXT("CannotOpenPreview", "Could not open the verified Blueprint preview."));
        return;
    }

    // The snapshot and the stock hologram share the actor anchor. Locking keeps the
    // saved pose from being replaced by the next trace and snap update.
    const bool bAligned = Preview->CanLockHologram() && Preview->SetActorTransform(Target);
    if (bAligned)
        Preview->LockHologramPosition(true);
    if (!bAligned || !Preview->IsHologramLocked() || Preview->IsDisabled()
        || !Preview->GetActorTransform().Equals(Target, 0.01))
    {
        Player->UnequipBuildGun();
        Notify(LOCTEXT("CannotLockPreview", "Could not lock the Blueprint preview at the selected plan."));
        return;
    }

    Preview->SetActorHiddenInGame(false);
    Preview->ValidatePlacementAndCost(Gun->GetInventory());
    PlanBuildPreview = Preview;
    PlanBuildId = Plan->Id;
    Notify(FText::Format(LOCTEXT("PreviewOpened", "Opened Blueprint preview [{Id}]. Confirm with your usual Build action."),
        FFormatNamedArguments{{ TEXT("Id"), FText::AsCultureInvariant(PlanBuildId.ToString()) }}));
}

#undef LOCTEXT_NAMESPACE
