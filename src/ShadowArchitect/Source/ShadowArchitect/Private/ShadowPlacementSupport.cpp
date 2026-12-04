#include "ShadowPlan.h"
#include "ShadowAlignmentGeometry.h"
#include "Buildables/FGBuildableFoundation.h"
#include "Equipment/FGBuildGunBuild.h"
#include "FGFactoryConnectionComponent.h"
#include "FGPipeConnectionComponent.h"
#include "GameFramework/PlayerController.h"
#include "Hologram/FGBlueprintHologram.h"
#include "Hologram/FGConveyorAttachmentHologram.h"
#include "Hologram/FGConveyorBeltHologram.h"
#include "Hologram/FGFoundationHologram.h"
#include "Hologram/FGPassthroughHologram.h"
#include "Hologram/FGPipelineHologram.h"
#include "Hologram/FGPipelineJunctionHologram.h"
#include "Patching/NativeHookManager.h"
#include "Subsystem/SubsystemActorManager.h"

namespace
{
#if !WITH_EDITOR
FDelegateHandle TraceHook;
FDelegateHandle ValidHitHook;
FDelegateHandle PositionHook;
FDelegateHandle PipeValidHitHook;
FDelegateHandle PipeCompatibleConnectionHook;
FDelegateHandle PipeConnectionHook;
FDelegateHandle HoleValidHitHook;
FDelegateHandle BeltValidHitHook;
FDelegateHandle BeltConnectionHook;
FDelegateHandle BeltCompatibleConnectionHook;
FDelegateHandle AttachmentValidHitHook;
FDelegateHandle JunctionValidHitHook;
FDelegateHandle JunctionSnapHook;

AShadowPlanSubsystem* LocalPlacementPlans(UWorld* World)
{
    auto* Manager = World ? World->GetSubsystem<USubsystemActorManager>() : nullptr;
    return Manager ? Manager->GetSubsystemActor<AShadowPlanSubsystem>() : nullptr;
}

bool IsPlanSupportHit(const FHitResult& Hit)
{
    return Hit.bBlockingHit && !Hit.GetComponent() && Cast<AShadowProjection>(Hit.GetActor());
}
#endif
}

void AShadowPlanSubsystem::TogglePlacementSupport()
{
    bUsePlanSupport = !bUsePlanSupport;
    Notify(bUsePlanSupport
        ? NSLOCTEXT("ShadowPlacementSupport", "WorldAndPlans", "Placement support: World and plans.")
        : NSLOCTEXT("ShadowPlacementSupport", "WorldOnly", "Placement support: World only."));
}

void AShadowPlanSubsystem::InstallPlacementSupportHooks()
{
#if !WITH_EDITOR
    TraceHook = SUBSCRIBE_METHOD_AFTER(AFGBuildGun::TraceForBuilding,
        [](const AFGBuildGun* Gun, APawn* Pawn, FHitResult& Hit)
        {
            if (!IsInGameThread() || !IsValid(Pawn) || !Pawn->IsLocallyControlled()) return;
            const auto* Build = Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
            auto* Preview = Build ? Build->GetHologram() : nullptr;
            if (!IsValid(Preview) || Preview->IsHologramLocked() || Preview->IsDisabled()) return;

            auto* World = Gun->GetWorld();
            const auto* Player = World->GetFirstPlayerController();
            auto* PlansActor = LocalPlacementPlans(World);
            if (!IsValid(PlansActor) || !IsValid(Player) || Player->GetPawn() != Pawn) return;
            if (auto* Blueprint = Cast<AFGBlueprintHologram>(Preview))
                PlansActor->TracePlacementSupport(*Blueprint, *Player, Gun->GetBuildGunRange(), Hit);
            else if (auto* Pipe = Cast<AFGPipelineHologram>(Preview); Pipe && PlansActor->IsPlanningBuild(*Build))
                PlansActor->TracePipeHoleSupport(*Pipe, *Player, Gun->GetBuildGunRange(), Hit);
            else if (auto* Junction = Cast<AFGPipelineJunctionHologram>(Preview); Junction && PlansActor->IsPlanningBuild(*Build))
                PlansActor->TracePipeJunctionSupport(*Junction, *Player, Gun->GetBuildGunRange(), Hit);
            else if (auto* Belt = Cast<AFGConveyorBeltHologram>(Preview); Belt && PlansActor->IsPlanningBuild(*Build))
                PlansActor->TraceBeltSupport(*Belt, *Player, Gun->GetBuildGunRange(), Hit);
            else if (PlansActor->IsPlanningBuild(*Build) && (Preview->IsA<AFGFoundationHologram>()
                || Preview->IsA<AFGConveyorAttachmentHologram>() || IsPipeFloorHolePreview(*Preview)))
                PlansActor->TraceFoundationSupport(static_cast<AFGBuildableHologram&>(*Preview), *Player, Gun->GetBuildGunRange(), Hit);
        });

    JunctionValidHitHook = SUBSCRIBE_UOBJECT_METHOD(AFGPipeAttachmentHologram, IsValidHitResult,
        [](auto& Scope, const AFGPipeAttachmentHologram* Preview, const FHitResult& Hit)
        {
            if (!IsInGameThread() || !IsPlanSupportHit(Hit)) return;
            const auto* Plans = LocalPlacementPlans(Preview->GetWorld());
            if (IsValid(Plans) && Plans->IsPlanningMode() && Plans->JunctionSnapPreview.Get() == Preview
                && Plans->JunctionSnapView.Get() == Hit.GetActor()) Scope.Override(true);
        });
    JunctionSnapHook = SUBSCRIBE_UOBJECT_METHOD(AFGPipeAttachmentHologram, TrySnapToActor,
        [](auto& Scope, AFGPipeAttachmentHologram* Preview, const FHitResult& Hit)
        {
            if (!IsInGameThread() || !IsPlanSupportHit(Hit)) return;
            const auto* Plans = LocalPlacementPlans(Preview->GetWorld());
            if (IsValid(Plans) && Plans->IsPlanningMode() && Plans->JunctionSnapPreview.Get() == Preview
                && Plans->JunctionSnapView.Get() == Hit.GetActor() && Preview->SetActorTransform(Plans->JunctionPose))
                Scope.Override(true);
        });
    const auto ValidFoundationHit = [](auto& Scope, const AFGBuildableHologram* Preview, const FHitResult& Hit)
        {
            if (!IsInGameThread() || !Hit.bBlockingHit || !Hit.GetActor()) return;
            const auto* PlansActor = LocalPlacementPlans(Preview->GetWorld());
            if (IsValid(PlansActor) && PlansActor->HoleSnapPreview.Get() == Preview && PlansActor->HoleFoundationTarget.Get() == Hit.GetActor())
                Scope.Override(true);
        };
    HoleValidHitHook = SUBSCRIBE_UOBJECT_METHOD(AFGBuildableHologram, IsValidHitResult, ValidFoundationHit);
    AttachmentValidHitHook = SUBSCRIBE_UOBJECT_METHOD(AFGConveyorAttachmentHologram, IsValidHitResult, ValidFoundationHit);
    BeltValidHitHook = SUBSCRIBE_UOBJECT_METHOD(AFGConveyorBeltHologram, IsValidHitResult,
        [](auto& Scope, const AFGConveyorBeltHologram* Preview, const FHitResult& Hit)
        {
            if (!IsInGameThread() || !Hit.bBlockingHit || !Hit.GetActor()) return;
            const auto* Plans = LocalPlacementPlans(Preview->GetWorld());
            if (IsValid(Plans) && Plans->BeltSnapPreview.Get() == Preview
                && Plans->FindPlannedBeltSocket(Hit.GetActor(), Hit.ImpactPoint, 1)) Scope.Override(true);
        });
    BeltCompatibleConnectionHook = SUBSCRIBE_METHOD(UFGFactoryConnectionComponent::FindCompatibleOverlappingConnections,
        [](auto& Scope, UFGFactoryConnectionComponent* Connection, const FVector& Location, const AActor* HitActor, float Radius)
        {
            if (!IsInGameThread() || !IsValid(Connection) || !IsValid(HitActor)) return;
            const auto* Plans = LocalPlacementPlans(HitActor->GetWorld());
            if (!IsValid(Plans) || !Plans->IsPlanningMode() || Plans->BeltSnapPreview.Get() != Connection->GetOwner()) return;
            auto* Socket = Plans->FindPlannedBeltSocket(HitActor, Location, Radius);
            const auto Direction = Connection->GetCompatibleSnapDirection();
            if (Socket && (Direction == EFactoryConnectionDirection::FCD_ANY || Direction == Socket->GetDirection())) Scope.Override(Socket);
        });
    BeltConnectionHook = SUBSCRIBE_METHOD(UFGFactoryConnectionComponent::FindOverlappingConnections,
        [](auto& Scope, UWorld* World, const FVector& Location, const AActor* HitActor, float Radius,
            EFactoryConnectionDirection Direction, const TArray<TSubclassOf<AFGBuildable>>& Classes,
            const TSet<UFGFactoryConnectionComponent*>& Ignored)
        {
            if (!IsInGameThread() || !IsValid(HitActor)) return;
            const auto* Plans = LocalPlacementPlans(World);
            if (!IsValid(Plans) || !Plans->IsPlanningMode() || !Plans->BeltSnapPreview.IsValid()) return;
            auto* Socket = Plans->FindPlannedBeltSocket(HitActor, Location, Radius);
            if (Socket && !Ignored.Contains(Socket) && (Direction == EFactoryConnectionDirection::FCD_ANY || Direction == Socket->GetDirection())
                && (Classes.IsEmpty() || Classes.ContainsByPredicate([HitActor](const auto& Class) { return Class && HitActor->IsA(Class); })))
                Scope.Override(Socket);
        });
    PipeValidHitHook = SUBSCRIBE_UOBJECT_METHOD(AFGPipelineHologram, IsValidHitResult,
        [](auto& Scope, const AFGPipelineHologram* Preview, const FHitResult& Hit)
        {
            if (!IsInGameThread() || !Hit.bBlockingHit || !Hit.GetActor()) return;
            const auto* PlansActor = LocalPlacementPlans(Preview->GetWorld());
            if (IsValid(PlansActor) && PlansActor->PipeSnapPreview.Get() == Preview
                && PlansActor->PipeSnapTargets.ContainsByPredicate([&Hit](const auto& Target) { return Target.Actor.Get() == Hit.GetActor(); }))
                Scope.Override(true);
        });
    const auto ResolveSocket = [](auto& Scope, UFGPipeConnectionComponentBase* Connection, const FVector& Location,
        const AActor* HitActor, float Radius, const TSet<UFGPipeConnectionComponentBase*>& Ignored)
    {
        if (!IsInGameThread() || !IsValid(Connection) || !IsValid(HitActor)) return;
        const auto* Preview = Cast<AFGPipelineHologram>(Connection->GetOwner());
        const auto* Plans = Preview ? LocalPlacementPlans(Preview->GetWorld()) : nullptr;
        if (!IsValid(Plans) || !Plans->IsPlanningMode() || Plans->PipeSnapPreview.Get() != Preview) return;
        const auto* Target = Plans->PipeSnapTargets.FindByPredicate([HitActor](const auto& Entry)
            { return Entry.Actor.Get() == HitActor && Entry.Socket.IsValid(); });
        auto* Socket = Target ? Target->Socket.Get() : nullptr;
        if (Socket && !Ignored.Contains(Socket) && Plans->IsPlannedPipeSocketFree(Target->Plan, Target->Port)
            && FVector::DistSquared(Location, Socket->GetConnectorLocation()) <= FMath::Square(double(Radius))) Scope.Override(Socket);
    };
    PipeCompatibleConnectionHook = SUBSCRIBE_METHOD(UFGPipeConnectionComponentBase::FindCompatibleOverlappingConnection, ResolveSocket);
    PipeConnectionHook = SUBSCRIBE_METHOD(UFGPipeConnectionComponentBase::FindOverlappingConnection, ResolveSocket);
    ValidHitHook = SUBSCRIBE_UOBJECT_METHOD(AFGBlueprintHologram, IsValidHitResult,
        [](auto& Scope, const AFGBlueprintHologram*, const FHitResult& Hit)
        {
            if (IsPlanSupportHit(Hit)) Scope.Override(true);
        });

    PositionHook = SUBSCRIBE_UOBJECT_METHOD(AFGBlueprintHologram, PostHologramPlacement,
        [](auto&, AFGBlueprintHologram* Preview, const FHitResult& Hit, bool)
        {
            if (!IsInGameThread() || !IsPlanSupportHit(Hit)) return;
            const auto* PlansActor = LocalPlacementPlans(Preview->GetWorld());
            if (!IsValid(PlansActor) || PlansActor->SupportGeometryPreview.Get() != Preview
                || !PlansActor->SupportGeometryBounds.IsValid) return;

            // The stock placement has applied scroll rotation. Keep it and seat the measured bottom on the face.
            const FTransform Orientation(Preview->GetActorQuat(), FVector::ZeroVector, Preview->GetActorScale3D());
            FVector Anchor = Hit.ImpactPoint;
            Anchor.Z -= PlansActor->SupportGeometryBounds.TransformBy(Orientation).Min.Z;
            Preview->SetActorLocation(Anchor);
        });
#endif
}

void AShadowPlanSubsystem::RemovePlacementSupportHooks()
{
#if !WITH_EDITOR
    UNSUBSCRIBE_UOBJECT_METHOD(AFGBlueprintHologram, PostHologramPlacement, PositionHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGBlueprintHologram, IsValidHitResult, ValidHitHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGPipeAttachmentHologram, TrySnapToActor, JunctionSnapHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGPipeAttachmentHologram, IsValidHitResult, JunctionValidHitHook);
    UNSUBSCRIBE_METHOD(UFGPipeConnectionComponentBase::FindOverlappingConnection, PipeConnectionHook);
    UNSUBSCRIBE_METHOD(UFGPipeConnectionComponentBase::FindCompatibleOverlappingConnection, PipeCompatibleConnectionHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGPipelineHologram, IsValidHitResult, PipeValidHitHook);
    UNSUBSCRIBE_METHOD(UFGFactoryConnectionComponent::FindOverlappingConnections, BeltConnectionHook);
    UNSUBSCRIBE_METHOD(UFGFactoryConnectionComponent::FindCompatibleOverlappingConnections, BeltCompatibleConnectionHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGConveyorBeltHologram, IsValidHitResult, BeltValidHitHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGConveyorAttachmentHologram, IsValidHitResult, AttachmentValidHitHook);
    UNSUBSCRIBE_UOBJECT_METHOD(AFGBuildableHologram, IsValidHitResult, HoleValidHitHook);
    UNSUBSCRIBE_METHOD(AFGBuildGun::TraceForBuilding, TraceHook);
#endif
}

void AShadowPlanSubsystem::TracePlacementSupport(AFGBlueprintHologram& Preview, const APlayerController& Player,
    double Range, FHitResult& Hit)
{
    if (!bUsePlanSupport || !bVisible || ViewMode == EShadowView::Footprint || Range <= UE_SMALL_NUMBER) return;

    FVector Start, Delta;
    double Closest = TracePlanAim(Player, Range, Start, Delta);
    // Retain blockers found by the stock Build Gun trace even when they do not block Visibility.
    if (Hit.bBlockingHit)
        Closest = FMath::Min(Closest, FVector::DotProduct(Hit.ImpactPoint - Start, Delta) / Delta.SizeSquared());
    if (Closest <= 0) return;

    const FVector End = Start + Delta;
    FVector Surface = FVector::ZeroVector;
    AShadowProjection* Target = nullptr;
    for (const FShadowPlacement& Plan : Plans)
    {
        auto* View = Views.FindRef(Plan.Id).Get();
        if (!View || View->IsHidden()) continue;
        for (const FShadowPart& Part : Plan.Parts)
            if (TraceShadowRoofTop(Part, Part.InPlan * Plan.Transform, Start, End, Closest, Surface)) Target = View;
    }
    if (!Target) return;

    const int32 PartCount = Preview.mBuildableToNewRoot.Num();
    if (SupportGeometryPreview.Get() != &Preview || SupportGeometrySource.Get() != Preview.mBlueprintDescriptor.Get()
        || SupportGeometryPartCount != PartCount || !SupportGeometryBounds.IsValid)
    {
        SupportGeometryPreview = &Preview;
        SupportGeometrySource = Preview.mBlueprintDescriptor.Get();
        SupportGeometryPartCount = PartCount;
        TArray<FShadowPart> Parts;
        SupportGeometryBounds = CaptureBlueprintGeometry(Preview, Parts) ? CalculateFootprint(Parts) : FBox(ForceInit);
    }
    if (!SupportGeometryBounds.IsValid) return;

    Hit = FHitResult(Target, nullptr, Surface, FVector::UpVector);
    Hit.bBlockingHit = true;
    Hit.Time = Closest;
    Hit.Distance = Closest * Range;
    Hit.TraceStart = Start;
    Hit.TraceEnd = End;
}
