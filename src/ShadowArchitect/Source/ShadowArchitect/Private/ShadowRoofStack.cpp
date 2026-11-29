#include "ShadowPlan.h"
#include "ShadowAlignmentGeometry.h"
#include "Engine/World.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGBlueprintHologram.h"

#define LOCTEXT_NAMESPACE "ShadowRoofStack"

DEFINE_LOG_CATEGORY_STATIC(LogShadowRoofStack, Log, All);

void AShadowPlanSubsystem::PlaceBlueprintOnRoof(const FGuid& Id)
{
    auto* PC = GetWorld()->GetFirstPlayerController();
    const auto* Lower = Plans.FindByPredicate([&Id](const FShadowPlacement& Plan) { return Plan.Id == Id; });
    const auto* View = Views.FindRef(Id).Get();
    if (!IsValid(PC) || !PC->IsLocalController() || !CanUsePlanControls(*PC)
        || !Lower || !View || View->IsHidden() || ViewMode == EShadowView::Footprint)
    {
        Notify(LOCTEXT("RoofPlacementUnavailable", "Place Blueprint on roof requires gameplay input and a visible plan in Ghost or Wireframe view."));
        return;
    }

    auto* Preview = Cast<AFGBlueprintHologram>(CurrentPreview());
    if (!IsValid(Preview))
    {
        Notify(NSLOCTEXT("ShadowPlan", "SelectBlueprint", "Select a blueprint with the Build Gun first."));
        return;
    }

    if (!Lower->Transform.GetUnitAxis(EAxis::Z).Equals(FVector::UpVector, UE_KINDA_SMALL_NUMBER))
    {
        Notify(LOCTEXT("UprightPlanRequired", "Place the lower plan upright before stacking blueprints."));
        return;
    }

    FVector Start, Delta;
    FVector Surface = FVector::ZeroVector;
    double Closest = TracePlanAim(*PC, PlanPickRange, Start, Delta);
    const double WorldHit = Closest;
    const FVector End = Start + Delta;
    for (const FShadowPart& Part : Lower->Parts)
        TraceShadowRoofTop(Part, Part.InPlan * Lower->Transform, Start, End, Closest, Surface);
    if (Closest == WorldHit)
    {
        UE_LOG(LogShadowRoofStack, Verbose, TEXT("No supported rooftop hit on %s within %.0f cm."),
            *Id.ToString(), WorldHit * PlanPickRange);
        Notify(LOCTEXT("AimAtRoof", "Aim at the top of a flat metal roof or concrete 1 m slab."));
        return;
    }

    FShadowPlacement Upper;
    FText Result;
    if (!CaptureBlueprint(*Preview, Upper, Result))
    {
        Notify(Result);
        return;
    }
    const FBox Bounds = CalculateFootprint(Upper.Parts);
    if (!Bounds.IsValid)
    {
        Notify(LOCTEXT("CannotMeasureBottom", "Could not measure the bottom of the selected blueprint."));
        return;
    }

    FVector Anchor = Lower->Transform.GetLocation();
    Anchor.Z = Surface.Z - Bounds.Min.Z;
    Upper.Transform = FTransform(FRotator(0, Lower->Transform.Rotator().Yaw, 0), Anchor);
    if (AddCapturedPlan(MoveTemp(Upper), Result))
    {
        FNumberFormattingOptions HeightOptions;
        HeightOptions.SetMinimumFractionalDigits(1).SetMaximumFractionalDigits(1).SetUseGrouping(false);
        Result = FText::Format(LOCTEXT("PlacedOnRoof", "{Placement} Roof height {Height} cm."),
            FFormatNamedArguments{
                { TEXT("Placement"), Result },
                { TEXT("Height"), FText::AsNumber(Surface.Z, &HeightOptions) }
            });
    }
    Notify(Result);
}

#undef LOCTEXT_NAMESPACE
