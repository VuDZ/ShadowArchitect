#include "ShadowPlan.h"
#include "ShadowBlueprintSource.h"
#include "Buildables/FGBuildable.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Engine/StaticMesh.h"
#include "FGBlueprintSubsystem.h"
#include "FGFactoryConnectionComponent.h"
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

bool CaptureBlueprintParts(AFGBlueprintHologram& Preview, TArray<FShadowPart>& Parts,
    TArray<FShadowConveyorPort>* Ports, FText* Error)
{
    check(IsInGameThread());
    Parts.Reset();
    if (Ports) Ports->Reset();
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
            || !CapturePart(*Pair.Key.Get(), *Pair.Value.Get(), Anchor, Part, Ports != nullptr))
        {
            if (Error)
                *Error = FText::Format(LOCTEXT("IncompletePreview", "Incomplete preview, no plan placed. Object: {Object}"),
                    FFormatNamedArguments{{ TEXT("Object"), FText::AsCultureInvariant(GetNameSafe(Pair.Key.Get())) }});
            Parts.Reset();
            if (Ports) Ports->Reset();
            return false;
        }
        if (Ports) CaptureConveyorPorts(*Pair.Key.Get(), Part.InPlan, *Ports);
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
    if (!CaptureBlueprintParts(Preview, Out.Parts, &Out.ConveyorPorts, &Error)) return false;
    Out.BlueprintId = Preview.mBlueprintDescriptor->GetBlueprintNameAsString();
    Out.Transform = Preview.GetActorTransform();
    Out.Id = FGuid::NewGuid();
    Out.BlueprintSourceProof = GetBlueprintSourceProof(Preview);
    return true;
}

#undef LOCTEXT_NAMESPACE
