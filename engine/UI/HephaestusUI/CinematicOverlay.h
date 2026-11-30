#pragma once

#include "UIStyle.h"

namespace Hephaestus {
struct CinematicState;
}

namespace Hephaestus::HephaestusUI {

class UIRenderer;

/// Draws what a playing cinematic puts on screen over everything else: letterbox bars and its titles and subtitles.
/// `layoutSize` is the UI's layout size (UIContext::GetLayoutSize); call after UISystem::Render so the renderer's
/// scale is set. With `guides`, the editor's title-safe and action-safe frames are drawn too.
void DrawCinematicOverlay(const CinematicState& state, UIRenderer& renderer, UIVec2 layoutSize, bool guides = false);

} // namespace Hephaestus::HephaestusUI
