#pragma once

#include "UIStyle.h"

#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace Hephaestus::HephaestusUI {

struct UIDrawRectCommand {
    UIRect rect;
    UIColor fillColor;
    UIColor borderColor;
    float borderWidth = 0.0f;
    float cornerRadius = 0.0f;
    float opacity = 1.0f;
    int zOrder = 0;
    std::string backgroundImageId;
    UIImageScaleMode imageScaleMode = UIImageScaleMode::Stretch;
    UIColor imageTint = UIColor::White();
};

struct UIDrawImageCommand {
    UIRect rect;
    std::string imageId;
    UIColor tint = UIColor::White();
    UIImageScaleMode scaleMode = UIImageScaleMode::Stretch;
    float opacity = 1.0f;
    int zOrder = 0;
};

struct UIDrawTextCommand {
    UIRect rect;
    std::string text;
    std::string fontFamily;
    float fontSize = 16.0f;
    bool bold = false;
    bool italic = false;
    UITextAlignment alignment = UITextAlignment::Left;
    bool wordWrap = false;
    UIColor textColor = UIColor::White();
    float opacity = 1.0f;
    int zOrder = 0;
    bool shadow = false;
    UIColor shadowColor = {0.0f, 0.0f, 0.0f, 0.5f};
    UIVec2 shadowOffset = {1.0f, 1.0f};
    float letterSpacing = 0.0f; // extra space after each character, pixels like fontSize
};

struct UIPathGeometry;

/// Filled outlines (UIPath): geometry points are drawn at origin + point * scale, in viewport pixels.
struct UIDrawPathCommand {
    std::shared_ptr<const UIPathGeometry> geometry;
    UIVec2 origin;
    float scale = 1.0f;
    UIColor color = UIColor::White();
    float opacity = 1.0f;
    int zOrder = 0;
};

struct UIPushClipRectCommand {
    UIRect rect;
};

struct UIPopClipRectCommand {};

using UIDrawCommand = std::variant<UIDrawRectCommand,
                                   UIDrawImageCommand,
                                   UIDrawTextCommand,
                                   UIPushClipRectCommand,
                                   UIPopClipRectCommand,
                                   UIDrawPathCommand>;

class UIRenderer {
public:
    void Reset();
    /// Viewport pixels per layout unit: commands are recorded in layout units and stored in pixels.
    void SetScale(float scale) { m_Scale = scale > 0.0f ? scale : 1.0f; }
    [[nodiscard]] float GetScale() const { return m_Scale; }

    void DrawRect(const UIDrawRectCommand& command);
    void DrawImage(const UIDrawImageCommand& command);
    void DrawText(const UIDrawTextCommand& command);
    void DrawPath(const UIDrawPathCommand& command);
    void PushClipRect(const UIRect& rect);
    void PopClipRect();

    [[nodiscard]] const std::vector<UIDrawCommand>& GetDrawCommands() const;

private:
    std::vector<UIDrawCommand> m_Commands;
    float m_Scale = 1.0f;
};

} // namespace Hephaestus::HephaestusUI
