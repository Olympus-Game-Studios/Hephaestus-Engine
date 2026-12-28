#include "CinematicOverlay.h"

#include "UIRenderer.h"

#include "../../Animation/Timeline.h"

#include <algorithm>

namespace Hephaestus::HephaestusUI {
namespace {

constexpr int kOverlayZ = 100000; // above any game UI

UIColor Rgba(uint32_t rgba, float opacity)
{
    return {((rgba >> 24) & 0xFF) / 255.0f, ((rgba >> 16) & 0xFF) / 255.0f, ((rgba >> 8) & 0xFF) / 255.0f,
            (rgba & 0xFF) / 255.0f * opacity};
}

void Frame(UIRenderer& renderer, const UIRect& r, UIColor colour)
{
    UIDrawRectCommand c;
    c.rect = r;
    c.fillColor = UIColor::Transparent();
    c.borderColor = colour;
    c.borderWidth = 1.0f;
    c.zOrder = kOverlayZ;
    renderer.DrawRect(c);
}

} // namespace

void DrawCinematicOverlay(const CinematicState& state, UIRenderer& renderer, UIVec2 size, bool guides)
{
    if (size.x <= 0.0f || size.y <= 0.0f) return;
    // The picture area: bars top and bottom (or at the sides) for the letterbox's shape.
    UIRect picture{0.0f, 0.0f, size.x, size.y};
    if (state.letterbox > 0.0f) {
        const float aspect = size.x / size.y;
        UIDrawRectCommand bar;
        bar.fillColor = UIColor::Black();
        bar.zOrder = kOverlayZ - 1;
        if (state.letterbox > aspect) {
            const float h = size.x / state.letterbox;
            const float band = (size.y - h) * 0.5f;
            picture = {0.0f, band, size.x, h};
            bar.rect = {0.0f, 0.0f, size.x, band};
            renderer.DrawRect(bar);
            bar.rect = {0.0f, size.y - band, size.x, band};
            renderer.DrawRect(bar);
        } else if (state.letterbox < aspect) {
            const float w = size.y * state.letterbox;
            const float band = (size.x - w) * 0.5f;
            picture = {band, 0.0f, w, size.y};
            bar.rect = {0.0f, 0.0f, band, size.y};
            renderer.DrawRect(bar);
            bar.rect = {size.x - band, 0.0f, band, size.y};
            renderer.DrawRect(bar);
        }
    }
    if (guides) {
        const UIColor guide{1.0f, 1.0f, 1.0f, 0.35f};
        for (const float inset : {0.05f, 0.1f}) { // action safe, title safe
            Frame(renderer, {picture.x + picture.width * inset, picture.y + picture.height * inset, picture.width * (1.0f - 2.0f * inset),
                             picture.height * (1.0f - 2.0f * inset)},
                  guide);
        }
    }
    // Titles are laid out on a 1080-line picture, so they keep their size and place at any resolution.
    const float scale = picture.height / 1080.0f;
    for (const auto* list : {&state.titles, &state.warmTitles}) for (const ActiveTitle& title : *list) {
        std::string text = title.speaker.empty() ? title.text : title.speaker + ": " + title.text;
        const float points = title.size * scale;
        const int lines = 1 + static_cast<int>(std::count(text.begin(), text.end(), '\n'));
        UIDrawTextCommand c;
        c.text = std::move(text);
        c.fontFamily = "Default";
        c.fontSize = points;
        c.bold = title.style == TitleStyle::Title || title.style == TitleStyle::LowerThird;
        c.wordWrap = true;
        c.alignment = title.style == TitleStyle::LowerThird ? UITextAlignment::Left : UITextAlignment::Center;
        c.textColor = Rgba(title.colour, 1.0f);
        c.opacity = std::clamp(title.opacity, 0.0f, 1.0f) * c.textColor.a;
        c.textColor.a = 1.0f;
        c.shadow = true;
        c.shadowColor = {0.0f, 0.0f, 0.0f, 0.8f};
        c.shadowOffset = {2.0f * scale, 2.0f * scale};
        c.zOrder = kOverlayZ;
        const float width = picture.width * (title.style == TitleStyle::LowerThird ? 0.5f : 0.8f);
        const float height = points * 1.5f * static_cast<float>(lines + 1);
        const float x = picture.x + picture.width * title.x;
        const float y = picture.y + picture.height * title.y;
        c.rect = {title.style == TitleStyle::LowerThird ? x : x - width * 0.5f, y - height * 0.5f, width, height};
        renderer.DrawText(c);
    }
}

} // namespace Hephaestus::HephaestusUI
