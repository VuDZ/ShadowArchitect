#include "RoofStackFixture.h"

#include "Camera/CameraActor.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/GameViewportClient.h"
#include "EngineUtils.h"
#include "FGChatManager.h"
#include "FGInputLibrary.h"
#include "FGSaveSession.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "HAL/FileManager.h"
#include "Kismet/KismetInternationalizationLibrary.h"
#include "Layout/Children.h"
#include "Misc/Paths.h"
#include "PlanMenuPointer.h"
#include "UnrealClient.h"
#include "Widgets/SViewport.h"
#include "Widgets/SWindow.h"
#include "Widgets/Text/STextBlock.h"

DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckLocalizationCounts, Log, All);

namespace
{
constexpr int32 LocalizationTargetCounts[] = { 1, 2, 5 };
const TCHAR* const LocalizationTargetNouns[] = { TEXT("план"), TEXT("плана"), TEXT("планов") };

bool HasHeading(SWidget& Widget, const FString& Expected)
{
    if (Widget.GetType() == TEXT("STextBlock")
        && static_cast<STextBlock&>(Widget).GetText().ToString() == Expected) return true;
    if (auto* Children = Widget.GetChildren())
        for (int32 Index = 0; Index < Children->Num(); ++Index)
            if (HasHeading(Children->GetChildAt(Index).Get(), Expected)) return true;
    return false;
}

struct FLocalizationCounts
{
    enum class EStep { Ready, Show, Press, Release, Inspect, Cancelled };
    EStep Step = EStep::Ready;
    FString Directory;
    TArray<FRoofStackPlan> InitialPlans;
    TArray<TWeakObjectPtr<AActor>> VisibleViews;
    TArray<FKey> Modifiers;
    FKey ClearKey;
    int32 Index = 0;
    int32 Wait = 0;
    int32 Total = 0;

    void Advance(EStep Value)
    {
        Step = Value;
        Wait = 0;
    }

    bool Complete(bool bPassed, const TCHAR* Reason) const
    {
        for (const auto& Entry : VisibleViews)
            if (auto* View = Entry.Get()) View->SetActorHiddenInGame(false);
        UE_LOG(LogSaveCheckLocalizationCounts, Display, TEXT("pass=%d count_index=%d step=%d %s"),
            bPassed, Index, static_cast<int32>(Step), Reason);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    static FString LastChat(UWorld& World)
    {
        TArray<FChatMessageStruct> Messages;
        if (auto* Chat = AFGChatManager::Get(&World)) Chat->GetReceivedChatMessages(Messages);
        for (int32 MessageIndex = Messages.Num() - 1; MessageIndex >= 0; --MessageIndex)
            if (Messages[MessageIndex].MessageSender.ToString() == TEXT("Shadow Architect"))
                return Messages[MessageIndex].MessageText.ToString();
        return {};
    }

    bool TickWorld(UWorld& World, APlayerController& Player)
    {
        if (++Wait > 70) return Complete(false, TEXT("step timed out"));
        const int32 Count = LocalizationTargetCounts[Index];
        switch (Step)
        {
        case EStep::Ready:
        {
            if (Wait < 35) break;
            const FString Language = UKismetInternationalizationLibrary::GetCurrentLanguage();
            if (Language != TEXT("ru") && !Language.StartsWith(TEXT("ru-")))
                return Complete(false, TEXT("this fixture expects the stock Russian game language"));
            auto* ViewClass = FindObject<UClass>(nullptr, TEXT("/Script/ShadowArchitect.ShadowProjection"));
            if (!ViewClass) return Complete(false, TEXT("projection class unavailable"));
            for (TActorIterator<AActor> It(&World, ViewClass); It; ++It)
                if (!It->IsHidden()) VisibleViews.Add(*It);
            if (!ReadRoofStackPlans(World, InitialPlans) || VisibleViews.Num() < LocalizationTargetCounts[UE_ARRAY_COUNT(LocalizationTargetCounts) - 1])
                return Complete(false, TEXT("need a fixture with at least five visible projections"));
            const FName Mapping(TEXT("ShadowArchitect.ClearInView"));
            UFGInputLibrary::RebindEnhancedKeyMapping(&Player, Mapping, EKeys::F11, { EKeys::LeftControl, EKeys::LeftShift });
            if (!UFGInputLibrary::GetCurrentMappingForAction(&Player, Mapping, ClearKey, Modifiers) || !ClearKey.IsValid())
                return Complete(false, TEXT("clear input rebind failed"));
            FBox Bounds(ForceInit);
            for (int32 ViewIndex = 0; ViewIndex < LocalizationTargetCounts[UE_ARRAY_COUNT(LocalizationTargetCounts) - 1]; ++ViewIndex)
                Bounds += VisibleViews[ViewIndex]->GetComponentsBoundingBox(true);
            if (!Bounds.IsValid) return Complete(false, TEXT("fixture projections have empty bounds"));
            const FVector Eye = Bounds.GetCenter() + FVector(0, 0, FMath::Max(4000.0, Bounds.GetExtent().GetMax() * 4.0));
            auto* Camera = World.SpawnActor<ACameraActor>(Eye, FRotator(-90, 0, 0));
            if (!Camera) return Complete(false, TEXT("camera unavailable"));
            Player.SetViewTarget(Camera);
            Advance(EStep::Show);
            break;
        }
        case EStep::Show:
            for (int32 ViewIndex = 0; ViewIndex < VisibleViews.Num(); ++ViewIndex)
                if (auto* View = VisibleViews[ViewIndex].Get()) View->SetActorHiddenInGame(ViewIndex >= Count);
            Advance(EStep::Press);
            break;
        case EStep::Press:
            if (Wait < 3) break;
            for (const FKey& Modifier : Modifiers) RoofStackKey(Player, Modifier, IE_Pressed);
            RoofStackKey(Player, ClearKey, IE_Pressed);
            Advance(EStep::Release);
            break;
        case EStep::Release:
            RoofStackKey(Player, ClearKey, IE_Released);
            for (const FKey& Modifier : Modifiers) RoofStackKey(Player, Modifier, IE_Released);
            Advance(EStep::Inspect);
            break;
        case EStep::Inspect:
        {
            const FString Heading = FString::Printf(TEXT("В кадре планов: %d"), Count);
            const FString ExpectedChat = FString::Printf(TEXT("В кадре %d %s для удаления."), Count, LocalizationTargetNouns[Index]);
            const auto View = GEngine->GameViewport->GetGameViewportWidget();
            const auto Window = View ? FSlateApplication::Get().FindWidgetWindow(View.ToSharedRef()) : nullptr;
            const FString Chat = LastChat(World);
            if (Wait == 4) UE_LOG(LogSaveCheckLocalizationCounts, Display, TEXT("expected=%s observed=%s"), *ExpectedChat, *Chat);
            if (!Window || !HasHeading(*Window, Heading) || Chat != ExpectedChat) break;
            const FString Path = Directory / FString::Printf(TEXT("ru-clear-count-%d.png"), Count);
            if (IFileManager::Get().FileSize(*Path) <= 0)
            {
                if (!FScreenshotRequest::IsScreenshotRequested()) FScreenshotRequest::RequestScreenshot(Path, true, false);
                break;
            }
            UE_LOG(LogSaveCheckLocalizationCounts, Display, TEXT("count=%d heading=%s notice=%s"), Count, *Heading, *Chat);
            if (!SendPlanMenuEscape()) return Complete(false, TEXT("Escape did not cancel clearing"));
            Advance(EStep::Cancelled);
            break;
        }
        case EStep::Cancelled:
        {
            if (LastChat(World) != TEXT("Очистка планов в кадре отменена.")) break;
            TArray<FRoofStackPlan> Current;
            if (!ReadRoofStackPlans(World, Current) || Current.Num() != InitialPlans.Num())
                return Complete(false, TEXT("clear cancellation changed saved plan count"));
            for (int32 PlanIndex = 0; PlanIndex < Current.Num(); ++PlanIndex)
                if (Current[PlanIndex].Id != InitialPlans[PlanIndex].Id
                    || !Current[PlanIndex].Anchor.Equals(InitialPlans[PlanIndex].Anchor, 0.01))
                    return Complete(false, TEXT("clear cancellation changed saved plan identity or pose"));
            if (++Index == UE_ARRAY_COUNT(LocalizationTargetCounts)) return Complete(true, TEXT("verified real 1/2/5 clear counts"));
            Advance(EStep::Show);
            break;
        }
        }
        return true;
    }

    bool Tick()
    {
        if (++Total > 1000) return Complete(false, TEXT("world timeout"));
        if (!GEngine || !GEngine->GameViewport || !GEngine->GameViewport->Viewport || !FSlateApplication::IsInitialized())
            return true;
        for (const auto& Context : GEngine->GetWorldContexts())
        {
            auto* World = Context.World();
            if (!World || !World->IsGameWorld() || !World->HasBegunPlay()
                || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
            auto* Save = UFGSaveSession::Get(World);
            auto* Player = World->GetFirstPlayerController();
            if (!Save || !Player || !Player->GetPawn() || !Player->PlayerInput) continue;
            Save->SetAutoSaveEnabled(false);
            return TickWorld(*World, *Player);
        }
        return true;
    }
};
}

FTickerDelegate MakeLocalizationCountsCheck(FString Directory)
{
    FLocalizationCounts Probe;
    Probe.Directory = FPaths::ConvertRelativePathToFull(Directory);
    IFileManager::Get().MakeDirectory(*Probe.Directory, true);
    return FTickerDelegate::CreateLambda([Probe = MoveTemp(Probe)](float) mutable { return Probe.Tick(); });
}
