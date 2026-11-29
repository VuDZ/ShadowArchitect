#include "ShadowPlan.h"
#include "EnhancedInputComponent.h"
#include "Engine/GameViewportClient.h"
#include "FGPlayerInput.h"
#include "Framework/Application/SlateApplication.h"
#include "GameFramework/PlayerController.h"
#include "GameFramework/PlayerInput.h"
#include "TimerManager.h"
#include "Widgets/SWidget.h"

#define LOCTEXT_NAMESPACE "ShadowControls"

namespace
{
const FName PlanningModeMapping(TEXT("ShadowArchitect.PlanningMode"));

bool IsBuildPreviewShortcutPressed(const UPlayerInput& Input, const FInputChord& Chord)
{
    return Input.WasJustPressed(Chord.Key) && Input.IsCtrlPressed() == Chord.bCtrl
        && Input.IsShiftPressed() == Chord.bShift && Input.IsAltPressed() == Chord.bAlt
        && Input.IsCmdPressed() == Chord.bCmd;
}

bool HasPlanningModeModifiers(const UFGPlayerInput& Input)
{
    FKey Primary;
    TArray<FKey> Modifiers;
    if (!Input.GetCurrentMappingForAction(PlanningModeMapping, Primary, Modifiers) || !Primary.IsValid()) return false;
    const auto UsesModifier = [&Primary, &Modifiers](const FKey& Left, const FKey& Right)
    {
        return Primary == Left || Primary == Right || Modifiers.Contains(Left) || Modifiers.Contains(Right);
    };
    return Input.IsCtrlPressed() == UsesModifier(EKeys::LeftControl, EKeys::RightControl)
        && Input.IsShiftPressed() == UsesModifier(EKeys::LeftShift, EKeys::RightShift)
        && Input.IsAltPressed() == UsesModifier(EKeys::LeftAlt, EKeys::RightAlt)
        && Input.IsCmdPressed() == UsesModifier(EKeys::LeftCommand, EKeys::RightCommand);
}
}

bool AShadowPlanSubsystem::CanUsePlanControls(const APlayerController& Player)
{
    UGameViewportClient* Viewport = Player.GetWorld()->GetGameViewport();
    if (Player.IsPaused() || Player.bShowMouseCursor || !Viewport || Viewport->IgnoreInput()) return false;
    if (!FSlateApplication::IsInitialized()) return true;

    const TSharedPtr<SWidget> Focus = FSlateApplication::Get().GetKeyboardFocusedWidget();
    return !Focus || !Focus->GetTypeAsString().Contains(TEXT("EditableText"));
}

void AShadowPlanSubsystem::BindControls()
{
    APlayerController* PC = GetWorld()->GetFirstPlayerController();
    auto* PlayerInput = IsValid(PC) && PC->IsLocalController() ? Cast<UFGPlayerInput>(PC->PlayerInput) : nullptr;
    auto Retry = [this]()
    {
        GetWorldTimerManager().SetTimer(InputRetry, this, &AShadowPlanSubsystem::BindControls, 0.5f, false);
    };
    if (!PlayerInput) { Retry(); return; }

    struct FControl
    {
        FName Mapping;
        void (AShadowPlanSubsystem::*Handler)();
        const UInputAction* Action = nullptr;
    };
    FControl Controls[] = {
        { TEXT("ShadowArchitect.Place"), &AShadowPlanSubsystem::Place },
        { PlanningModeMapping, &AShadowPlanSubsystem::TogglePlanningMode },
        { TEXT("ShadowArchitect.PlacementSupport"), &AShadowPlanSubsystem::TogglePlacementSupport },
        { TEXT("ShadowArchitect.Select"), &AShadowPlanSubsystem::SelectNext },
        { TEXT("ShadowArchitect.SelectUnderCrosshair"), &AShadowPlanSubsystem::SelectPlanUnderCrosshair },
        { TEXT("ShadowArchitect.Move"), &AShadowPlanSubsystem::MoveSelected },
        { TEXT("ShadowArchitect.Delete"), &AShadowPlanSubsystem::DeleteSelected },
        { TEXT("ShadowArchitect.Visibility"), &AShadowPlanSubsystem::ToggleVisibility },
        { TEXT("ShadowArchitect.View"), &AShadowPlanSubsystem::CycleView },
        { TEXT("ShadowArchitect.ClearInView"), &AShadowPlanSubsystem::RequestClearInView },
        { TEXT("ShadowArchitect.OpenPlanMenu"), &AShadowPlanSubsystem::OpenPlanMenu }
    };
    for (FControl& Control : Controls)
    {
        Control.Action = PlayerInput->FindActionByMappableActionName(Control.Mapping);
        if (!Control.Action) { Retry(); return; }
    }
    if (!ImportLegacyKeybindings(*PC)) { Retry(); return; }

    CreateInputComponent(UEnhancedInputComponent::StaticClass());
    auto* Input = CastChecked<UEnhancedInputComponent>(InputComponent);
    const FInputChord BuildBinding = BuildPreviewChord.IsValidChord()
        ? BuildPreviewChord : FInputChord(EKeys::F8, true, true, false, false);
    for (const FControl& Control : Controls)
    {
        Input->BindActionInstanceLambda(Control.Action, ETriggerEvent::Triggered,
            [Owner = TWeakObjectPtr<AShadowPlanSubsystem>(this), Handler = Control.Handler, BuildBinding](const FInputActionInstance&)
            {
                if (auto* PlansActor = Owner.Get())
                {
                    const APlayerController* Player = PlansActor->GetWorld()->GetFirstPlayerController();
                    if (!IsValid(Player) || !CanUsePlanControls(*Player)) return;
                    if (Handler == &AShadowPlanSubsystem::TogglePlanningMode)
                    {
                        // Plain F8 shares its key with legacy placement and build preview chords.
                        const auto* CurrentInput = Cast<UFGPlayerInput>(Player->PlayerInput);
                        if (!CurrentInput || !HasPlanningModeModifiers(*CurrentInput)
                            || IsBuildPreviewShortcutPressed(*CurrentInput, BuildBinding)) return;
                    }
                    (PlansActor->*Handler)();
                }
            });
    }
    Input->UInputComponent::BindKey(BuildBinding, IE_Pressed, this,
        &AShadowPlanSubsystem::OpenSelectedBuildPreview).bConsumeInput = false;
    EnableInput(PC);
    StartPlanningControls();

    const FText Key = KeybindingHint(*PC, TEXT("ShadowArchitect.Place"));
    FFormatNamedArguments Arguments{
        { TEXT("Count"), Plans.Num() },
        { TEXT("Command"), FText::AsCultureInvariant(TEXT("/shadowplace")) }
    };
    if (Key.IsEmpty())
        Notify(FText::Format(LOCTEXT("ReadyWithCommand", "Ready. {Count} saved {Count}|plural(zero=plans,one=plan,two=plans,few=plans,many=plans,other=plans). Place with {Command}."), Arguments));
    else
    {
        Arguments.Add(TEXT("Key"), Key);
        Notify(FText::Format(LOCTEXT("ReadyWithKey", "Ready. {Count} saved {Count}|plural(zero=plans,one=plan,two=plans,few=plans,many=plans,other=plans). Place with {Key} or {Command}."), Arguments));
    }
}

#undef LOCTEXT_NAMESPACE
