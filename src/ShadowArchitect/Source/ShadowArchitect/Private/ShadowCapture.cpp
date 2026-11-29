#include "ShadowPlan.h"
#include "ShadowBlueprintSource.h"
#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableConveyorBelt.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "FGBlueprintSubsystem.h"
#include "FGFactoryConnectionComponent.h"
#include "FGPipeConnectionComponent.h"
#include "Hologram/FGBlueprintHologram.h"

#define LOCTEXT_NAMESPACE "ShadowCapture"

namespace
{
bool Measurable(const FBox& Box)
{
    return Box.IsValid && !Box.Min.ContainsNaN() && !Box.Max.ContainsNaN()
        && Box.GetSize().GetMin() > UE_SMALL_NUMBER;
}

bool CapturePart(AFGBuildable& Source, USceneComponent& Root, const FTransform& Anchor, FShadowPart& Part, bool bCaptureMeshes)
{
    const FTransform Frame = Root.GetComponentTransform();
    Part.SourceClass = Source.GetClass()->GetPathName();
    Part.InPlan = Frame.GetRelativeTransform(Anchor);
    TArray<USceneComponent*> Components;
    Root.GetChildrenComponents(true, Components);
    Components.Add(&Root);
    FBox Bounds(ForceInit);
    bool bNeedsProxy = false;
    for (USceneComponent* Component : Components)
    {
        UMeshComponent* Visual = Cast<UMeshComponent>(Component);
        if (!IsValid(Visual) || !Visual->IsRegistered() || !Visual->IsVisible()) continue;
        const FTransform InPart = Visual->GetComponentTransform().GetRelativeTransform(Frame);
        const FBox VisualBounds = Component->CalcBounds(InPart).GetBox();
        if (!Measurable(VisualBounds)) continue;
        Bounds += VisualBounds;
        if (!bCaptureMeshes) continue;
        UStaticMeshComponent* Static = Cast<UStaticMeshComponent>(Visual);
        if (!Static || Static->IsA<USplineMeshComponent>() || !IsValid(Static->GetStaticMesh())
            || !Static->GetStaticMesh()->IsAsset())
        {
            bNeedsProxy = true;
            continue;
        }
        if (UInstancedStaticMeshComponent* Instances = Cast<UInstancedStaticMeshComponent>(Static))
        {
            for (int32 Index = 0; Index < Instances->GetInstanceCount(); ++Index)
            {
                FTransform World;
                if (!Instances->GetInstanceTransform(Index, World, true)) return false;
                FShadowMesh& Mesh = Part.Meshes.AddDefaulted_GetRef();
                Mesh.Asset = Static->GetStaticMesh();
                Mesh.InPart = World.GetRelativeTransform(Frame);
            }
        }
        else
        {
            FShadowMesh& Mesh = Part.Meshes.AddDefaulted_GetRef();
            Mesh.Asset = Static->GetStaticMesh();
            Mesh.InPart = InPart;
        }
    }
    if (!Measurable(Bounds)) Bounds = Source.CalculateComponentsBoundingBoxInLocalSpace(true, false);
    if (!Measurable(Bounds) || !Part.InPlan.IsValid()) return false;
    if (bNeedsProxy) Part.Meshes.Reset();
    Part.BoundsCenter = Bounds.GetCenter();
    Part.BoundsSize = Bounds.GetSize();
    return true;
}

void CaptureConveyorPorts(const AFGBuildable& Source, const FTransform& PartInPlan, TArray<FShadowConveyorPort>& Ports)
{
    TInlineComponentArray<UFGFactoryConnectionComponent*> Connections;
    Source.GetComponents(Connections);
    for (const auto* Connection : Connections)
    {
        if (!IsValid(Connection) || IsValid(Connection->GetConnection())) continue;
        const auto Direction = Connection->GetDirection();
        if (Direction != EFactoryConnectionDirection::FCD_INPUT && Direction != EFactoryConnectionDirection::FCD_OUTPUT)
            continue;

        const FTransform InPart = Connection->GetComponentTransform().GetRelativeTransform(Source.GetActorTransform());
        const FTransform InPlan = InPart * PartInPlan;
        if (InPlan.IsValid()) Ports.Add({ InPlan, Direction == EFactoryConnectionDirection::FCD_OUTPUT });
    }
}

void CapturePipePorts(const AFGBuildable& Source, const FTransform& PartInPlan, TArray<FShadowPipePort>& Ports)
{
    TInlineComponentArray<UFGPipeConnectionComponentBase*> Connections;
    Source.GetComponents(Connections);
    for (const auto* Connection : Connections)
    {
        if (!IsValid(Connection) || IsValid(Connection->GetConnection())) continue;
        EShadowPortDirection Direction;
        switch (Connection->GetPipeConnectionType())
        {
        case EPipeConnectionType::PCT_CONSUMER: Direction = EShadowPortDirection::Input; break;
        case EPipeConnectionType::PCT_PRODUCER: Direction = EShadowPortDirection::Output; break;
        case EPipeConnectionType::PCT_ANY:
        case EPipeConnectionType::PCT_SNAP_ONLY: Direction = EShadowPortDirection::Neutral; break;
        default: continue;
        }

        const FTransform InPart = Connection->GetComponentTransform().GetRelativeTransform(Source.GetActorTransform());
        const FTransform InPlan = InPart * PartInPlan;
        if (InPlan.IsValid()) Ports.Add({ InPlan, Direction });
    }
}

void CaptureConveyorFlow(const AFGBuildableConveyorBelt& Belt, const FTransform& PartInPlan, TArray<FTransform>& Arrows)
{
    const auto* Spline = Belt.GetSplineComponent();
    const auto* First = Belt.GetConnection0();
    const auto* Second = Belt.GetConnection1();
    if (!IsValid(Spline) || !IsValid(First) || !IsValid(Second)) return;
    const auto* Input = First->GetDirection() == EFactoryConnectionDirection::FCD_INPUT ? First : Second;
    const auto* Output = Input == First ? Second : First;
    if (Input->GetDirection() != EFactoryConnectionDirection::FCD_INPUT
        || Output->GetDirection() != EFactoryConnectionDirection::FCD_OUTPUT) return;

    const float Length = Spline->GetSplineLength();
    if (!FMath::IsFinite(Length) || Length <= UE_SMALL_NUMBER) return;
    constexpr auto Space = ESplineCoordinateSpace::World;
    const FVector Start = Spline->GetLocationAtDistanceAlongSpline(0, Space);
    const FVector End = Spline->GetLocationAtDistanceAlongSpline(Length, Space);
    const FVector Inlet = Input->GetComponentLocation();
    const FVector Outlet = Output->GetComponentLocation();
    // Spline points can run in either order. The live connectors identify the flow.
    const bool bAlongSpline = FVector::DistSquared(Start, Inlet) + FVector::DistSquared(End, Outlet)
        <= FVector::DistSquared(Start, Outlet) + FVector::DistSquared(End, Inlet);
    const int32 Count = FMath::CeilToInt(FMath::Clamp(Length / 400.0f, 1.0f, 12.0f));
    const FTransform Source = Belt.GetActorTransform();
    for (int32 Index = 0; Index < Count; ++Index)
    {
        const float Distance = Length * (Index + 0.5f) / Count;
        const FVector Direction = Spline->GetDirectionAtDistanceAlongSpline(Distance, Space) * (bAlongSpline ? 1 : -1);
        if (Direction.IsNearlyZero() || Direction.ContainsNaN()) continue;
        const FVector Up = Spline->GetUpVectorAtDistanceAlongSpline(Distance, Space);
        const FVector Location = Spline->GetLocationAtDistanceAlongSpline(Distance, Space) + Up * 50.0;
        if (Location.ContainsNaN()) continue;
        const FTransform Arrow(FRotationMatrix::MakeFromXZ(Direction, Up).ToQuat(), Location);
        const FTransform InPlan = Arrow.GetRelativeTransform(Source) * PartInPlan;
        if (InPlan.IsValid()) Arrows.Add(InPlan);
    }
}

bool CaptureBlueprintParts(AFGBlueprintHologram& Preview, TArray<FShadowPart>& Parts,
    FShadowPlacement* Placement, FText* Error)
{
    check(IsInGameThread());
    Parts.Reset();
    if (Placement)
    {
        Placement->ConveyorPorts.Reset();
        Placement->PipePorts.Reset();
        Placement->ConveyorFlowArrows.Reset();
    }
    if (!IsValid(Preview.mBlueprintDescriptor) || Preview.mBuildableToNewRoot.IsEmpty())
    {
        if (Error) *Error = LOCTEXT("PreviewNotReady", "Blueprint preview has no object roots yet. Try again after it appears.");
        return false;
    }
    // The temporary world can already be released. While it is still available,
    // use its source list to detect an incomplete preview (including special mod buildings).
    auto* Library = AFGBlueprintSubsystem::Get(Preview.GetWorld());
    if (IsValid(Library) && Library->GetActiveBlueprintDescriptor() == Preview.mBlueprintDescriptor.Get())
    {
        for (AFGBuildable* Building : Library->GetBlueprintWorldBuildables())
        {
            if (IsValid(Building) && !Preview.mBuildableToNewRoot.Contains(Building))
            {
                if (Error)
                    *Error = FText::Format(LOCTEXT("NoVisualRoot", "Preview has no visual root for {Object}."),
                        FFormatNamedArguments{{ TEXT("Object"), FText::AsCultureInvariant(Building->GetName()) }});
                return false;
            }
        }
    }
    const FTransform Anchor = Preview.GetActorTransform();
    for (const auto& Pair : Preview.mBuildableToNewRoot)
    {
        FShadowPart& Part = Parts.AddDefaulted_GetRef();
        if (!IsValid(Pair.Key.Get()) || !IsValid(Pair.Value.Get()) || !Pair.Value->IsRegistered()
            || !CapturePart(*Pair.Key.Get(), *Pair.Value.Get(), Anchor, Part, Placement != nullptr))
        {
            if (Error)
                *Error = FText::Format(LOCTEXT("IncompletePreview", "Incomplete preview, no plan placed. Object: {Object}"),
                    FFormatNamedArguments{{ TEXT("Object"), FText::AsCultureInvariant(GetNameSafe(Pair.Key.Get())) }});
            Parts.Reset();
            if (Placement)
            {
                Placement->ConveyorPorts.Reset();
                Placement->PipePorts.Reset();
                Placement->ConveyorFlowArrows.Reset();
            }
            return false;
        }
        if (Placement)
        {
            CaptureConveyorPorts(*Pair.Key.Get(), Part.InPlan, Placement->ConveyorPorts);
            CapturePipePorts(*Pair.Key.Get(), Part.InPlan, Placement->PipePorts);
            if (const auto* Belt = Cast<AFGBuildableConveyorBelt>(Pair.Key.Get()))
                CaptureConveyorFlow(*Belt, Part.InPlan, Placement->ConveyorFlowArrows);
        }
    }
    return true;
}
}

bool CaptureBlueprintGeometry(AFGBlueprintHologram& Preview, TArray<FShadowPart>& Parts)
{
    return CaptureBlueprintParts(Preview, Parts, nullptr, nullptr);
}

bool CaptureBlueprint(AFGBlueprintHologram& Preview, FShadowPlacement& Out, FText& Error)
{
    if (!CaptureBlueprintParts(Preview, Out.Parts, &Out, &Error)) return false;
    Out.BlueprintId = Preview.mBlueprintDescriptor->GetBlueprintNameAsString();
    Out.Transform = Preview.GetActorTransform();
    Out.Id = FGuid::NewGuid();
    Out.BlueprintSourceProof = GetBlueprintSourceProof(Preview);
    return true;
}

#undef LOCTEXT_NAMESPACE
