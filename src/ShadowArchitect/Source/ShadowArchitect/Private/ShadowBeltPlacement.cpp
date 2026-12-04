#include "ShadowPlan.h"
#include "Buildables/FGBuildable.h"
#include "FGFactoryConnectionComponent.h"
#include "Hologram/FGConveyorBeltHologram.h"

void AShadowPlanSubsystem::TraceBeltSupport(AFGConveyorBeltHologram& Preview, const APlayerController& Player,
    double Range, FHitResult& Hit)
{
    if (BeltSnapPreview.Get() != &Preview)
    {
        ClearBeltSnapTargets();
        BeltSnapPreview = &Preview;
    }
    const auto* StartPort = Preview.GetCurrentBuildStep() != ESplineHologramBuildStep::SHBS_FindStart
        ? PlanningBeltPort(Preview, 0) : nullptr;
    const auto* StartTarget = BeltSnapTargets.FindByPredicate([StartPort](const auto& Entry) { return Entry.Socket.Get() == StartPort; });
    const FShadowPlacement* BestPlan = nullptr;
    int32 BestPort = INDEX_NONE;
    FTransform BestPose;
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
            if (!IsValid(View) || View->IsHidden() || Plan.Parts.IsEmpty()) continue;
            for (int32 Index = 0; Index < Plan.ConveyorPorts.Num(); ++Index)
            {
                const auto& Port = Plan.ConveyorPorts[Index];
                if (!Port.bPlanningSocket || (StartTarget && StartTarget->Plan == Plan.Id && StartTarget->Port == Index)) continue;
                if (StartPort && Port.bOutput == (StartPort->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT)) continue;
                const FTransform Pose = Port.InPlan * Plan.Transform;
                const FVector Normal = Pose.GetUnitAxis(EAxis::X);
                const double Along = FVector::DotProduct(Delta, Normal);
                if (Along >= -UE_SMALL_NUMBER) continue;
                const double Time = FVector::DotProduct(Pose.GetLocation() - Start, Normal) / Along;
                if (Time <= 0 || Time >= Closest || FVector::DistSquared(Start + Time * Delta, Pose.GetLocation()) > FMath::Square(65.0)
                    || !IsPlannedBeltPortFree(Plan.Id, Index)) continue;
                Closest = Time;
                BestPlan = &Plan;
                BestPort = Index;
                BestPose = Pose;
            }
        }
    }

    UFGFactoryConnectionComponent* Socket = nullptr;
    if (BestPlan)
    {
        const auto* Existing = BeltSnapTargets.FindByPredicate([&](const auto& Entry)
        {
            return Entry.Plan == BestPlan->Id && Entry.Port == BestPort && Entry.Socket.IsValid()
                && Entry.Socket->GetComponentTransform().Equals(BestPose, 0.01);
        });
        Socket = Existing ? Existing->Socket.Get() : nullptr;
        if (!Socket)
        {
            auto* Class = FSoftClassPath(BestPlan->Parts[0].SourceClass).TryLoadClass<AFGBuildable>();
            auto* Actor = Class ? SpawnPlacementTarget(*GetWorld(), *Class, BestPose) : nullptr;
            if (IsValid(Actor))
            {
                const auto& Port = BestPlan->ConveyorPorts[BestPort];
                Socket = NewObject<UFGFactoryConnectionComponent>(Actor, NAME_None, RF_Transient);
                Socket->SetDirection(Port.bOutput ? EFactoryConnectionDirection::FCD_OUTPUT : EFactoryConnectionDirection::FCD_INPUT);
                Socket->SetConnectorClearance(Port.Clearance);
                Actor->AddInstanceComponent(Socket);
                Socket->SetupAttachment(Actor->GetRootComponent());
                Socket->RegisterComponent();
                Socket->SetWorldTransform(BestPose);
                BeltSnapTargets.Add({ BestPlan->Id, BestPort, Socket });
            }
        }
    }
    BeltSnapTargets.RemoveAll([&](const auto& Entry)
    {
        auto* Existing = Entry.Socket.Get();
        if (Existing && (Existing == StartPort || Existing == Socket)) return false;
        if (Existing) Existing->GetOwner()->Destroy();
        return true;
    });
    if (Socket)
    {
        SetPlacementHit(Hit, *Socket->GetOwner(), Start, Delta, BestPose.GetUnitAxis(EAxis::X), Closest, Range);
        Hit.ImpactPoint = Hit.Location = Socket->GetConnectorLocation();
    }
}

void AShadowPlanSubsystem::ClearBeltSnapTargets()
{
    for (const auto& Entry : BeltSnapTargets)
        if (auto* Socket = Entry.Socket.Get()) Socket->GetOwner()->Destroy();
    BeltSnapTargets.Reset();
    BeltSnapPreview.Reset();
}

bool AShadowPlanSubsystem::IsPlannedBeltPortFree(const FGuid& Id, int32 Port) const
{
    for (const auto& Plan : Plans)
        for (const auto& Part : Plan.Parts)
            if (Part.ConveyorLinks.ContainsByPredicate([&](const auto& Link) { return Link.Plan == Id && Link.Port == Port; }))
                return false;
    return true;
}

UFGFactoryConnectionComponent* AShadowPlanSubsystem::FindPlannedBeltSocket(const AActor* Actor, const FVector& Location, float Radius) const
{
    const auto* Target = BeltSnapTargets.FindByPredicate([Actor](const auto& Entry)
        { return Entry.Socket.IsValid() && Entry.Socket->GetOwner() == Actor; });
    auto* Socket = Target ? Target->Socket.Get() : nullptr;
    return Socket && FVector::DistSquared(Location, Socket->GetConnectorLocation()) <= FMath::Square(double(Radius))
        && IsPlannedBeltPortFree(Target->Plan, Target->Port) ? Socket : nullptr;
}

bool AShadowPlanSubsystem::ResolvePlannedBeltJoins(FShadowPlacement& Placement, const AFGConveyorBeltHologram& Preview) const
{
    for (int32 End = 0; End < 2; ++End)
    {
        const auto* Snapped = PlanningBeltPort(Preview, End);
        if (!Snapped) return false;
        const auto* Target = BeltSnapTargets.FindByPredicate([Snapped](const auto& Entry) { return Entry.Socket.Get() == Snapped; });
        if (!Target) continue;
        const auto* Plan = Plans.FindByPredicate([Target](const auto& Entry) { return Entry.Id == Target->Plan; });
        if (!Plan || !Plan->ConveyorPorts.IsValidIndex(Target->Port) || !IsPlannedBeltPortFree(Target->Plan, Target->Port)
            || !(Plan->ConveyorPorts[Target->Port].InPlan * Plan->Transform).Equals(Snapped->GetComponentTransform(), 0.01)) return false;
        Placement.Parts[0].ConveyorLinks.Add({ Target->Plan, Target->Port });
    }
    return true;
}
