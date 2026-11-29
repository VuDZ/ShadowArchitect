#include "ShadowPlan.h"
#include "FGPipeConnectionComponent.h"
#include "Hologram/FGPipelineJunctionHologram.h"

#define LOCTEXT_NAMESPACE "ShadowPipeJunction"

namespace
{
struct FJunctionLayout
{
    FVector Midpoint;
    FVector Axis;
    double HalfLength;
    const UFGPipeConnectionComponentBase* First = nullptr;
    const UFGPipeConnectionComponentBase* Last = nullptr;
};

bool GetJunctionLayout(const AFGPipelineJunctionHologram& Preview, FJunctionLayout& Layout)
{
    const TInlineComponentArray<UFGPipeConnectionComponentBase*> Ports(&Preview);
    const FTransform Pose = Preview.GetActorTransform();
    for (const auto* First : Ports)
        for (const auto* Last : Ports)
        {
            if (First == Last || FVector::DotProduct(First->GetConnectorNormal(), Last->GetConnectorNormal()) > -0.99) continue;
            const FVector A = Pose.InverseTransformPosition(First->GetConnectorLocation());
            const FVector B = Pose.InverseTransformPosition(Last->GetConnectorLocation());
            const FVector Axis = (B - A).GetSafeNormal();
            if (Axis.IsNearlyZero() || FMath::Abs(FVector::DotProduct(Pose.InverseTransformVectorNoScale(First->GetConnectorNormal()), Axis)) < 0.99)
                continue;
            Layout = { (A + B) * 0.5, Axis, FVector::Distance(A, B) * 0.5, First, Last };
            return true;
        }
    return false;
}

bool GetStraightSection(const FShadowSplineMesh& Segment, const FTransform& PartFrame, FVector& A, FVector& B, FVector& Direction)
{
    const FTransform Pose = Segment.InPart * PartFrame;
    A = Pose.TransformPosition(Segment.Start.Position);
    B = Pose.TransformPosition(Segment.End.Position);
    Direction = (B - A).GetSafeNormal();
    return !Direction.IsNearlyZero()
        && FVector::DotProduct(Direction, Pose.TransformVector(Segment.Start.Tangent).GetSafeNormal()) > 0.9999
        && FVector::DotProduct(Direction, Pose.TransformVector(Segment.End.Tangent).GetSafeNormal()) > 0.9999;
}

bool FitsStraightSection(const FShadowPart& Part, const FTransform& Frame, const FVector& Center,
    const FVector& Direction, double HalfLength)
{
    TArray<FVector2D, TInlineAllocator<32>> Intervals;
    for (const auto& Segment : Part.SplineMeshes)
    {
        FVector A, B, Axis;
        if (!GetStraightSection(Segment, Frame, A, B, Axis) || FVector::DotProduct(Axis, Direction) < 0.9999
            || FVector::CrossProduct(A - Center, Direction).SizeSquared() > 1.0) continue;
        Intervals.Emplace(FVector::DotProduct(A - Center, Direction), FVector::DotProduct(B - Center, Direction));
    }
    Intervals.Sort([](const auto& A, const auto& B) { return A.X < B.X; });
    double End = -HalfLength;
    for (const auto& Interval : Intervals)
    {
        if (Interval.X > End + 0.1) break;
        End = FMath::Max(End, Interval.Y);
        if (End >= HalfLength) return true;
    }
    return false;
}
}

void AShadowPlanSubsystem::TracePipeJunctionSupport(AFGPipelineJunctionHologram& Preview, const APlayerController& Player,
    double Range, FHitResult& Hit)
{
    JunctionSnapPreview.Reset();
    JunctionSnapView.Reset();
    JunctionSnap = {};
    FJunctionLayout Layout;
    if (!bVisible || ViewMode == EShadowView::Footprint || Range <= UE_SMALL_NUMBER || !GetJunctionLayout(Preview, Layout)) return;

    FVector Start, Delta;
    double Closest = TracePlanAim(Player, Range, Start, Delta);
    if (Hit.bBlockingHit)
        Closest = FMath::Min(Closest, FVector::DotProduct(Hit.ImpactPoint - Start, Delta) / Delta.SizeSquared());
    FVector Contact = FVector::ZeroVector;
    for (const auto& Plan : Plans)
    {
        auto* View = Views.FindRef(Plan.Id).Get();
        if (!IsValid(View) || View->IsHidden()) continue;
        for (int32 Index = 0; Index < Plan.Parts.Num(); ++Index)
        {
            const auto& Part = Plan.Parts[Index];
            if (!Part.SourceClass.Contains(TEXT("/Pipeline/"))) continue;
            const FTransform Frame = Part.InPlan * Plan.Transform;
            for (const auto& Segment : Part.SplineMeshes)
            {
                FVector A, B, Axis, RayPoint, Center;
                if (!GetStraightSection(Segment, Frame, A, B, Axis)) continue;
                FMath::SegmentDistToSegmentSafe(Start, Start + Delta, A, B, RayPoint, Center);
                const double Distance = FVector::DotProduct(RayPoint - Start, Delta) / Delta.SizeSquared();
                if (Distance <= 0 || Distance >= Closest || FVector::DistSquared(RayPoint, Center) > FMath::Square(75.0)) continue;
                if (!FitsStraightSection(Part, Frame, Center, Axis, Layout.HalfLength)) continue;
                if (Plans.ContainsByPredicate([&](const auto& Entry)
                    { return Entry.PipeBranch.Plan == Plan.Id && Entry.PipeBranch.Part == Index
                        && FVector::DistSquared(Plan.Transform.TransformPosition(Entry.PipeBranch.Position), Center) < FMath::Square(2 * Layout.HalfLength); }))
                    continue;

                const FQuat Align = FRotationMatrix::MakeFromXZ(Axis, FVector::UpVector).ToQuat()
                    * FRotationMatrix::MakeFromXZ(Layout.Axis, FVector::UpVector).ToQuat().Inverse();
                const FQuat Rotation = FQuat(Axis, FMath::DegreesToRadians(double(Preview.GetScrollRotateValue()))) * Align;
                Closest = Distance;
                Contact = RayPoint;
                JunctionPose = FTransform(Rotation, Center - Rotation.RotateVector(Layout.Midpoint));
                JunctionSnap = { Plan.Id, Index, Plan.Transform.InverseTransformPosition(Center),
                    Plan.Transform.InverseTransformVector(Axis * Layout.HalfLength) };
                JunctionSnapView = View;
            }
        }
    }
    auto* View = JunctionSnapView.Get();
    if (!View) return;
    JunctionSnapPreview = &Preview;
    Hit = FHitResult(View, nullptr, Contact, -Delta.GetSafeNormal());
    Hit.bBlockingHit = true;
    Hit.Time = Closest;
    Hit.Distance = Closest * Range;
    Hit.TraceStart = Start;
    Hit.TraceEnd = Start + Delta;
}

bool AShadowPlanSubsystem::CapturePlannedPipeJunction(AFGPipelineJunctionHologram& Preview, FShadowPlacement& Plan, FText& Error) const
{
    FJunctionLayout Layout;
    if (!JunctionSnapView.IsValid() || JunctionSnapPreview.Get() != &Preview || !JunctionSnap.Plan.IsValid()
        || !Preview.GetActorTransform().Equals(JunctionPose, 0.1) || !GetJunctionLayout(Preview, Layout))
    {
        Error = LOCTEXT("StraightPipeRequired", "Aim the junction at a straight section of a visible planned pipe.");
        return false;
    }
    if (!CaptureBuilding(Preview, Plan, Error)) return false;
    Plan.PipeBranch = JunctionSnap;
    Plan.PipePorts.Reset();
    const TInlineComponentArray<UFGPipeConnectionComponentBase*> Ports(&Preview);
    for (const auto* Port : Ports)
        if (Port != Layout.First && Port != Layout.Last)
        {
            const FTransform Pose(Port->GetConnectorNormal().Rotation(), Port->GetConnectorLocation());
            Plan.PipePorts.Add({ Pose.GetRelativeTransform(Plan.Transform), EShadowPortDirection::Neutral, true });
        }
    return true;
}

void CutPipeForJunction(FShadowPlacement& Host, const FShadowPipeBranch& Branch)
{
    if (!Host.Parts.IsValidIndex(Branch.Part) || Branch.HalfExtent.IsNearlyZero()) return;
    auto& Part = Host.Parts[Branch.Part];
    const FVector Center = Host.Transform.TransformPosition(Branch.Position);
    const FVector Extent = Host.Transform.TransformVector(Branch.HalfExtent);
    const FVector Axis = Extent.GetSafeNormal();
    const double HalfLength = Extent.Size();
    const FTransform Frame = Part.InPlan * Host.Transform;
    TArray<FShadowSplineMesh> Pieces;
    Pieces.Reserve(Part.SplineMeshes.Num() + 1);
    for (const auto& Segment : Part.SplineMeshes)
    {
        FVector A, B, Direction;
        if (!GetStraightSection(Segment, Frame, A, B, Direction)
            || FVector::DotProduct(Direction, Axis) < 0.9999
            || FVector::CrossProduct(A - Center, Axis).SizeSquared() > 1.0)
        {
            Pieces.Add(Segment);
            continue;
        }
        const double From = FVector::DotProduct(A - Center, Axis);
        const double To = FVector::DotProduct(B - Center, Axis);
        if (From >= HalfLength || To <= -HalfLength)
        {
            Pieces.Add(Segment);
            continue;
        }
        const FTransform Pose = Segment.InPart * Frame;
        const auto PositionAt = [&](double T)
        {
            return FMath::CubicInterp(Segment.Start.Position, Segment.Start.Tangent, Segment.End.Position, Segment.End.Tangent, T);
        };
        const auto FindParameter = [&](double Distance)
        {
            double Low = 0.0, High = 1.0;
            for (int32 Step = 0; Step < 20; ++Step)
            {
                const double Mid = (Low + High) * 0.5;
                if (FVector::DotProduct(Pose.TransformPosition(PositionAt(Mid)) - Center, Axis) < Distance) Low = Mid;
                else High = Mid;
            }
            return (Low + High) * 0.5;
        };
        const auto AddPiece = [&](double Start, double End)
        {
            const auto PointAt = [&](double T) -> FShadowSplineEnd
            {
                const double Fraction = Segment.bSmooth ? FMath::SmoothStep(0.0, 1.0, T) : T;
                return { PositionAt(T),
                    FMath::CubicInterpDerivative(Segment.Start.Position, Segment.Start.Tangent,
                        Segment.End.Position, Segment.End.Tangent, T) * (End - Start),
                    FMath::Lerp(Segment.Start.Scale, Segment.End.Scale, Fraction),
                    FMath::Lerp(Segment.Start.Offset, Segment.End.Offset, Fraction),
                    FMath::Lerp(Segment.Start.Roll, Segment.End.Roll, Fraction) };
            };
            auto& Piece = Pieces.Add_GetRef(Segment);
            Piece.Start = PointAt(Start);
            Piece.End = PointAt(End);
        };
        if (From < -HalfLength - 0.01) AddPiece(0.0, FindParameter(-HalfLength));
        if (To > HalfLength + 0.01) AddPiece(FindParameter(HalfLength), 1.0);
    }
    Part.SplineMeshes = MoveTemp(Pieces);
}

#undef LOCTEXT_NAMESPACE
