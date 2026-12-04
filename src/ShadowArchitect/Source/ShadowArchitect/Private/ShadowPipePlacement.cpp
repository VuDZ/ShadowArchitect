#include "ShadowPlan.h"
#include "Buildables/FGBuildableFoundation.h"
#include "Buildables/FGBuildablePassthrough.h"
#include "Engine/World.h"
#include "FGPipeConnectionComponent.h"
#include "Hologram/FGFoundationHologram.h"
#include "Hologram/FGPassthroughHologram.h"
#include "Hologram/FGPipelineHologram.h"

AActor* AShadowPlanSubsystem::SpawnPlacementTarget(UWorld& World, UClass& Class, const FTransform& Pose)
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

void AShadowPlanSubsystem::SetPlacementHit(FHitResult& Hit, AActor& Actor, const FVector& Start, const FVector& Delta,
    const FVector& Normal, double Time, double Range)
{
    Hit = FHitResult(&Actor, nullptr, Start + Time * Delta, Normal);
    Hit.bBlockingHit = true;
    Hit.Time = Time;
    Hit.Distance = Time * Range;
    Hit.TraceStart = Start;
    Hit.TraceEnd = Start + Delta;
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
        const auto* Socket = Target.Socket.Get();
        return Actor && (PlanningPipeHole(Preview, 0) == Actor || PlanningPipeHole(Preview, 1) == Actor
            || (Socket && (PlanningPipeConnection(Preview, 0, true) == Socket || PlanningPipeConnection(Preview, 1, true) == Socket)));
    };
    const FShadowPlacement* BestPlan = nullptr;
    int32 BestPart = INDEX_NONE;
    int32 BestPort = INDEX_NONE;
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
                BestPort = INDEX_NONE;
                BestNormal = Pose.GetUnitAxis(EAxis::Z) * (bUpper ? 1 : -1);
            }
            for (int32 Index = 0; Index < Plan.PipePorts.Num(); ++Index)
            {
                const auto& Port = Plan.PipePorts[Index];
                if (!Port.bPlanningSocket || Plan.Parts.IsEmpty()) continue;
                const FTransform Pose = Port.InPlan * Plan.Transform;
                const FVector Normal = Pose.GetUnitAxis(EAxis::X);
                const double Along = FVector::DotProduct(Delta, Normal);
                if (Along >= -UE_SMALL_NUMBER) continue;
                const double Time = FVector::DotProduct(Pose.GetLocation() - Start, Normal) / Along;
                if (Time <= 0 || Time >= Closest || FVector::DistSquared(Start + Time * Delta, Pose.GetLocation()) > FMath::Square(85.0)
                    || !IsPlannedPipeSocketFree(Plan.Id, Index)) continue;
                Closest = Time;
                BestPlan = &Plan;
                BestPart = 0;
                BestPort = Index;
                BestNormal = Normal;
            }
        }
    }

    AFGBuildable* Actor = nullptr;
    if (BestPlan)
    {
        const auto& Part = BestPlan->Parts[BestPart];
        const FTransform Pose = (BestPort == INDEX_NONE ? Part.InPlan : BestPlan->PipePorts[BestPort].InPlan) * BestPlan->Transform;
        const auto* Existing = PipeSnapTargets.FindByPredicate([&](const auto& Target)
        {
            return Target.Plan == BestPlan->Id && Target.Part == BestPart && Target.Port == BestPort && Target.Actor.IsValid()
                && Target.Actor->GetActorTransform().Equals(Pose, 0.01);
        });
        Actor = Existing ? Existing->Actor.Get() : nullptr;
        if (!Actor)
        {
            const auto Class = FSoftClassPath(Part.SourceClass).TryLoadClass<AFGBuildable>();
            if (Class)
            {
                Actor = Cast<AFGBuildable>(SpawnPlacementTarget(*GetWorld(), *Class, Pose));
                if (IsValid(Actor))
                {
                    if (auto* Hole = Cast<AFGBuildablePassthrough>(Actor); Hole && BestPort == INDEX_NONE)
                    {
                        Hole->SetSnappedBuildingThickness_BeforeBeginPlay(Part.PipeHoleThickness);
                        PipeSnapTargets.Add({ BestPlan->Id, BestPart, Actor });
                    }
                    else if (BestPort != INDEX_NONE)
                    {
                        auto* Socket = NewObject<UFGPipeConnectionComponent>(Actor, NAME_None, RF_Transient);
                        Socket->SetPipeConnectionType(EPipeConnectionType::PCT_ANY);
                        Actor->AddInstanceComponent(Socket);
                        Socket->SetupAttachment(Actor->GetRootComponent());
                        Socket->RegisterComponent();
                        Socket->SetWorldTransform(Pose);
                        PipeSnapTargets.Add({ BestPlan->Id, BestPart, Actor, BestPort, Socket });
                    }
                    else
                    {
                        Actor->Destroy();
                        Actor = nullptr;
                    }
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
    if (IsValid(Actor))
    {
        SetPlacementHit(Hit, *Actor, Start, Delta, BestNormal, Closest, Range);
        if (BestPort != INDEX_NONE) Hit.ImpactPoint = Hit.Location = Actor->GetActorLocation();
    }
}

void AShadowPlanSubsystem::TraceFoundationSupport(AFGBuildableHologram& Preview, const APlayerController& Player,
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
    FVector BestNormal = FVector::UpVector;
    const bool bFoundation = Preview.IsA<AFGFoundationHologram>();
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
            const FVector HalfSize = FVector(Foundation->mDepth, Foundation->mWidth, Foundation->mHeight) * 0.5;
            FVector Surface, Normal;
            float Time;
            if (!FMath::LineExtentBoxIntersection(FBox(-HalfSize, HalfSize), LocalStart, LocalStart + LocalDelta,
                    FVector::ZeroVector, Surface, Normal, Time) || Time <= 0 || Time >= Closest
                || (!bFoundation && Normal.Z <= 0)) continue;
            BestClass = Class;
            BestPose = Pose;
            BestNormal = Pose.TransformVectorNoScale(Normal);
            Closest = Time;
        }
    }
    auto* Actor = HoleFoundationTarget.Get();
    if (!BestClass || HoleSnapPreview.Get() != &Preview || !Actor || Actor->GetClass() != BestClass
        || !Actor->GetActorTransform().Equals(BestPose, 0.01))
    {
        ClearHoleFoundationTarget();
        if (!BestClass) return;
        Actor = Cast<AFGBuildableFoundation>(SpawnPlacementTarget(*GetWorld(), *BestClass, BestPose));
        HoleFoundationTarget = Actor;
        HoleSnapPreview = &Preview;
    }
    if (IsValid(Actor)) SetPlacementHit(Hit, *Actor, Start, Delta, BestNormal, Closest, Range);
}

void AShadowPlanSubsystem::ClearPipeSnapTargets()
{
    for (const auto& Target : PipeSnapTargets)
        if (auto* Actor = Target.Actor.Get()) Actor->Destroy();
    PipeSnapTargets.Reset();
    PipeSnapPreview.Reset();
}

void AShadowPlanSubsystem::RefreshSnapTargets()
{
    if (PipeSnapTargets.IsEmpty() && BeltSnapTargets.IsEmpty() && !HoleFoundationTarget.IsValid()) return;
    const auto* Preview = CurrentPreview();
    if (!BeltSnapTargets.IsEmpty() && (!BeltSnapPreview.IsValid() || Preview != BeltSnapPreview.Get()))
        ClearBeltSnapTargets();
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

bool AShadowPlanSubsystem::IsPlannedPipeSocketFree(const FGuid& Id, int32 Port) const
{
    for (const auto& Plan : Plans)
        for (const auto& Part : Plan.Parts)
            if (Part.PipeSocketLinks.ContainsByPredicate([&](const auto& Link) { return Link.Plan == Id && Link.Port == Port; }))
                return false;
    return true;
}

bool AShadowPlanSubsystem::ResolvePlannedPipeJoins(FShadowPlacement& Placement, const AFGPipelineHologram& Preview) const
{
    for (int32 End = 0; End < 2; ++End)
    {
        const auto* Snapped = PlanningPipeConnection(Preview, End, true);
        if (!IsValid(Snapped)) continue;
        const auto* Target = PipeSnapTargets.FindByPredicate([Snapped](const auto& Entry) { return Entry.Socket.Get() == Snapped; });
        if (!Target) continue;
        const auto* Plan = Plans.FindByPredicate([Target](const auto& Entry) { return Entry.Id == Target->Plan; });
        if (!Plan || !Plan->PipePorts.IsValidIndex(Target->Port) || !IsPlannedPipeSocketFree(Target->Plan, Target->Port)
            || !(Plan->PipePorts[Target->Port].InPlan * Plan->Transform).Equals(Snapped->GetComponentTransform(), 0.01)) return false;
        Placement.Parts[0].PipeSocketLinks.Add({ Target->Plan, Target->Port });
    }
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

void AShadowPlanSubsystem::DetachExternalJoins(const FGuid& PlanId)
{
    for (auto& Plan : Plans)
    {
        if (Plan.Id == PlanId || Plan.PipeBranch.Plan == PlanId) Plan.PipeBranch = {};
        for (auto& Part : Plan.Parts)
        {
            Part.PipeSocketLinks.RemoveAll([&](const auto& Link) { return Link.Plan == PlanId || Plan.Id == PlanId; });
            Part.ConveyorLinks.RemoveAll([&](const auto& Link) { return Link.Plan == PlanId || Plan.Id == PlanId; });
            Part.PipeJoins.RemoveAll([&](const auto& Join)
            {
                return Join.HolePlan == PlanId || (Plan.Id == PlanId && (Join.HolePlan.IsValid() || !Join.WorldHole.IsNull()));
            });
        }
    }
}
