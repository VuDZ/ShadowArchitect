#include "ShadowPlan.h"
#include "Buildables/FGBuildableFoundation.h"
#include "Buildables/FGBuildablePassthrough.h"
#include "Engine/World.h"
#include "Hologram/FGPassthroughHologram.h"
#include "Hologram/FGPipelineHologram.h"

namespace
{
AActor* SpawnPipePlacementTarget(UWorld& World, UClass& Class, const FTransform& Pose)
{
    FActorSpawnParameters Params;
    Params.ObjectFlags |= RF_Transient;
    Params.bDeferConstruction = true;
    Params.SpawnCollisionHandlingOverride = ESpawnActorCollisionHandlingMethod::AlwaysSpawn;
    // Keep the target outside the buildable lifecycle. Only the synthetic Build Gun hit sees it.
    auto* Actor = World.SpawnActor(&Class, &Pose, Params);
    if (!IsValid(Actor)) return nullptr;
    Actor->SetActorEnableCollision(false);
    Actor->SetActorHiddenInGame(true);
    return Actor;
}

void SetPipePlacementHit(FHitResult& Hit, AActor& Actor, const FVector& Start, const FVector& Delta,
    const FVector& Normal, double Time, double Range)
{
    Hit = FHitResult(&Actor, nullptr, Start + Time * Delta, Normal);
    Hit.bBlockingHit = true;
    Hit.Time = Time;
    Hit.Distance = Time * Range;
    Hit.TraceStart = Start;
    Hit.TraceEnd = Start + Delta;
}
}

bool AShadowPlanSubsystem::IsPipeHoleSideFree(const FGuid& Id, int32 Part, bool bUpper) const
{
    for (const auto& Plan : Plans)
        for (const auto& Piece : Plan.Parts)
            for (const auto& Join : Piece.PipeJoins)
                if ((Join.HolePlan.IsValid() ? Join.HolePlan : Plan.Id) == Id && Join.HolePart == Part && Join.bUpper == bUpper)
                    return false;
    return true;
}

void AShadowPlanSubsystem::TracePipeHoleSupport(AFGPipelineHologram& Preview, const APlayerController& Player,
    double Range, FHitResult& Hit)
{
    if (PipeSnapPreview.Get() != &Preview)
    {
        ClearPipeSnapTargets();
        PipeSnapPreview = &Preview;
    }
    const auto KeepSnapped = [&](const FPipeSnapTarget& Target)
    {
        const auto* Actor = Target.Actor.Get();
        return Actor && (PlanningPipeHole(Preview, 0) == Actor || PlanningPipeHole(Preview, 1) == Actor);
    };
    const FShadowPlacement* BestPlan = nullptr;
    int32 BestPart = INDEX_NONE;
    FVector BestNormal;
    FVector Start, Delta;
    double Closest = 0;
    if (bVisible && ViewMode != EShadowView::Footprint && Range > UE_SMALL_NUMBER)
    {
        Closest = TracePlanAim(Player, Range, Start, Delta);
        if (Hit.bBlockingHit)
            Closest = FMath::Min(Closest, FVector::DotProduct(Hit.ImpactPoint - Start, Delta) / Delta.SizeSquared());
        for (const auto& Plan : Plans)
        {
            const auto* View = Views.FindRef(Plan.Id).Get();
            if (!IsValid(View) || View->IsHidden()) continue;
            for (int32 Index = 0; Index < Plan.Parts.Num(); ++Index)
            {
                const auto& Part = Plan.Parts[Index];
                if (Part.PipeHoleThickness <= 0) continue;
                const FTransform Pose = Part.InPlan * Plan.Transform;
                const FVector LocalStart = Pose.InverseTransformPosition(Start);
                const FVector LocalDelta = Pose.InverseTransformVector(Delta);
                if (FMath::IsNearlyZero(LocalDelta.Z)) continue;
                const bool bUpper = LocalDelta.Z < 0;
                const FVector Extent = Part.BoundsSize * 0.5;
                const double Face = Part.BoundsCenter.Z + (bUpper ? Extent.Z : -Extent.Z);
                const double Distance = (Face - LocalStart.Z) / LocalDelta.Z;
                if (Distance <= 0 || Distance >= Closest) continue;
                const FVector Relative = LocalStart + Distance * LocalDelta - Part.BoundsCenter;
                if (FMath::Abs(Relative.X) > Extent.X || FMath::Abs(Relative.Y) > Extent.Y
                    || !IsPipeHoleSideFree(Plan.Id, Index, bUpper)) continue;
                Closest = Distance;
                BestPlan = &Plan;
                BestPart = Index;
                BestNormal = Pose.GetUnitAxis(EAxis::Z) * (bUpper ? 1 : -1);
            }
        }
    }

    AFGBuildablePassthrough* Actor = nullptr;
    if (BestPlan)
    {
        const auto& Part = BestPlan->Parts[BestPart];
        const FTransform Pose = Part.InPlan * BestPlan->Transform;
        const auto* Existing = PipeSnapTargets.FindByPredicate([&](const auto& Target)
        {
            return Target.Plan == BestPlan->Id && Target.Part == BestPart && Target.Actor.IsValid()
                && Target.Actor->GetActorTransform().Equals(Pose, 0.01);
        });
        Actor = Existing ? Existing->Actor.Get() : nullptr;
        if (!Actor)
        {
            const auto Class = FSoftClassPath(Part.SourceClass).TryLoadClass<AFGBuildablePassthrough>();
            if (Class)
            {
                Actor = Cast<AFGBuildablePassthrough>(SpawnPipePlacementTarget(*GetWorld(), *Class, Pose));
                if (IsValid(Actor))
                {
                    Actor->SetSnappedBuildingThickness_BeforeBeginPlay(Part.PipeHoleThickness);
                    PipeSnapTargets.Add({ BestPlan->Id, BestPart, Actor });
                }
            }
        }
    }
    PipeSnapTargets.RemoveAll([&](const auto& Target)
    {
        if ((Actor && Target.Actor.Get() == Actor) || KeepSnapped(Target)) return false;
        if (auto* Stale = Target.Actor.Get()) Stale->Destroy();
        return true;
    });
    if (IsValid(Actor)) SetPipePlacementHit(Hit, *Actor, Start, Delta, BestNormal, Closest, Range);
}

void AShadowPlanSubsystem::TraceHoleFoundationSupport(AFGPassthroughHologram& Preview, const APlayerController& Player,
    double Range, FHitResult& Hit)
{
    if (!bVisible || ViewMode == EShadowView::Footprint || Range <= UE_SMALL_NUMBER)
    {
        ClearHoleFoundationTarget();
        return;
    }
    FVector Start, Delta;
    double Closest = TracePlanAim(Player, Range, Start, Delta);
    if (Hit.bBlockingHit)
        Closest = FMath::Min(Closest, FVector::DotProduct(Hit.ImpactPoint - Start, Delta) / Delta.SizeSquared());
    UClass* BestClass = nullptr;
    FTransform BestPose;
    for (const auto& Plan : Plans)
    {
        const auto* View = Views.FindRef(Plan.Id).Get();
        if (!IsValid(View) || View->IsHidden()) continue;
        for (const auto& Part : Plan.Parts)
        {
            const FTransform Pose = Part.InPlan * Plan.Transform;
            if (!Pose.GetUnitAxis(EAxis::Z).Equals(FVector::UpVector) || !Pose.GetScale3D().Equals(FVector::OneVector)) continue;
            auto* Class = FSoftClassPath(Part.SourceClass).ResolveClass();
            if (!Class && Part.SourceClass.Contains(TEXT("Foundation")))
                Class = FSoftClassPath(Part.SourceClass).TryLoadClass<AFGBuildableFoundation>();
            const auto* Foundation = Class ? Cast<AFGBuildableFoundation>(Class->GetDefaultObject(false)) : nullptr;
            if (!Foundation || Foundation->mIsFrame || !FMath::IsNearlyZero(Foundation->mElevation)) continue;
            const FVector LocalStart = Pose.InverseTransformPosition(Start);
            const FVector LocalDelta = Pose.InverseTransformVector(Delta);
            if (LocalDelta.Z >= -UE_SMALL_NUMBER) continue;
            const double Time = (Foundation->mHeight * 0.5 - LocalStart.Z) / LocalDelta.Z;
            if (Time <= 0 || Time >= Closest) continue;
            const FVector Surface = LocalStart + Time * LocalDelta;
            if (FMath::Abs(Surface.X) > Foundation->mDepth * 0.5 || FMath::Abs(Surface.Y) > Foundation->mWidth * 0.5) continue;
            BestClass = Class;
            BestPose = Pose;
            Closest = Time;
        }
    }
    auto* Actor = HoleFoundationTarget.Get();
    if (!BestClass || HoleSnapPreview.Get() != &Preview || !Actor || Actor->GetClass() != BestClass
        || !Actor->GetActorTransform().Equals(BestPose, 0.01))
    {
        ClearHoleFoundationTarget();
        if (!BestClass) return;
        Actor = Cast<AFGBuildableFoundation>(SpawnPipePlacementTarget(*GetWorld(), *BestClass, BestPose));
        HoleFoundationTarget = Actor;
        HoleSnapPreview = &Preview;
    }
    if (IsValid(Actor)) SetPipePlacementHit(Hit, *Actor, Start, Delta, FVector::UpVector, Closest, Range);
}

void AShadowPlanSubsystem::ClearPipeSnapTargets()
{
    for (const auto& Target : PipeSnapTargets)
        if (auto* Actor = Target.Actor.Get()) Actor->Destroy();
    PipeSnapTargets.Reset();
    PipeSnapPreview.Reset();
}

void AShadowPlanSubsystem::RefreshPipeSnapTargets()
{
    if (PipeSnapTargets.IsEmpty() && !HoleFoundationTarget.IsValid()) return;
    const auto* Preview = CurrentPreview();
    if (!PipeSnapTargets.IsEmpty() && (!PipeSnapPreview.IsValid() || Preview != PipeSnapPreview.Get()))
        ClearPipeSnapTargets();
    if (HoleFoundationTarget.IsValid() && (!HoleSnapPreview.IsValid() || Preview != HoleSnapPreview.Get()))
        ClearHoleFoundationTarget();
}

void AShadowPlanSubsystem::ClearHoleFoundationTarget()
{
    if (auto* Actor = HoleFoundationTarget.Get()) Actor->Destroy();
    HoleFoundationTarget.Reset();
    HoleSnapPreview.Reset();
}

bool AShadowPlanSubsystem::ResolvePlannedPipeJoins(FShadowPlacement& Placement) const
{
    for (auto& Join : Placement.Parts[0].PipeJoins)
    {
        const auto* Target = PipeSnapTargets.FindByPredicate([&Join](const auto& Entry)
            { return Entry.Actor.IsValid() && FSoftObjectPath(Entry.Actor.Get()) == Join.WorldHole; });
        if (!Target)
        {
            for (const auto& Plan : Plans)
                for (const auto& Part : Plan.Parts)
                    if (Part.PipeJoins.ContainsByPredicate([&Join](const auto& Existing)
                        { return Existing.WorldHole == Join.WorldHole && Existing.bUpper == Join.bUpper; })) return false;
            continue;
        }
        const auto* Plan = Plans.FindByPredicate([Target](const auto& Entry) { return Entry.Id == Target->Plan; });
        if (!Plan || !Plan->Parts.IsValidIndex(Target->Part)
            || !Target->Actor->GetActorTransform().Equals(Plan->Parts[Target->Part].InPlan * Plan->Transform, 0.01)
            || !IsPipeHoleSideFree(Target->Plan, Target->Part, Join.bUpper)) return false;
        Join.WorldHole.Reset();
        Join.HolePlan = Target->Plan;
        Join.HolePart = Target->Part;
    }
    return true;
}

void AShadowPlanSubsystem::DetachExternalPipeJoins(const FGuid& PlanId)
{
    for (auto& Plan : Plans)
        for (auto& Part : Plan.Parts)
            Part.PipeJoins.RemoveAll([&](const auto& Join)
            {
                return Join.HolePlan == PlanId || (Plan.Id == PlanId && (Join.HolePlan.IsValid() || !Join.WorldHole.IsNull()));
            });
}
