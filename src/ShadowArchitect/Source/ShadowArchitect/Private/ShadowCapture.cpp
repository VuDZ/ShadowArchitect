#include "ShadowPlan.h"
#include "ShadowBlueprintSource.h"
#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableConveyorBelt.h"
#include "Buildables/FGBuildableConveyorBase.h"
#include "Buildables/FGBuildableManufacturer.h"
#include "Buildables/FGBuildablePassthrough.h"
#include "Buildables/FGBuildablePipeline.h"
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
#include "Hologram/FGFoundationHologram.h"
#include "Hologram/FGPassthroughHologram.h"
#include "Hologram/FGPipelineHologram.h"
#include "Hologram/FGPipelineJunctionHologram.h"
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

bool CaptureSplineMesh(const USplineMeshComponent& Mesh, const FTransform& InPart, FShadowPart& Part)
{
    UStaticMesh* Asset = Mesh.GetStaticMesh();
    if (!IsValid(Asset) || !Asset->IsAsset()) return false;
    auto& Segment = Part.SplineMeshes.AddDefaulted_GetRef();
    Segment.Asset = Asset;
    Segment.InPart = InPart;
    Segment.Start = { Mesh.GetStartPosition(), Mesh.GetStartTangent(), Mesh.GetStartScale(), Mesh.GetStartOffset(), Mesh.GetStartRoll() };
    Segment.End = { Mesh.GetEndPosition(), Mesh.GetEndTangent(), Mesh.GetEndScale(), Mesh.GetEndOffset(), Mesh.GetEndRoll() };
    Segment.Up = Mesh.GetSplineUpDir();
    Segment.BoundaryMin = Mesh.SplineBoundaryMin;
    Segment.BoundaryMax = Mesh.SplineBoundaryMax;
    Segment.ForwardAxis = Mesh.GetForwardAxis();
    Segment.bSmooth = Mesh.bSmoothInterpRollScale;
    return Segment.IsValid();
}

bool IsPipeHole(const AFGBuildablePassthrough* Hole)
{
    return Hole && Hole->GetConnectionClass() && Hole->GetConnectionClass()->IsChildOf(UFGPipeConnectionComponent::StaticClass());
}

bool CapturePipeHole(const AFGBuildablePassthrough& Hole, float Thickness, const FTransform& InPlan, FShadowPart& Part)
{
    const float Step = Hole.GetMidMeshLength();
    auto* Cap = Hole.GetCapMesh();
    if (!IsValid(Cap) || !FMath::IsFinite(Thickness) || Thickness <= 0 || !FMath::IsFinite(Step) || Step <= 0
        || !InPlan.IsValid() || Thickness / Step > 1024.0f) return false;
    const int32 Middle = FMath::RoundToInt(Thickness / Step);
    auto* Tube = Hole.GetMidMesh();
    if (Middle > 0 && !IsValid(Tube)) return false;

    // Same local cap and tube poses as BuildStaticMeshesForPassthrough. Blueprint previews can omit all of these meshes.
    FBox Bounds(ForceInit);
    const auto Add = [&](UStaticMesh& Mesh, const FRotator& Rotation, const FVector& Position)
    {
        const FTransform Pose(Rotation, Position);
        Part.Meshes.Add({ &Mesh, Pose });
        Bounds += Mesh.GetBoundingBox().TransformBy(Pose);
    };
    const FVector CapOffset = FVector(0, 0, Thickness * 0.5 - 3.0) + Hole.GetEndCapTranslation();
    Add(*Cap, FRotator(0, 0, 180) + Hole.GetEndCapRotation(), -CapOffset);
    Add(*Cap, Hole.GetEndCapRotation(), CapOffset);
    for (int32 Index = 0; Index < Middle; ++Index)
        Add(*Tube, Hole.GetMidMeshRotation(), FVector(0, 0, Index * Step - Thickness * 0.5));
    if (!Measurable(Bounds)) return false;
    Part.InPlan = InPlan;
    Part.SourceClass = Hole.GetClass()->GetPathName();
    Part.BoundsCenter = Bounds.GetCenter();
    Part.BoundsSize = Bounds.GetSize();
    Part.PipeHoleThickness = Thickness;
    return true;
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
    const AFGBuildable* BlueprintSource, bool bCaptureMeshes, FShadowPlacement* Building = nullptr,
    bool bPipe = false, bool bZoopBase = false)
{
    const FTransform Frame = Root.GetComponentTransform();
    Part.InPlan = Frame.GetRelativeTransform(Anchor);
    TArray<USceneComponent*> Components;
    Root.GetChildrenComponents(true, Components);
    Components.Add(&Root);
    FBox Bounds(ForceInit);
    bool bNeedsProxy = false;
    const auto* Settings = Building ? UFGFactorySettings::Get() : nullptr;
    TSet<UStaticMesh*> PipeTemplates;
    if (bPipe)
        for (const auto* Component : Components)
            if (const auto* Segment = Cast<USplineMeshComponent>(Component); Segment && Segment->IsRegistered() && Segment->IsVisible())
                PipeTemplates.Add(Segment->GetStaticMesh());
    for (USceneComponent* Component : Components)
    {
        UMeshComponent* Visual = Cast<UMeshComponent>(Component);
        if (!IsValid(Visual) || !Visual->IsRegistered() || (!Visual->IsVisible() && !bZoopBase)) continue;
        auto* Static = Cast<UStaticMeshComponent>(Visual);
        if (bZoopBase && Cast<UInstancedStaticMeshComponent>(Static)) continue;
        // The hologram also carries an undeformed copy of the pipe mesh at its root.
        if (bPipe && Static && !Static->IsA<USplineMeshComponent>() && PipeTemplates.Contains(Static->GetStaticMesh())) continue;
        if (Settings && Static && IsValid(Static->GetStaticMesh()) && CaptureBuildingIndicator(*Static, Anchor, *Settings, *Building)) continue;
        const FTransform InPart = Visual->GetComponentTransform().GetRelativeTransform(Frame);
        const FBox VisualBounds = Component->CalcBounds(InPart).GetBox();
        if (!Measurable(VisualBounds)) continue;
        Bounds += VisualBounds;
        if (!bCaptureMeshes) continue;
        if (const auto* Segment = Cast<USplineMeshComponent>(Static); Segment && bPipe)
        {
            if (!CaptureSplineMesh(*Segment, InPart, Part)) return false;
            continue;
        }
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
    if (bCaptureMeshes && bPipe && (bNeedsProxy || Part.SplineMeshes.IsEmpty())) return false;
    if (!BlueprintSource && (bNeedsProxy || (Part.Meshes.IsEmpty() && Part.SplineMeshes.IsEmpty()))) return false;
    if (bNeedsProxy) Part.Meshes.Reset();
    Part.BoundsCenter = Bounds.GetCenter();
    Part.BoundsSize = Bounds.GetSize();
    return true;
}

void CaptureConveyorPorts(const AActor& Source, const FTransform& PartInPlan, TArray<FShadowConveyorPort>& Ports, bool bPlanningSocket = false)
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
        if (InPlan.IsValid()) Ports.Add({ InPlan, Direction == EFactoryConnectionDirection::FCD_OUTPUT,
            bPlanningSocket, Connection->GetConnectorClearance() });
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
    TMap<const AFGBuildable*, int32> HoleParts;
    TArray<TPair<int32, const AFGBuildablePipeline*>> Pipes;
    for (const auto& Pair : Preview.mBuildableToNewRoot)
    {
        auto* Source = Pair.Key.Get();
        auto* Root = Pair.Value.Get();
        const auto* Hole = Cast<AFGBuildablePassthrough>(Source);
        const auto* Pipe = Cast<AFGBuildablePipeline>(Source);
        FShadowPart& Part = Parts.AddDefaulted_GetRef();
        const bool bCaptured = IsValid(Source) && IsValid(Root) && Root->IsRegistered()
            && (IsPipeHole(Hole)
                ? CapturePipeHole(*Hole, Hole->GetSnappedBuildingThickness(), Root->GetComponentTransform().GetRelativeTransform(Anchor), Part)
                : CapturePart(*Root, Anchor, Part, Source, Placement != nullptr, nullptr, Pipe != nullptr));
        if (!bCaptured)
        {
            if (Error)
                *Error = FText::Format(LOCTEXT("IncompletePreview", "Incomplete preview, no plan placed. Object: {Object}"),
                    FFormatNamedArguments{{ TEXT("Object"), FText::AsCultureInvariant(GetNameSafe(Source)) }});
            Parts.Reset();
            if (Placement)
            {
                Placement->ConveyorPorts.Reset();
                Placement->PipePorts.Reset();
                Placement->ConveyorFlowArrows.Reset();
            }
            return false;
        }
        Part.SourceClass = Source->GetClass()->GetPathName();
        if (Placement)
        {
            if (Part.PipeHoleThickness > 0) HoleParts.Add(Source, Parts.Num() - 1);
            if (Pipe) Pipes.Emplace(Parts.Num() - 1, Pipe);
            CaptureConveyorPorts(*Source, Part.InPlan, Placement->ConveyorPorts);
            CapturePipePorts(*Source, Part.InPlan, Placement->PipePorts);
            if (const auto* Belt = Cast<AFGBuildableConveyorBelt>(Source))
                CaptureConveyorFlow(*Belt, Part.InPlan, Placement->ConveyorFlowArrows);
        }
    }
    for (const auto& Entry : Pipes)
        for (auto* Hole : Entry.Value->GetSnappedPassthroughs())
        {
            const int32* Index = HoleParts.Find(Hole);
            if (!Index) continue;
            for (bool bUpper : { false, true })
            {
                const auto* Port = bUpper ? Hole->GetTopSnappedConnection<UFGPipeConnectionComponentBase>()
                    : Hole->GetBottomSnappedConnection<UFGPipeConnectionComponentBase>();
                if (Port && Port->GetOwner() == Entry.Value) Parts[Entry.Key].PipeJoins.Add({ {}, *Index, {}, bUpper });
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

bool IsPipeFloorHolePreview(const AFGHologram& Preview)
{
    const auto Class = Preview.GetBuildClass();
    return Preview.IsA<AFGPassthroughHologram>() && Class
        && IsPipeHole(Cast<AFGBuildablePassthrough>(Class->GetDefaultObject()));
}

bool CaptureBuilding(AFGHologram& Preview, FShadowPlacement& Out, FText& Error)
{
    const auto* Junction = Cast<AFGConveyorAttachmentHologram>(&Preview);
    if (Junction)
    {
        const auto* Conveyor = FindFProperty<FObjectPropertyBase>(AFGConveyorAttachmentHologram::StaticClass(), TEXT("mSnappedConveyor"));
        const auto* Port = Junction->GetSnappedConnection();
        if (!Conveyor || IsValid(Conveyor->GetObjectPropertyValue_InContainer(Junction))
            || (Port && Port->GetOwner() && Port->GetOwner()->IsA<AFGBuildableConveyorBase>()))
        {
            Error = LOCTEXT("ConveyorInsertionUnsupported", "Place the splitter or merger on a surface, then connect belts to its ports.");
            return false;
        }
    }
    const auto* Buildable = Cast<AFGBuildableHologram>(&Preview);
    const auto BuildClass = Preview.GetBuildClass();
    const auto Recipe = Preview.GetRecipe();
    const auto* Hole = Preview.IsA<AFGPassthroughHologram>() && BuildClass
        ? Cast<AFGBuildablePassthrough>(BuildClass->GetDefaultObject()) : nullptr;
    const bool bPipeHole = IsPipeHole(Hole);
    if (!Buildable || !BuildClass || !Recipe || (!Preview.IsA<AFGFoundationHologram>()
        && !bPipeHole && !Junction && !Preview.IsA<AFGPipelineJunctionHologram>()
        && !BuildClass->IsChildOf(AFGBuildableManufacturer::StaticClass())))
    {
        Error = NSLOCTEXT("ShadowPlanningMode", "Unsupported", "Planning mode cannot place this type yet. Turn it off to build.");
        return false;
    }
    const bool bZoop = Preview.IsA<AFGFoundationHologram>() && Buildable->IsInZoopBuildMode();
    if ((!bZoop && Buildable->IsInZoopBuildMode()) || Preview.IsUpgrade())
    {
        Error = LOCTEXT("SingleBuildingMode", "Use the default placement mode for a single new building plan.");
        return false;
    }
    if (Preview.IsHidden() || Preview.IsDisabled() || (Junction && !Preview.CanConstruct()))
    {
        Error = LOCTEXT("BuildingPreviewUnavailable", "Aim the building preview at a surface before placing a plan.");
        return false;
    }
    auto* Root = Preview.GetRootComponent();
    const FTransform Anchor = Preview.GetActorTransform();
    FShadowPart Part;
    bool bCaptured = false;
    if (bPipeHole)
    {
        const auto* Thickness = FindFProperty<FFloatProperty>(AFGPassthroughHologram::StaticClass(), TEXT("mSnappedBuildingThickness"));
        bCaptured = Thickness && Preview.CanConstruct()
            && CapturePipeHole(*Hole, Thickness->GetPropertyValue_InContainer(&Preview), FTransform::Identity, Part);
        if (!bCaptured)
        {
            Error = LOCTEXT("PipeHoleNeedsFoundation", "Snap the pipe floor hole to a foundation before placing its plan.");
            return false;
        }
    }
    else if (IsValid(Root) && Root->IsRegistered() && Anchor.IsValid())
        bCaptured = CapturePart(*Root, Anchor, Part, nullptr, true, &Out, false, bZoop);
    if (Junction && bCaptured)
    {
        Out.ConveyorPorts.Reset();
        CaptureConveyorPorts(*Junction, FTransform::Identity, Out.ConveyorPorts, true);
        bCaptured = Out.ConveyorPorts.Num() >= 2;
    }
    if (!bCaptured || !Anchor.IsValid())
    {
        Error = LOCTEXT("BuildingGeometryUnavailable", "The building preview has no complete mesh geometry to place as a plan.");
        return false;
    }

    Part.SourceClass = BuildClass->GetPathName();
    Out.BlueprintId = UFGRecipe::GetRecipeName(Recipe).ToString();
    Out.BuildingRecipe = FSoftClassPath(Recipe.Get());
    Out.Transform = Anchor;
    Out.Id = FGuid::NewGuid();
    if (!bZoop) Out.Parts.Add(MoveTemp(Part));
    else
    {
        Out.Parts.Add(Part);
        for (const auto& Instance : Buildable->GetZoopInstanceTransforms())
        {
            if (!Instance.IsValid()) return false;
            if (Instance.Equals(FTransform::Identity, 0.01)) continue;
            auto& Tile = Out.Parts.Add_GetRef(Part);
            Tile.InPlan = Part.InPlan * Instance;
        }
    }
    return true;
}

void RemoveRigidPipeTemplates(FShadowPlacement& Plan)
{
    for (auto& Part : Plan.Parts)
    {
        if (Part.SplineMeshes.IsEmpty() || Part.Meshes.IsEmpty()) continue;
        const auto* Class = FSoftClassPath(Part.SourceClass).ResolveClass();
        if ((!Class || !Class->IsChildOf(AFGBuildablePipeline::StaticClass())) && !Part.SourceClass.Contains(TEXT("/Pipeline/"))) continue;
        Part.Meshes.RemoveAll([&Part](const auto& Mesh)
        {
            return Part.SplineMeshes.ContainsByPredicate([&Mesh](const auto& Segment) { return Segment.Asset == Mesh.Asset; });
        });
    }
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
        Error = LOCTEXT("BeltNeedsPorts", "Aim at a free conveyor input or output. Built ports and planned splitters or mergers are supported.");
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
        const FTransform InPart = Mesh->GetComponentTransform().GetRelativeTransform(Anchor);
        if (!CaptureSplineMesh(*Mesh, InPart, Part)) return false;
        Bounds += Mesh->CalcBounds(InPart).GetBox();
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

AFGBuildablePassthrough* PlanningPipeHole(const AFGPipelineHologram& Preview, int32 Index)
{
    const auto* Array = FindFProperty<FArrayProperty>(AFGPipelineHologram::StaticClass(), TEXT("mSnappedPassthroughs"));
    const auto* Item = Array ? CastField<FObjectPropertyBase>(Array->Inner) : nullptr;
    if (!Item) return nullptr;
    FScriptArrayHelper Snaps(Array, Array->ContainerPtrToValuePtr<void>(&Preview));
    return Snaps.IsValidIndex(Index) ? Cast<AFGBuildablePassthrough>(Item->GetObjectPropertyValue(Snaps.GetRawPtr(Index))) : nullptr;
}

UFGPipeConnectionComponentBase* PlanningPipeConnection(const AFGPipelineHologram& Preview, int32 Index, bool bSnapped)
{
    const auto* Property = FindFProperty<FObjectPropertyBase>(AFGPipelineHologram::StaticClass(),
        bSnapped ? TEXT("mSnappedConnectionComponents") : TEXT("mConnectionComponents"));
    if (!Property || Index < 0 || Index >= Property->ArrayDim) return nullptr;
    return Cast<UFGPipeConnectionComponentBase>(Property->GetObjectPropertyValue_InContainer(&Preview, Index));
}

bool CapturePipe(AFGPipelineHologram& Preview, FShadowPlacement& Out, FText& Error)
{
    Error = LOCTEXT("PipeShapeUnavailable", "The pipe preview has no complete shape or supports to place as a plan.");
    const FTransform Anchor = Preview.GetActorTransform();
    auto* Root = Preview.GetRootComponent();
    const auto Recipe = Preview.GetRecipe();
    const auto Class = Preview.GetBuildClass();
    const auto* Spline = Preview.FindComponentByClass<USplineComponent>();
    if (!Recipe || !Class || !IsValid(Root) || !Root->IsRegistered() || !IsValid(Spline) || Preview.IsUpgrade() || !Preview.CanConstruct()
        || !Anchor.IsValid()) return false;
    auto& Part = Out.Parts.AddDefaulted_GetRef();
    if (!CapturePart(*Root, Anchor, Part, nullptr, true, &Out, true)) return false;
    Part.SourceClass = Class->GetPathName();
    Out.PipePorts.Reset();
    for (int32 Index = 0; Index < 2; ++Index)
    {
        const auto* Hole = PlanningPipeHole(Preview, Index);
        if (!IsPipeHole(Hole))
        {
            const auto* Port = PlanningPipeConnection(Preview, Index, false);
            if (IsValid(Port) && !IsValid(PlanningPipeConnection(Preview, Index, true)))
            {
                const FTransform Pose(Port->GetConnectorNormal().Rotation(), Port->GetConnectorLocation());
                Out.PipePorts.Add({ Pose.GetRelativeTransform(Anchor), EShadowPortDirection::Neutral, true });
            }
            continue;
        }
        const auto Point = Spline->GetLocationAtDistanceAlongSpline(Index == 0 ? 0 : Spline->GetSplineLength(), ESplineCoordinateSpace::World);
        const bool bUpper = Hole->GetActorTransform().InverseTransformPosition(Point).Z >= 0;
        Part.PipeJoins.Add({ {}, INDEX_NONE, FSoftObjectPath(Hole), bUpper });
    }
    for (auto* Child : Preview.GetHologramChildren())
    {
        if (!IsValid(Child) || Child->IsHidden() || Child->IsDisabled()) continue;
        auto* ChildRoot = Child->GetRootComponent();
        const auto ChildClass = Child->GetBuildClass();
        auto& Support = Out.Parts.AddDefaulted_GetRef();
        if (!IsValid(ChildRoot) || !ChildRoot->IsRegistered() || !ChildClass
            || !CapturePart(*ChildRoot, Anchor, Support, nullptr, true, &Out)) return false;
        Support.SourceClass = ChildClass->GetPathName();
    }
    Out.BlueprintId = UFGRecipe::GetRecipeName(Recipe).ToString();
    Out.BuildingRecipe = FSoftClassPath(Recipe.Get());
    Out.Transform = Anchor;
    Out.Id = FGuid::NewGuid();
    return true;
}

#undef LOCTEXT_NAMESPACE
