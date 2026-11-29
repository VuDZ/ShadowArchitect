#include "ShadowPlan.h"
#include "ShadowBlueprintSource.h"
#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableConveyorBelt.h"
#include "Buildables/FGBuildableManufacturer.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "FGBlueprintSubsystem.h"
#include "FGFactoryConnectionComponent.h"
#include "FGFactorySettings.h"
#include "FGPipeConnectionComponent.h"
#include "FGRecipe.h"
#include "Hologram/FGBlueprintHologram.h"
#include "Hologram/FGConveyorAttachmentHologram.h"
#include "Hologram/FGConveyorBeltHologram.h"
#include "Hologram/FGConveyorLiftHologram.h"
#include "Hologram/FGFoundationHologram.h"
#include "Materials/MaterialInstance.h"
#include "UObject/UnrealType.h"

#define LOCTEXT_NAMESPACE "ShadowCapture"

namespace
{
bool Measurable(const FBox& Box)
{
    return Box.IsValid && !Box.Min.ContainsNaN() && !Box.Max.ContainsNaN()
        && Box.GetSize().GetMin() > UE_SMALL_NUMBER;
}

bool CaptureBuildingIndicator(const UStaticMeshComponent& Component, const FTransform& Anchor,
    const UFGFactorySettings& Settings, FShadowPlacement& Placement)
{
    const UStaticMesh* Mesh = Component.GetStaticMesh();
    const bool bConveyor = Mesh == Settings.mDefaultConveyorConnectionFrameMesh;
    const bool bPipe = Mesh == Settings.mDefaultPipeConnectionFrameMesh;
    if (!bConveyor && !bPipe)
        return Mesh == Settings.mDefaultConveyorConnectionArrowMesh || Mesh == Settings.mDefaultPipeConnectionArrowMesh
            || Mesh == Settings.mDefaultPowerConnectionMesh || Mesh == Settings.mDefaultAttachmentPointConnectionMesh
            || Mesh == Settings.mClearanceMesh;

    const FTransform InPlan = Component.GetComponentTransform().GetRelativeTransform(Anchor);
    if (!InPlan.IsValid()) return true;
    for (const UMaterialInterface* Material = Component.GetMaterial(0); Material;)
    {
        if (Material == Settings.mDefaultInputConnectionMaterial || Material == Settings.mDefaultOutputConnectionMaterial)
        {
            const bool bOutput = Material == Settings.mDefaultOutputConnectionMaterial;
            if (bConveyor) Placement.ConveyorPorts.Add({ InPlan, bOutput });
            else Placement.PipePorts.Add({ InPlan, bOutput ? EShadowPortDirection::Output : EShadowPortDirection::Input });
            break;
        }
        if (bPipe && Material == Settings.mDefaultNeutralConnectionMaterial)
        {
            Placement.PipePorts.Add({ InPlan, EShadowPortDirection::Neutral });
            break;
        }
        const auto* Instance = Cast<UMaterialInstance>(Material);
        Material = Instance ? Instance->Parent.Get() : nullptr;
    }
    return true;
}

bool CapturePart(USceneComponent& Root, const FTransform& Anchor, FShadowPart& Part,
    const AFGBuildable* BlueprintSource, bool bCaptureMeshes, FShadowPlacement* Building = nullptr)
{
    const FTransform Frame = Root.GetComponentTransform();
    Part.InPlan = Frame.GetRelativeTransform(Anchor);
    TArray<USceneComponent*> Components;
    Root.GetChildrenComponents(true, Components);
    Components.Add(&Root);
    FBox Bounds(ForceInit);
    bool bNeedsProxy = false;
    const auto* Settings = Building ? UFGFactorySettings::Get() : nullptr;
    for (USceneComponent* Component : Components)
    {
        UMeshComponent* Visual = Cast<UMeshComponent>(Component);
        if (!IsValid(Visual) || !Visual->IsRegistered() || !Visual->IsVisible()) continue;
        auto* Static = Cast<UStaticMeshComponent>(Visual);
        if (Settings && Static && IsValid(Static->GetStaticMesh()) && CaptureBuildingIndicator(*Static, Anchor, *Settings, *Building)) continue;
        const FTransform InPart = Visual->GetComponentTransform().GetRelativeTransform(Frame);
        const FBox VisualBounds = Component->CalcBounds(InPart).GetBox();
        if (!Measurable(VisualBounds)) continue;
        Bounds += VisualBounds;
        if (!bCaptureMeshes) continue;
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
    if (BlueprintSource && !Measurable(Bounds))
        Bounds = BlueprintSource->CalculateComponentsBoundingBoxInLocalSpace(true, false);
    if (!Measurable(Bounds) || !Part.InPlan.IsValid()) return false;
    if (!BlueprintSource && (bNeedsProxy || Part.Meshes.IsEmpty())) return false;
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

void CaptureSplineFlow(const USplineComponent& Spline, const FVector& Inlet, const FVector& Outlet,
    const FTransform& Source, const FTransform& PartInPlan, TArray<FTransform>& Arrows)
{
    const float Length = Spline.GetSplineLength();
    if (!FMath::IsFinite(Length) || Length <= UE_SMALL_NUMBER) return;
    constexpr auto Space = ESplineCoordinateSpace::World;
    const FVector Start = Spline.GetLocationAtDistanceAlongSpline(0, Space);
    const FVector End = Spline.GetLocationAtDistanceAlongSpline(Length, Space);
    // Spline points can run in either order. The live connectors identify the flow.
    const bool bAlongSpline = FVector::DistSquared(Start, Inlet) + FVector::DistSquared(End, Outlet)
        <= FVector::DistSquared(Start, Outlet) + FVector::DistSquared(End, Inlet);
    const int32 Count = FMath::CeilToInt(FMath::Clamp(Length / 400.0f, 1.0f, 12.0f));
    for (int32 Index = 0; Index < Count; ++Index)
    {
        const float Distance = Length * (Index + 0.5f) / Count;
        const FVector Direction = Spline.GetDirectionAtDistanceAlongSpline(Distance, Space) * (bAlongSpline ? 1 : -1);
        if (Direction.IsNearlyZero() || Direction.ContainsNaN()) continue;
        const FVector Up = Spline.GetUpVectorAtDistanceAlongSpline(Distance, Space);
        const FVector Location = Spline.GetLocationAtDistanceAlongSpline(Distance, Space) + Up * 50.0;
        if (Location.ContainsNaN()) continue;
        const FTransform Arrow(FRotationMatrix::MakeFromXZ(Direction, Up).ToQuat(), Location);
        const FTransform InPlan = Arrow.GetRelativeTransform(Source) * PartInPlan;
        if (InPlan.IsValid()) Arrows.Add(InPlan);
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
    CaptureSplineFlow(*Spline, Input->GetComponentLocation(), Output->GetComponentLocation(),
        Belt.GetActorTransform(), PartInPlan, Arrows);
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
            || !CapturePart(*Pair.Value.Get(), Anchor, Part, Pair.Key.Get(), Placement != nullptr))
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
        Part.SourceClass = Pair.Key->GetClass()->GetPathName();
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

bool CaptureBuilding(AFGHologram& Preview, FShadowPlacement& Out, FText& Error)
{
    if (Preview.IsA<AFGConveyorAttachmentHologram>() || Preview.IsA<AFGConveyorLiftHologram>())
    {
        Error = LOCTEXT("ConveyorInsertionUnsupported", "Use the belt to aim at existing free ports. Planning cannot insert a junction or lift into a belt.");
        return false;
    }
    const auto* Buildable = Cast<AFGBuildableHologram>(&Preview);
    const auto BuildClass = Preview.GetBuildClass();
    const auto Recipe = Preview.GetRecipe();
    if (!Buildable || !BuildClass || !Recipe || (!Preview.IsA<AFGFoundationHologram>()
        && !BuildClass->IsChildOf(AFGBuildableManufacturer::StaticClass())))
    {
        Error = NSLOCTEXT("ShadowPlanningMode", "Unsupported", "Planning mode cannot place this type yet. Turn it off to build.");
        return false;
    }
    if (Buildable->IsInZoopBuildMode() || Preview.IsUpgrade())
    {
        Error = LOCTEXT("SingleBuildingMode", "Use the default placement mode for a single new building plan.");
        return false;
    }
    if (Preview.IsHidden() || Preview.IsDisabled())
    {
        Error = LOCTEXT("BuildingPreviewUnavailable", "Aim the building preview at a surface before placing a plan.");
        return false;
    }
    auto* Root = Preview.GetRootComponent();
    const FTransform Anchor = Preview.GetActorTransform();
    FShadowPart Part;
    if (!IsValid(Root) || !Root->IsRegistered() || !Anchor.IsValid() || !CapturePart(*Root, Anchor, Part, nullptr, true, &Out))
    {
        Error = LOCTEXT("BuildingGeometryUnavailable", "The building preview has no complete mesh geometry to place as a plan.");
        return false;
    }

    Part.SourceClass = BuildClass->GetPathName();
    Out.BlueprintId = UFGRecipe::GetRecipeName(Recipe).ToString();
    Out.BuildingRecipe = FSoftClassPath(Recipe.Get());
    Out.Transform = Anchor;
    Out.Id = FGuid::NewGuid();
    Out.Parts.Add(MoveTemp(Part));
    return true;
}

bool FShadowSplineMesh::IsValid() const
{
    const auto ValidEnd = [](const FShadowSplineEnd& Point)
    {
        return !Point.Position.ContainsNaN() && !Point.Tangent.ContainsNaN() && !Point.Scale.ContainsNaN()
            && !Point.Offset.ContainsNaN() && FMath::IsFinite(Point.Roll);
    };
    return InPart.IsValid() && !Up.ContainsNaN() && !Up.IsNearlyZero() && ForwardAxis < 3
        && FMath::IsFinite(BoundaryMin) && FMath::IsFinite(BoundaryMax) && ValidEnd(Start) && ValidEnd(End);
}

UFGFactoryConnectionComponent* PlanningBeltPort(const AFGConveyorBeltHologram& Preview, int32 Index)
{
    const auto* Snaps = FindFProperty<FObjectPropertyBase>(AFGConveyorBeltHologram::StaticClass(), TEXT("mSnappedConnectionComponents"));
    if (!Snaps || Index < 0 || Index >= Snaps->ArrayDim) return nullptr;
    auto* Port = Cast<UFGFactoryConnectionComponent>(Snaps->GetObjectPropertyValue_InContainer(&Preview, Index));
    if (!IsValid(Port) || Port->IsConnected() || !IsValid(Cast<AFGBuildable>(Port->GetOwner()))) return nullptr;
    return Port->GetDirection() == EFactoryConnectionDirection::FCD_INPUT
        || Port->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT ? Port : nullptr;
}

bool CaptureBelt(AFGConveyorBeltHologram& Preview, FShadowPlacement& Out, FText& Error)
{
    const auto* First = PlanningBeltPort(Preview, 0);
    const auto* Second = PlanningBeltPort(Preview, 1);
    if (!First || !Second || First->GetDirection() == Second->GetDirection() || Preview.IsUpgrade())
    {
        Error = LOCTEXT("BeltNeedsPorts", "Plan the belt between two existing free input and output ports.");
        return false;
    }
    Error = LOCTEXT("BeltShapeUnavailable", "The conveyor preview has no complete belt shape to place as a plan.");
    const auto Recipe = Preview.GetRecipe();
    const auto BuildClass = Preview.GetBuildClass();
    const FTransform Anchor = Preview.GetActorTransform();
    const auto* Spline = Preview.FindComponentByClass<USplineComponent>();
    if (!Recipe || !BuildClass || !IsValid(Spline) || !Anchor.IsValid()) return false;

    FShadowPart Part;
    FBox Bounds(ForceInit);
    const TInlineComponentArray<USplineMeshComponent*> Meshes(&Preview);
    for (const auto* Mesh : Meshes)
    {
        if (!IsValid(Mesh) || !Mesh->IsRegistered() || !Mesh->IsVisible()) continue;
        const UStaticMesh* Asset = Mesh->GetStaticMesh();
        if (!IsValid(Asset) || !Asset->IsAsset()) return false;
        auto& Segment = Part.SplineMeshes.AddDefaulted_GetRef();
        Segment.Asset = Mesh->GetStaticMesh();
        Segment.InPart = Mesh->GetComponentTransform().GetRelativeTransform(Anchor);
        Segment.Start = { Mesh->GetStartPosition(), Mesh->GetStartTangent(), Mesh->GetStartScale(), Mesh->GetStartOffset(), Mesh->GetStartRoll() };
        Segment.End = { Mesh->GetEndPosition(), Mesh->GetEndTangent(), Mesh->GetEndScale(), Mesh->GetEndOffset(), Mesh->GetEndRoll() };
        Segment.Up = Mesh->GetSplineUpDir();
        Segment.BoundaryMin = Mesh->SplineBoundaryMin;
        Segment.BoundaryMax = Mesh->SplineBoundaryMax;
        Segment.ForwardAxis = Mesh->GetForwardAxis();
        Segment.bSmooth = Mesh->bSmoothInterpRollScale;
        if (!Segment.IsValid()) return false;
        Bounds += Mesh->CalcBounds(Segment.InPart).GetBox();
    }
    if (!Measurable(Bounds) || Part.SplineMeshes.IsEmpty()) return false;
    const auto* Outlet = First->GetDirection() == EFactoryConnectionDirection::FCD_OUTPUT ? First : Second;
    const auto* Inlet = Outlet == First ? Second : First;
    CaptureSplineFlow(*Spline, Outlet->GetConnectorLocation(), Inlet->GetConnectorLocation(), Anchor,
        FTransform::Identity, Out.ConveyorFlowArrows);
    if (Out.ConveyorFlowArrows.IsEmpty()) return false;

    Part.SourceClass = BuildClass->GetPathName();
    Part.BoundsCenter = Bounds.GetCenter();
    Part.BoundsSize = Bounds.GetSize();
    Out.BlueprintId = UFGRecipe::GetRecipeName(Recipe).ToString();
    Out.BuildingRecipe = FSoftClassPath(Recipe.Get());
    Out.Transform = Anchor;
    Out.Id = FGuid::NewGuid();
    Out.Parts.Add(MoveTemp(Part));
    return true;
}

#undef LOCTEXT_NAMESPACE
