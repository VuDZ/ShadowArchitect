#include "Algo/Count.h"
#include "Buildables/FGBuildable.h"
#include "Buildables/FGBuildableFoundation.h"
#include "Buildables/FGBuildablePassthrough.h"
#include "Buildables/FGBuildablePipeline.h"
#include "Components/InstancedStaticMeshComponent.h"
#include "Components/SplineMeshComponent.h"
#include "Components/StaticMeshComponent.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "Engine/StaticMesh.h"
#include "EngineUtils.h"
#include "Equipment/FGBuildGunBuild.h"
#include "FGBlueprintSubsystem.h"
#include "FGCentralStorageSubsystem.h"
#include "FGCharacterPlayer.h"
#include "FGChatManager.h"
#include "FGConstructDisqualifier.h"
#include "FGFactoryConnectionComponent.h"
#include "FGFactorySettings.h"
#include "FGGameState.h"
#include "FGGameUserSettings.h"
#include "FGInputLibrary.h"
#include "FGInventoryComponent.h"
#include "FGLightweightBuildableSubsystem.h"
#include "FGPipeConnectionComponent.h"
#include "FGPlayerState.h"
#include "FGRecipe.h"
#include "FGRecipeManager.h"
#include "FGSaveSession.h"
#include "FGSaveSystem.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/CharacterMovementComponent.h"
#include "Hologram/FGBlueprintHologram.h"
#include "Hologram/FGConveyorBeltHologram.h"
#include "Hologram/FGConveyorAttachmentHologram.h"
#include "Hologram/FGFoundationHologram.h"
#include "Hologram/FGPipelineHologram.h"
#include "HAL/FileManager.h"
#include "InputKeyEventArgs.h"
#include "Interfaces/IPluginManager.h"
#include "Layout/Children.h"
#include "Materials/MaterialInstance.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/FileHelper.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "Patching/NativeHookManager.h"
#include "Resources/FGBuildingDescriptor.h"
#include "RoofStackFixture.h"
#include "UObject/UnrealType.h"
#include "UnrealClient.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckBuildInterception, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckPlanningMode, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckPlanningPipe, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckPipeFloor, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckPlanningBlueprint, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckBuildingPlan, Log, All);
DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckPlanningBelt, Log, All);

namespace
{
#if !WITH_EDITOR
using FStock = TMap<TSubclassOf<UFGItemDescriptor>, int32>;

int32 PlacementStep(AFGHologram* Preview)
{
    if (auto* Belt = Cast<AFGConveyorBeltHologram>(Preview)) return static_cast<int32>(Belt->GetCurrentBuildStep());
    const auto* Step = Preview ? FindFProperty<FEnumProperty>(Preview->GetClass(), TEXT("mBuildableHologramBuildStep")) : nullptr;
    return Step ? static_cast<int32>(Step->GetUnderlyingProperty()->GetSignedIntPropertyValue(
        Step->ContainerPtrToValuePtr<void>(Preview))) : INDEX_NONE;
}

FStock InventoryStock(UFGInventoryComponent& Inventory)
{
    TArray<FInventoryStack> Stacks;
    Inventory.GetInventoryStacks(Stacks);
    FStock Stock;
    for (const auto& Stack : Stacks)
        if (Stack.HasItems()) Stock.FindOrAdd(Stack.Item.GetItemClass()) += Stack.NumItems;
    return Stock;
}

struct FInterceptionCheck
{
    FString Target;
    bool bBlock = false;
    int32 Wait = 0;
    int32 Age = 0;
    int32 Click = 0;
    int32 StepBefore = 0;
    int32 FinalSteps = 0;
    int32 Attempts = 0;
    int32 ServerCalls = 0;
    TSet<FString> ObjectsBefore;
    bool bCancelTrial = false;
    bool bAimAtEnd = false;
    int32 CancelledObjects = 0;
    FStock Cost;
    FStock Before;
    FStock DepotBefore;
    FVector Origin = FVector::ZeroVector;
    FVector BeltAim[2];
    TWeakObjectPtr<UFGFactoryConnectionComponent> BeltPorts[2];
    bool bStraightBelt = false;
    TSubclassOf<UFGRecipe> Recipe;
    FString Blueprint;
    TWeakObjectPtr<UFGBuildGunStateBuild> State;
    const TCHAR* Edge = TEXT("idle");
    FDelegateHandle PressHook, ReleaseHook, SecondaryHook, FoundationHook, BlueprintHook, BeltHook, ConstructHook, ServerHook;

    ~FInterceptionCheck()
    {
        if (!ConstructHook.IsValid()) return;
        UNSUBSCRIBE_METHOD(UFGBuildGunStateBuild::Server_ConstructHologram, ServerHook);
        UNSUBSCRIBE_METHOD(UFGBuildGunStateBuild::InternalConstructHologram, ConstructHook);
        UNSUBSCRIBE_UOBJECT_METHOD(AFGConveyorBeltHologram, DoMultiStepPlacement, BeltHook);
        UNSUBSCRIBE_UOBJECT_METHOD(AFGBlueprintHologram, DoMultiStepPlacement, BlueprintHook);
        UNSUBSCRIBE_UOBJECT_METHOD(AFGBuildableHologram, DoMultiStepPlacement, FoundationHook);
        UNSUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, SecondaryFire_Implementation, SecondaryHook);
        UNSUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFireRelease_Implementation, ReleaseHook);
        UNSUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFire_Implementation, PressHook);
    }

    void Trace(const TCHAR* Event, UFGBuildGunStateBuild* Build) const
    {
        UE_LOG(LogSaveCheckBuildInterception, Display,
            TEXT("click=%d trial=%s edge=%s event=%s frame=%llu authority=%d step=%d hologram=%s"), Click,
            bCancelTrial ? TEXT("cancel") : TEXT("confirm"), Edge, Event, GFrameCounter, Build->HasAuthority(),
            PlacementStep(Build->GetHologram()), *GetNameSafe(Build->GetHologram()));
    }

    void InstallHooks()
    {
        PressHook = SUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFire_Implementation,
            [this](auto&, UFGBuildGunStateBuild* Build) { if (Build == State.Get()) Trace(TEXT("PrimaryFire"), Build); });
        ReleaseHook = SUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, PrimaryFireRelease_Implementation,
            [this](auto&, UFGBuildGunStateBuild* Build) { if (Build == State.Get()) Trace(TEXT("PrimaryFireRelease"), Build); });
        SecondaryHook = SUBSCRIBE_UOBJECT_METHOD(UFGBuildGunStateBuild, SecondaryFire_Implementation,
            [this](auto&, UFGBuildGunStateBuild* Build) { if (Build == State.Get()) Trace(TEXT("SecondaryFire"), Build); });
        const auto TraceStep = [this](auto& Scope, auto* Preview, bool bRelease)
        {
            const auto* Build = State.Get();
            if (!Build || Build->GetHologram() != Preview) return;
            const int32 From = PlacementStep(Preview);
            const bool bFinal = Scope(Preview, bRelease);
            if (bFinal)
            {
                ++FinalSteps;
                if (bBlock) Scope.Override(false);
            }
            UE_LOG(LogSaveCheckBuildInterception, Display,
                TEXT("click=%d trial=%s edge=%s event=DoMultiStepPlacement from_release=%d step_before=%d step_after=%d final=%d blocked=%d"),
                Click, bCancelTrial ? TEXT("cancel") : TEXT("confirm"), Edge, bRelease, From, PlacementStep(Preview), bFinal, bBlock && bFinal);
        };
        const auto TraceFoundation = [this, TraceStep](auto& Scope, AFGBuildableHologram* Preview, bool bRelease)
        { if (Target == TEXT("foundation")) TraceStep(Scope, Preview, bRelease); };
        FoundationHook = SUBSCRIBE_UOBJECT_METHOD(AFGBuildableHologram, DoMultiStepPlacement, TraceFoundation);
        BlueprintHook = SUBSCRIBE_UOBJECT_METHOD(AFGBlueprintHologram, DoMultiStepPlacement, TraceStep);
        BeltHook = SUBSCRIBE_UOBJECT_METHOD(AFGConveyorBeltHologram, DoMultiStepPlacement, TraceStep);
        ConstructHook = SUBSCRIBE_METHOD(UFGBuildGunStateBuild::InternalConstructHologram,
            [this](auto&, UFGBuildGunStateBuild* Build, FNetConstructionID)
            {
                if (Build != State.Get()) return;
                ++Attempts;
                Trace(TEXT("InternalConstructHologram"), Build);
            });
        ServerHook = SUBSCRIBE_METHOD(UFGBuildGunStateBuild::Server_ConstructHologram,
            [this](auto&, UFGBuildGunStateBuild* Build, FNetConstructionID, FConstructHologramMessage)
            {
                if (Build != State.Get()) return;
                ++ServerCalls;
                Trace(TEXT("Server_ConstructHologram"), Build);
            });
    }

    AFGBuildable* SpawnFixture(UWorld& World, TSubclassOf<AFGBuildable> Class, TSubclassOf<UFGRecipe> BuiltWith, const FTransform& Pose)
    {
        auto* Actor = World.SpawnActorDeferred<AFGBuildable>(Class, Pose, nullptr, nullptr,
            ESpawnActorCollisionHandlingMethod::AlwaysSpawn);
        if (Actor)
        {
            Actor->SetBuiltWithRecipe(BuiltWith);
            Actor->FinishSpawning(Pose);
        }
        return Actor;
    }

    bool PrepareBeltPorts(UWorld& World)
    {
        const auto Storage = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_StorageContainerMk1.Recipe_StorageContainerMk1_C"));
        if (!Storage) return false;
        const auto Products = UFGRecipe::GetProducts(Storage);
        if (Products.Num() != 1) return false;
        const auto StorageClass = UFGBuildingDescriptor::GetBuildableClass(Products[0].ItemClass.Get());
        if (!StorageClass) return false;
        for (int32 Index = 0; Index < 2; ++Index)
        {
            const FVector Inward = (Index == 0 ? 1 : -1) * (bStraightBelt ? FVector::YAxisVector : FVector::XAxisVector);
            auto* Container = SpawnFixture(World, StorageClass, Storage, FTransform(Origin - Inward * 1300 + FVector(0, 0, 51)));
            if (!Container) return false;
            const auto Direction = Index == 0 ? EFactoryConnectionDirection::FCD_OUTPUT : EFactoryConnectionDirection::FCD_INPUT;
            const TInlineComponentArray<UFGFactoryConnectionComponent*> Ports(Container);
            auto* const* Match = Ports.FindByPredicate([Direction](const auto* Port)
                { return Port->GetDirection() == Direction && !Port->IsConnected(); });
            if (!Match) return false;
            BeltPorts[Index] = *Match;
            BeltAim[Index] = (*Match)->GetConnectorLocation() - Inward * 10;
            UE_LOG(LogSaveCheckBuildInterception, Display, TEXT("belt_port=%d aim=%s normal=%s"),
                Index, *BeltAim[Index].ToString(), *(*Match)->GetConnectorNormal().ToString());
        }
        return true;
    }

    bool Prepare(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character, bool bTrace = true)
    {
        if (World.GetNetMode() != NM_Standalone || !Player.IsLocalController() || !Character.HasAuthority()) return false;
        auto* Session = UFGSaveSession::Get(&World);
        auto* GameState = World.GetGameState<AFGGameState>();
        auto* PlayerState = Character.GetPlayerState<AFGPlayerState>();
        auto* Recipes = AFGRecipeManager::Get(&World);
        if (!Session || !GameState || !PlayerState || !Recipes) return false;
        Session->SetAutoSaveEnabled(false);
        GameState->SetCheatNoCost(false);
        PlayerState->SetTakeFromInventoryBeforeCentralStorage(true);
        if (PlayerState->GetPlayerRules().NoBuildCost)
        {
            UFunction* SetNoBuildCost = PlayerState->FindFunction(TEXT("Server_SetNoBuildCost"));
            bool bNoBuildCost = false;
            if (SetNoBuildCost) PlayerState->ProcessEvent(SetNoBuildCost, &bNoBuildCost);
        }
        if (Character.GetInventory()->GetNoBuildCost()) return false;

        const auto Foundation = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Foundations/Recipe_Foundation_8x1_01.Recipe_Foundation_8x1_01_C"));
        if (!Foundation) return false;
        const auto Products = UFGRecipe::GetProducts(Foundation);
        if (Products.Num() != 1) return false;
        const auto FoundationClass = UFGBuildingDescriptor::GetBuildableClass(Products[0].ItemClass.Get());
        if (!FoundationClass) return false;
        Origin = Character.GetActorLocation() + FVector(0, 0, 6200);
        for (int32 X = -2; X <= 2; ++X)
        {
            for (int32 Y = -2; Y <= 2; ++Y)
            {
                const FTransform Pose(Origin + FVector(X * 800, Y * 800, 0));
                if (!SpawnFixture(World, FoundationClass, Foundation, Pose)) return false;
            }
        }
        Character.GetCharacterMovement()->SetMovementMode(MOVE_Flying);
        if (!Character.TeleportTo(Origin + (bStraightBelt ? FVector(-1450, 0, 550) : FVector(0, -1450, 550)), FRotator::ZeroRotator)) return false;
        Player.SetViewTarget(&Character);
        Recipe = Foundation;
        if (Target == TEXT("belt"))
        {
            Recipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_ConveyorBeltMk1.Recipe_ConveyorBeltMk1_C"));
            if (!PrepareBeltPorts(World)) return false;
        }
        if (!Recipe) return false;
        Recipes->AddAvailableRecipe(Recipe);
        if (Target == TEXT("blueprint"))
        {
            TArray<UFGBlueprintDescriptor*> Blueprints;
            AFGBlueprintSubsystem::GetBlueprintDescriptors(Blueprints, &World);
            if (Blueprints.Num() != 1 || !Blueprints[0]) return false;
            Blueprint = Blueprints[0]->GetBlueprintNameAsString();
        }
        bCancelTrial = Target == TEXT("belt");
        if (!bTrace) return true;
        InstallHooks();
        const auto Mod = IPluginManager::Get().FindPlugin(TEXT("ShadowArchitect"));
        UE_LOG(LogSaveCheckBuildInterception, Display, TEXT("target=%s block=%d mode=standalone session=%s mod=%s enabled=%d blueprint=%s origin=%s"),
            *Target, bBlock, *GameState->GetSessionName(), Mod ? *Mod->GetDescriptor().VersionName : TEXT("absent"),
            Mod && Mod->IsEnabled(), *Blueprint, *Origin.ToString());
        return true;
    }

    static void Key(APlayerController& Player, FKey Input, EInputEvent Event)
    {
        auto* Viewport = GEngine->GameViewport ? GEngine->GameViewport->Viewport : nullptr;
        Player.InputKey(FInputKeyEventArgs(Viewport, FInputDeviceId::CreateFromInternalId(0), Input, Event, FPlatformTime::Cycles64()));
    }

    TSet<FString> BuildablePositions(UWorld& World) const
    {
        const FVector Extent(2200, 2200, 1600);
        const FBox Bounds(Origin - Extent, Origin + Extent);
        TSet<FString> Positions;
        const auto Add = [&Bounds, &Positions](const UClass* Type, const FVector& Location)
        {
            if (Bounds.IsInsideOrOn(Location))
                Positions.Add(FString::Printf(TEXT("%s@%s"), *GetNameSafe(Type), *FIntVector(FMath::RoundToInt(Location.X),
                    FMath::RoundToInt(Location.Y), FMath::RoundToInt(Location.Z)).ToString()));
        };
        for (TActorIterator<AFGBuildable> It(&World); It; ++It)
            if (It->HasActorBegunPlay() || !It->HasAnyFlags(RF_Transient))
                Add(It->GetClass(), It->GetActorLocation());
        if (auto* Lightweights = AFGLightweightBuildableSubsystem::Get(&World))
            for (const auto& Entry : Lightweights->GetAllLightweightBuildableInstances())
                for (const auto& Data : Entry.Value)
                    if (Data.IsValid()) Add(Entry.Key.Get(), Data.Transform.GetLocation());
        return Positions;
    }

    bool Finish(bool bPass, const TCHAR* Reason) const
    {
        UE_LOG(LogSaveCheckBuildInterception, Display, TEXT("target=%s block=%d pass=%d result=%s"), *Target, bBlock, bPass, Reason);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        if (++Age == 1 && Click == 0 && !Prepare(World, Player, Character)) return Finish(false, TEXT("fixture"));
        const FVector Aim = Target == TEXT("belt") ? BeltAim[bAimAtEnd ? 1 : 0] : Origin + FVector(0, 0, 50);
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        auto* Gun = Character.GetBuildGun();
        auto* Build = Gun && Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
        auto* Preview = Build ? Build->GetHologram() : nullptr;
        auto& Inventory = *Character.GetInventory();
        auto* Depot = AFGCentralStorageSubsystem::Get(&World);
        if (Age == 4 && Click == 0)
        {
            if (Blueprint.IsEmpty()) Character.HotKeyRecipe(Recipe);
            else Character.HotKeyBlueprint(Blueprint);
        }
        if (Age == 12)
        {
            const bool bExpected = Target == TEXT("foundation") ? Cast<AFGFoundationHologram>(Preview) != nullptr
                : Target == TEXT("belt") ? Cast<AFGConveyorBeltHologram>(Preview) != nullptr : Cast<AFGBlueprintHologram>(Preview) != nullptr;
            if (!bExpected || Preview->IsHidden()) return Finish(false, TEXT("expected visible preview"));
            State = Build;
            Cost.Reset();
            DepotBefore.Reset();
            for (const auto& Item : Preview->GetCost(true))
                if (Item.ItemClass && Item.Amount > 0) Cost.FindOrAdd(Item.ItemClass) += Item.Amount;
            for (const auto& Item : Cost)
            {
                const int32 Extra = Item.Value * 3 - Inventory.GetNumItems(Item.Key);
                if (Extra > 0 && Inventory.AddStack(FInventoryStack(Extra, Item.Key)) != Extra)
                    return Finish(false, TEXT("cannot stock fixture"));
                DepotBefore.Add(Item.Key, Depot ? Depot->GetNumItemsFromCentralStorage(Item.Key) : 0);
            }
        }
        if (Age == 17)
        {
            if (State.Get() != Build || !Preview || !Preview->CanTakeNextBuildStep())
            {
                if (Preview)
                {
                    TArray<TSubclassOf<UFGConstructDisqualifier>> Reasons;
                    Preview->GetConstructDisqualifiers(Reasons);
                    for (const auto& Reason : Reasons)
                        UE_LOG(LogSaveCheckBuildInterception, Display, TEXT("invalid_step=%d reason=%s"),
                            PlacementStep(Preview), *GetNameSafe(Reason.Get()));
                }
                return Finish(false, TEXT("invalid build step"));
            }
            Before = InventoryStock(Inventory);
            ObjectsBefore = BuildablePositions(World);
            StepBefore = PlacementStep(Preview);
            CancelledObjects = 0;
            FinalSteps = 0;
            Attempts = 0;
            ServerCalls = 0;
            Edge = TEXT("press");
            Trace(TEXT("LMB"), State.Get());
            Key(Player, EKeys::LeftMouseButton, IE_Pressed);
        }
        if (Age == (Target == TEXT("belt") ? 22 : 18))
        {
            Edge = TEXT("release");
            if (auto* Current = State.Get()) Trace(TEXT("LMB"), Current);
            Key(Player, EKeys::LeftMouseButton, IE_Released);
        }
        if (Age == 26 && bCancelTrial)
        {
            if (!Preview || PlacementStep(Preview) <= 0 || Attempts || ServerCalls)
                return Finish(false, TEXT("first belt click must advance without constructing"));
            CancelledObjects = BuildablePositions(World).Difference(ObjectsBefore).Num();
            Edge = TEXT("cancel-press");
            Trace(TEXT("RMB"), Build);
            Key(Player, EKeys::RightMouseButton, IE_Pressed);
        }
        if (Age == 27 && bCancelTrial)
        {
            Edge = TEXT("cancel-release");
            Key(Player, EKeys::RightMouseButton, IE_Released);
        }
        if (Age < 31) return true;

        const auto Positions = BuildablePositions(World);
        const auto Added = Positions.Difference(ObjectsBefore);
        const auto Removed = ObjectsBefore.Difference(Positions);
        const int32 Objects = Added.Num() - Removed.Num();
        const bool bObjectsSame = Added.IsEmpty() && Removed.IsEmpty();
        for (const auto& Position : Added)
            UE_LOG(LogSaveCheckBuildInterception, Display, TEXT("click=%d real_buildable_added=%s"), Click, *Position);
        for (const auto& Position : Removed)
            UE_LOG(LogSaveCheckBuildInterception, Display, TEXT("click=%d real_buildable_removed=%s"), Click, *Position);
        const FStock After = InventoryStock(Inventory);
        int32 Spent = 0;
        bool bDepotSame = true;
        for (const auto& Item : Cost)
        {
            const int32 Delta = After.FindRef(Item.Key) - Before.FindRef(Item.Key);
            const int32 DepotDelta = (Depot ? Depot->GetNumItemsFromCentralStorage(Item.Key) : 0) - DepotBefore.FindRef(Item.Key);
            UE_LOG(LogSaveCheckBuildInterception, Display, TEXT("click=%d trial=%s material=%s preview_cost=%d inventory_delta=%d depot_delta=%d"),
                Click, bCancelTrial ? TEXT("cancel") : TEXT("confirm"), *GetNameSafe(Item.Key.Get()), Item.Value, Delta, DepotDelta);
            Spent -= Delta + DepotDelta;
            bDepotSame &= DepotDelta == 0;
        }
        const bool bStockSame = bDepotSame && Before.OrderIndependentCompareEqual(After);
        UE_LOG(LogSaveCheckBuildInterception, Display,
            TEXT("click=%d trial=%s event=settled step=%d final_steps=%d attempts=%d server_calls=%d objects_delta=%d stock_same=%d spent=%d cancelled_objects_delta=%d"),
            Click, bCancelTrial ? TEXT("cancel") : TEXT("confirm"), PlacementStep(Preview), FinalSteps, Attempts, ServerCalls, Objects, bStockSame, Spent, CancelledObjects);
        if (bCancelTrial)
        {
            if (FinalSteps || Attempts || ServerCalls || CancelledObjects || !bObjectsSame || !bStockSame || (Preview && PlacementStep(Preview) != 0))
                return Finish(false, TEXT("belt cancellation"));
            bCancelTrial = false;
            // RMB resets the belt and keeps it selected.
            Age = 5;
            return true;
        }
        if (Target == TEXT("belt") && FinalSteps == 0)
        {
            const int32 StepAfter = PlacementStep(Preview);
            if (Click >= 3 || Attempts || ServerCalls || !bObjectsSame || !bStockSame || StepAfter <= StepBefore)
                return Finish(false, TEXT("intermediate belt click"));
            bAimAtEnd = StepAfter >= static_cast<int32>(ESplineHologramBuildStep::SHBS_PlacePoleOrSnapEnding);
            ++Click;
            Age = 0;
            return true;
        }
        const bool bPass = FinalSteps == 1 && (bBlock ? Attempts == 0 && ServerCalls == 0 && bObjectsSame && bStockSame && !Cost.IsEmpty()
            : Attempts == 1 && ServerCalls == 1 && Objects > 0 && Spent > 0);
        return Finish(bPass, TEXT("final click"));
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                if (Character && Character->GetInventory() && Player->PlayerInput) return TickWorld(*World, *Player, *Character);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};

const FName PlanningMapping(TEXT("ShadowArchitect.PlanningMode"));
const TCHAR UnsupportedPlanningText[] = TEXT("Planning mode cannot place this type yet. Turn it off to build.");

FString FindPlanningIndicator(SWidget& Widget)
{
    if (!Widget.GetVisibility().IsVisible()) return {};
    if (Widget.GetTag() == PlanningMapping && Widget.GetType() == TEXT("STextBlock"))
        return static_cast<STextBlock&>(Widget).GetText().ToString();
    if (auto* Children = Widget.GetChildren())
        for (int32 Index = 0; Index < Children->Num(); ++Index)
        {
            FString Text = FindPlanningIndicator(Children->GetChildAt(Index).Get());
            if (!Text.IsEmpty()) return Text;
        }
    return {};
}

FString PlanningIndicator()
{
    const auto Viewport = GEngine->GameViewport ? GEngine->GameViewport->GetGameViewportWidget() : nullptr;
    const auto Window = Viewport && FSlateApplication::IsInitialized()
        ? FSlateApplication::Get().FindWidgetWindow(Viewport.ToSharedRef()) : nullptr;
    return Window ? FindPlanningIndicator(*Window) : FString();
}

AActor* PlanningProjection(UWorld& World, const FTransform& Pose)
{
    auto* Class = FindObject<UClass>(nullptr, TEXT("/Script/ShadowArchitect.ShadowProjection"));
    if (Class)
        for (TActorIterator<AActor> It(&World, Class); It; ++It)
            if (It->GetActorTransform().Equals(Pose, 0.1)) return *It;
    return nullptr;
}

enum class EPlanningView { Ghost, Wireframe, Footprint };

bool CheckPlanningProjection(UWorld& World, const FTransform& Pose, EPlanningView Mode)
{
    auto* View = PlanningProjection(World, Pose);
    const auto* Settings = UFGFactorySettings::Get();
    if (!View || !Settings) return false;
    const TInlineComponentArray<UStaticMeshComponent*> Meshes(View);
    int32 Inputs = 0, Outputs = 0, Flow = 0, Wireframe = 0, Ghost = 0;
    for (const auto* Mesh : Meshes)
    {
        if (!Mesh->IsRegistered() || !Mesh->IsVisible()) continue;
        const auto* Material = Mesh->GetMaterial(0);
        if (Mesh->ComponentHasTag(TEXT("ShadowArchitect.ConveyorPort")))
        {
            Inputs += Material && Material == Settings->mDefaultInputConnectionMaterial.Get();
            Outputs += Material && Material == Settings->mDefaultOutputConnectionMaterial.Get();
        }
        else if (Mesh->ComponentHasTag(TEXT("ShadowArchitect.ConveyorFlow")))
            Flow += IsValid(Material) && IsValid(Mesh->GetStaticMesh());
        else
        {
            const FString MaterialName = GetNameSafe(Material);
            Wireframe += MaterialName.Contains(TEXT("ShadowWireframe")) || MaterialName.Contains(TEXT("ShadowBoxEdges"));
            Ghost += MaterialName == TEXT("Hologram_Blue_Inst");
        }
    }
    UE_LOG(LogSaveCheckPlanningMode, Display, TEXT("wireframe=%d ghost=%d stock_input_material=%s input_meshes=%d stock_output_material=%s output_meshes=%d flow_arrows=%d"),
        Wireframe, Ghost, *GetNameSafe(Settings->mDefaultInputConnectionMaterial.Get()), Inputs,
        *GetNameSafe(Settings->mDefaultOutputConnectionMaterial.Get()), Outputs, Flow);
    const bool bView = Mode == EPlanningView::Wireframe ? Wireframe > 0
        : Mode == EPlanningView::Footprint ? Ghost == 1 : Ghost > 1;
    return bView && Inputs == 2 && Outputs == 6 && Flow >= 2
        && Settings->mDefaultInputConnectionMaterial != Settings->mDefaultOutputConnectionMaterial;
}

int32 CountPlanningRefusals(UWorld& World)
{
    TArray<FChatMessageStruct> Messages;
    if (auto* Chat = AFGChatManager::Get(&World)) Chat->GetReceivedChatMessages(Messages);
    return Algo::CountIf(Messages, [](const FChatMessageStruct& Message)
    {
        const FString Source = Message.MessageText.BuildSourceString();
        return Source == UnsupportedPlanningText;
    });
}

struct FPlanningModeCheck
{
    enum class EStep { Ready, OneOff, Enable, DeleteSeed, Lift, Splitter, Storage, Blueprint, Ghost, Wireframe, Disable, Footprint,
        NativeFoundation, Rebind, OldKey, NewOn, NewOff };

    FString Frames;
    bool bRestart = false;
    FInterceptionCheck Fixture;
    EStep Step = EStep::Ready;
    int32 Age = 0;
    int32 Wait = 0;
    int32 PreviousRefusals = 0;
    int32 PreviousPlans = 0;
    FTransform Pose;
    FStock Before, Cost, DepotBefore;
    TSet<FString> ObjectsBefore;
    TSubclassOf<UFGRecipe> StorageRecipe;
    TSubclassOf<UFGRecipe> LiftRecipe;
    TSubclassOf<UFGRecipe> SplitterRecipe;

    bool Finish(bool bPass, const TCHAR* Reason) const
    {
        UE_LOG(LogSaveCheckPlanningMode, Display, TEXT("pass=%d restart=%d step=%d result=%s"), bPass, bRestart, int32(Step), Reason);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    bool Next(EStep NewStep) { Step = NewStep; Age = 0; return true; }

    static bool MappingIs(APlayerController& Player, const FKey& Key)
    {
        FKey Actual;
        TArray<FKey> Modifiers;
        return UFGInputLibrary::GetCurrentMappingForAction(&Player, PlanningMapping, Actual, Modifiers)
            && Actual == Key && Modifiers.IsEmpty();
    }

    static bool CheckHud(bool bEnabled)
    {
        const FString Text = PlanningIndicator();
        UE_LOG(LogSaveCheckPlanningMode, Display, TEXT("hud_expected=%d hud_text=%s"), bEnabled, *Text);
        return bEnabled == !Text.IsEmpty();
    }

    void Send(APlayerController& Player, const FKey& Key, int32 FirstAge, bool bCtrlShift = false) const
    {
        if (Age == FirstAge)
        {
            if (bCtrlShift)
            {
                Fixture.Key(Player, EKeys::LeftControl, IE_Pressed);
                Fixture.Key(Player, EKeys::LeftShift, IE_Pressed);
            }
            Fixture.Key(Player, Key, IE_Pressed);
        }
        if (Age == FirstAge + 1)
        {
            Fixture.Key(Player, Key, IE_Released);
            if (bCtrlShift)
            {
                Fixture.Key(Player, EKeys::LeftShift, IE_Released);
                Fixture.Key(Player, EKeys::LeftControl, IE_Released);
            }
        }
    }

    bool CheckFrame(const TCHAR* Name) const
    {
        const FString Path = FPaths::Combine(Frames, FString(Name) + TEXT(".png"));
        if (Age == 7) FScreenshotRequest::RequestScreenshot(Path, true, false);
        return Age > 7 && IFileManager::Get().FileSize(*Path) > 0;
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        if (++Age > 140) return Finish(false, TEXT("step timeout"));
        if (Step == EStep::Ready)
        {
            if (Age < 35 || !MappingIs(Player, bRestart ? EKeys::F2 : EKeys::F8)) return true;
            if (!CheckHud(false)) return Finish(false, TEXT("mode must start disabled"));
            if (bRestart) return Next(EStep::OldKey);
            Fixture.Target = TEXT("blueprint");
            if (!Fixture.Prepare(World, Player, Character, false)) return Finish(false, TEXT("world fixture"));
            StorageRecipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_StorageContainerMk1.Recipe_StorageContainerMk1_C"));
            LiftRecipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_ConveyorLiftMk1.Recipe_ConveyorLiftMk1_C"));
            SplitterRecipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_ConveyorAttachmentSplitter.Recipe_ConveyorAttachmentSplitter_C"));
            if (!StorageRecipe || !LiftRecipe || !SplitterRecipe || !IFileManager::Get().MakeDirectory(*Frames, true))
                return Finish(false, TEXT("storage, lift or splitter recipe or frames directory"));
            AFGRecipeManager::Get(&World)->AddAvailableRecipe(StorageRecipe);
            AFGRecipeManager::Get(&World)->AddAvailableRecipe(LiftRecipe);
            AFGRecipeManager::Get(&World)->AddAvailableRecipe(SplitterRecipe);
            return Next(EStep::OneOff);
        }
        if (Step == EStep::Enable || Step == EStep::Disable || Step == EStep::OldKey || Step == EStep::NewOn || Step == EStep::NewOff)
        {
            const bool bNewKey = Step == EStep::NewOn || Step == EStep::NewOff;
            Send(Player, bNewKey ? EKeys::F2 : EKeys::F8, 1);
            if (Age < 6) return true;
            if (!CheckHud(Step == EStep::Enable || Step == EStep::NewOn)) return Finish(false, TEXT("keyboard toggle"));
            if (Step == EStep::OldKey) return Next(EStep::NewOn);
            if (Step == EStep::NewOn) return Next(EStep::NewOff);
            if (Step == EStep::NewOff) return Finish(true, TEXT("restart mapping and indicator"));
            if (!CheckPlanningProjection(World, Pose, Step == EStep::Disable ? EPlanningView::Wireframe : EPlanningView::Ghost))
                return Finish(false, TEXT("view changed during toggle"));
            return Next(Step == EStep::Enable ? EStep::DeleteSeed : EStep::Footprint);
        }
        if (Step == EStep::DeleteSeed)
        {
            Send(Player, EKeys::K, 1, true);
            if (Age < 6) return true;
            if (PlanningProjection(World, Pose)) return Finish(false, TEXT("one-off plan still overlaps visual fixture"));
            return Next(EStep::Lift);
        }
        if (Step == EStep::Ghost || Step == EStep::Wireframe || Step == EStep::Footprint)
        {
            if (Step == EStep::Ghost && Age == 1)
            {
                Character.UnequipBuildGun();
                if (!Character.TeleportTo(Pose.GetLocation() + FVector(650, -920, 1680), FRotator::ZeroRotator))
                    return Finish(false, TEXT("frame pose"));
            }
            Player.SetControlRotation((Pose.GetLocation() + FVector(0, 0, 220) - Character.GetPawnViewLocation()).Rotation());
            const auto Mode = Step == EStep::Ghost ? EPlanningView::Ghost
                : Step == EStep::Wireframe ? EPlanningView::Wireframe : EPlanningView::Footprint;
            if (Mode != EPlanningView::Ghost) Send(Player, EKeys::G, 1, true);
            if (Age == 6 && (!CheckHud(Mode != EPlanningView::Footprint) || !CheckPlanningProjection(World, Pose, Mode)))
                return Finish(false, TEXT("conveyor indicators or view"));
            const TCHAR* Frame = Mode == EPlanningView::Ghost ? TEXT("Planning-Ghost")
                : Mode == EPlanningView::Wireframe ? TEXT("Planning-Wireframe") : TEXT("Planning-Footprint");
            if (!CheckFrame(Frame)) return true;
            if (Mode != EPlanningView::Footprint) return Next(Mode == EPlanningView::Ghost ? EStep::Wireframe : EStep::Disable);
            if (!Character.TeleportTo(Fixture.Origin + FVector(0, -1450, 550), FRotator::ZeroRotator))
                return Finish(false, TEXT("return to build pose"));
            return Next(EStep::NativeFoundation);
        }
        if (Step == EStep::Rebind)
        {
            FString UserDir;
            const auto* Branch = GConfig->FindBranch(FName(*GGameUserSettingsIni), GGameUserSettingsIni);
            auto* Settings = UFGGameUserSettings::GetFGGameUserSettings();
            if (!Settings || !FParse::Value(FCommandLine::Get(), TEXT("UserDir="), UserDir) || UserDir.IsEmpty()
                || !Branch || !FPaths::IsUnderDirectory(Branch->IniPath, FPaths::ProjectUserDir()))
                return Finish(false, TEXT("write test requires separate UserDir"));
            UFGInputLibrary::RebindEnhancedKeyMapping(&Player, PlanningMapping, EKeys::F2, {});
            Settings->SaveSettings();
            UE_LOG(LogSaveCheckPlanningMode, Display, TEXT("rebind_api=1 old=F8 new=F2"));
            return Finish(MappingIs(Player, EKeys::F2), TEXT("saved mapping"));
        }

        const bool bBlueprint = Step == EStep::Blueprint || Step == EStep::OneOff;
        const bool bBlocked = Step == EStep::Lift || Step == EStep::Storage;
        const bool bNative = Step == EStep::NativeFoundation;
        auto Recipe = Fixture.Recipe;
        if (Step == EStep::Lift) Recipe = LiftRecipe;
        if (Step == EStep::Splitter) Recipe = SplitterRecipe;
        if (Step == EStep::Storage) Recipe = StorageRecipe;
        const FVector Aim = Fixture.Origin + FVector(Step == EStep::Blueprint ? 800 : 0, 0, 50);
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        if (Age == 1)
        {
            if (bBlueprint) Character.HotKeyBlueprint(Fixture.Blueprint);
            else Character.HotKeyRecipe(Recipe);
            return true;
        }
        if (Age < 12) return true;
        auto& Inventory = *Character.GetInventory();
        auto* Depot = AFGCentralStorageSubsystem::Get(&World);
        TArray<FRoofStackPlan> Plans;
        if (Age == 12)
        {
            auto* Gun = Character.GetBuildGun();
            auto* Build = Gun && Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
            auto* Preview = Build ? Build->GetHologram() : nullptr;
            if (!Preview || Preview->IsHidden() || (Cast<AFGBlueprintHologram>(Preview) != nullptr) != bBlueprint
                || (!bBlueprint && Preview->GetRecipe() != Recipe)) return Finish(false, TEXT("expected recipe preview"));
            Cost.Reset();
            DepotBefore.Reset();
            for (const auto& Item : Preview->GetCost(true))
                if (Item.ItemClass && Item.Amount > 0) Cost.FindOrAdd(Item.ItemClass) += Item.Amount;
            if (Cost.IsEmpty()) return Finish(false, TEXT("expected native cost"));
            for (const auto& Item : Cost)
            {
                const int32 Extra = Item.Value * 3 - Inventory.GetNumItems(Item.Key);
                if (Extra > 0 && Inventory.AddStack(FInventoryStack(Extra, Item.Key)) != Extra)
                    return Finish(false, TEXT("cannot stock fixture"));
                DepotBefore.Add(Item.Key, Depot ? Depot->GetNumItemsFromCentralStorage(Item.Key) : 0);
            }
            Before = InventoryStock(Inventory);
            ObjectsBefore = Fixture.BuildablePositions(World);
            if (!ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("plan records unavailable"));
            PreviousPlans = Plans.Num();
            PreviousRefusals = CountPlanningRefusals(World);
        }
        Send(Player, Step == EStep::OneOff ? EKeys::F7 : EKeys::LeftMouseButton, 16);
        if (Age < 30) return true;

        if (!ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("plan records unavailable"));
        const auto Added = Fixture.BuildablePositions(World).Difference(ObjectsBefore);
        const FStock After = InventoryStock(Inventory);
        bool bExpectedCost = true;
        for (const auto& Item : Cost)
        {
            const int32 InventoryDelta = After.FindRef(Item.Key) - Before.FindRef(Item.Key);
            const int32 DepotDelta = (Depot ? Depot->GetNumItemsFromCentralStorage(Item.Key) : 0) - DepotBefore.FindRef(Item.Key);
            bExpectedCost &= DepotDelta == 0 && InventoryDelta == (bNative ? -Item.Value : 0);
            UE_LOG(LogSaveCheckPlanningMode, Display, TEXT("step=%d item=%s price=%d inventory_delta=%d depot_delta=%d"),
                int32(Step), *GetNameSafe(Item.Key.Get()), Item.Value, InventoryDelta, DepotDelta);
        }
        const int32 PlansDelta = Plans.Num() - PreviousPlans;
        const int32 Refusals = CountPlanningRefusals(World) - PreviousRefusals;
        UE_LOG(LogSaveCheckPlanningMode, Display, TEXT("step=%d recipe=%s new_objects=%d plans_delta=%d refusal_delta=%d"),
            int32(Step), *GetNameSafe(Recipe.Get()), Added.Num(), PlansDelta, Refusals);
        if (!bExpectedCost || Added.Num() != (bNative ? 1 : 0) || PlansDelta != (bBlueprint || Step == EStep::Splitter ? 1 : 0)
            || (!bNative && !Before.OrderIndependentCompareEqual(After)) || (bBlocked && Refusals != 1))
            return Finish(false, TEXT("construction, placement or refusal outcome"));
        if (bBlueprint) Pose = Plans.Last().Anchor;
        switch (Step)
        {
        case EStep::OneOff: return Next(EStep::Enable);
        case EStep::Lift: return Next(EStep::Splitter);
        case EStep::Splitter: return Next(EStep::Storage);
        case EStep::Storage: return Next(EStep::Blueprint);
        case EStep::Blueprint: return Next(EStep::Ghost);
        default: return Next(EStep::Rebind);
        }
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                auto* Session = UFGSaveSession::Get(World);
                if (!Character || !Character->GetInventory() || !Player->PlayerInput || !Session) continue;
                if (Step == EStep::Ready && Age == 0) Session->SetAutoSaveEnabled(false);
                return TickWorld(*World, *Player, *Character);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};

struct FPlanningPipeCheck
{
    FString Frames;
    bool bSeed = false;
    int32 Age = 0;
    int32 Wait = 0;
    int32 PlansBefore = 0;
    FInterceptionCheck Fixture;
    FTransform Pose;
    static constexpr TCHAR BlueprintName[] = TEXT("SAQ_P02_Refinery");

    bool Finish(bool bPass, const TCHAR* Result) const
    {
        UE_LOG(LogSaveCheckPlanningPipe, Display, TEXT("pass=%d seed=%d result=%s"), bPass, bSeed, Result);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    bool Seed(UWorld& World, AFGCharacterPlayer& Character, AFGBlueprintSubsystem& Library, TSubclassOf<UFGRecipe> Recipe)
    {
        FString Path;
        if (!FParse::Value(FCommandLine::Get(), TEXT("FGBlueprintDir="), Path) || Path.IsEmpty()) return Finish(false, TEXT("explicit fixture library required"));
        Path = FPaths::ConvertRelativePathToFull(Path);
        const FString Actual = FPaths::ConvertRelativePathToFull(Library.GetSessionBlueprintPath());
        if (!FPaths::IsSamePath(Path, Actual) && !FPaths::IsUnderDirectory(Actual, Path))
            return Finish(false, TEXT("fixture library directory mismatch"));
        const FString BlueprintFile = Actual / (FString(BlueprintName) + TEXT(".sbp"));
        const FString ConfigFile = Actual / (FString(BlueprintName) + TEXT(".sbpcfg"));
        auto& Files = IFileManager::Get();
        if (Files.FileExists(*BlueprintFile) || Files.FileExists(*ConfigFile)) return Finish(false, TEXT("fixture already exists"));
        auto* Building = LoadClass<AFGBuildable>(nullptr, TEXT("/Game/FactoryGame/Buildable/Factory/OilRefinery/Build_OilRefinery.Build_OilRefinery_C"));
        const FTransform Origin(Character.GetActorLocation() + FVector(0, 0, 6200));
        auto* Refinery = Building ? Fixture.SpawnFixture(World, Building, Recipe, Origin) : nullptr;
        if (!Refinery) return Finish(false, TEXT("spawn refinery"));

        const TInlineComponentArray<UFGPipeConnectionComponentBase*> Ports(Refinery);
        int32 Inputs = 0, Outputs = 0;
        for (const auto* Port : Ports)
        {
            Inputs += Port->GetPipeConnectionType() == EPipeConnectionType::PCT_CONSUMER;
            Outputs += Port->GetPipeConnectionType() == EPipeConnectionType::PCT_PRODUCER;
        }
        UE_LOG(LogSaveCheckPlanningPipe, Display, TEXT("fixture_refinery_inputs=%d fixture_refinery_outputs=%d directory=%s"),
            Inputs, Outputs, *Actual);
        if (!Inputs || !Outputs) return Finish(false, TEXT("expected typed refinery pipe ports"));

        FBlueprintRecord Record;
        Record.BlueprintName = BlueprintName;
        Record.FilteredBlueprintName = BlueprintName;
        Library.AssignCategoryAndSubcategoryToBlueprintRecord(Record);
        const auto Header = Library.WriteBlueprintToArchive(Record, Origin, { Refinery }, FIntVector(4, 4, 4));
        const bool bWritten = Header.IsValid() && Library.WriteBlueprintToDisk(Record) && Library.WriteBlueprintConfigToDisk(Record)
            && Files.FileSize(*BlueprintFile) > 0 && Files.FileSize(*ConfigFile) > 0;
        return Finish(bWritten, TEXT("write refinery Blueprint fixture"));
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character, AFGBlueprintSubsystem& Library)
    {
        if (++Age > 130) return Finish(false, TEXT("step timeout"));
        if (Age < 35) return true;
        if (Age == 35)
        {
            const auto Recipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_OilRefinery.Recipe_OilRefinery_C"));
            if (!Recipe) return Finish(false, TEXT("refinery recipe"));
            if (bSeed) return Seed(World, Character, Library, Recipe);
            Fixture.Target = TEXT("blueprint");
            if (!FPlanningModeCheck::MappingIs(Player, EKeys::F8) || !Fixture.Prepare(World, Player, Character, false)
                || Fixture.Blueprint != BlueprintName || !IFileManager::Get().MakeDirectory(*Frames, true))
                return Finish(false, TEXT("fixture library, binding or frame directory"));
            AFGRecipeManager::Get(&World)->AddAvailableRecipe(Recipe);
            Library.RefreshBlueprintRecipeRequirements();
            TArray<FRoofStackPlan> Plans;
            if (!ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("plan records"));
            PlansBefore = Plans.Num();
        }
        if (Age < 70)
            Player.SetControlRotation((Fixture.Origin + FVector(0, 0, 50) - Character.GetPawnViewLocation()).Rotation());
        if (Age == 40) Fixture.Key(Player, EKeys::F8, IE_Pressed);
        if (Age == 41) Fixture.Key(Player, EKeys::F8, IE_Released);
        if (Age == 45) Character.HotKeyBlueprint(Fixture.Blueprint);
        if (Age == 60) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Pressed);
        if (Age == 61) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Released);
        if (Age == 70)
        {
            TArray<FRoofStackPlan> Plans;
            if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != PlansBefore + 1 || Plans.Last().Name != BlueprintName)
                return Finish(false, TEXT("refinery was not placed as a plan"));
            Pose = Plans.Last().Anchor;
            auto* Projection = PlanningProjection(World, Pose);
            const auto* Settings = UFGFactorySettings::Get();
            if (!Projection || !Settings) return Finish(false, TEXT("refinery projection or factory settings"));
            const TInlineComponentArray<UStaticMeshComponent*> Meshes(Projection);
            int32 Inputs = 0, Outputs = 0;
            for (const auto* Mesh : Meshes)
            {
                if (!Mesh->ComponentHasTag(TEXT("ShadowArchitect.PipePort")) || !Mesh->IsRegistered() || !Mesh->IsVisible()) continue;
                const auto* Material = Mesh->GetMaterial(0);
                Inputs += Material && Material == Settings->mDefaultInputConnectionMaterial.Get();
                Outputs += Material && Material == Settings->mDefaultOutputConnectionMaterial.Get();
            }
            UE_LOG(LogSaveCheckPlanningPipe, Display, TEXT("input_meshes=%d output_meshes=%d input_material=%s output_material=%s"),
                Inputs, Outputs, *GetNameSafe(Settings->mDefaultInputConnectionMaterial.Get()), *GetNameSafe(Settings->mDefaultOutputConnectionMaterial.Get()));
            if (Inputs == 0 || Outputs == 0 || Settings->mDefaultInputConnectionMaterial == Settings->mDefaultOutputConnectionMaterial)
                return Finish(false, TEXT("typed pipe materials"));
            Character.UnequipBuildGun();
            if (!Character.TeleportTo(Pose.GetLocation() + FVector(1850, -2400, 1440), FRotator::ZeroRotator))
                return Finish(false, TEXT("pipe frame pose"));
        }
        if (Age >= 70)
        {
            Player.SetControlRotation((Pose.GetLocation() + FVector(0, 0, 400) - Character.GetPawnViewLocation()).Rotation());
            const FString Path = FPaths::Combine(Frames, TEXT("Planning-PipePorts.png"));
            if (Age == 75) FScreenshotRequest::RequestScreenshot(Path, true, false);
            if (Age > 75 && IFileManager::Get().FileSize(*Path) > 0) return Finish(true, TEXT("typed pipe materials"));
        }
        return true;
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                auto* Session = UFGSaveSession::Get(World);
                auto* Library = AFGBlueprintSubsystem::Get(World);
                if (!Character || !Character->GetInventory() || !Player->PlayerInput || !Session || !Library || World->GetNetMode() != NM_Standalone) continue;
                if (Age == 0) Session->SetAutoSaveEnabled(false);
                return TickWorld(*World, *Player, *Character, *Library);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};

struct FPlanningZoopCheck
{
    FInterceptionCheck Fixture;
    int32 Age = 0;
    int32 Wait = 0;
    int32 BasePlans = 0;
    FVector Aim;
    FTransform Anchor;
    FStock Stock;
    TSet<FString> Buildings;
    TArray<FTransform> Tiles;

    bool Finish(bool bPass, const TCHAR* Reason) const
    {
        UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("zoop=1 pass=%d result=%s"), bPass, Reason);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        if (++Age < 35) return true;
        TArray<FRoofStackPlan> Plans;
        if (Age == 35)
        {
            Fixture.Target = TEXT("foundation");
            if (!FPlanningModeCheck::MappingIs(Player, EKeys::F8) || !Fixture.Prepare(World, Player, Character, false)
                || !ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("fixture"));
            BasePlans = Plans.Num();
            Stock = InventoryStock(*Character.GetInventory());
            Buildings = Fixture.BuildablePositions(World);
            Aim = Fixture.Origin + FVector(0, 0, 50);
            Fixture.Key(Player, EKeys::F8, IE_Pressed);
        }
        if (Age == 36) Fixture.Key(Player, EKeys::F8, IE_Released);
        if (Age == 39) Character.HotKeyRecipe(Fixture.Recipe);
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        auto* Gun = Character.GetBuildGun();
        auto* Build = Gun && Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
        auto* Preview = Build ? Cast<AFGFoundationHologram>(Build->GetHologram()) : nullptr;
        if (Age == 50)
        {
            if (!Preview || Preview->IsHidden() || !Preview->SetActorLocation(Fixture.Origin + FVector(0, 0, 1400)))
                return Finish(false, TEXT("initial foundation preview"));
            Build->PrimaryFire_Implementation();
            Build->PrimaryFireRelease_Implementation();
        }
        if (Age == 55)
        {
            if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != BasePlans + 1) return Finish(false, TEXT("initial plan"));
            const auto Center = Plans.Last().Anchor.GetLocation();
            if (!Character.TeleportTo(Center + FVector(0, -1300, 0), FRotator::ZeroRotator))
                return Finish(false, TEXT("view facing side of plan"));
            Aim = Center + FVector(0, -399, 0);
        }
        if (Age == 64)
        {
            const auto* Hit = Gun ? Gun->GetHitResult().GetActor() : nullptr;
            if (!Preview || Preview->IsHidden() || !Hit || Hit->HasActorBegunPlay() || !Hit->HasAnyFlags(RF_Transient)
                || !FMath::IsNearlyEqual(Preview->GetActorLocation().Y - Aim.Y, -401.0, 1.0))
                return Finish(false, TEXT("foundation did not snap to projected neighbor"));
            TArray<TSubclassOf<UFGBuildGunModeDescriptor>> Modes;
            Preview->GetSupportedBuildModes(Modes);
            const auto* Zoop = Modes.FindByPredicate([](const auto& Mode)
                { return Mode && Mode->GetName().Contains(TEXT("Zoop")) && !Mode->GetName().Contains(TEXT("Vertical")); });
            if (!Zoop) return Finish(false, TEXT("missing Zoop mode"));
            Preview->SetBuildModeOverride(TSubclassOf<UFGHologramBuildModeDescriptor>(Zoop->Get()));
            UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("zoop foundation_snap=%d mode=%s active=%d"), 1,
                *GetNameSafe(Zoop->Get()), Preview->IsInZoopBuildMode());
            if (!Preview->IsInZoopBuildMode()) return Finish(false, TEXT("native Zoop mode unavailable"));
        }
        if (Age == 67) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Pressed);
        if (Age == 68) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Released);
        if (Age == 73)
        {
            if (!Preview || !ReadRoofStackPlans(World, Plans) || Plans.Num() != BasePlans + 1)
                return Finish(false, TEXT("first Zoop click must only set the anchor"));
            Anchor = Preview->GetActorTransform();
            Preview->SetZoopAmount(FIntVector(2, 0, 0));
            Preview->RegenerateZoopInstances();
            Tiles = Preview->GetZoopInstanceTransforms();
            UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("zoop native_tiles=%d anchor=%s"), Tiles.Num(), *Anchor.ToString());
            for (const auto& Tile : Tiles) UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("zoop native_tile=%s"), *Tile.ToString());
            if (Tiles.Num() < 2) return Finish(false, TEXT("native Zoop preview did not expand"));
            Build->PrimaryFire_Implementation();
            Build->PrimaryFireRelease_Implementation();
        }
        if (Age < 81) return true;
        if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != BasePlans + 2)
            return Finish(false, TEXT("final Zoop click must place one plan"));
        const auto& Result = Plans.Last();
        UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("zoop planned_tiles=%d"), Result.Parts.Num());
        if (Result.Parts.Num() != 3 || !Result.Anchor.Equals(Anchor, 0.1)
            || !Stock.OrderIndependentCompareEqual(InventoryStock(*Character.GetInventory())))
            return Finish(false, TEXT("wrong Zoop size, anchor or inventory"));
        for (const auto& Tile : Tiles)
            if (!Result.Parts.ContainsByPredicate([&](const auto& Part) { return Part.Relative.GetLocation().Equals(Tile.GetLocation(), 0.1); }))
                return Finish(false, TEXT("captured tile differs from native preview"));
        const auto Actual = Fixture.BuildablePositions(World);
        return Finish(Buildings.Difference(Actual).IsEmpty() && Actual.Difference(Buildings).IsEmpty(), TEXT("native Zoop positions and unchanged world"));
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                if (Character && Character->GetInventory() && Player->PlayerInput) return TickWorld(*World, *Player, *Character);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};

struct FPipeFloorCheck
{
    enum class EStep { Ready, PlanFoundation, BuildHole, BuildTop, BuildBottom, Blueprint, Junction, BranchPipe };
    EStep Step = EStep::Ready;
    FInterceptionCheck Fixture;
    TSubclassOf<UFGRecipe> HoleRecipe, PipeRecipe, JunctionRecipe;
    TWeakObjectPtr<AFGBuildablePassthrough> Hole;
    TWeakObjectPtr<AFGBuildablePipeline> TopPipe;
    FString FrameDir;
    FString OutputSlot;
    bool bSeed = false;
    bool bWithoutHole = false;
    bool bDirect = false;
    bool bReload = false;
    bool bJunction = false;
    int32 Age = 0;
    int32 Wait = 0;
    int32 PlansBefore = 0;
    FStock InventoryBefore;
    TSet<FString> BuildingsBefore;
    FVector TargetAim;
    FGuid PlannedHole;
    FVector HoleLocation;
    FVector BranchAim;
    FVector BranchEnd;
    FGuid PlannedTee;
    static constexpr TCHAR BlueprintName[] = TEXT("SAQ_PipeFloor");
    static constexpr TCHAR ControlBlueprintName[] = TEXT("SAQ_PipeWithoutHole");

    bool Finish(bool bPass, const TCHAR* Reason) const
    {
        UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("pass=%d seed=%d without_hole=%d step=%d result=%s"),
            bPass, bSeed, bWithoutHole, int32(Step), Reason);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    bool Next(EStep NextStep)
    {
        Age = 0;
        Step = NextStep;
        return true;
    }

    static TArray<FString> SplineShapes(const AActor& View, const FTransform& Anchor)
    {
        TArray<FString> Shapes;
        const TInlineComponentArray<USplineMeshComponent*> Meshes(&View);
        for (const auto* Mesh : Meshes)
        {
            if (!Mesh->IsRegistered() || !Mesh->IsVisible() || !Mesh->GetStaticMesh()) continue;
            const auto Pose = Mesh->GetComponentTransform().GetRelativeTransform(Anchor);
            Shapes.Add(FString::Printf(TEXT("%s|%s|%s|%s|%s|%s"), *Mesh->GetStaticMesh()->GetPathName(),
                *Pose.ToString(), *Mesh->GetStartPosition().ToString(), *Mesh->GetEndPosition().ToString(),
                *Mesh->GetStartTangent().ToString(), *Mesh->GetEndTangent().ToString()));
        }
        Shapes.Sort();
        return Shapes;
    }

    static const AActor* FindPipeView(UWorld& World, const FRoofStackPlan& Plan)
    {
        if (Plan.Parts.Num() != 1 || !Plan.Parts[0].SourceClass.Contains(TEXT("FoundationPassthrough_Pipe")))
            return PlanningProjection(World, Plan.Anchor);
        auto* Class = FindObject<UClass>(nullptr, TEXT("/Script/ShadowArchitect.ShadowProjection"));
        for (TActorIterator<AActor> It(&World, Class); It; ++It)
        {
            if (!It->GetActorTransform().Equals(Plan.Anchor, 0.1)) continue;
            const TInlineComponentArray<UStaticMeshComponent*> Meshes(*It);
            if (Meshes.ContainsByPredicate([](const auto* Mesh)
                { return GetNameSafe(Mesh->GetStaticMesh()) == TEXT("SM_PipelineSupport_01"); })) return *It;
        }
        return nullptr;
    }

    FString Snapshot(UWorld& World, const TArray<FRoofStackPlan>& Plans) const
    {
        const int32 Count = bJunction ? 5 : bDirect ? 3 : 1;
        if (Plans.Num() < Count) return {};
        FString Result = FString::Printf(TEXT("%d\n"), Plans.Num());
        int32 Links = 0, UpperLinks = 0, Splines = 0, CapMeshes = 0, Tees = 0, Sockets = 0;
        for (int32 Index = Plans.Num() - Count; Index < Plans.Num(); ++Index)
        {
            const auto& Plan = Plans[Index];
            const auto* View = FindPipeView(World, Plan);
            if (!View || View->IsHidden()) return {};
            Result += Plan.Id.ToString() + TEXT("|") + Plan.Anchor.ToString() + TEXT("\n");
            const auto Shapes = SplineShapes(*View, Plan.Anchor);
            Splines += Shapes.Num();
            Result += FString::Join(Shapes, TEXT("\n")) + TEXT("\n");
            if (Plan.PipeBranchHost.IsValid())
            {
                const auto* Host = Plans.FindByPredicate([&](const auto& Entry) { return Entry.Id == Plan.PipeBranchHost; });
                const auto* HostView = Host ? FindPipeView(World, *Host) : nullptr;
                if (!HostView || Plan.PipeBranchExtent.IsNearlyZero()) return {};
                const auto Center = Host->Anchor.TransformPosition(Plan.PipeBranchCenter);
                const auto Extent = Host->Anchor.TransformVector(Plan.PipeBranchExtent);
                const auto Axis = Extent.GetSafeNormal();
                const TInlineComponentArray<USplineMeshComponent*> HostMeshes(HostView);
                for (const auto* Mesh : HostMeshes)
                    for (int32 Sample = 0; Sample <= 8; ++Sample)
                    {
                        const auto Point = FMath::CubicInterp(Mesh->GetStartPosition(), Mesh->GetStartTangent(),
                            Mesh->GetEndPosition(), Mesh->GetEndTangent(), Sample / 8.0);
                        const auto Relative = Mesh->GetComponentTransform().TransformPosition(Point) - Center;
                        if (FVector::CrossProduct(Relative, Axis).SizeSquared() < 1.0
                            && FMath::Abs(FVector::DotProduct(Relative, Axis)) < Extent.Size() - 0.1) return {};
                    }
                Result += Plan.PipeBranchHost.ToString() + TEXT("|") + Center.ToString() + TEXT("|") + Extent.ToString() + TEXT("\n");
                ++Tees;
            }
            for (const auto& Part : Plan.Parts)
            {
                for (const auto& Target : Part.PipeSocketTargets)
                {
                    const auto* SocketPlan = Plans.FindByPredicate([&](const auto& Entry) { return Entry.Id == Target; });
                    if (!SocketPlan || !SocketPlan->PipeBranchHost.IsValid()) return {};
                    Result += Target.ToString() + TEXT("\n");
                    ++Sockets;
                }
                for (const auto& Join : Part.PipeJoins)
                {
                    const auto* Target = Join.HolePlan.IsValid() ? Plans.FindByPredicate([&Join](const auto& Entry)
                        { return Entry.Id == Join.HolePlan; }) : &Plan;
                    if (!Target || !Target->Parts.IsValidIndex(Join.HolePart)
                        || !Target->Parts[Join.HolePart].SourceClass.Contains(TEXT("FoundationPassthrough_Pipe"))) return {};
                    const FTransform HolePose = Target->Parts[Join.HolePart].Relative * Target->Anchor;
                    const TInlineComponentArray<USplineMeshComponent*> Meshes(View);
                    const bool bAligned = Meshes.ContainsByPredicate([&](const auto* Mesh)
                    {
                        const auto AtSide = [&](const FVector& Position)
                        {
                            const FVector Local = HolePose.InverseTransformPosition(Mesh->GetComponentTransform().TransformPosition(Position));
                            return Local.SizeSquared2D() < 1.0 && FMath::Abs(Local.Z) < 100.0 && (Local.Z > 0) == Join.bUpper;
                        };
                        return AtSide(Mesh->GetStartPosition()) || AtSide(Mesh->GetEndPosition());
                    });
                    if (!bAligned) return {};
                    Result += FString::Printf(TEXT("%s|%d|%d\n"), *Target->Id.ToString(), Join.HolePart, Join.bUpper);
                    ++Links;
                    UpperLinks += Join.bUpper;
                }
            }
            const TInlineComponentArray<UStaticMeshComponent*> Meshes(View);
            for (const auto* Mesh : Meshes)
            {
                if (Mesh->ComponentHasTag(TEXT("ShadowArchitect.ProxyMesh"))) return {};
                if (!Mesh->IsA<USplineMeshComponent>() && GetNameSafe(Mesh->GetStaticMesh()) == TEXT("SM_Pipe")) return {};
                if (GetNameSafe(Mesh->GetStaticMesh()) == TEXT("SM_PipelineSupport_01"))
                {
                    ++CapMeshes;
                    Result += GetNameSafe(Mesh->GetStaticMesh()) + TEXT("|") + Mesh->GetComponentTransform().ToString() + TEXT("\n");
                }
            }
        }
        UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("reload=%d plans=%d splines=%d caps=%d links=%d upper=%d tee=%d sockets=%d"),
            bReload, Count, Splines, CapMeshes, Links, UpperLinks, Tees, Sockets);
        if (bJunction && (Tees != 1 || Sockets != 1)) return {};
        return Splines > 2 && (bWithoutHole ? Links == 0 : Links == 2 && UpperLinks == 1 && CapMeshes == 2) ? Result : FString();
    }

    bool Save(UWorld& World, const TArray<FRoofStackPlan>& Plans) const
    {
        const FString State = Snapshot(World, Plans);
        if (State.IsEmpty()) return Finish(false, TEXT("expected exact pipe meshes and two linked sides"));
        if (OutputSlot.IsEmpty()) return Finish(true, TEXT("pipe geometry and joints"));
        FString Existing;
        auto* Session = UFGSaveSession::Get(&World);
        const FString Path = FrameDir / TEXT("pipe-state.txt");
        if (!Session || !OutputSlot.StartsWith(TEXT("SAQ_PIPES_")) || IFileManager::Get().FileExists(*Path)
            || UFGSaveSystem::GetAbsolutePathForSaveGame(&World, OutputSlot, Existing)
            || !FFileHelper::SaveStringToFile(State, *Path, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
            return Finish(false, TEXT("new pipe test slot and snapshot required"));
        Session->SaveGame(OutputSlot, FOnSaveGameComplete::CreateLambda([](bool bOk, const FText& Error, void*)
        {
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("pass=%d save=%d error=%s"), bOk, bOk, *Error.ToString());
            FPlatformMisc::RequestExit(false);
        }), nullptr);
        return false;
    }

    void Mouse(APlayerController& Player, int32 PressAge) const
    {
        if (Age == PressAge) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Pressed);
        if (Age == PressAge + 1) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Released);
    }

    AFGBuildable* GetFixtureFoundation(UWorld& World) const
    {
        auto* Lightweights = AFGLightweightBuildableSubsystem::Get(&World);
        if (!Lightweights) return nullptr;
        for (const auto& Entry : Lightweights->GetAllLightweightBuildableInstances())
        {
            if (!Entry.Key || !Entry.Key->IsChildOf(AFGBuildableFoundation::StaticClass())) continue;
            const int32 Index = Entry.Value.IndexOfByPredicate([this](const auto& Data)
                { return Data.IsValid() && Data.Transform.GetLocation().Equals(Fixture.Origin, 1); });
            if (Index == INDEX_NONE) continue;
            FLightweightBuildableInstanceRef Ref;
            Ref.Initialize(Lightweights, Entry.Key, Index);
            return Ref.SpawnTemporaryBuildable();
        }
        return nullptr;
    }

    static bool WriteNamedBlueprint(AFGBlueprintSubsystem& Library, const FString& Path, const TCHAR* Name,
        const FTransform& Origin, const TArray<AFGBuildable*>& Buildables)
    {
        const FString BlueprintPath = Path / (FString(Name) + TEXT(".sbp"));
        const FString ConfigPath = Path / (FString(Name) + TEXT(".sbpcfg"));
        auto& Files = IFileManager::Get();
        if (Files.FileExists(*BlueprintPath) || Files.FileExists(*ConfigPath)) return false;
        FBlueprintRecord Record;
        Record.BlueprintName = Name;
        Record.FilteredBlueprintName = Name;
        Library.AssignCategoryAndSubcategoryToBlueprintRecord(Record);
        const auto Header = Library.WriteBlueprintToArchive(Record, Origin, Buildables, FIntVector(4, 4, 4));
        return Header.IsValid() && Library.WriteBlueprintToDisk(Record) && Library.WriteBlueprintConfigToDisk(Record)
            && Files.FileSize(*BlueprintPath) > 0 && Files.FileSize(*ConfigPath) > 0;
    }

    bool WriteBlueprints(UWorld& World, AFGBlueprintSubsystem& Library, AFGBuildablePipeline& BottomPipe) const
    {
        FString Path;
        if (!FParse::Value(FCommandLine::Get(), TEXT("FGBlueprintDir="), Path) || Path.IsEmpty()
            || !FPaths::IsSamePath(Path, Library.GetSessionBlueprintPath())) return false;
        auto* Foundation = GetFixtureFoundation(World);
        if (!IsValid(Foundation)) return false;
        const FTransform Anchor(Fixture.Origin - FVector(0, 0, 1000));
        return WriteNamedBlueprint(Library, Path, BlueprintName, Anchor, { Foundation, Hole.Get(), TopPipe.Get(), &BottomPipe })
            && WriteNamedBlueprint(Library, Path, ControlBlueprintName, Anchor, { Foundation, TopPipe.Get(), &BottomPipe });
    }

    bool PrepareTarget(UWorld& World, AFGCharacterPlayer& Character, bool bBelow)
    {
        const auto Products = UFGRecipe::GetProducts(JunctionRecipe);
        if (Products.Num() != 1) return false;
        const auto Class = UFGBuildingDescriptor::GetBuildableClass(Products[0].ItemClass.Get());
        const FVector JunctionPosition = Fixture.Origin + FVector(1080, 0, bBelow ? -940 : 260);
        const auto* Junction = Class ? Fixture.SpawnFixture(World, Class, JunctionRecipe, FTransform(JunctionPosition)) : nullptr;
        if (!Junction || !Character.TeleportTo(Fixture.Origin + FVector(430, -1030, bBelow ? -660 : 550), FRotator::ZeroRotator))
            return false;
        const TInlineComponentArray<UFGPipeConnectionComponentBase*> Ports(Junction);
        const auto* const* Target = Ports.FindByPredicate([](const auto* Port)
            { return Port->GetConnectorNormal().X < -0.9 && Port->GetPipeConnectionType() == EPipeConnectionType::PCT_ANY; });
        if (!Target) return false;
        TargetAim = (*Target)->GetConnectorLocation() - (*Target)->GetConnectorNormal() * 8;
        return true;
    }

    bool TickBlueprint(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        const TCHAR* Name = bWithoutHole ? ControlBlueprintName : BlueprintName;
        const auto Aim = Fixture.Origin + FVector(0, 0, 50);
        if (Age < 32) Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        if (Age == 1) Fixture.Key(Player, EKeys::F8, IE_Pressed);
        if (Age == 2) Fixture.Key(Player, EKeys::F8, IE_Released);
        if (Age == 5)
        {
            InventoryBefore = InventoryStock(*Character.GetInventory());
            BuildingsBefore = Fixture.BuildablePositions(World);
            Character.HotKeyBlueprint(Name);
        }
        if (Age == 19)
        {
            auto* Gun = Character.GetBuildGun();
            auto* Preview = Gun ? RoofStackPreview(*Gun) : nullptr;
            if (!Preview || Preview->IsHidden() || Preview->mBuildableToNewRoot.IsEmpty())
                return Finish(false, TEXT("expected visible native Blueprint preview"));
            if (!bWithoutHole)
            {
                for (const auto& Pair : Preview->mBuildableToNewRoot)
                {
                    if (!Cast<AFGBuildablePassthrough>(Pair.Key.Get())) continue;
                    const auto* Root = Pair.Value.Get();
                    TArray<USceneComponent*> Children;
                    if (Root) Root->GetChildrenComponents(true, Children);
                    UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("hole_root_registered=%d hole_child_components=%d"),
                        Root && Root->IsRegistered(), Children.Num());
                }
                FScreenshotRequest::RequestScreenshot(FrameDir / TEXT("Blueprint-PipeFloor-NativePreview.png"), true, false);
            }
        }
        Mouse(Player, 20);
        if (Age < 32) return true;
        TArray<FRoofStackPlan> Plans;
        const auto Buildings = Fixture.BuildablePositions(World);
        if (!ReadRoofStackPlans(World, Plans)
            || !InventoryBefore.OrderIndependentCompareEqual(InventoryStock(*Character.GetInventory()))
            || !Buildings.Difference(BuildingsBefore).IsEmpty() || !BuildingsBefore.Difference(Buildings).IsEmpty())
            return Finish(false, TEXT("Blueprint plan changed the real world or inventory"));
        if (Plans.Num() != PlansBefore + 1 || Plans.Last().Name != Name)
            return Finish(false, TEXT("expected one Blueprint plan"));
        const auto& Plan = Plans.Last();
        const auto* View = PlanningProjection(World, Plan.Anchor);
        if (!View || View->IsHidden() || Plan.Parts.Num() != (bWithoutHole ? 3 : 4))
            return Finish(false, TEXT("expected complete visible Blueprint plan"));
        if (Age == 32)
        {
            for (const auto& Part : Plan.Parts)
                UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("class=%s bounds=%s"), *Part.SourceClass, *Part.Bounds.ToString());
            const TInlineComponentArray<UStaticMeshComponent*> Components(View);
            for (const auto* Mesh : Components)
                UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("mesh=%s proxy=%d spline=%d pipe_port=%d pos=%s"),
                    *GetNameSafe(Mesh->GetStaticMesh()), Mesh->ComponentHasTag(TEXT("ShadowArchitect.ProxyMesh")), Mesh->IsA<USplineMeshComponent>(),
                    Mesh->ComponentHasTag(TEXT("ShadowArchitect.PipePort")), *Mesh->GetComponentLocation().ToString());
            if (!Character.UnequipBuildGun() || !Character.TeleportTo(Plan.Anchor.GetLocation() + FVector(2400, -1750, 1580), FRotator::ZeroRotator))
                return Finish(false, TEXT("camera for Blueprint projection"));
        }
        Player.SetControlRotation((Plan.Anchor.GetLocation() + FVector(450, 0, 950) - Character.GetPawnViewLocation()).Rotation());
        const FString Frame = FrameDir / TEXT("Blueprint-Pipe-Ghost.png");
        if (Age == 38) FScreenshotRequest::RequestScreenshot(Frame, true, false);
        if (Age < 44) return true;
        if (IFileManager::Get().FileSize(*Frame) <= 0) return Finish(false, TEXT("Blueprint projection frame"));
        return Save(World, Plans);
    }

    bool TickJunction(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        if (Age == 1)
        {
            if (!Character.TeleportTo(Fixture.Origin + FVector(400, -1500, 650), FRotator::ZeroRotator))
                return Finish(false, TEXT("junction test camera"));
            const auto Recipe = LoadClass<UFGRecipe>(nullptr,
                TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_PipelineJunction_T.Recipe_PipelineJunction_T_C"));
            if (!Recipe) return Finish(false, TEXT("tee recipe"));
            AFGRecipeManager::Get(&World)->AddAvailableRecipe(Recipe);
            Character.HotKeyRecipe(Recipe);
        }
        Player.SetControlRotation((Fixture.Origin + FVector(690, 0, 250) - Character.GetPawnViewLocation()).Rotation());
        if (Age == 12) Fixture.Key(Player, EKeys::LeftControl, IE_Pressed);
        if (Age == 26) Fixture.Key(Player, EKeys::LeftControl, IE_Released);
        if (Age == 19)
        {
            InventoryBefore = InventoryStock(*Character.GetInventory());
            BuildingsBefore = Fixture.BuildablePositions(World);
            auto* Gun = Character.GetBuildGun();
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("tee aim hit=%s"), Gun ? *GetNameSafe(Gun->GetHitResult().GetActor()) : TEXT("none"));
        }
        Mouse(Player, 20);
        if (Age < 28) return true;
        TArray<FRoofStackPlan> Plans;
        const auto Buildings = Fixture.BuildablePositions(World);
        if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != PlansBefore + 4
            || !InventoryBefore.OrderIndependentCompareEqual(InventoryStock(*Character.GetInventory()))
            || !Buildings.Difference(BuildingsBefore).IsEmpty() || !BuildingsBefore.Difference(Buildings).IsEmpty())
            return Finish(false, TEXT("planned tee did not land on the pipe"));
        const auto& Plan = Plans.Last();
        const auto* View = PlanningProjection(World, Plan.Anchor);
        if (!View || Plan.Parts.Num() != 1 || !Plan.Parts[0].SourceClass.Contains(TEXT("Junction")))
            return Finish(false, TEXT("tee geometry"));
        PlannedTee = Plan.Id;
        const TInlineComponentArray<UStaticMeshComponent*> Meshes(View);
        const auto* const* FreePort = Meshes.FindByPredicate([](const auto* Mesh)
            { return Mesh->ComponentHasTag(TEXT("ShadowArchitect.PipePort")); });
        if (!FreePort) return Finish(false, TEXT("tee branch outlet"));
        BranchAim = (*FreePort)->GetComponentLocation();
        const FVector Direction = (*FreePort)->GetForwardVector();
        const auto Products = UFGRecipe::GetProducts(JunctionRecipe);
        const auto Class = Products.Num() == 1 ? UFGBuildingDescriptor::GetBuildableClass(Products[0].ItemClass.Get()) : nullptr;
        const auto* Target = Class ? Fixture.SpawnFixture(World, Class, JunctionRecipe, FTransform(Direction.Rotation(), BranchAim + Direction * 1000)) : nullptr;
        if (!Target) return Finish(false, TEXT("branch destination fixture"));
        const TInlineComponentArray<UFGPipeConnectionComponentBase*> Ports(Target);
        const auto* const* Port = Ports.FindByPredicate([&](const auto* Component)
            { return FVector::DotProduct(Component->GetConnectorNormal(), Direction) < -0.99; });
        if (!Port) return Finish(false, TEXT("branch destination port"));
        BranchEnd = (*Port)->GetConnectorLocation() + Direction * 8;
        FVector Across = FVector::CrossProduct(Direction, FVector::UpVector).GetSafeNormal();
        if (Across.IsNearlyZero()) Across = FVector::YAxisVector;
        if (!Character.TeleportTo(BranchAim + Direction * 400 + Across * 800 + FVector(0, 0, 200), FRotator::ZeroRotator))
            return Finish(false, TEXT("branch camera"));
        UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("tee planned=1 free_outlet=%s"), *BranchAim.ToString());
        return Next(EStep::BranchPipe);
    }

    bool TickBranchPipe(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        if (Age == 1)
        {
            InventoryBefore = InventoryStock(*Character.GetInventory());
            BuildingsBefore = Fixture.BuildablePositions(World);
            Character.HotKeyRecipe(PipeRecipe);
        }
        const FVector Aim = Age < 22 ? BranchAim : BranchEnd;
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        if (Age == 14 || Age == 24 || Age == 33)
        {
            auto* Gun = Character.GetBuildGun();
            const auto* Hit = Gun ? Gun->GetHitResult().GetActor() : nullptr;
            auto* Build = Gun ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
            auto* Pipe = Build ? Cast<AFGPipelineHologram>(Build->GetHologram()) : nullptr;
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("branch aim age=%d hit=%s spline_step=%d snapped=%d,%d"),
                Age, *GetNameSafe(Hit), Pipe ? int32(Pipe->GetCurrentBuildStep()) : INDEX_NONE,
                Pipe && Pipe->IsConnectionSnapped(false), Pipe && Pipe->IsConnectionSnapped(true));
            if (Age == 14 && (!Pipe || !Hit || Hit->HasActorBegunPlay() || !Hit->HasAnyFlags(RF_Transient)))
                return Finish(false, TEXT("branch pipe must aim at planned tee"));
        }
        Mouse(Player, 15);
        Mouse(Player, 34);
        if (Age < 47) return true;
        TArray<FRoofStackPlan> Plans;
        const auto Buildings = Fixture.BuildablePositions(World);
        const bool bRead = ReadRoofStackPlans(World, Plans);
        const bool bSocket = bRead && !Plans.IsEmpty() && !Plans.Last().Parts.IsEmpty()
            && Plans.Last().Parts[0].PipeSocketTargets.Contains(PlannedTee);
        const bool bSameStock = InventoryBefore.OrderIndependentCompareEqual(InventoryStock(*Character.GetInventory()));
        const bool bSameBuildings = Buildings.Difference(BuildingsBefore).IsEmpty() && BuildingsBefore.Difference(Buildings).IsEmpty();
        UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("branch plans=%d read=%d socket=%d same_stock=%d same_buildings=%d"),
            Plans.Num() - PlansBefore, bRead, bSocket, bSameStock, bSameBuildings);
        if (!bRead || Plans.Num() != PlansBefore + 5 || !bSocket || !bSameStock || !bSameBuildings)
            return Finish(false, TEXT("planned pipe must retain the tee outlet and leave the world unchanged"));
        return Save(World, Plans);
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character, AFGBlueprintSubsystem& Library)
    {
        ++Age;
        auto& Inventory = *Character.GetInventory();
        if (Step == EStep::Ready)
        {
            if (Age < 35) return true;
            if (bReload)
            {
                TArray<FRoofStackPlan> Plans;
                FString Expected;
                const bool bMatches = ReadRoofStackPlans(World, Plans)
                    && FFileHelper::LoadFileToString(Expected, *(FrameDir / TEXT("pipe-state.txt")))
                    && !Expected.IsEmpty() && Snapshot(World, Plans) == Expected;
                return Finish(bMatches, TEXT("reloaded pipe geometry and joints"));
            }
            Fixture.Target = TEXT("foundation");
            HoleRecipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Buildable/Factory/FoundationPassthrough/Recipe_FoundationPassthrough_Pipe.Recipe_FoundationPassthrough_Pipe_C"));
            PipeRecipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_Pipeline.Recipe_Pipeline_C"));
            JunctionRecipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_PipelineJunction_Cross.Recipe_PipelineJunction_Cross_C"));
            if (!HoleRecipe || !PipeRecipe || !JunctionRecipe || !FPlanningModeCheck::MappingIs(Player, EKeys::F8)
                || !Fixture.Prepare(World, Player, Character, false)) return Finish(false, TEXT("fixture, recipes or F8"));
            for (const auto Recipe : { HoleRecipe, PipeRecipe, JunctionRecipe })
            {
                AFGRecipeManager::Get(&World)->AddAvailableRecipe(Recipe);
                if (bSeed)
                    for (const auto& Item : UFGRecipe::GetIngredients(&World, Recipe))
                        if (Inventory.GetNumItems(Item.ItemClass) < 50) Inventory.AddStack(FInventoryStack(50, Item.ItemClass));
            }
            TArray<FRoofStackPlan> Plans;
            if (!ReadRoofStackPlans(World, Plans) || !IFileManager::Get().MakeDirectory(*FrameDir, true))
                return Finish(false, TEXT("plans or frames directory"));
            PlansBefore = Plans.Num();
            if (!bSeed && !bDirect)
            {
                Library.RefreshBlueprintRecipeRequirements();
                return Next(EStep::Blueprint);
            }
            return Next(bDirect ? EStep::PlanFoundation : EStep::BuildHole);
        }
        if (Step == EStep::Blueprint) return TickBlueprint(World, Player, Character);
        if (Step == EStep::Junction) return TickJunction(World, Player, Character);
        if (Step == EStep::BranchPipe) return TickBranchPipe(World, Player, Character);
        if (Step == EStep::PlanFoundation)
        {
            const auto Aim = Fixture.Origin + FVector(0, 0, 50);
            Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
            if (Age == 1) Fixture.Key(Player, EKeys::F8, IE_Pressed);
            if (Age == 2) Fixture.Key(Player, EKeys::F8, IE_Released);
            if (Age == 4) Character.HotKeyRecipe(Fixture.Recipe);
            if (Age == 15)
            {
                auto* Gun = Character.GetBuildGun();
                auto* Build = Gun ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
                auto* Hologram = Build ? Cast<AFGFoundationHologram>(Build->GetHologram()) : nullptr;
                if (!Hologram || Hologram->IsHidden() || !Hologram->SetActorLocation(Fixture.Origin + FVector(0, 0, 1400)))
                    return Finish(false, TEXT("elevated foundation preview"));
                Build->PrimaryFire_Implementation();
                Build->PrimaryFireRelease_Implementation();
            }
            if (Age < 22) return true;
            TArray<FRoofStackPlan> Plans;
            if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != PlansBefore + 1
                || !Plans.Last().Anchor.GetLocation().Equals(Fixture.Origin + FVector(0, 0, 1400), 0.1))
                return Finish(false, TEXT("elevated foundation plan"));
            Fixture.Origin = Plans.Last().Anchor.GetLocation();
            ++PlansBefore;
            if (!Character.TeleportTo(Fixture.Origin + FVector(0, -1450, 550), FRotator::ZeroRotator))
                return Finish(false, TEXT("camera above projected foundation"));
            return Next(EStep::BuildHole);
        }

        const bool bPipe = Step == EStep::BuildTop || Step == EStep::BuildBottom;
        const bool bBelow = Step == EStep::BuildBottom;
        const bool bCancelFirst = bDirect && Step == EStep::BuildTop;
        const int32 RetryOffset = bCancelFirst ? 15 : 0;
        if (Age == 3 && bPipe && !PrepareTarget(World, Character, bBelow))
            return Finish(false, TEXT("junction and camera setup"));
        const auto Recipe = bPipe ? PipeRecipe : HoleRecipe;
        FVector Aim = Fixture.Origin + FVector(0, 0, 50);
        if (bPipe)
        {
            const FVector HoleAim = HoleLocation + FVector(32, 0, (bBelow ? -1 : 1) * 53);
            Aim = (Age < 23 + RetryOffset) != bBelow ? HoleAim : TargetAim;
        }
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        auto* Gun = Character.GetBuildGun();
        auto* Build = Gun && Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
        auto* Preview = Build ? Build->GetHologram() : nullptr;
        if (Age == 4 && (!Preview || Preview->GetRecipe() != Recipe)) Character.HotKeyRecipe(Recipe);
        auto* Pipe = Cast<AFGPipelineHologram>(Preview);
        if (Age == 14 || (Age == 33 + RetryOffset && bPipe))
        {
            if (!Preview || Preview->IsHidden() || Preview->GetRecipe() != Recipe)
            {
                UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("gun=%d hologram=%s hidden=%d hit=%s aim=%s"), Gun && Gun->IsEquipped(),
                    *GetNameSafe(Preview), Preview && Preview->IsHidden(), Gun ? *GetNameSafe(Gun->GetHitResult().GetActor()) : TEXT("none"), *Aim.ToString());
                return Finish(false, TEXT("expected visible recipe preview"));
            }
            TArray<TSubclassOf<UFGConstructDisqualifier>> Reasons;
            Preview->GetConstructDisqualifiers(Reasons);
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("step=%d age=%d preview=%s can_step=%d spline_step=%d snapped=%d,%d hit=%s"),
                int32(Step), Age, *GetNameSafe(Preview->GetClass()), Preview->CanTakeNextBuildStep(),
                Pipe ? static_cast<int32>(Pipe->GetCurrentBuildStep()) : INDEX_NONE,
                Pipe && Pipe->IsConnectionSnapped(false), Pipe && Pipe->IsConnectionSnapped(true), *GetNameSafe(Gun->GetHitResult().GetActor()));
            for (const auto& Reason : Reasons) UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("disqualifier=%s"), *GetNameSafe(Reason.Get()));
            if (bDirect && !bPipe)
            {
                const auto* Surface = Cast<AFGBuildableFoundation>(Gun->GetHitResult().GetActor());
                if (!Surface || Surface->HasActorBegunPlay() || !Surface->HasAnyFlags(RF_Transient))
                    return Finish(false, TEXT("hole did not aim at the projected foundation"));
            }
            if (bDirect && bPipe && ((Age == 14) != bBelow))
            {
                const auto* HitHole = Cast<AFGBuildablePassthrough>(Gun->GetHitResult().GetActor());
                if (!HitHole || HitHole->HasActorBegunPlay() || !HitHole->HasAnyFlags(RF_Transient))
                    return Finish(false, TEXT("pipe did not aim at the projected hole"));
            }
            if (bDirect && Age == 14)
            {
                InventoryBefore = InventoryStock(Inventory);
                BuildingsBefore = Fixture.BuildablePositions(World);
            }
        }
        Mouse(Player, 15);
        if (bCancelFirst)
        {
            if (Age == 20) Fixture.Key(Player, EKeys::RightMouseButton, IE_Pressed);
            if (Age == 21) Fixture.Key(Player, EKeys::RightMouseButton, IE_Released);
            if (Age == 26)
            {
                TArray<FRoofStackPlan> Plans;
                if (!Pipe || Pipe->GetCurrentBuildStep() != ESplineHologramBuildStep::SHBS_FindStart
                    || !ReadRoofStackPlans(World, Plans) || Plans.Num() != PlansBefore + 1
                    || !InventoryBefore.OrderIndependentCompareEqual(InventoryStock(Inventory)))
                    return Finish(false, TEXT("right click did not cancel the first pipe point"));
                UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("cancelled_first_step=1 plan_delta=0"));
            }
            Mouse(Player, 15 + RetryOffset);
        }
        if (bPipe) Mouse(Player, 34 + RetryOffset);
        if (Age == 22 + RetryOffset && bPipe && (!Pipe || Pipe->GetCurrentBuildStep() == ESplineHologramBuildStep::SHBS_FindStart))
            return Finish(false, TEXT("native pipe did not take first point"));
        if (Age < (bPipe ? 47 + RetryOffset : 22)) return true;

        if (bDirect)
        {
            TArray<FRoofStackPlan> Plans;
            const auto Buildings = Fixture.BuildablePositions(World);
            const bool bUnchanged = ReadRoofStackPlans(World, Plans) && Plans.Num() == PlansBefore + (bBelow ? 3 : bPipe ? 2 : 1)
                && Buildings.Difference(BuildingsBefore).IsEmpty() && BuildingsBefore.Difference(Buildings).IsEmpty()
                && InventoryBefore.OrderIndependentCompareEqual(InventoryStock(Inventory));
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("planned_recipe=%s unchanged_world=%d plans=%d"),
                *GetNameSafe(Recipe.Get()), bUnchanged, Plans.Num());
            if (!bUnchanged) return Finish(false, TEXT("expected one plan and unchanged world or inventory"));
            if (!bPipe)
            {
                if (Plans.Last().Parts.Num() != 1 || !Plans.Last().Parts[0].SourceClass.Contains(TEXT("FoundationPassthrough_Pipe")))
                    return Finish(false, TEXT("wrong planned hole part"));
                PlannedHole = Plans.Last().Id;
                HoleLocation = Plans.Last().Anchor.GetLocation();
                return Next(EStep::BuildTop);
            }
            if (Plans.Last().Parts.IsEmpty() || Plans.Last().Parts[0].PipeJoins.Num() != 1
                || Plans.Last().Parts[0].PipeJoins[0].HolePlan != PlannedHole
                || Plans.Last().Parts[0].PipeJoins[0].bUpper == bBelow)
                return Finish(false, TEXT("planned pipe did not retain the expected side of the planned hole"));
            if (!bBelow) return Next(EStep::BuildBottom);
            Character.UnequipBuildGun();
            if (bJunction) return Next(EStep::Junction);
            return Save(World, Plans);
        }
        if (Step == EStep::BuildHole)
        {
            for (TActorIterator<AFGBuildablePassthrough> It(&World); It; ++It)
                if (FVector::DistSquared(It->GetActorLocation(), Fixture.Origin) < FMath::Square(250.0)) Hole = *It;
            if (!Hole.IsValid()) return Finish(false, TEXT("native hole not built"));
            HoleLocation = Hole->GetActorLocation();
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("native_hole=%s thickness=%.1f pos=%s"), *GetNameSafe(Hole->GetClass()),
                Hole->GetSnappedBuildingThickness(), *Hole->GetActorLocation().ToString());
            return Next(EStep::BuildTop);
        }
        for (TActorIterator<AFGBuildablePipeline> It(&World); It; ++It)
        {
            const auto Holes = It->GetSnappedPassthroughs();
            if (*It == TopPipe.Get() || !Holes.Contains(Hole.Get())) continue;
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("native_pipe_below=%d length_cm=%.1f attached_to_hole=1"), bBelow, It->GetLength());
            if (!bBelow)
            {
                TopPipe = *It;
                return Next(EStep::BuildBottom);
            }
            const auto* Top = Hole->GetTopSnappedConnection<UFGPipeConnectionComponentBase>();
            const auto* Bottom = Hole->GetBottomSnappedConnection<UFGPipeConnectionComponentBase>();
            const bool bLinked = Top && Bottom && Top->GetConnection() == Bottom && Bottom->GetConnection() == Top;
            UE_LOG(LogSaveCheckPipeFloor, Display, TEXT("top_attachment=%d bottom_attachment=%d reciprocal_pipe_link=%d"),
                Top != nullptr, Bottom != nullptr, bLinked);
            return Finish(WriteBlueprints(World, Library, **It), TEXT("native floor passage and Blueprint fixtures"));
        }
        return Finish(false, TEXT("native pipe did not retain the floor hole"));
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                auto* Session = UFGSaveSession::Get(World);
                auto* Library = AFGBlueprintSubsystem::Get(World);
                if (!Character || !Character->GetInventory() || !Player->PlayerInput || !Session || !Library) continue;
                if (Step == EStep::Ready && Age == 0) Session->SetAutoSaveEnabled(false);
                return TickWorld(*World, *Player, *Character, *Library);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};

struct FPlanningBlueprintCheck
{
    enum class EStep { Setup, First, Second, Third, Hidden, Native };
    EStep Step = EStep::Setup;
    int32 Age = 0;
    int32 Wait = 0;
    int32 BasePlans = 0;
    int32 RefusalsBefore = 0;
    TArray<FRoofStackPlan> Placed;
    FInterceptionCheck Fixture;
    FStock Cost, Before, DepotBefore;
    TSet<FString> BuildingsBefore;

    bool Finish(bool bPass, const TCHAR* Reason) const
    {
        UE_LOG(LogSaveCheckPlanningBlueprint, Display, TEXT("pass=%d step=%d result=%s"), bPass, int32(Step), Reason);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    static int32 PreviewRefusals(UWorld& World)
    {
        TArray<FChatMessageStruct> Messages;
        if (auto* Chat = AFGChatManager::Get(&World)) Chat->GetReceivedChatMessages(Messages);
        return Algo::CountIf(Messages, [](const FChatMessageStruct& Message)
        {
            return Message.MessageText.BuildSourceString() == TEXT("Aim the Blueprint preview at a surface before placing a plan.");
        });
    }

    static int32 DepotStock(AFGCentralStorageSubsystem* Depot, TSubclassOf<UFGItemDescriptor> Item)
    {
        return Depot ? Depot->GetNumItemsFromCentralStorage(Item) : 0;
    }

    bool SetStock(AFGBuildGun& Gun, UFGInventoryComponent& Inventory, AFGCentralStorageSubsystem* Depot)
    {
        auto* Preview = RoofStackPreview(Gun);
        if (!Preview || Preview->IsHidden() || Preview->IsDisabled()) return false;
        Cost.Reset();
        for (const auto& Item : Preview->GetCost(true))
            if (Item.ItemClass && Item.Amount > 0) Cost.FindOrAdd(Item.ItemClass) += Item.Amount;
        if (Cost.IsEmpty()) return false;
        if (Step == EStep::First)
        {
            for (const auto& Item : Cost)
            {
                if (DepotStock(Depot, Item.Key)) continue;
                const int32 Stock = Inventory.GetNumItems(Item.Key);
                if (Stock) Inventory.Remove(Item.Key, Stock);
                const int32 Remaining = Inventory.GetNumItems(Item.Key);
                UE_LOG(LogSaveCheckPlanningBlueprint, Display, TEXT("shortage=%s need=%d inventory=%d depot=0"),
                    *GetNameSafe(Item.Key.Get()), Item.Value, Remaining);
                return Remaining == 0;
            }
            return false;
        }
        if (Step == EStep::Native)
            for (const auto& Item : Cost)
            {
                const int32 Missing = Item.Value - Inventory.GetNumItems(Item.Key);
                if (Missing > 0 && Inventory.AddStack(FInventoryStack(Missing, Item.Key)) != Missing) return false;
            }
        return true;
    }

    bool CheckClick(UWorld& World, UFGInventoryComponent& Inventory, AFGCentralStorageSubsystem* Depot)
    {
        TArray<FRoofStackPlan> Plans;
        if (!ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("plan records unavailable"));
        for (const auto& Previous : Placed)
        {
            const auto* View = PlanningProjection(World, Previous.Anchor);
            if (!View || View->IsHidden() || !Plans.ContainsByPredicate([&Previous](const auto& Plan) { return Plan.Id == Previous.Id; }))
                return Finish(false, TEXT("previously placed plan missing or hidden"));
        }
        const bool bPlan = Step <= EStep::Third;
        const bool bNative = Step == EStep::Native;
        const int32 PlansDelta = Plans.Num() - BasePlans - Placed.Num();
        const FStock After = InventoryStock(Inventory);
        bool bPaid = true;
        for (const auto& Item : Cost)
        {
            const int32 Delta = After.FindRef(Item.Key) - Before.FindRef(Item.Key);
            const int32 DepotDelta = DepotStock(Depot, Item.Key) - DepotBefore.FindRef(Item.Key);
            bPaid &= DepotDelta == 0 && Delta == (bNative ? -Item.Value : 0);
            UE_LOG(LogSaveCheckPlanningBlueprint, Display, TEXT("step=%d item=%s price=%d inventory_delta=%d depot_delta=%d"),
                int32(Step), *GetNameSafe(Item.Key.Get()), Item.Value, Delta, DepotDelta);
        }
        const auto Positions = Fixture.BuildablePositions(World);
        const int32 Added = Positions.Difference(BuildingsBefore).Num();
        const int32 Removed = BuildingsBefore.Difference(Positions).Num();
        const int32 Refusals = PreviewRefusals(World) - RefusalsBefore;
        UE_LOG(LogSaveCheckPlanningBlueprint, Display,
            TEXT("step=%d plans_delta=%d added=%d removed=%d stock_same=%d refusals=%d"),
            int32(Step), PlansDelta, Added, Removed, Before.OrderIndependentCompareEqual(After), Refusals);
        if (PlansDelta != (bPlan ? 1 : 0) || Removed || Added != (bNative ? Placed.Last().Parts.Num() : 0)
            || !bPaid || (!bNative && !Before.OrderIndependentCompareEqual(After)) || Refusals != (Step == EStep::Hidden ? 1 : 0))
            return Finish(false, TEXT("placement, refusal or construction outcome"));
        if (bNative) return Finish(true, TEXT("three plans, invalid preview refused, native build restored"));
        if (bPlan)
        {
            const FRoofStackPlan& Plan = Plans.Last();
            const auto* View = PlanningProjection(World, Plan.Anchor);
            if (!Plan.Id.IsValid() || Plan.Name != Fixture.Blueprint || Plan.Parts.IsEmpty() || !View || View->IsHidden()
                || Placed.ContainsByPredicate([&Plan](const auto& Other)
                    { return Other.Id == Plan.Id || Other.Anchor.GetLocation().Equals(Plan.Anchor.GetLocation(), 1.0); }))
                return Finish(false, TEXT("expected a distinct visible snapshot"));
            UE_LOG(LogSaveCheckPlanningBlueprint, Display, TEXT("step=%d id=%s location=%s parts=%d"),
                int32(Step), *Plan.Id.ToString(), *Plan.Anchor.GetLocation().ToString(), Plan.Parts.Num());
            Placed.Add(Plan);
        }
        Step = static_cast<EStep>(int32(Step) + 1);
        Age = 0;
        return true;
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        if (Step == EStep::Setup)
        {
            if (++Age < 35) return true;
            Fixture.Target = TEXT("blueprint");
            TArray<FRoofStackPlan> Plans;
            if (!FPlanningModeCheck::MappingIs(Player, EKeys::F8) || !Fixture.Prepare(World, Player, Character, false)
                || !ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("test world or default binding"));
            BasePlans = Plans.Num();
            Fixture.Key(Player, EKeys::F8, IE_Pressed);
            Step = EStep::First;
            Age = 0;
            return true;
        }

        ++Age;
        if (Step == EStep::First)
        {
            if (Age == 1) Fixture.Key(Player, EKeys::F8, IE_Released);
            if (Age == 3) Character.HotKeyBlueprint(Fixture.Blueprint);
        }
        if (Step == EStep::Native && Age <= 2) Fixture.Key(Player, EKeys::F8, Age == 1 ? IE_Pressed : IE_Released);

        const FVector Aims[] = { FVector(-1000, -200, 50), FVector(1000, -200, 50), FVector(0, 1100, 50),
            FVector::ZeroVector, FVector(1100, 900, 50) };
        Player.SetControlRotation(Step == EStep::Hidden ? FRotator(80, 0, 0)
            : (Fixture.Origin + Aims[int32(Step) - 1] - Character.GetPawnViewLocation()).Rotation());
        auto& Inventory = *Character.GetInventory();
        auto* Depot = AFGCentralStorageSubsystem::Get(&World);
        if (Age == 13)
        {
            auto* Gun = Character.GetBuildGun();
            auto* Preview = Gun ? RoofStackPreview(*Gun) : nullptr;
            if (!Preview || (Step == EStep::Hidden ? !Preview->IsHidden() : !SetStock(*Gun, Inventory, Depot))
                || !FPlanningModeCheck::CheckHud(Step != EStep::Native)) return Finish(false, TEXT("preview or mode fixture"));
            Before = InventoryStock(Inventory);
            BuildingsBefore = Fixture.BuildablePositions(World);
            RefusalsBefore = PreviewRefusals(World);
            DepotBefore.Reset();
            for (const auto& Item : Cost) DepotBefore.Add(Item.Key, DepotStock(Depot, Item.Key));
        }
        if (Age == 16 || Age == 18 || Age == 20)
        {
            const EInputEvent Event = Age == 16 ? IE_Pressed : Age == 18 ? IE_Repeat : IE_Released;
            UE_LOG(LogSaveCheckPlanningBlueprint, Display, TEXT("step=%d input=%d frame=%llu"), int32(Step), int32(Event), GFrameCounter);
            Fixture.Key(Player, EKeys::LeftMouseButton, Event);
        }
        return Age < 31 || CheckClick(World, Inventory, Depot);
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                auto* Session = UFGSaveSession::Get(World);
                if (!Character || !Character->GetInventory() || !Player->PlayerInput || !Session) continue;
                if (Step == EStep::Setup && Age == 0) Session->SetAutoSaveEnabled(false);
                return TickWorld(*World, *Player, *Character);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};
struct FBuildingShape
{
    TArray<TPair<FString, FTransform>> Meshes;
    FBox Bounds{ForceInit};
    int32 Inputs = 0;
    int32 Outputs = 0;

    bool Read(const AActor& Actor)
    {
        const auto* Settings = UFGFactorySettings::Get();
        if (!Settings) return false;
        const TInlineComponentArray<UStaticMeshComponent*> Components(&Actor);
        const auto Add = [this](const UStaticMesh& Asset, const FTransform& World)
        {
            Meshes.Emplace(Asset.GetPathName(), World);
            Bounds += Asset.GetBoundingBox().TransformBy(World);
        };
        for (const auto* Component : Components)
        {
            const UStaticMesh* Mesh = Component->GetStaticMesh();
            if (!Component->IsRegistered() || !Component->IsVisible() || !IsValid(Mesh)) continue;
            if (Component->ComponentHasTag(TEXT("ShadowArchitect.ProxyMesh"))) return false;
            if (Mesh == Settings->mDefaultConveyorConnectionFrameMesh.Get() || Mesh == Settings->mDefaultPipeConnectionFrameMesh.Get())
            {
                for (const UMaterialInterface* Material = Component->GetMaterial(0); Material;)
                {
                    if (Material == Settings->mDefaultInputConnectionMaterial.Get()) { ++Inputs; break; }
                    if (Material == Settings->mDefaultOutputConnectionMaterial.Get()) { ++Outputs; break; }
                    const auto* Instance = Cast<UMaterialInstance>(Material);
                    Material = Instance ? Instance->Parent.Get() : nullptr;
                }
                continue;
            }
            if (Mesh == Settings->mDefaultConveyorConnectionArrowMesh.Get() || Mesh == Settings->mDefaultPipeConnectionArrowMesh.Get()
                || Mesh == Settings->mDefaultPowerConnectionMesh.Get() || Mesh == Settings->mDefaultAttachmentPointConnectionMesh.Get()
                || Mesh == Settings->mClearanceMesh.Get()) continue;
            if (const auto* Group = Cast<UInstancedStaticMeshComponent>(Component))
            {
                for (int32 Index = 0; Index < Group->GetInstanceCount(); ++Index)
                {
                    FTransform World;
                    if (!Group->GetInstanceTransform(Index, World, true)) return false;
                    Add(*Mesh, World);
                }
            }
            else Add(*Mesh, Component->GetComponentTransform());
        }
        return !Meshes.IsEmpty() && Bounds.IsValid;
    }

    bool Matches(const FBuildingShape& Other) const
    {
        if (Meshes.Num() != Other.Meshes.Num() || Inputs != Other.Inputs || Outputs != Other.Outputs || !Bounds.Min.Equals(Other.Bounds.Min, 0.02)
            || !Bounds.Max.Equals(Other.Bounds.Max, 0.02)) return false;
        auto Remaining = Other.Meshes;
        for (const auto& Mesh : Meshes)
        {
            const int32 Index = Remaining.IndexOfByPredicate([&Mesh](const auto& Candidate)
                { return Candidate.Key == Mesh.Key && Candidate.Value.Equals(Mesh.Value, 0.002); });
            if (Index == INDEX_NONE) return false;
            Remaining.RemoveAtSwap(Index);
        }
        return true;
    }
};

struct FBuildingPlanCheck
{
    FInterceptionCheck Fixture;
    FString Snapshot, OutputSlot;
    bool bReload = false;
    int32 Target = 0;
    int32 Age = 0;
    int32 Wait = 0;
    int32 BasePlans = INDEX_NONE;
    TSubclassOf<UFGRecipe> Machine;
    FStock InventoryBefore;
    TSet<FString> BuildingsBefore;
    FTransform Pose[2];
    FBuildingShape Expected[2];
    double InitialYaw = 0;

    bool Finish(bool bPass, const TCHAR* Reason) const
    {
        UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("pass=%d reload=%d target=%d result=%s"), bPass, bReload, Target, Reason);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    FString RecordedState(UWorld& World, UFGInventoryComponent& Inventory, const TArray<FRoofStackPlan>& Plans) const
    {
        if (Plans.Num() < 2 || (BasePlans >= 0 && Plans.Num() != BasePlans + 2)) return {};
        TArray<FString> Materials;
        for (const auto& Item : InventoryStock(Inventory))
            Materials.Add(FString::Printf(TEXT("%s=%d"), *Item.Key->GetPathName(), Item.Value));
        Materials.Sort();
        auto Buildings = Fixture.BuildablePositions(World).Array();
        Buildings.Sort();
        FString Result = FString::Printf(TEXT("%s\nplans=%d\nmaterial=%s\nbuildings=%s\n"), *Fixture.Origin.ToString(),
            Plans.Num(), *FString::Join(Materials, TEXT(";")), *FString::Join(Buildings, TEXT(";")));
        for (int32 Index = 0; Index < 2; ++Index)
        {
            const auto& Plan = Plans[Plans.Num() - 2 + Index];
            const auto* View = PlanningProjection(World, Plan.Anchor);
            FBuildingShape Shape;
            if (!View || View->IsHidden() || !Shape.Read(*View) || Plan.Parts.Num() != 1
                || (!bReload && (!Expected[Index].Matches(Shape) || !Pose[Index].Equals(Plan.Anchor, 0.002)))) return {};
            UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("reload=%d part=%d id=%s class=%s pose=%s min=%s max=%s meshes=%d inputs=%d outputs=%d"), bReload,
                Index, *Plan.Id.ToString(), *Plan.Parts[0].SourceClass, *Plan.Anchor.ToString(),
                *Shape.Bounds.Min.ToString(), *Shape.Bounds.Max.ToString(), Shape.Meshes.Num(), Shape.Inputs, Shape.Outputs);
            Result += FString::Printf(TEXT("%s|%s|%s|inputs=%d|outputs=%d\n"),
                *Plan.Id.ToString(), *Plan.Parts[0].SourceClass, *Plan.Anchor.ToString(), Shape.Inputs, Shape.Outputs);
            TArray<FString> Meshes;
            for (const auto& Mesh : Shape.Meshes) Meshes.Add(Mesh.Key + TEXT("|") + Mesh.Value.ToString());
            Meshes.Sort();
            Result += FString::Join(Meshes, TEXT("\n")) + TEXT("\n");
        }
        UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("reload=%d materials=%d real_objects_in_fixture=%d"), bReload, Materials.Num(), Buildings.Num());
        return Result;
    }

    bool Reload(UWorld& World, UFGInventoryComponent& Inventory, const TArray<FRoofStackPlan>& Plans)
    {
        FString Saved, Origin, Remainder;
        if (!FFileHelper::LoadFileToString(Saved, *Snapshot) || !Saved.Split(TEXT("\n"), &Origin, &Remainder)
            || !Fixture.Origin.InitFromString(Origin)) return Finish(false, TEXT("read fixture snapshot"));
        const FString Actual = RecordedState(World, Inventory, Plans);
        return Finish(Actual == Saved, TEXT("compare reloaded GUIDs, poses, meshes, inventory and real buildings"));
    }

    bool CheckUnavailableGeometry(UWorld& World, UFGBuildGunStateBuild& Build, AFGHologram& Preview) const
    {
        const auto CountRefusals = [&World]()
        {
            TArray<FChatMessageStruct> Messages;
            if (auto* Chat = AFGChatManager::Get(&World)) Chat->GetReceivedChatMessages(Messages);
            return Algo::CountIf(Messages, [](const FChatMessageStruct& Message)
            {
                return Message.MessageText.BuildSourceString() == TEXT("The building preview has no complete mesh geometry to place as a plan.");
            });
        };
        const int32 Before = CountRefusals();
        TArray<UMeshComponent*> Visible;
        const TInlineComponentArray<UMeshComponent*> Components(&Preview);
        for (auto* Mesh : Components)
            if (Mesh->IsVisible())
            {
                Visible.Add(Mesh);
                Mesh->SetVisibility(false);
            }
        Build.PrimaryFire_Implementation();
        Build.PrimaryFireRelease_Implementation();
        for (auto* Mesh : Visible) Mesh->SetVisibility(true);

        TArray<FRoofStackPlan> Plans;
        const int32 Refusals = CountRefusals() - Before;
        const int32 AdditionalPlans = ReadRoofStackPlans(World, Plans) ? Plans.Num() - BasePlans - 1 : INDEX_NONE;
        UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("geometry_unavailable=%d refusal_delta=%d plans_delta=%d"),
            Visible.Num(), Refusals, AdditionalPlans);
        return Visible.Num() > 0 && Refusals == 1 && AdditionalPlans == 0;
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character, UFGSaveSession& Session)
    {
        TArray<FRoofStackPlan> Plans;
        auto& Inventory = *Character.GetInventory();
        if (BasePlans == INDEX_NONE)
        {
            if (++Age < 35) return true;
            if (!ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("read saved plans"));
            if (bReload) return Reload(World, Inventory, Plans);
            if (!OutputSlot.StartsWith(TEXT("SAQ_P04_")) || IFileManager::Get().FileExists(*Snapshot))
                return Finish(false, TEXT("new P04 slot and snapshot required"));
            FString Existing;
            if (UFGSaveSystem::GetAbsolutePathForSaveGame(&World, OutputSlot, Existing))
                return Finish(false, TEXT("test slot already exists"));
            Fixture.Target = TEXT("foundation");
            Machine = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_SmelterMk1.Recipe_SmelterMk1_C"));
            if (!Machine || !FPlanningModeCheck::MappingIs(Player, EKeys::F8) || !Fixture.Prepare(World, Player, Character, false))
                return Finish(false, TEXT("setup building fixture"));
            AFGRecipeManager::Get(&World)->AddAvailableRecipe(Machine);
            BasePlans = Plans.Num();
            Fixture.Key(Player, EKeys::F8, IE_Pressed);
            Age = 0;
            return true;
        }

        ++Age;
        if (Target == 2)
        {
            if (Age < 8) return true;
            if (!ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("read plans after stowing gun"));
            const FString State = RecordedState(World, Inventory, Plans);
            const auto Buildings = Fixture.BuildablePositions(World);
            if (!InventoryBefore.OrderIndependentCompareEqual(InventoryStock(Inventory))
                || !Buildings.Difference(BuildingsBefore).IsEmpty() || !BuildingsBefore.Difference(Buildings).IsEmpty() || State.IsEmpty()
                || !FFileHelper::SaveStringToFile(State, *Snapshot, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
                return Finish(false, TEXT("final pose, shape, inventory or real buildings"));
            UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("new_plans=2 inventory_delta=0 real_objects_delta=0 save=%s"), *OutputSlot);
            Session.SaveGame(OutputSlot, FOnSaveGameComplete::CreateLambda([](bool bOk, const FText& Error, void*)
            {
                UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("pass=%d reload=0 save=%d error=%s"), bOk, bOk, *Error.ToString());
                FPlatformMisc::RequestExit(false);
            }), nullptr);
            return false;
        }

        if (Target == 0 && Age == 1) Fixture.Key(Player, EKeys::F8, IE_Released);
        const FVector Aim = Fixture.Origin + FVector(Target == 0 ? -850 : 850, 0, 50);
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        const auto Recipe = Target == 0 ? Fixture.Recipe : Machine;
        if (Age == 3) Character.HotKeyRecipe(Recipe);
        auto* Gun = Character.GetBuildGun();
        auto* Build = Gun && Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
        auto* Preview = Build ? Build->GetHologram() : nullptr;
        if (Age == 13)
        {
            if (!Preview || Preview->IsHidden() || Preview->GetRecipe() != Recipe || PlanningIndicator().IsEmpty())
                return Finish(false, TEXT("expected visible foundation or machine preview"));
            InitialYaw = Preview->GetActorRotation().Yaw;
            Preview->Scroll(Target == 0 ? 1 : 3);
        }
        if (Age == 16 && Target == 1 && (!Preview || !CheckUnavailableGeometry(World, *Build, *Preview)))
            return Finish(false, TEXT("missing-geometry refusal"));
        if (Age == 18)
        {
            if (!Preview || Preview->IsHidden() || !Expected[Target].Read(*Preview)
                || FMath::IsNearlyZero(FMath::FindDeltaAngleDegrees(InitialYaw, Preview->GetActorRotation().Yaw), 0.1)
                || (Target == 1 && Expected[Target].Meshes.Num() < 2)) return Finish(false, TEXT("rotated multi-mesh preview geometry"));
            Pose[Target] = Preview->GetActorTransform();
            UE_LOG(LogSaveCheckBuildingPlan, Display, TEXT("preview=%d yaw_before=%.1f pose=%s min=%s max=%s meshes=%d inputs=%d outputs=%d"), Target,
                InitialYaw, *Pose[Target].ToString(), *Expected[Target].Bounds.Min.ToString(), *Expected[Target].Bounds.Max.ToString(),
                Expected[Target].Meshes.Num(), Expected[Target].Inputs, Expected[Target].Outputs);
            if (Target == 0)
            {
                InventoryBefore = InventoryStock(Inventory);
                BuildingsBefore = Fixture.BuildablePositions(World);
            }
            Fixture.Key(Player, EKeys::LeftMouseButton, IE_Pressed);
        }
        if (Age == 20) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Released);
        if (Age < 30) return true;
        if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != BasePlans + Target + 1 || !Plans.Last().Id.IsValid()
            || !Plans.Last().Anchor.Equals(Pose[Target], 0.002) || Plans.Last().Parts.Num() != 1 || !Preview
            || Plans.Last().Parts[0].SourceClass != Preview->GetBuildClass()->GetPathName())
            return Finish(false, TEXT("expected one plan matching the preview"));
        ++Target;
        Age = 0;
        if (Target == 2 && !Character.UnequipBuildGun()) return Finish(false, TEXT("stow build gun"));
        return true;
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                auto* Session = UFGSaveSession::Get(World);
                if (!Character || !Character->GetInventory() || !Player->PlayerInput || !Session) continue;
                if (BasePlans == INDEX_NONE && Age == 0) Session->SetAutoSaveEnabled(false);
                return TickWorld(*World, *Player, *Character, *Session);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};

struct FBeltPlanCheck
{
    FInterceptionCheck Fixture;
    FString Snapshot, OutputSlot;
    bool bReload = false;
    bool bJunctions = false;
    int32 Age = 0;
    int32 Wait = 0;
    int32 BasePlans = INDEX_NONE;
    FStock InventoryBefore;
    TSet<FString> BuildingsBefore;
    TArray<FString> Expected;
    FString ReloadState;
    TSubclassOf<UFGRecipe> Junctions[2];
    TSubclassOf<UFGRecipe> Foundation;

    bool Finish(bool bPass, const TCHAR* Result) const
    {
        UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("pass=%d reload=%d straight=%d result=%s"),
            bPass, bReload, Fixture.bStraightBelt, Result);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    static TArray<FString> Shape(const AActor& Actor, const FTransform& Anchor, double& Bend)
    {
        TArray<FString> Result;
        TArray<FVector> Positions;
        const TInlineComponentArray<USplineMeshComponent*> Meshes(&Actor);
        for (const auto* Mesh : Meshes)
        {
            if (!Mesh->IsRegistered() || !Mesh->IsVisible() || !Mesh->GetStaticMesh()) continue;
            const auto Pose = Mesh->GetComponentTransform().GetRelativeTransform(Anchor);
            const auto Start = Mesh->GetStartPosition(), End = Mesh->GetEndPosition();
            const auto StartTangent = Mesh->GetStartTangent(), EndTangent = Mesh->GetEndTangent();
            Result.Add(FString::Printf(TEXT("%s|%s|%s|%s|%s|%s"), *Mesh->GetStaticMesh()->GetPathName(),
                *Pose.ToString(), *Start.ToString(), *End.ToString(), *StartTangent.ToString(), *EndTangent.ToString()));
            Positions.Add(Pose.TransformPosition(Start));
            Positions.Add(Pose.TransformPosition(End));
        }
        Result.Sort();
        double Longest = 0;
        FVector A = FVector::ZeroVector, B = FVector::ZeroVector;
        for (const auto& P : Positions)
            for (const auto& Q : Positions)
                if (const auto Length = FVector::DistSquared(P, Q); Length > Longest)
                {
                    A = P;
                    B = Q;
                    Longest = Length;
                }
        Bend = 0;
        for (const auto& P : Positions) Bend = FMath::Max(Bend, FMath::PointDistToSegment(P, A, B));
        return Result;
    }

    bool Unchanged(UWorld& World, UFGInventoryComponent& Inventory) const
    {
        const auto Buildings = Fixture.BuildablePositions(World);
        return InventoryBefore.OrderIndependentCompareEqual(InventoryStock(Inventory))
            && Buildings.Difference(BuildingsBefore).IsEmpty() && BuildingsBefore.Difference(Buildings).IsEmpty()
            && (bJunctions || (Fixture.BeltPorts[0].IsValid() && Fixture.BeltPorts[1].IsValid()
                && !Fixture.BeltPorts[0]->IsConnected() && !Fixture.BeltPorts[1]->IsConnected()));
    }

    FString Record(UWorld& World, UFGInventoryComponent& Inventory, const TArray<FRoofStackPlan>& Plans) const
    {
        if (Plans.IsEmpty() || (!bReload && Plans.Num() != BasePlans + 1)) return {};
        const auto& Plan = Plans.Last();
        const auto* View = PlanningProjection(World, Plan.Anchor);
        if (!View || View->IsHidden() || Plan.Parts.Num() != 1 || !Plan.Id.IsValid()) return {};
        double Bend;
        const auto Meshes = Shape(*View, Plan.Anchor, Bend);
        TArray<FString> Arrows;
        const TInlineComponentArray<UStaticMeshComponent*> Components(View);
        for (const auto* Mesh : Components)
        {
            if (!Mesh->ComponentHasTag(TEXT("ShadowArchitect.ConveyorFlow")) || !Mesh->IsVisible() || !Mesh->GetMaterial(0)) continue;
            const auto Pose = Mesh->GetComponentTransform().GetRelativeTransform(Plan.Anchor);
            if (!bReload)
            {
                const FVector Travel = Fixture.BeltAim[1] - Fixture.BeltAim[0];
                if (FVector::DotProduct(Travel.GetSafeNormal(), Mesh->GetForwardVector()) < -0.05) return {};
            }
            Arrows.Add(Pose.ToString());
        }
        Arrows.Sort();
        UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("reload=%d id=%s parts=%d spline_meshes=%d bend_cm=%.2f arrows=%d"),
            bReload, *Plan.Id.ToString(), Plan.Parts.Num(), Meshes.Num(), Bend, Arrows.Num());
        if (Meshes.Num() < 2 || Arrows.Num() < 2 || (Bend < 1) != Fixture.bStraightBelt
            || (!bReload && Meshes != Expected)) return {};
        auto Buildings = Fixture.BuildablePositions(World).Array();
        Buildings.Sort();
        TArray<FString> Stock;
        for (const auto& Item : InventoryStock(Inventory)) Stock.Add(FString::Printf(TEXT("%s=%d"), *Item.Key->GetPathName(), Item.Value));
        Stock.Sort();
        FString Result = FString::Printf(TEXT("%s\n%d|%s|%s\n%s\n%s\n%s\n%s\n"), *Fixture.Origin.ToString(), Plans.Num(),
            *Plan.Id.ToString(), *Plan.Anchor.ToString(), *FString::Join(Meshes, TEXT("\n")), *FString::Join(Arrows, TEXT("\n")),
            *FString::Join(Buildings, TEXT(";")), *FString::Join(Stock, TEXT(";")));
        if (bJunctions)
        {
            const auto& Links = Plan.Parts[0].ConveyorTargets;
            if (Plans.Num() < 3 || Links.Num() != 2 || !Links.Contains(Plans[Plans.Num() - 3].Id)
                || !Links.Contains(Plans[Plans.Num() - 2].Id)) return {};
            for (const auto& Id : Links) Result += Id.ToString() + TEXT("\n");
            UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("junction_links=%d reload=%d"), Links.Num(), bReload);
        }
        return Result;
    }

    bool PrepareJunctionSupport(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        if (Age == -102) Fixture.Key(Player, EKeys::F8, IE_Released);
        if (Age == -100) Character.HotKeyRecipe(Foundation);
        const int32 Index = Age < -79 ? 0 : 1;
        const int32 LocalAge = Age + (Index == 0 ? 102 : 79);
        const FVector Inward = (Index == 0 ? 1 : -1) * FVector::YAxisVector;
        const FVector Aim = Fixture.Origin - Inward * 1000 + FVector(0, 0, 50);
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        if (LocalAge == 12)
        {
            auto* Gun = Character.GetBuildGun();
            auto* Build = Gun ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
            auto* Preview = Build ? Cast<AFGFoundationHologram>(Build->GetHologram()) : nullptr;
            if (!Preview || Preview->IsHidden() || !Preview->SetActorLocation(Aim + FVector(0, 0, 400)))
                return Finish(false, TEXT("planned foundation fixture"));
            Build->PrimaryFire_Implementation();
            Build->PrimaryFireRelease_Implementation();
        }
        if (LocalAge == 18)
        {
            TArray<FRoofStackPlan> Plans;
            if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != BasePlans + Index + 1)
                return Finish(false, TEXT("expected a planned foundation"));
            if (Index == 1) BasePlans += 2;
        }
        return true;
    }

    bool PlaceJunction(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character)
    {
        const int32 Index = Age < -27 ? 0 : 1;
        const int32 LocalAge = Age + (Index == 0 ? 55 : 27);
        const FVector Inward = (Index == 0 ? 1 : -1) * FVector::YAxisVector;
        const FVector Aim = Fixture.Origin - Inward * 1000 + FVector(0, 0, 500);
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        if (LocalAge == 2) Character.HotKeyRecipe(Junctions[Index]);
        if (LocalAge == 13)
        {
            auto* Gun = Character.GetBuildGun();
            auto* Build = Gun ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
            auto* Junction = Build ? Cast<AFGConveyorAttachmentHologram>(Build->GetHologram()) : nullptr;
            const auto* Support = Gun ? Gun->GetHitResult().GetActor() : nullptr;
            if (!Junction || Junction->IsHidden() || !Support || !Support->HasAnyFlags(RF_Transient) || Support->HasActorBegunPlay())
                return Finish(false, TEXT("visible splitter or merger preview snapped to a planned foundation"));
            const auto Direction = Index == 0 ? EFactoryConnectionDirection::FCD_OUTPUT : EFactoryConnectionDirection::FCD_INPUT;
            const TInlineComponentArray<UFGFactoryConnectionComponent*> Ports(Junction);
            const auto* Port = Ports.FindByPredicate([Direction](const auto* Entry) { return Entry->GetDirection() == Direction; });
            if (!Port) return Finish(false, TEXT("junction preview exposes directional ports"));
            const double Turn = FRotator::NormalizeAxis(Inward.Rotation().Yaw - (*Port)->GetConnectorNormal().Rotation().Yaw);
            FRotator Rotation = Junction->GetActorRotation();
            Rotation.Yaw += Turn;
            Junction->SetActorRotation(Rotation);
            UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("junction=%d ports=%d can_construct=%d support_is_plan=1 placed_at=%s"),
                Index, Ports.Num(), Junction->CanConstruct(), *Junction->GetActorLocation().ToString());
            Build->PrimaryFire_Implementation();
            Build->PrimaryFireRelease_Implementation();
        }
        if (LocalAge == 20)
        {
            TArray<FRoofStackPlan> Plans;
            if (!ReadRoofStackPlans(World, Plans) || Plans.Num() != BasePlans + Index + 1)
                return Finish(false, TEXT("junction must add one visual plan"));
            const auto& Junction = Plans.Last();
            const auto* Port = Junction.ConveyorPorts.FindByPredicate([Index, &Inward](const auto& Entry)
                { return Entry.bOutput == (Index == 0) && FVector::DotProduct(Entry.Pose.GetUnitAxis(EAxis::X), Inward) > 0.99; });
            if (!Port || Junction.ConveyorPorts.Num() != 4) return Finish(false, TEXT("four planned ports, aligned input and output"));
            Fixture.BeltAim[Index] = Port->Pose.GetLocation();
            UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("junction_plan=%s direction=%d aim=%s"),
                *Junction.Id.ToString(), Port->bOutput, *Fixture.BeltAim[Index].ToString());
            if (Index == 1) BasePlans += 2;
        }
        return true;
    }

    bool TickWorld(UWorld& World, APlayerController& Player, AFGCharacterPlayer& Character, UFGSaveSession& Session)
    {
        auto& Inventory = *Character.GetInventory();
        TArray<FRoofStackPlan> Plans;
        ++Age;
        if (BasePlans == INDEX_NONE)
        {
            if (Age < 35) return true;
            if (!ReadRoofStackPlans(World, Plans)) return Finish(false, TEXT("load plans"));
            if (bReload)
            {
                if (Age == 35)
                {
                    FString Origin;
                    if (!FFileHelper::LoadFileToString(ReloadState, *Snapshot) || !ReloadState.Split(TEXT("\n"), &Origin, nullptr)
                        || !Fixture.Origin.InitFromString(Origin) || Record(World, Inventory, Plans) != ReloadState)
                        return Finish(false, TEXT("saved shape, arrows, inventory or real objects differ"));
                    Player.SetControlRotation((Fixture.Origin - Character.GetPawnViewLocation()).Rotation());
                    Fixture.Key(Player, EKeys::LeftControl, IE_Pressed);
                    Fixture.Key(Player, EKeys::LeftShift, IE_Pressed);
                    Fixture.Key(Player, EKeys::G, IE_Pressed);
                }
                if (Age == 36)
                {
                    Fixture.Key(Player, EKeys::G, IE_Released);
                    Fixture.Key(Player, EKeys::LeftShift, IE_Released);
                    Fixture.Key(Player, EKeys::LeftControl, IE_Released);
                }
                if (Age < 43) return true;
                const auto* View = Plans.IsEmpty() ? nullptr : PlanningProjection(World, Plans.Last().Anchor);
                if (!View || Record(World, Inventory, Plans) != ReloadState)
                    return Finish(false, TEXT("switching to Wireframe changed saved geometry or arrows"));
                const TInlineComponentArray<USplineMeshComponent*> Meshes(View);
                if (Meshes.IsEmpty() || Meshes.ContainsByPredicate([](const auto* Mesh)
                    { return !GetNameSafe(Mesh->GetMaterial(0)).Contains(TEXT("ShadowWireframe")); }))
                    return Finish(false, TEXT("spline segments did not switch to Wireframe"));
                const FString Frame = Snapshot + TEXT(".wireframe.png");
                if (Age == 43) FScreenshotRequest::RequestScreenshot(Frame, true, false);
                if (Age < 50) return true;
                return Finish(IFileManager::Get().FileSize(*Frame) > 0, TEXT("saved shape, arrows, inventory, real objects and Wireframe"));
            }
            FString Existing;
            if (!OutputSlot.StartsWith(TEXT("SAQ_P05_")) || IFileManager::Get().FileExists(*Snapshot)
                || UFGSaveSystem::GetAbsolutePathForSaveGame(&World, OutputSlot, Existing))
                return Finish(false, TEXT("new P05 slot and snapshot required"));
            Fixture.Target = bJunctions ? TEXT("foundation") : TEXT("belt");
            if (!FPlanningModeCheck::MappingIs(Player, EKeys::F8) || !Fixture.Prepare(World, Player, Character, false))
                return Finish(false, TEXT("belt fixture and F8 mapping"));
            if (bJunctions)
            {
                auto* Recipes = AFGRecipeManager::Get(&World);
                Foundation = Fixture.Recipe;
                Junctions[0] = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_ConveyorAttachmentSplitter.Recipe_ConveyorAttachmentSplitter_C"));
                Junctions[1] = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_ConveyorAttachmentMerger.Recipe_ConveyorAttachmentMerger_C"));
                Fixture.Recipe = LoadClass<UFGRecipe>(nullptr, TEXT("/Game/FactoryGame/Recipes/Buildings/Recipe_ConveyorBeltMk1.Recipe_ConveyorBeltMk1_C"));
                if (!Recipes || !Junctions[0] || !Junctions[1] || !Fixture.Recipe) return Finish(false, TEXT("load conveyor recipes"));
                Recipes->AddAvailableRecipe(Junctions[0]);
                Recipes->AddAvailableRecipe(Junctions[1]);
                Recipes->AddAvailableRecipe(Fixture.Recipe);
            }
            auto* Depot = AFGCentralStorageSubsystem::Get(&World);
            for (const auto& Item : UFGRecipe::GetIngredients(&World, Fixture.Recipe))
            {
                const int32 Available = Inventory.GetNumItems(Item.ItemClass);
                if (Available > 0) Inventory.Remove(Item.ItemClass, Available);
                const int32 Stored = Depot ? Depot->GetNumItemsFromCentralStorage(Item.ItemClass) : 0;
                if (Stored > 0) Depot->TryRemoveItemsFromCentralStorage(Item.ItemClass, Stored);
                if (Inventory.GetNumItems(Item.ItemClass) != 0 || (Depot && Depot->GetNumItemsFromCentralStorage(Item.ItemClass) != 0))
                    return Finish(false, TEXT("materials must be unavailable"));
                UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("material=%s inventory=0 depot=0"), *GetNameSafe(Item.ItemClass.Get()));
            }
            BasePlans = Plans.Num();
            InventoryBefore = InventoryStock(Inventory);
            BuildingsBefore = Fixture.BuildablePositions(World);
            Fixture.Key(Player, EKeys::F8, IE_Pressed);
            Age = bJunctions ? -103 : 0;
            return true;
        }

        if (Age < -55) return PrepareJunctionSupport(World, Player, Character);
        if (Age < 0) return PlaceJunction(World, Player, Character);

        // Start at the input in the straight case, and at the output in the curved case.
        const int32 Start = Fixture.bStraightBelt ? 1 : 0;
        const FVector Aim = Age < 34 ? Fixture.BeltAim[Start] : Age < 49 ? Fixture.BeltAim[1 - Start] : Fixture.Origin;
        Player.SetControlRotation((Aim - Character.GetPawnViewLocation()).Rotation());
        if (Age == 1) Fixture.Key(Player, EKeys::F8, IE_Released);
        if (Age == 3) Character.HotKeyRecipe(Fixture.Recipe);
        auto* Gun = Character.GetBuildGun();
        auto* Build = Gun && Gun->IsEquipped() ? Cast<UFGBuildGunStateBuild>(Gun->GetCurrentState()) : nullptr;
        auto* Belt = Build ? Cast<AFGConveyorBeltHologram>(Build->GetHologram()) : nullptr;
        if (Age == 12)
        {
            if (!Belt || Belt->IsHidden() || PlanningIndicator().IsEmpty()) return Finish(false, TEXT("visible belt preview and planning HUD"));
        }
        if (Belt && (Age == 12 || Age == 42))
        {
            TArray<TSubclassOf<UFGConstructDisqualifier>> Reasons;
            Belt->GetConstructDisqualifiers(Reasons);
            UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("tick=%d ready=%d disqualifiers=%d"),
                Age, Belt->CanTakeNextBuildStep(), Reasons.Num());
            if (bJunctions)
            {
                const auto* Snaps = FindFProperty<FObjectPropertyBase>(AFGConveyorBeltHologram::StaticClass(), TEXT("mSnappedConnectionComponents"));
                const auto* First = Snaps ? Snaps->GetObjectPropertyValue_InContainer(Belt, 0) : nullptr;
                const auto* Second = Snaps ? Snaps->GetObjectPropertyValue_InContainer(Belt, 1) : nullptr;
                UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("junction_hit=%s snapped=%d,%d"),
                    *GetNameSafe(Gun->GetHitResult().GetActor()), IsValid(First), IsValid(Second));
            }
            for (const auto& Reason : Reasons) UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("disqualifier=%s"), *GetNameSafe(Reason.Get()));
        }
        if (Age == 12 || Age == 28 || Age == 43) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Pressed);
        if (Age == 14 || Age == 30 || Age == 45) Fixture.Key(Player, EKeys::LeftMouseButton, IE_Released);
        if (Age == 18 || Age == 24 || Age == 33)
        {
            const int32 Step = PlacementStep(Belt);
            UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("tick=%d step=%d first=%d"), Age, Step, Start);
            const auto ExpectedStep = Age == 24 ? ESplineHologramBuildStep::SHBS_FindStart : ESplineHologramBuildStep::SHBS_PlacePoleOrSnapEnding;
            if (Step != static_cast<int32>(ExpectedStep) || !ReadRoofStackPlans(World, Plans) || Plans.Num() != BasePlans || !Unchanged(World, Inventory))
                return Finish(false, TEXT("first point or cancellation changed plans, real objects, ports or inventory"));
        }
        if (Age == 19) Fixture.Key(Player, EKeys::RightMouseButton, IE_Pressed);
        if (Age == 21) Fixture.Key(Player, EKeys::RightMouseButton, IE_Released);
        if (Age == 42)
        {
            double Bend;
            if (!Belt || Belt->IsHidden()) return Finish(false, TEXT("visible second point"));
            Expected = Shape(*Belt, Belt->GetActorTransform(), Bend);
            UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("preview_spline_meshes=%d bend_cm=%.2f"), Expected.Num(), Bend);
            if (Expected.Num() < 2 || (Bend < 1) != Fixture.bStraightBelt) return Finish(false, TEXT("expected native straight or curved geometry"));
        }
        if (Age == 49)
        {
            if (PlacementStep(Belt) != 0 || !Character.UnequipBuildGun()) return Finish(false, TEXT("reset belt and stow build gun"));
        }
        if (Age == 53) FScreenshotRequest::RequestScreenshot(Snapshot + TEXT(".png"), true, false);
        if (Age < 58) return true;
        if (!ReadRoofStackPlans(World, Plans) || !Unchanged(World, Inventory)) return Finish(false, TEXT("real objects, ports or inventory changed"));
        const FString State = Record(World, Inventory, Plans);
        if (State.IsEmpty() || !FFileHelper::SaveStringToFile(State, *Snapshot, FFileHelper::EEncodingOptions::ForceUTF8WithoutBOM))
            return Finish(false, TEXT("projection does not match native preview or snapshot failed"));
        UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("new_plans=1 inventory_delta=0 real_objects_delta=0 ports_unchanged=1 save=%s"), *OutputSlot);
        Session.SaveGame(OutputSlot, FOnSaveGameComplete::CreateLambda([](bool bOk, const FText& Error, void*)
        {
            UE_LOG(LogSaveCheckPlanningBelt, Display, TEXT("pass=%d reload=0 save=%d error=%s"), bOk, bOk, *Error.ToString());
            FPlatformMisc::RequestExit(false);
        }), nullptr);
        return false;
    }

    bool Tick()
    {
        if (GEngine)
            for (const auto& Context : GEngine->GetWorldContexts())
            {
                auto* World = Context.World();
                if (!World || !World->IsGameWorld() || !World->HasBegunPlay() || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
                auto* Player = World->GetFirstPlayerController();
                auto* Character = Player ? Cast<AFGCharacterPlayer>(Player->GetPawn()) : nullptr;
                auto* Session = UFGSaveSession::Get(World);
                if (!Character || !Character->GetInventory() || !Player->PlayerInput || !Session) continue;
                if (Age == 0) Session->SetAutoSaveEnabled(false);
                return TickWorld(*World, *Player, *Character, *Session);
            }
        return ++Wait < 500 || Finish(false, TEXT("world timeout"));
    }
};
#endif
}

FTickerDelegate MakeBeltPlanCheck(FString Snapshot, FString OutputSlot, bool bReload, bool bStraight, bool bJunctions)
{
#if !WITH_EDITOR
    const auto Check = MakeShared<FBeltPlanCheck>();
    Check->Snapshot = MoveTemp(Snapshot);
    Check->OutputSlot = MoveTemp(OutputSlot);
    Check->bReload = bReload;
    Check->bJunctions = bJunctions;
    Check->Fixture.bStraightBelt = bStraight || bJunctions;
    return FTickerDelegate::CreateLambda([Check](float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([](float) { return false; });
#endif
}

FTickerDelegate MakeBuildingPlanCheck(FString Snapshot, FString OutputSlot, bool bReload)
{
#if !WITH_EDITOR
    const auto Check = MakeShared<FBuildingPlanCheck>();
    Check->Snapshot = MoveTemp(Snapshot);
    Check->OutputSlot = MoveTemp(OutputSlot);
    Check->bReload = bReload;
    return FTickerDelegate::CreateLambda([Check](float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([](float) { return false; });
#endif
}

FTickerDelegate MakePlanningBlueprintCheck()
{
#if !WITH_EDITOR
    const auto Check = MakeShared<FPlanningBlueprintCheck>();
    return FTickerDelegate::CreateLambda([Check](float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([](float) { return false; });
#endif
}

FTickerDelegate MakePlanningModeCheck(FString Frames, bool bRestart)
{
#if !WITH_EDITOR
    const auto Check = MakeShared<FPlanningModeCheck>();
    Check->Frames = MoveTemp(Frames);
    Check->bRestart = bRestart;
    return FTickerDelegate::CreateLambda([Check](float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([](float) { return false; });
#endif
}

FTickerDelegate MakePlanningPipeCheck(FString Frames, bool bSeed)
{
#if !WITH_EDITOR
    const auto Check = MakeShared<FPlanningPipeCheck>();
    Check->Frames = MoveTemp(Frames);
    Check->bSeed = bSeed;
    return FTickerDelegate::CreateLambda([Check](float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([](float) { return false; });
#endif
}

FTickerDelegate MakePipeFloorCheck(FString Frames, FString OutputSlot, bool bSeed, bool bWithoutHole, bool bDirect, bool bReload, bool bJunction)
{
#if !WITH_EDITOR
    const auto Check = MakeShared<FPipeFloorCheck>();
    Check->FrameDir = MoveTemp(Frames);
    Check->OutputSlot = MoveTemp(OutputSlot);
    Check->bSeed = bSeed;
    Check->bWithoutHole = bWithoutHole;
    Check->bDirect = bDirect;
    Check->bReload = bReload;
    Check->bJunction = bJunction;
    return FTickerDelegate::CreateLambda([Check](float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([](float) { return false; });
#endif
}

FTickerDelegate MakePlanningZoopCheck()
{
#if !WITH_EDITOR
    const auto Check = MakeShared<FPlanningZoopCheck>();
    return FTickerDelegate::CreateLambda([Check](float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([](float) { return false; });
#endif
}

FTickerDelegate MakeBuildInterceptionCheck(FString Target, bool bIntercept)
{
#if !WITH_EDITOR
    auto Check = MakeShared<FInterceptionCheck>();
    Check->Target = MoveTemp(Target);
    Check->bBlock = bIntercept;
    return FTickerDelegate::CreateLambda([Check] (float) { return Check->Tick(); });
#else
    return FTickerDelegate::CreateLambda([] (float) { return false; });
#endif
}
