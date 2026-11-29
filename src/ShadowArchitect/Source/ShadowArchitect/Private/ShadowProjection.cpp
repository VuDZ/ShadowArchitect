#include "ShadowPlan.h"
#include "Components/SplineMeshComponent.h"
#include "ShadowProjectionProfile.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SceneComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Components/WidgetComponent.h"
#include "Engine/StaticMesh.h"
#include "Engine/World.h"
#include "FGFactorySettings.h"
#include "GameFramework/PlayerController.h"
#include "HAL/PlatformTime.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/CommandLine.h"
#include "Misc/Parse.h"
#include "Styling/CoreStyle.h"
#include "Widgets/Text/STextBlock.h"

namespace
{
const FName ShadowProxyMeshTag(TEXT("ShadowArchitect.ProxyMesh"));
const FName ShadowConveyorPortTag(TEXT("ShadowArchitect.ConveyorPort"));
const FName ShadowPipePortTag(TEXT("ShadowArchitect.PipePort"));
const FName ShadowConveyorFlowTag(TEXT("ShadowArchitect.ConveyorFlow"));
constexpr TCHAR WireframeMaterialPath[] = TEXT("/ShadowArchitect/Materials/M_ShadowWireframe.M_ShadowWireframe");

bool CanUsePerPlanInstances(UMaterialInterface& Material)
{
    static const bool bEnabled = FParse::Param(FCommandLine::Get(), TEXT("ShadowPerPlanISM"));
    if (!bEnabled || !Material.CheckMaterialUsage_Concurrent(MATUSAGE_InstancedStaticMeshes)) return false;

    // Ghost components must also support the in-place transition to Wireframe.
    static const bool bSupportsWireframe = []
    {
        const auto* Wireframe = LoadObject<UMaterialInterface>(nullptr, WireframeMaterialPath);
        return Wireframe && Wireframe->CheckMaterialUsage_Concurrent(MATUSAGE_InstancedStaticMeshes);
    }();
    return bSupportsWireframe;
}

bool HasValidPartGeometry(const FShadowPart& Part)
{
    return Part.InPlan.IsValid() && !Part.BoundsCenter.ContainsNaN()
        && !Part.BoundsSize.ContainsNaN() && Part.BoundsSize.GetMin() > 0;
}
}

FBox CalculateFootprint(const TArray<FShadowPart>& Parts)
{
    FBox Footprint(ForceInit);
    for (const FShadowPart& Part : Parts)
    {
        if (!HasValidPartGeometry(Part)) return FBox(ForceInit);

        const FVector Extent = Part.BoundsSize * 0.5;
        const FBox PartBounds(Part.BoundsCenter - Extent, Part.BoundsCenter + Extent);
        FVector Corners[8];
        PartBounds.GetVertices(Corners);
        for (const FVector& Corner : Corners)
        {
            const FVector InPlan = Part.InPlan.TransformPosition(Corner);
            if (InPlan.ContainsNaN()) return FBox(ForceInit);
            Footprint += InPlan;
        }
    }
    return Footprint;
}

AShadowProjection::AShadowProjection()
{
    SetRootComponent(CreateDefaultSubobject<USceneComponent>(TEXT("PlanOrigin")));
    RootComponent->SetMobility(EComponentMobility::Movable);
    PrimaryActorTick.bCanEverTick = true;
    PrimaryActorTick.bStartWithTickEnabled = false;
    SetActorEnableCollision(false);
}

void AShadowProjection::SetSelectionMarker(const FBox& Footprint)
{
    if (!Footprint.IsValid)
    {
        if (SelectionMarker) SelectionMarker->DestroyComponent();
        SelectionMarker = nullptr;
        SetActorTickEnabled(false);
        return;
    }

    // Slate can render translated glyphs while the marker stays anchored to the plan.
    SelectionMarker = NewObject<UWidgetComponent>(this, NAME_None, RF_Transient);
    SelectionMarker->SetupAttachment(GetRootComponent());
    SelectionMarker->SetMobility(EComponentMobility::Movable);
    SelectionMarker->SetAbsolute(false, true, true);
    const FVector Center = Footprint.GetCenter();
    SelectionMarker->SetRelativeLocation(FVector(Center.X, Center.Y, Footprint.Max.Z + 24.0));
    SelectionMarker->SetWidgetSpace(EWidgetSpace::World);
    SelectionMarker->SetPivot(FVector2D(0.5, 1.0));
    SelectionMarker->SetDrawAtDesiredSize(true);
    SelectionMarker->SetBlendMode(EWidgetBlendMode::Transparent);
    SelectionMarker->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    SelectionMarker->SetGenerateOverlapEvents(false);
    SelectionMarker->SetSlateWidget(
        SNew(STextBlock)
        .Text(NSLOCTEXT("ShadowArchitect", "SelectedPlanMarker", "SELECTED"))
        .Font(FCoreStyle::GetDefaultFontStyle("Bold", 24))
        .ColorAndOpacity(FLinearColor(FColor(255, 198, 75)))
        .Visibility(EVisibility::HitTestInvisible));
    SelectionMarker->SetCanEverAffectNavigation(false);
    SelectionMarker->SetCastShadow(false);
    SelectionMarker->RegisterComponent();
    SetActorTickEnabled(true);
}

void AShadowProjection::Tick(float DeltaSeconds)
{
    Super::Tick(DeltaSeconds);
    if (!SelectionMarker || IsHidden()) return;
    const auto* Player = GetWorld()->GetFirstPlayerController();
    if (!IsValid(Player)) return;

    FVector Camera;
    FRotator Aim;
    Player->GetPlayerViewPoint(Camera, Aim);
    const FVector ToCamera = Camera - SelectionMarker->GetComponentLocation();
    SelectionMarker->SetWorldRotation(ToCamera.Rotation());
    SelectionMarker->SetWorldScale3D(FVector(FMath::Clamp(ToCamera.Size() / 1200.0, 0.45, 12.0)));
}

void AShadowProjection::AddMesh(UStaticMesh& Asset, UMaterialInterface& Material, const FTransform& Relative,
    FShadowProjectionProfile* Profile, FName Tag, const TArray<FTransform>* Instances, const FShadowSplineMesh* Spline)
{
    const uint64 Start = Profile ? FPlatformTime::Cycles64() : 0;
    auto* Group = Instances ? NewObject<UInstancedStaticMeshComponent>(this, NAME_None, RF_Transient) : nullptr;
    auto* SplineMesh = Spline ? NewObject<USplineMeshComponent>(this, NAME_None, RF_Transient) : nullptr;
    UStaticMeshComponent* Mesh = SplineMesh ? static_cast<UStaticMeshComponent*>(SplineMesh)
        : Group ? Group : NewObject<UStaticMeshComponent>(this, NAME_None, RF_Transient);
    if (!Tag.IsNone()) Mesh->ComponentTags.Add(Tag);
    if (Tag == ShadowConveyorFlowTag || Tag == ShadowConveyorPortTag || Tag == ShadowPipePortTag)
        Mesh->SetTranslucentSortPriority(1);
    Mesh->SetupAttachment(GetRootComponent());
    Mesh->SetMobility(EComponentMobility::Movable);
    Mesh->SetCollisionEnabled(ECollisionEnabled::NoCollision);
    Mesh->SetGenerateOverlapEvents(false);
    Mesh->SetCanEverAffectNavigation(false);
    Mesh->SetCastShadow(false);
    if (const UMaterial* BaseMaterial = Material.GetMaterial())
        Mesh->bDisallowNanite = BaseMaterial->Wireframe;
    Mesh->SetStaticMesh(&Asset);
    Mesh->SetRelativeTransform(Relative);
    if (SplineMesh)
    {
        SplineMesh->SetStartAndEnd(Spline->Start.Position, Spline->Start.Tangent, Spline->End.Position, Spline->End.Tangent, false);
        SplineMesh->SetStartScale(Spline->Start.Scale, false);
        SplineMesh->SetEndScale(Spline->End.Scale, false);
        SplineMesh->SetStartRoll(Spline->Start.Roll, false);
        SplineMesh->SetEndRoll(Spline->End.Roll, false);
        SplineMesh->SetStartOffset(Spline->Start.Offset, false);
        SplineMesh->SetEndOffset(Spline->End.Offset, false);
        SplineMesh->SetForwardAxis(static_cast<ESplineMeshAxis::Type>(Spline->ForwardAxis), false);
        SplineMesh->SetSplineUpDir(Spline->Up, false);
        SplineMesh->SplineBoundaryMin = Spline->BoundaryMin;
        SplineMesh->SplineBoundaryMax = Spline->BoundaryMax;
        SplineMesh->bSmoothInterpRollScale = Spline->bSmooth;
    }
    for (int32 Slot = 0; Slot < FMath::Max(1, Mesh->GetNumMaterials()); ++Slot)
        Mesh->SetMaterial(Slot, &Material);
    if (Group) Group->AddInstances(*Instances, false, false, false);
    AddInstanceComponent(Mesh);
    const uint64 RegisterStart = Profile ? FPlatformTime::Cycles64() : 0;
    Mesh->RegisterComponent();
    if (Profile)
    {
        const uint64 End = FPlatformTime::Cycles64();
        Profile->ComponentCycles += End - Start;
        Profile->RegisterCycles += End - RegisterStart;
    }
}

bool AShadowProjection::BuildFootprint(const FShadowPlacement& Plan, UStaticMesh& Cube, UMaterialInterface& Material,
    FShadowProjectionProfile* Profile)
{
    check(IsInGameThread());
    if (Plan.SchemaVersion != 1 || !Plan.Transform.IsValid()) return false;

    const FBox Footprint = CalculateFootprint(Plan.Parts);
    const FBox CubeBounds = Cube.GetBoundingBox();
    const FVector CubeSize = CubeBounds.GetSize();
    if (!Footprint.IsValid || !CubeBounds.IsValid || CubeSize.GetMin() <= 0) return false;

    const FVector Scale = Footprint.GetSize() / CubeSize;
    const FVector Offset = Footprint.GetCenter() - CubeBounds.GetCenter() * Scale;
    const FTransform Relative(FQuat::Identity, Offset, Scale);
    if (!Relative.IsValid()) return false;

    AddMesh(Cube, Material, Relative, Profile);
    AddConnectionIndicators(Plan, Profile);
    LocalPlanBounds = Footprint;
    return true;
}

bool AShadowProjection::Build(const FShadowPlacement& Plan, UStaticMesh& Cube, UMaterialInterface& Material,
    FShadowProjectionProfile* Profile)
{
    return BuildParts(Plan, Cube, Material, Material, Profile);
}

bool LoadShadowWireframeMaterials(UMaterialInterface*& Wireframe, UMaterialInterface*& BoxEdges, FShadowProjectionProfile* Profile)
{
    check(IsInGameThread());
    const uint64 Start = Profile ? FPlatformTime::Cycles64() : 0;
    Wireframe = LoadObject<UMaterialInterface>(nullptr, WireframeMaterialPath);
    BoxEdges = LoadObject<UMaterialInterface>(nullptr,
        TEXT("/ShadowArchitect/Materials/M_ShadowBoxEdges.M_ShadowBoxEdges"));
    if (Profile) Profile->MaterialCycles += FPlatformTime::Cycles64() - Start;
    return IsValid(Wireframe) && IsValid(BoxEdges);
}

bool AShadowProjection::BuildWireframe(const FShadowPlacement& Plan, UStaticMesh& Cube, FShadowProjectionProfile* Profile)
{
    UMaterialInterface* Wireframe = nullptr;
    UMaterialInterface* BoxEdges = nullptr;
    return LoadShadowWireframeMaterials(Wireframe, BoxEdges, Profile)
        && BuildParts(Plan, Cube, *Wireframe, *BoxEdges, Profile);
}

bool AShadowProjection::PrepareWireframe(UMaterialInterface* Wireframe, UMaterialInterface* BoxEdges,
    TArray<FShadowWireframeChange>& Changes) const
{
    if (!IsValid(Wireframe) || !IsValid(BoxEdges) || GetInstanceComponents().IsEmpty()) return false;
    const auto* WireframeBase = Wireframe->GetMaterial();
    const auto* BoxBase = BoxEdges->GetMaterial();
    if (!WireframeBase || !BoxBase) return false;
    for (const auto& Component : GetInstanceComponents())
    {
        if (IsValid(Component) && (Component->ComponentHasTag(ShadowConveyorPortTag)
            || Component->ComponentHasTag(ShadowPipePortTag)
            || Component->ComponentHasTag(ShadowConveyorFlowTag))) continue;
        auto* Mesh = Cast<UStaticMeshComponent>(Component);
        if (!IsValid(Mesh) || !Mesh->IsRegistered() || !IsValid(Mesh->GetStaticMesh())) return false;
        const bool bProxy = Mesh->ComponentHasTag(ShadowProxyMeshTag);
        if (Mesh->IsA<UInstancedStaticMeshComponent>()
            && !Wireframe->CheckMaterialUsage_Concurrent(MATUSAGE_InstancedStaticMeshes)) return false;
        if (Mesh->IsA<USplineMeshComponent>() && !Wireframe->CheckMaterialUsage_Concurrent(MATUSAGE_SplineMesh)) return false;
        Changes.Add({ Mesh, bProxy ? BoxEdges : Wireframe, FMath::Max(1, Mesh->GetNumMaterials()),
            bProxy ? bool(BoxBase->Wireframe) : bool(WireframeBase->Wireframe) });
    }
    return true;
}

bool AShadowProjection::BuildParts(const FShadowPlacement& Plan, UStaticMesh& Cube,
    UMaterialInterface& MeshMaterial, UMaterialInterface& ProxyMaterial, FShadowProjectionProfile* Profile)
{
    check(IsInGameThread());
    const FBox Footprint = CalculateFootprint(Plan.Parts);
    if (Plan.SchemaVersion != 1 || !Footprint.IsValid || !Plan.Transform.IsValid()) return false;
    const bool bUseInstances = CanUsePerPlanInstances(MeshMaterial);
    // Ordinary parts share the same override in every slot. Proxy boxes keep their own components.
    TMap<UStaticMesh*, TArray<FTransform>> MeshGroups;
    for (const FShadowPart& Part : Plan.Parts)
    {
        for (const FShadowSplineMesh& Spline : Part.SplineMeshes)
        {
            UStaticMesh* Asset = Profile ? Profile->ResolveMesh(Spline.Asset) : Spline.Asset.LoadSynchronous();
            if (!IsValid(Asset) || !Spline.IsValid() || !MeshMaterial.CheckMaterialUsage_Concurrent(MATUSAGE_SplineMesh)) return false;
            AddMesh(*Asset, MeshMaterial, Spline.InPart * Part.InPlan, Profile, NAME_None, nullptr, &Spline);
        }
        if (!Part.SplineMeshes.IsEmpty() && Part.Meshes.IsEmpty()) continue;
        // Resolve the complete building before adding any components. A removed mod mesh
        // should produce one measured proxy, without overlapping scraps of the building.
        TArray<UStaticMesh*> Assets;
        for (const FShadowMesh& Mesh : Part.Meshes)
        {
            UStaticMesh* Asset = Profile ? Profile->ResolveMesh(Mesh.Asset) : Mesh.Asset.LoadSynchronous();
            if (!IsValid(Asset) || !Mesh.InPart.IsValid()) break;
            Assets.Add(Asset);
        }
        if (Assets.IsEmpty() || Assets.Num() != Part.Meshes.Num())
        {
            const FBox CubeBounds = Cube.GetBoundingBox();
            const FVector CubeSize = CubeBounds.GetSize();
            if (CubeSize.GetMin() <= 0) return false;
            const FVector Scale = Part.BoundsSize / CubeSize;
            const FTransform Box(FQuat::Identity, Part.BoundsCenter - CubeBounds.GetCenter() * Scale, Scale);
            if (Profile) ++Profile->ProxyParts;
            AddMesh(Cube, ProxyMaterial, Box * Part.InPlan, Profile, ShadowProxyMeshTag);
        }
        else
        {
            for (int32 Index = 0; Index < Assets.Num(); ++Index)
            {
                const FTransform Relative = Part.Meshes[Index].InPart * Part.InPlan;
                if (bUseInstances && Relative.GetScale3D().GetMin() > UE_SMALL_NUMBER)
                    MeshGroups.FindOrAdd(Assets[Index]).Add(Relative);
                else
                    AddMesh(*Assets[Index], MeshMaterial, Relative, Profile);
            }
        }
    }
    // Mirrored or degenerate local scales stay on the ordinary path above.
    for (const auto& Group : MeshGroups)
    {
        if (Group.Value.Num() == 1)
            AddMesh(*Group.Key, MeshMaterial, Group.Value[0], Profile);
        else
            AddMesh(*Group.Key, MeshMaterial, FTransform::Identity, Profile, NAME_None, &Group.Value);
    }
    AddConnectionIndicators(Plan, Profile);
    LocalPlanBounds = Footprint;
    return true;
}

void AShadowProjection::AddConnectionIndicators(const FShadowPlacement& Plan, FShadowProjectionProfile* Profile)
{
    if (Plan.ConveyorPorts.IsEmpty() && Plan.PipePorts.IsEmpty() && Plan.ConveyorFlowArrows.IsEmpty()) return;
    const auto* Settings = UFGFactorySettings::Get();
    if (!Settings) return;
    const auto AddPort = [this, Settings, Profile](const FTransform& InPlan, EShadowPortDirection Direction, FName Tag,
        UStaticMesh* Frame, UStaticMesh* Arrow, const FVector& ArrowOffset)
    {
        UMaterialInterface* Material = nullptr;
        switch (Direction)
        {
        case EShadowPortDirection::Input: Material = Settings->mDefaultInputConnectionMaterial.Get(); break;
        case EShadowPortDirection::Output: Material = Settings->mDefaultOutputConnectionMaterial.Get(); break;
        case EShadowPortDirection::Neutral: Material = Settings->mDefaultNeutralConnectionMaterial.Get(); break;
        }
        if (!IsValid(Material) || !InPlan.IsValid()) return;
        if (IsValid(Frame)) AddMesh(*Frame, *Material, InPlan, Profile, Tag);
        if (IsValid(Arrow) && Direction != EShadowPortDirection::Neutral)
        {
            const FQuat Rotation = Direction == EShadowPortDirection::Output ? FQuat::Identity : FQuat(FVector::UpVector, UE_PI);
            AddMesh(*Arrow, *Material, FTransform(Rotation, ArrowOffset) * InPlan, Profile, Tag);
        }
    };
    auto* Arrow = Settings->mDefaultConveyorConnectionArrowMesh.Get();
    for (const FShadowConveyorPort& Port : Plan.ConveyorPorts)
        AddPort(Port.InPlan, Port.bOutput ? EShadowPortDirection::Output : EShadowPortDirection::Input, ShadowConveyorPortTag,
            Settings->mDefaultConveyorConnectionFrameMesh.Get(), Arrow, FVector(60, 0, 28));
    for (const FShadowPipePort& Port : Plan.PipePorts)
        AddPort(Port.InPlan, Port.Direction, ShadowPipePortTag, Settings->mDefaultPipeConnectionFrameMesh.Get(),
            Settings->mDefaultPipeConnectionArrowMesh.Get(), FVector(150, 0, 0));

    auto* FlowMaterial = Settings->mDefaultNeutralConnectionMaterial.Get();
    if (!IsValid(Arrow) || !IsValid(FlowMaterial)) return;
    for (const FTransform& Pose : Plan.ConveyorFlowArrows)
    {
        if (Pose.IsValid()) AddMesh(*Arrow, *FlowMaterial, Pose, Profile, ShadowConveyorFlowTag);
    }
}
