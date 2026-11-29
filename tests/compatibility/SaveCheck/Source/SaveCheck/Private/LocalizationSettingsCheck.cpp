#include "Blueprint/UserWidget.h"
#include "Components/Button.h"
#include "Components/TextBlock.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "FGPlayerController.h"
#include "FGSaveSession.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "Kismet/KismetInternationalizationLibrary.h"
#include "Layout/WidgetPath.h"
#include "Misc/Paths.h"
#include "PlanMenuPointer.h"
#include "UI/FGButtonWidget.h"
#include "UI/FGGameUI.h"
#include "UnrealClient.h"
#include "UObject/UObjectIterator.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Widgets/Layout/SScrollBox.h"

DEFINE_LOG_CATEGORY_STATIC(LogSaveCheckLocalizationSettings, Log, All);

namespace
{
FText FrontEndLabel(UFGButtonWidget& Button)
{
    auto* Getter = Button.FindFunction(TEXT("GetButtonText"));
    const auto* Text = Getter ? CastField<FTextProperty>(Getter->GetReturnProperty()) : nullptr;
    if (!Text || Getter->NumParms != 1) return {};
    FStructOnScope Arguments(Getter);
    Button.ProcessEvent(Getter, Arguments.GetStructMemory());
    return Text->GetPropertyValue_InContainer(Arguments.GetStructMemory());
}

bool WidgetPath(UWidget& Widget, FWidgetPath& Path)
{
    const auto Slate = Widget.GetCachedWidget();
    return Widget.IsVisible() && Slate
        && FSlateApplication::Get().GeneratePathToWidgetUnchecked(Slate.ToSharedRef(), Path);
}

bool ClickKeybindingsTab(UWorld& World)
{
    for (TObjectIterator<UFGButtonWidget> It; It; ++It)
    {
        auto& Tab = **It;
        const auto Slate = Tab.GetCachedWidget();
        if (Tab.IsTemplate() || Tab.GetWorld() != &World || !Tab.IsVisible() || !Slate
            || Slate->GetTickSpaceGeometry().GetLocalSize().IsNearlyZero()
            || !Tab.GetClass()->GetName().StartsWith(TEXT("Widget_FrontEnd_Button"))) continue;
        const FText Label = FrontEndLabel(Tab);
        const FString Source = Label.BuildSourceString().Replace(TEXT(" "), TEXT(""));
        const FString Display = Label.ToString();
        if (!Source.Equals(TEXT("Keybindings"), ESearchCase::IgnoreCase)
            && Display != TEXT("Назначения клавиш")) continue;
        if (auto* Native = Cast<UButton>(Tab.GetWidgetFromName(TEXT("mFrontEndButton"))))
            Native->OnClicked.Broadcast();
        else
            Tab.SimulateKeyPress();
        UE_LOG(LogSaveCheckLocalizationSettings, Display, TEXT("requested_stock_tab=%s label=%s route=UMG"),
            *Tab.GetName(), *Display);
        return true;
    }
    for (const TCHAR* Label : { TEXT("Назначения клавиш"), TEXT("Keybindings") })
        if (ClickPlanMenuButton(Label))
        {
            UE_LOG(LogSaveCheckLocalizationSettings, Display, TEXT("requested_stock_tab=%s route=Slate"), Label);
            return true;
        }
    return false;
}

class FLocalizationSettingsCheck
{
public:
    explicit FLocalizationSettingsCheck(FString InDirectory) : Directory(MoveTemp(InDirectory)) {}

    bool Tick(float)
    {
        if (!GEngine || !FSlateApplication::IsInitialized()) return true;
        for (const FWorldContext& Context : GEngine->GetWorldContexts())
        {
            auto* World = Context.World();
            if (!World || !World->IsGameWorld() || !World->HasBegunPlay()
                || !World->GetMapName().Contains(TEXT("Persistent_Level"))) continue;
            auto* Player = Cast<AFGPlayerController>(World->GetFirstPlayerController());
            auto* UI = Player && Player->GetPawn() ? Player->GetGameUI() : nullptr;
            auto* Save = UFGSaveSession::Get(World);
            if (!UI || !Save) continue;
            Save->SetAutoSaveEnabled(false);
            return Advance(*World, *UI);
        }
        return true;
    }

private:
    enum class EStep { Pause, Options, Keybindings, Row, Frame };

    bool Finish(bool bPass, const TCHAR* Result) const
    {
        UE_LOG(LogSaveCheckLocalizationSettings, Display, TEXT("pass=%d step=%d result=%s frame=%s"),
            bPass, int32(FrameStep), Result, *Frame);
        FPlatformMisc::RequestExit(false);
        return false;
    }

    bool RequestFrame(const TCHAR* Result, bool bPass)
    {
        IFileManager::Get().MakeDirectory(*Directory, true);
        const FString Language = UKismetInternationalizationLibrary::GetCurrentLanguage();
        Frame = FPaths::CreateTempFilename(*Directory,
            *FString::Printf(TEXT("keybindings-%s-%s-"), *Language, bPass ? TEXT("rows") : TEXT("diagnostic")), TEXT(".png"));
        FrameStep = Step;
        Outcome = Result;
        bFramePass = bPass;
        FScreenshotRequest::RequestScreenshot(Frame, true, false);
        Step = EStep::Frame;
        Age = 0;
        return true;
    }

    bool Advance(UWorld& World, UFGGameUI& UI)
    {
        if (++Age > 150)
            return Step == EStep::Frame ? Finish(false, TEXT("Screenshot did not complete"))
                : RequestFrame(TEXT("Timed out on stock keybindings route"), false);
        const auto Next = [this](EStep InStep) { Step = InStep; Age = 0; };
        if (Step == EStep::Pause)
        {
            // The world starts ticking while the FICSIT loading screen is still covering the viewport.
            if (Age < 35) return true;
            if (!UI.IsPauseMenuOpen() && Age % 6 == 5) UI.Native_HandlePauseGamePressed();
            if (UI.IsPauseMenuOpen() && UI.GetPauseMenu())
            {
                UE_LOG(LogSaveCheckLocalizationSettings, Display, TEXT("pause=%s"), *UI.GetPauseMenu()->GetName());
                Next(EStep::Options);
            }
            return true;
        }
        if (Step == EStep::Frame)
            return IFileManager::Get().FileSize(*Frame) > 0 ? Finish(bFramePass, *Outcome) : true;

        auto* Pause = UI.GetPauseMenu();
        if (!Pause) return true;
        if (Step == EStep::Options)
        {
            auto* Options = Pause->GetWidgetFromName(TEXT("mOptions"));
            if (auto* Open = Pause->FindFunction(TEXT("OnOptionsClicked")); Open && Open->ParmsSize == 0)
                Pause->ProcessEvent(Open, nullptr);
            else if (auto* FGButton = Cast<UFGButtonWidget>(Options))
                FGButton->SimulateKeyPress();
            else if (auto* Button = Cast<UButton>(Options))
                Button->OnClicked.Broadcast();
            else return true;
            UE_LOG(LogSaveCheckLocalizationSettings, Display, TEXT("requested_options=%s"), *GetNameSafe(Options));
            Next(EStep::Keybindings);
            return true;
        }

        if (Step == EStep::Keybindings)
        {
            if (ClickKeybindingsTab(World)) Next(EStep::Row);
            return true;
        }

        const FString Language = UKismetInternationalizationLibrary::GetCurrentLanguage();
        const bool bRussian = Language == TEXT("ru") || Language.StartsWith(TEXT("ru-"));
        const TCHAR* Expected = bRussian ? TEXT("Разместить план") : TEXT("Place plan");
        UTextBlock* Label = nullptr;
        FWidgetPath RowPath;
        for (TObjectIterator<UUserWidget> It; It; ++It)
        {
            const auto& Row = **It;
            if (Row.IsTemplate() || Row.GetWorld() != &World
                || !Row.GetClass()->GetName().StartsWith(TEXT("BPW_EnhancedKeybindButton"))) continue;
            auto* Text = Cast<UTextBlock>(Row.GetWidgetFromName(TEXT("mLabel")));
            if (!Text || (Text->GetText().BuildSourceString() != TEXT("Place plan")
                && Text->GetText().ToString() != TEXT("Разместить план"))) continue;
            if (WidgetPath(*Text, RowPath))
            {
                Label = Text;
                break;
            }
        }
        if (!Label)
        {
            VisibleTicks = 0;
            return true;
        }
        if (Label->GetText().ToString() != Expected)
        {
            UE_LOG(LogSaveCheckLocalizationSettings, Error, TEXT("language=%s expected=%s actual=%s"),
                *Language, Expected, *Label->GetText().ToString());
            return RequestFrame(TEXT("Stock keybinding row has the wrong language"), false);
        }

        const FVector2D Size = RowPath.Widgets.Last().Geometry.GetLocalSize();
        const FVector2D Center = RowPath.Widgets.Last().Geometry.LocalToAbsolute(Size / 2);
        const auto RowSlate = Label->GetCachedWidget();
        for (int32 Index = RowPath.Widgets.Num() - 2; Index >= 0; --Index)
        {
            const FArrangedWidget& Parent = RowPath.Widgets[Index];
            if (Parent.Widget->GetType() != TEXT("SScrollBox")) continue;
            const FVector2D Local = Parent.Geometry.AbsoluteToLocal(Center);
            const FVector2D ScrollSize = Parent.Geometry.GetLocalSize();
            if (Size.IsNearlyZero() || Local.Y < Size.Y || Local.Y + Size.Y > ScrollSize.Y)
            {
                VisibleTicks = 0;
                StaticCastSharedRef<SScrollBox>(Parent.Widget)->ScrollDescendantIntoView(
                    RowSlate, false, EDescendantScrollDestination::Center);
                return true;
            }
            break;
        }
        if (++VisibleTicks < 3) return true;

        UE_LOG(LogSaveCheckLocalizationSettings, Display, TEXT("language=%s widget=%s label=%s"),
            *Language, *Label->GetPathName(), Expected);
        return RequestFrame(TEXT("Stock keybinding row verified"), true);
    }

    FString Directory;
    FString Frame;
    FString Outcome;
    EStep Step = EStep::Pause;
    EStep FrameStep = EStep::Pause;
    int32 Age = 0;
    int32 VisibleTicks = 0;
    bool bFramePass = false;
};
}

FTickerDelegate MakeLocalizationSettingsCheck(FString Directory)
{
    const auto Check = MakeShared<FLocalizationSettingsCheck>(MoveTemp(Directory));
    return FTickerDelegate::CreateLambda([Check](float Delta) { return Check->Tick(Delta); });
}
