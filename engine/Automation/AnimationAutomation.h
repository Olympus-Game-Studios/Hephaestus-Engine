#pragma once

namespace Hephaestus::Automation {

class AutomationService;

/// animation.* and sequence.* tools: animatable properties, clip and sequence assets, timeline sequences, binding
/// and scrubbing. They use the same registry, asset format and player as the editor and the game.
void RegisterAnimationAutomation(AutomationService& service);

} // namespace Hephaestus::Automation
