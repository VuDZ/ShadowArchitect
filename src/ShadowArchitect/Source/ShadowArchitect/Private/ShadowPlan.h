#pragma once

#include "CoreMinimal.h"
#include "Command/ChatCommandInstance.h"
#include "FGSaveInterface.h"
#include "Framework/Commands/InputChord.h"
#include "InputCoreTypes.h"
#include "Module/GameWorldModule.h"
#include "Subsystem/ModSubsystem.h"
#include "ShadowPlan.generated.h"

class AFGBlueprintHologram;
class AFGConveyorBeltHologram;
class AFGBuildablePassthrough;
class AFGBuildable;
class AFGBuildableFoundation;
class AFGPassthroughHologram;
class AFGBuildableHologram;
class AFGPipelineHologram;
class AFGPipelineJunctionHologram;
class AFGSplineHologram;
class AFGHologram;
class FShadowAlignmentGuide;
class FShadowClearInView;
class FShadowPlanMenu;
class FShadowPlacementFeedback;
class FShadowPlanningControls;
class FShadowProjectionProfile;
class IFileHandle;
class UFGBuildGunStateBuild;
class UFGBlueprintDescriptor;
class UFGFactoryConnectionComponent;
class UFGPipeConnectionComponentBase;
class UMaterialInterface;
class UStaticMesh;
class UStaticMeshComponent;
class UWidgetComponent;

USTRUCT()
struct FShadowMesh
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) TSoftObjectPtr<UStaticMesh> Asset;
    UPROPERTY(SaveGame) FTransform InPart;
};

USTRUCT()
struct FShadowSplineEnd
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FVector Position = FVector::ZeroVector;
    UPROPERTY(SaveGame) FVector Tangent = FVector::ZeroVector;
    UPROPERTY(SaveGame) FVector2D Scale = FVector2D::UnitVector;
    UPROPERTY(SaveGame) FVector2D Offset = FVector2D::ZeroVector;
    UPROPERTY(SaveGame) float Roll = 0;
};

USTRUCT()
struct FShadowSplineMesh
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) TSoftObjectPtr<UStaticMesh> Asset;
    UPROPERTY(SaveGame) FTransform InPart;
    UPROPERTY(SaveGame) FShadowSplineEnd Start;
    UPROPERTY(SaveGame) FShadowSplineEnd End;
    UPROPERTY(SaveGame) FVector Up = FVector::UpVector;
    UPROPERTY(SaveGame) float BoundaryMin = 0;
    UPROPERTY(SaveGame) float BoundaryMax = 0;
    UPROPERTY(SaveGame) uint8 ForwardAxis = 0;
    UPROPERTY(SaveGame) bool bSmooth = false;
    bool IsValid() const;
};

USTRUCT()
struct FShadowPipeJoin
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FGuid HolePlan;
    UPROPERTY(SaveGame) int32 HolePart = INDEX_NONE;
    UPROPERTY(SaveGame) FSoftObjectPath WorldHole;
    UPROPERTY(SaveGame) bool bUpper = false;
};

USTRUCT()
struct FShadowPipeSocketLink
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FGuid Plan;
    UPROPERTY(SaveGame) int32 Port = INDEX_NONE;
};

USTRUCT()
struct FShadowConveyorLink
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FGuid Plan;
    UPROPERTY(SaveGame) int32 Port = INDEX_NONE;
};

USTRUCT()
struct FShadowPart
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FString SourceClass;
    UPROPERTY(SaveGame) FTransform InPlan;
    UPROPERTY(SaveGame) FVector BoundsCenter = FVector::ZeroVector;
    UPROPERTY(SaveGame) FVector BoundsSize = FVector::ZeroVector;
    UPROPERTY(SaveGame) TArray<FShadowMesh> Meshes;
    UPROPERTY(SaveGame) TArray<FShadowSplineMesh> SplineMeshes;
    UPROPERTY(SaveGame) float PipeHoleThickness = 0;
    UPROPERTY(SaveGame) TArray<FShadowPipeJoin> PipeJoins;
    UPROPERTY(SaveGame) TArray<FShadowPipeSocketLink> PipeSocketLinks;
    UPROPERTY(SaveGame) TArray<FShadowConveyorLink> ConveyorLinks;
};

USTRUCT()
struct FShadowConveyorPort
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FTransform InPlan;
    UPROPERTY(SaveGame) bool bOutput = false;
    UPROPERTY(SaveGame) bool bPlanningSocket = false;
    UPROPERTY(SaveGame) float Clearance = 0;
};

UENUM()
enum class EShadowPortDirection : uint8
{
    Neutral,
    Input,
    Output
};

USTRUCT()
struct FShadowPipePort
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FTransform InPlan;
    UPROPERTY(SaveGame) EShadowPortDirection Direction = EShadowPortDirection::Neutral;
    UPROPERTY(SaveGame) bool bPlanningSocket = false;
};

USTRUCT()
struct FShadowPipeBranch
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) FGuid Plan;
    UPROPERTY(SaveGame) int32 Part = INDEX_NONE;
    UPROPERTY(SaveGame) FVector Position = FVector::ZeroVector;
    UPROPERTY(SaveGame) FVector HalfExtent = FVector::ZeroVector;
};

USTRUCT()
struct FShadowPlacement
{
    GENERATED_BODY()
    UPROPERTY(SaveGame) int32 SchemaVersion = 1;
    UPROPERTY(SaveGame) FGuid Id;
    UPROPERTY(SaveGame) FString BlueprintId;
    UPROPERTY(SaveGame) FTransform Transform;
    UPROPERTY(SaveGame) TArray<FShadowPart> Parts;
    UPROPERTY(SaveGame) FString BlueprintSourceProof;
    UPROPERTY(SaveGame) FSoftClassPath BuildingRecipe;
    UPROPERTY(SaveGame) TArray<FShadowConveyorPort> ConveyorPorts;
    UPROPERTY(SaveGame) TArray<FShadowPipePort> PipePorts;
    UPROPERTY(SaveGame) FShadowPipeBranch PipeBranch;
    UPROPERTY(SaveGame) TArray<FTransform> ConveyorFlowArrows;
};

// Alignment geometry belongs to the current viewport, outside the save data.
USTRUCT()
struct FShadowAlignmentSegment
{
    GENERATED_BODY()
    UPROPERTY() FVector Start = FVector::ZeroVector;
    UPROPERTY() FVector End = FVector::ZeroVector;
    FLinearColor Color = FLinearColor::White;
    float Thickness = 2.0f;
};

bool CaptureBlueprint(AFGBlueprintHologram& Preview, FShadowPlacement& Out, FText& Error);
bool CaptureBuilding(AFGHologram& Preview, FShadowPlacement& Out, FText& Error);
bool CaptureBelt(AFGConveyorBeltHologram& Preview, FShadowPlacement& Out, FText& Error);
UFGFactoryConnectionComponent* PlanningBeltPort(const AFGConveyorBeltHologram& Preview, int32 Index);
bool CapturePipe(AFGPipelineHologram& Preview, FShadowPlacement& Out, FText& Error);
void RemoveRigidPipeTemplates(FShadowPlacement& Plan);
void CutPipeForJunction(FShadowPlacement& Host, const FShadowPipeBranch& Branch);
AFGBuildablePassthrough* PlanningPipeHole(const AFGPipelineHologram& Preview, int32 Index);
UFGPipeConnectionComponentBase* PlanningPipeConnection(const AFGPipelineHologram& Preview, int32 Index, bool bSnapped);
bool IsPipeFloorHolePreview(const AFGHologram& Preview);
bool CaptureBlueprintGeometry(AFGBlueprintHologram& Preview, TArray<FShadowPart>& Parts);
FBox CalculateFootprint(const TArray<FShadowPart>& Parts);
int32 FindShadowPartOnRay(const FShadowPlacement& Plan, const FVector& Start, const FVector& Delta, double& Limit);

enum class EShadowView : uint8
{
    Ghost,
    Wireframe,
    Footprint
};

struct FShadowWireframeChange
{
    UStaticMeshComponent* Component;
    UMaterialInterface* Material;
    int32 Slots;
    bool bDisallowNanite;
};

bool LoadShadowWireframeMaterials(UMaterialInterface*& Wireframe, UMaterialInterface*& BoxEdges, FShadowProjectionProfile* Profile);

UCLASS(Transient, NotPlaceable)
class AShadowProjection : public AActor
{
    GENERATED_BODY()
public:
    AShadowProjection();
    bool Build(const FShadowPlacement& Plan, UStaticMesh& Cube, UMaterialInterface& Material, FShadowProjectionProfile* Profile = nullptr);
    bool BuildFootprint(const FShadowPlacement& Plan, UStaticMesh& Cube, UMaterialInterface& Material, FShadowProjectionProfile* Profile = nullptr);
    bool BuildWireframe(const FShadowPlacement& Plan, UStaticMesh& Cube, FShadowProjectionProfile* Profile = nullptr);
    bool PrepareWireframe(UMaterialInterface* Wireframe, UMaterialInterface* BoxEdges, TArray<FShadowWireframeChange>& Changes) const;
    const FBox& GetLocalPlanBounds() const { return LocalPlanBounds; }
    void SetSelectionMarker(const FBox& Footprint);
protected:
    virtual void Tick(float DeltaSeconds) override;
private:
    UPROPERTY(Transient) TObjectPtr<UWidgetComponent> SelectionMarker;
    FBox LocalPlanBounds{ForceInit};
    bool BuildParts(const FShadowPlacement& Plan, UStaticMesh& Cube,
        UMaterialInterface& MeshMaterial, UMaterialInterface& ProxyMaterial, FShadowProjectionProfile* Profile);
    void AddConnectionIndicators(const FShadowPlacement& Plan, FShadowProjectionProfile* Profile);
    void AddMesh(UStaticMesh& Asset, UMaterialInterface& Material, const FTransform& Relative,
        FShadowProjectionProfile* Profile, FName Tag = NAME_None, const TArray<FTransform>* Instances = nullptr,
        const FShadowSplineMesh* Spline = nullptr);
};

UCLASS()
class UShadowWorldModule : public UGameWorldModule
{
    GENERATED_BODY()
public:
    UShadowWorldModule();
};

UCLASS(Config=Game)
class AShadowPlanSubsystem : public AModSubsystem, public IFGSaveInterface
{
    GENERATED_BODY()
public:
    AShadowPlanSubsystem();
    bool TryPlace(FText& Result);
    bool IsPlanningMode() const { return bPlanningMode; }
    virtual bool ShouldSave_Implementation() const override { return true; }
    virtual bool NeedTransform_Implementation() override { return false; }
    virtual void PostLoadGame_Implementation(int32 SaveVersion, int32 GameVersion) override;
protected:
    virtual void BeginPlay() override;
    virtual void EndPlay(const EEndPlayReason::Type Reason) override;
    virtual void Tick(float DeltaSeconds) override;
private:
    friend class FShadowArchitectModule;
    friend class FShadowClearInView;
    friend class FShadowPlanMenu;

    static constexpr double PlanPickRange = 10000.0;
    UPROPERTY(SaveGame) TArray<FShadowPlacement> Plans;
    UPROPERTY(SaveGame) bool bVisible = true;
    UPROPERTY(Transient) TObjectPtr<UStaticMesh> ProxyCube;
    UPROPERTY(Transient) TObjectPtr<UMaterialInterface> ShadowMaterial;
    UPROPERTY(Config) FInputChord BuildPreviewChord;
    EShadowView ViewMode = EShadowView::Ghost;
    bool bPlanningMode = false;
    bool bForwardPlanningRelease = false;
    TWeakObjectPtr<UFGBuildGunStateBuild> PlanningPress;
    TWeakObjectPtr<AFGHologram> PlanningPreview;
    struct FPipeSnapTarget
    {
        FGuid Plan;
        int32 Part = INDEX_NONE;
        TWeakObjectPtr<AFGBuildable> Actor;
        int32 Port = INDEX_NONE;
        TWeakObjectPtr<UFGPipeConnectionComponentBase> Socket;
    };
    TArray<FPipeSnapTarget> PipeSnapTargets;
    TWeakObjectPtr<AFGPipelineHologram> PipeSnapPreview;
    struct FBeltSnapTarget
    {
        FGuid Plan;
        int32 Port;
        TWeakObjectPtr<UFGFactoryConnectionComponent> Socket;
    };
    TArray<FBeltSnapTarget> BeltSnapTargets;
    TWeakObjectPtr<AFGConveyorBeltHologram> BeltSnapPreview;
    TWeakObjectPtr<AFGBuildableFoundation> HoleFoundationTarget;
    TWeakObjectPtr<AFGBuildableHologram> HoleSnapPreview;
    TWeakObjectPtr<AFGPipelineJunctionHologram> JunctionSnapPreview;
    TWeakObjectPtr<AShadowProjection> JunctionSnapView;
    FShadowPipeBranch JunctionSnap;
    FTransform JunctionPose;
    bool bUsePlanSupport = false;
    TWeakObjectPtr<AFGBlueprintHologram> SupportGeometryPreview;
    TWeakObjectPtr<UFGBlueprintDescriptor> SupportGeometrySource;
    int32 SupportGeometryPartCount = 0;
    FBox SupportGeometryBounds{ForceInit};
    TMap<FGuid, TWeakObjectPtr<AShadowProjection>> Views;
    FGuid Selected;
    TSharedPtr<FShadowClearInView> ClearInView;
    TSharedPtr<FShadowPlanMenu> PlanMenu;
    TSharedPtr<FShadowAlignmentGuide> AlignmentGuide;
    TSharedPtr<FShadowPlacementFeedback> PlacementFeedback;
    UPROPERTY(Transient) TArray<FShadowAlignmentSegment> AlignmentLines;
    FGuid AlignmentPlan;
    FTimerHandle AlignmentRefresh;
    TWeakObjectPtr<AFGBlueprintHologram> PlanBuildPreview;
    FGuid PlanBuildId;
    TWeakObjectPtr<UFGBuildGunStateBuild> ClosingBuildState;
    TWeakObjectPtr<UFGBlueprintDescriptor> ClosingBuildSource;
    bool bConfirmingPlanBuild = false;
    bool bPlanBuildSucceeded = false;
    FTimerHandle InputRetry;
    TSharedPtr<FShadowPlanningControls> PlanningControls;
    void Restore();
    bool ShowPlan(const FShadowPlacement& Plan, FShadowProjectionProfile* Profile = nullptr);
    bool BuildView(AShadowProjection& View, const FShadowPlacement& Plan, EShadowView Mode, FShadowProjectionProfile* Profile) const;
    bool RefreshPipeView(const FGuid& Id);
    void ClearViews();
    void BindControls();
    void StartPlanningControls();
    bool RefreshPlanningControls(float DeltaTime);
    static bool CanUsePlanControls(const APlayerController& Player);
    bool ImportLegacyKeybindings(APlayerController& Player);
    FText KeybindingHint(APlayerController& Player, FName Mapping) const;
    void Notify(const FText& Text) const;
    AFGHologram* CurrentPreview() const;
    AFGHologram* ActivePreview() const;
    bool AddCapturedPlan(FShadowPlacement Plan, FText& Result);
    void Place();
    void PlaceBuilding(AFGHologram& Preview);
    void PlaceSpline(AFGSplineHologram& Preview);
    void ResetPlanningPreview(AFGHologram& Preview);
    void ResetNativePlanningPreview(AFGHologram& Preview);
    void TogglePlanningMode();
    bool IsPlanningBuild(const UFGBuildGunStateBuild& State) const;
    void TogglePlacementSupport();
    static void InstallPlacementSupportHooks();
    static void RemovePlacementSupportHooks();
    void TracePlacementSupport(AFGBlueprintHologram& Preview, const APlayerController& Player, double Range, FHitResult& Hit);
    void TracePipeHoleSupport(AFGPipelineHologram& Preview, const APlayerController& Player, double Range, FHitResult& Hit);
    void TraceBeltSupport(AFGConveyorBeltHologram& Preview, const APlayerController& Player, double Range, FHitResult& Hit);
    void ClearBeltSnapTargets();
    bool IsPlannedBeltPortFree(const FGuid& Id, int32 Port) const;
    bool ResolvePlannedBeltJoins(FShadowPlacement& Placement, const AFGConveyorBeltHologram& Preview) const;
    UFGFactoryConnectionComponent* FindPlannedBeltSocket(const AActor* Actor, const FVector& Location, float Radius) const;
    static AActor* SpawnPlacementTarget(UWorld& World, UClass& Class, const FTransform& Pose);
    static void SetPlacementHit(FHitResult& Hit, AActor& Actor, const FVector& Start, const FVector& Delta,
        const FVector& Normal, double Time, double Range);
    void TraceFoundationSupport(AFGBuildableHologram& Preview, const APlayerController& Player, double Range, FHitResult& Hit);
    void TracePipeJunctionSupport(AFGPipelineJunctionHologram& Preview, const APlayerController& Player, double Range, FHitResult& Hit);
    bool CapturePlannedPipeJunction(AFGPipelineJunctionHologram& Preview, FShadowPlacement& Plan, FText& Error) const;
    void ClearPipeSnapTargets();
    void RefreshSnapTargets();
    void ClearHoleFoundationTarget();
    bool ResolvePlannedPipeJoins(FShadowPlacement& Placement, const AFGPipelineHologram& Preview) const;
    void DetachExternalJoins(const FGuid& PlanId);
    bool IsPipeHoleSideFree(const FGuid& Id, int32 Part, bool bUpper) const;
    bool IsPlannedPipeSocketFree(const FGuid& Id, int32 Port) const;
    void PlaceBlueprintOnRoof(const FGuid& Id);
    void SelectNext();
    void SelectPlanUnderCrosshair();
    void SelectPlan(const FShadowPlacement& Plan);
    void SetSelectedPlan(const FShadowPlacement* Plan);
    void MoveSelected();
    bool TryMovePlan(const FGuid& Id);
    void DeleteSelected();
    void DeletePlan(const FGuid& Id);
    void ToggleVisibility();
    void CycleView();
    bool ReuseProjectionMeshesForWireframe(FShadowProjectionProfile& Profile);
    double TracePlanAim(const APlayerController& Player, double Range, FVector& Start, FVector& Delta) const;
    FGuid FindPlanUnderCrosshair() const;
    void ToggleAlignmentGuide(const FGuid& Id);
    void RefreshAlignmentGuide();
    void ClearAlignmentGuide();
    void RefreshPlacementFeedback();
    void OpenPlanMenu();
    void ClosePlanMenu();
    bool IsPlanMenuOpen() const;
    FString PendingPlanMoveName() const;
    void RequestClearInView();
    void CloseClearInView();
    bool ConfirmPendingPlanMove();
    void OpenSelectedBuildPreview();
    void OpenPlanBuildPreview(const FGuid& Id);
    static void InstallPlanConstructionHooks();
    static void RemovePlanConstructionHooks();
    TUniquePtr<IFileHandle> VerifyPlanConstruction(UFGBuildGunStateBuild& State,
        AFGBlueprintHologram& Preview, FText& Error) const;
    void ClosePlanBuildAfterConfirmation(UFGBuildGunStateBuild& BuildState, UFGBlueprintDescriptor* BuildSource);
};

UCLASS()
class AShadowPlaceCommand : public AChatCommandInstance
{
    GENERATED_BODY()
public:
    AShadowPlaceCommand();
    virtual EExecutionStatus ExecuteCommand_Implementation(UCommandSender* Sender,
        const TArray<FString>& Arguments, const FString& Label) override;
};
