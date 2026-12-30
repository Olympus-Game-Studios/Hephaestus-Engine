#pragma once

#include "HUICommon.h"
#include "UIFontAtlas.h"
#include "../UIRenderer.h"

#include <memory>
#include <string>
#include <vector>

namespace Hephaestus::HephaestusUI {

/**
 * HUIGeometryBuilder.h
 *
 * Converts the renderer-independent HUI draw command list into batched quad
 * geometry (UIBatchData). Pure CPU work with no GPU dependency:
 *
 *   - Resolves images through a UITextureResolver callback
 *   - Resolves fonts through an IFontAtlasProvider callback (lazy rasterization)
 *   - Applies opacity, borders, rounded corners, scale modes, alignment,
 *     clipping/scissor tracking, and draw ordering
 *
 * The GPU backend uploads the produced buffers and submits the batches in
 * order; headless tests can feed the same input and assert on the geometry.
 */

/** Where an image of texWidth x texHeight is drawn inside rect for a scale mode, and which pixels of it show. */
struct UIImagePlacement {
    UIRect destination;
    UIRect source;
};
UIImagePlacement PlaceImage(const UIRect& rect, float texWidth, float texHeight, UIImageScaleMode scaleMode);

/** File for a HUI imageId: an existing absolute path, else under projectRoot with or without "assets/". Empty if none. */
std::string ResolveHUIImagePath(const std::string& projectRoot, const std::string& imageId);

/** Folders searched for HUI fonts (each also as <folder>/fonts): the project, its assets and fonts, then the
 *  engine's bundled fonts (assets/ beside the editor, .engine/ in a packaged game). */
std::vector<std::string> HUIFontSearchPaths(const std::string& projectRoot);

/** One line of text as the game renderer lays it out, in pixels from the line's left edge; all 0 when no font loads.
 *  width is the advance (where the next text would start); inkLeft/inkRight bound the drawn pixels. */
struct UITextMeasure {
    float width = 0.0f;
    float inkLeft = 0.0f;
    float inkRight = 0.0f;
};
UITextMeasure MeasureHUIText(const std::string& projectRoot, const std::string& text, const UIFontKey& key,
                             float letterSpacing = 0.0f);

class IFontAtlasProvider {
public:
    virtual ~IFontAtlasProvider() = default;
    /** Return a loaded atlas for the key (creating it if necessary), or nullptr. */
    virtual UIFontAtlas* GetOrCreateAtlas(const UIFontKey& key) = 0;
};

class HUIGeometryBuilder {
public:
    /** Reset per-frame state. */
    void Reset();

    /**
     * Convert commands into vertex/index/batch data.
     * @param commands       Renderer-independent draw commands (paint order)
     * @param viewport       Logical viewport size in pixels
     * @param resolveTexture Callback mapping an imageId to a texture slot
     * @param fonts          Font atlas provider
     */
    UIBatchData Build(const std::vector<UIDrawCommand>& commands,
                      const UIVec2& viewport,
                      const UITextureResolver& resolveTexture,
                      IFontAtlasProvider& fonts);

private:
    using VertexIndex = std::uint32_t;

    void EmitQuad(const UIRect& rect, float u0, float v0, float u1, float v1,
                  const UIColor& color, float opacity, float cornerRadius,
                  int32_t textureSlot, int zOrder);

    void EmitRect(const UIRect& rect, const UIColor& fill, float fillOpacity,
                  const UIColor& border, float borderWidth, float cornerRadius,
                  float commandOpacity, const std::string& backgroundImageId,
                  UIColor imageTint, UIImageScaleMode imageScaleMode,
                  const UITextureResolver& resolveTexture, int zOrder);

    void EmitImage(const UIRect& rect, const std::string& imageId,
                   UIColor tint, UIImageScaleMode scaleMode, float opacity,
                   int zOrder, const UITextureResolver& resolveTexture);

    void EmitImageQuad(const UIRect& rect, const UITextureInfo& tex,
                       UIImageScaleMode scaleMode, UIColor tint,
                       float opacity, float cornerRadius, int zOrder);

    void EmitText(const UIDrawTextCommand& command, IFontAtlasProvider& fonts);

    void EmitPath(const UIDrawPathCommand& command);

    /** Continue the current batch, or start a new one when the texture or scissor changes. */
    void UseBatch(int32_t textureSlot, int zOrder);

    UIRect CurrentClip() const;

    UIBatchData m_Data;
    std::vector<UIRect> m_ClipStack;
    bool m_HasBatch = false;
    UIBatch m_CurrentBatch{};
    UIVec2 m_Viewport{};
};

} // namespace Hephaestus::HephaestusUI