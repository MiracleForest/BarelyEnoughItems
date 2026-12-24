#pragma once

#include "core/model/RecipeView.h"

#include <optional>

class ContainerManagerController;

namespace bei::actions::remote {
void install();
void uninstall();

// nullopt means no negotiated support: run the original vanilla path. Never retry an
// already submitted request through vanilla, including on timeout or refusal.
std::optional<bool> transfer(ContainerManagerController&, core::RecipeView const&, bool maximum, int grid = 0);
std::optional<bool> give(core::ItemKey const&, int count, int aux);
} // namespace bei::actions::remote
