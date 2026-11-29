#include "Blueprint/UserWidget.h"
#include "Components/Button.h"
#include "Components/TextBlock.h"
#include "Containers/Ticker.h"
#include "Engine/Engine.h"
#include "Engine/World.h"
#include "FGGameUserSettings.h"
#include "FGInputLibrary.h"
#include "FGPlayerController.h"
#include "FGSaveSession.h"
#include "Framework/Application/SlateApplication.h"
#include "HAL/FileManager.h"
#include "Kismet/KismetInternationalizationLibrary.h"
#include "Layout/WidgetPath.h"
#include "Misc/CommandLine.h"
#include "Misc/ConfigCacheIni.h"
#include "Misc/Parse.h"
#include "Misc/Paths.h"
#include "PlanMenuPointer.h"
#include "UI/FGButtonWidget.h"
#include "UI/FGGameUI.h"
#include "UnrealClient.h"
#include "UObject/UObjectIterator.h"
#include "UObject/StructOnScope.h"
#include "UObject/UnrealType.h"
#include "Widgets/Layout/SScrollBox.h"
#include "Widgets/SWindow.h"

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

bool ClickBindingButton(UButton& Button)
{
    FWidgetPath Path;
    if (!WidgetPath(Button, Path)) return false;
    const auto& Geometry = Path.Widgets.Last().Geometry;
    const FVector2D Position = Geometry.LocalToAbsolute(Geometry.GetLocalSize() * 0.5);
    auto& Slate = FSlateApplication::Get();
    const auto Hit = Slate.LocateWindowUnderMouse(Position, Slate.GetInteractiveTopLevelWindows());
    if (!Hit.IsValid() || !Hit.ContainsWidget(Button.GetCachedWidget().Get())) return false;
    const FVector2D Previous = Slate.GetCursorPos();
    Slate.SetCursorPos(Position);
    Slate.ProcessMouseMoveEvent(FPointerEvent(FSlateApplication::CursorPointerIndex, Position, Previous, {}, FKey(), 0, FModifierKeysState()));
    const FPointerEvent Down(FSlateApplication::CursorPointerIndex, Position, Position,
        { EKeys::LeftMouseButton }, EKeys::LeftMouseButton, 0, FModifierKeysState());
    const FPointerEvent Up(FSlateApplication::CursorPointerIndex, Position, Position,
        {}, EKeys::LeftMouseButton, 0, FModifierKeysState());
    const bool bDown = Slate.ProcessMouseButtonDownEvent(Hit.GetWindow()->GetNativeWindow(), Down);
    return Slate.ProcessMouseButtonUpEvent(Up) && bDown;
}

class FLocalizationSettingsCheck
{
public:
    FLocalizationSettingsCheck(FString InDirectory, bool bInPlanningMode, bool bInRebindPlanning)
        : Directory(MoveTemp(InDirectory)), bPlanningMode(bInPlanningMode), bRebindPlanning(bInRebindPlanning) {}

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
    enum class EStep { Pause, Options, Keybindings, Row, Rebind, Frame };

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
        if (Step == EStep::Rebind)
        {
            auto& Slate = FSlateApplication::Get();
            const FKeyEvent Event(EKeys::F2, FModifierKeysState(), FInputDeviceId::CreateFromInternalId(0), false, 0, 0, 0);
            if (Age == 1) Slate.ProcessKeyDownEvent(Event);
            if (Age == 2) Slate.ProcessKeyUpEvent(Event);
            if (Age < 6) return true;
            FKey Actual;
            TArray<FKey> Modifiers;
            if (!UFGInputLibrary::GetCurrentMappingForAction(World.GetFirstPlayerController(), TEXT("ShadowArchitect.PlanningMode"), Actual, Modifiers)
                || Actual != EKeys::F2 || !Modifiers.IsEmpty()) return true;
            if (auto* Settings = UFGGameUserSettings::GetFGGameUserSettings()) Settings->SaveSettings();
            UE_LOG(LogSaveCheckLocalizationSettings, Display, TEXT("rebind_route=stock_menu_pointer old=F8 new=F2"));
            return RequestFrame(TEXT("Rebound planning mode through stock keybindings"), true);
        }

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
        const TCHAR* English = bPlanningMode ? TEXT("Toggle planning mode") : TEXT("Place plan");
        const TCHAR* Russian = bPlanningMode ? TEXT("Переключить режим планирования") : TEXT("Разместить план");
        const TCHAR* Expected = bRussian ? Russian : English;
        UTextBlock* Label = nullptr;
        UButton* KeyButton = nullptr;
        FWidgetPath RowPath;
        for (TObjectIterator<UUserWidget> It; It; ++It)
        {
            const auto& Row = **It;
            if (Row.IsTemplate() || Row.GetWorld() != &World
                || !Row.GetClass()->GetName().StartsWith(TEXT("BPW_EnhancedKeybindButton"))) continue;
            auto* Text = Cast<UTextBlock>(Row.GetWidgetFromName(TEXT("mLabel")));
            if (!Text || (Text->GetText().BuildSourceString() != English && Text->GetText().ToString() != Russian)) continue;
            if (WidgetPath(*Text, RowPath))
            {
                Label = Text;
                KeyButton = Cast<UButton>(Row.GetWidgetFromName(TEXT("mKeyButton")));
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
        if (bRebindPlanning)
        {
            FString Profile;
            const auto* UserSettings = GConfig->FindBranch(FName(*GGameUserSettingsIni), GGameUserSettingsIni);
            if (!FParse::Value(FCommandLine::Get(), TEXT("UserDir="), Profile) || Profile.IsEmpty() || !UserSettings
                || !FPaths::IsUnderDirectory(UserSettings->IniPath, FPaths::ProjectUserDir()))
                return Finish(false, TEXT("write test requires a separate -UserDir profile"));
            FKey Current;
            TArray<FKey> Modifiers;
            if (!UFGInputLibrary::GetCurrentMappingForAction(World.GetFirstPlayerController(), TEXT("ShadowArchitect.PlanningMode"), Current, Modifiers)
                || Current != EKeys::F8 || !Modifiers.IsEmpty() || !IsValid(KeyButton) || !ClickBindingButton(*KeyButton))
                return RequestFrame(TEXT("Could not click stock F8 planning keybind"), false);
            Next(EStep::Rebind);
            return true;
        }
        return RequestFrame(TEXT("Stock keybinding row verified"), true);
    }

    FString Directory;
    FString Frame;
    FString Outcome;
    bool bPlanningMode;
    bool bRebindPlanning;
    EStep Step = EStep::Pause;
    EStep FrameStep = EStep::Pause;
    int32 Age = 0;
    int32 VisibleTicks = 0;
    bool bFramePass = false;
};
}

FTickerDelegate MakeLocalizationSettingsCheck(FString Directory, bool bPlanningMode, bool bRebindPlanning)
{
    const auto Check = MakeShared<FLocalizationSettingsCheck>(MoveTemp(Directory), bPlanningMode, bRebindPlanning);
    return FTickerDelegate::CreateLambda([Check](float Delta) { return Check->Tick(Delta); });
}
