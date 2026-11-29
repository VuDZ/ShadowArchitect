#pragma once

#include "Containers/StringView.h"

enum class EPlanMenuPointer { Hover, Down, Up };

bool ClickPlanMenuButton(FStringView Label);
bool SendPlanMenuPointer(FStringView Label, EPlanMenuPointer Action);
bool IsPlanMenuButtonVisible(FStringView Label);
bool SendPlanMenuEscape();
