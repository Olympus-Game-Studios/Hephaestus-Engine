/**
 * HUIRendererTests.cpp
 *
 * Headless (no GPU) tests for the HephaestusUI command-generation, layout,
 * hit-testing, visibility, ordering, and the Vulkan-backend geometry
 * conversion layer (Stage 8A).
 *
 * Usage: HUIRendererTests <repoRoot>
 */

#include "../UI/HephaestusUI/HUIAsset.h"
#include "../UI/HephaestusUI/UIButton.h"
#include "../UI/HephaestusUI/UICanvas.h"
#include "../UI/HephaestusUI/UIContext.h"
#include "../UI/HephaestusUI/UIElement.h"
#include "../UI/HephaestusUI/UIImage.h"
#include "../UI/HephaestusUI/UIPanel.h"
#include "../UI/HephaestusUI/UIPath.h"
#include "../UI/HephaestusUI/UIRenderer.h"
#include "../UI/HephaestusUI/UIScreen.h"
#include "../UI/HephaestusUI/UISystem.h"
#include "../UI/HephaestusUI/UIText.h"
#include "../UI/HephaestusUI/UIVerticalBox.h"
#include "../UI/HephaestusUI/Rendering/HUIGeometryBuilder.h"
#include "../UI/HephaestusUI/Rendering/UIFontAtlas.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <variant>
#include <vector>

#include "../UI/HephaestusUI/UIDynamicImages.h"

namespace HUI = Hephaestus::HephaestusUI;

namespace {

bool g_Ok = true;

bool Check(bool condition, const std::string& message) {
    if (!condition) {
        std::printf("[FAIL] %s\n", message.c_str());
        g_Ok = false;
    } else {
        std::printf("[PASS] %s\n", message.c_str());
    }
    return condition;
}

bool Near(float a, float b, float epsilon = 0.01f) {
    return std::abs(a - b) <= epsilon;
}

// ─────────────────────────────────────────────────────────────────────────────
// Helpers
// ─────────────────────────────────────────────────────────────────────────────

std::shared_ptr<HUI::UIScreen> MakeScreen(float width, float height) {
    auto screen = std::make_shared<HUI::UIScreen>("TestScreen");
    screen->SetViewportSize({width, height});
    return screen;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: draw command generation for a panel/text/button/image hierarchy
// ─────────────────────────────────────────────────────────────────────────────

bool TestDrawCommandGeneration() {
    bool local = true;
    auto screen = MakeScreen(1280, 720);
    HUI::UIElement* root = screen->GetRootCanvas();

    auto panel = std::make_unique<HUI::UIPanel>();
    HUI::UIStyle panelStyle;
    panelStyle.backgroundColor = {0.2f, 0.4f, 0.6f, 1.0f};
    panel->SetOwnedStyle(panelStyle);
    panel->SetPosition({10, 20});
    panel->SetSize({200, 120});
    HUI::UIElement* panelRaw = root->AddChild(std::move(panel));

    auto text = std::make_unique<HUI::UIText>("Hello HUI");
    text->SetPosition({0, 0});
    text->SetSize({180, 30});
    panelRaw->AddChild(std::move(text));

    auto button = std::make_unique<HUI::UIButton>("Click");
    button->SetPosition({10, 50});
    button->SetSize({120, 40});
    panelRaw->AddChild(std::move(button));

    auto image = std::make_unique<HUI::UIImage>("assets/textures/test.png");
    image->SetPosition({10, 100});
    image->SetSize({40, 40});
    panelRaw->AddChild(std::move(image));

    screen->GetRootCanvas()->UpdateLayout();

    HUI::UIRenderer renderer;
    screen->Draw(renderer);
    const auto& commands = renderer.GetDrawCommands();

    int rectCount = 0, textCount = 0, imageCount = 0;
    for (const auto& cmd : commands) {
        if (std::get_if<HUI::UIDrawRectCommand>(&cmd)) ++rectCount;
        else if (std::get_if<HUI::UIDrawTextCommand>(&cmd)) ++textCount;
        else if (std::get_if<HUI::UIDrawImageCommand>(&cmd)) ++imageCount;
    }

    // Panel rect (1) + button rect (1) = 2 rects; text: 2 (panel text + button label).
    if (!Check(rectCount == 2, "rect commands == 2 (panel + button)")) local = false;
    if (!Check(textCount == 2, "text commands == 2 (panel text + button label)")) local = false;
    if (!Check(imageCount == 1, "image command == 1")) local = false;

    // Verify the first command is the panel rect with correct geometry.
    if (!commands.empty()) {
        if (const auto* rect = std::get_if<HUI::UIDrawRectCommand>(&commands.front())) {
            if (!Check(Near(rect->rect.x, 10) && Near(rect->rect.y, 20), "panel rect x/y")) local = false;
            if (!Check(Near(rect->rect.width, 200) && Near(rect->rect.height, 120), "panel rect size")) local = false;
        } else {
            Check(false, "first command is a rect");
            local = false;
        }
    }
    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: anchors and layouts produce the expected bounds
// ─────────────────────────────────────────────────────────────────────────────

bool TestLayoutAnchors() {
    bool local = true;
    const float W = 1280, H = 720;

    auto screen = MakeScreen(W, H);
    HUI::UIElement* root = screen->GetRootCanvas();

    auto topRight = std::make_unique<HUI::UIPanel>();
    topRight->SetSize({100, 50});
    topRight->SetAnchor({HUI::UIAnchorPreset::TopRight});
    root->AddChild(std::move(topRight));

    auto bottomLeft = std::make_unique<HUI::UIPanel>();
    bottomLeft->SetSize({100, 50});
    bottomLeft->SetAnchor({HUI::UIAnchorPreset::BottomLeft});
    root->AddChild(std::move(bottomLeft));

    auto center = std::make_unique<HUI::UIPanel>();
    center->SetSize({200, 100});
    center->SetAnchor({HUI::UIAnchorPreset::Center});
    root->AddChild(std::move(center));

    auto stretch = std::make_unique<HUI::UIPanel>();
    stretch->SetAnchor({HUI::UIAnchorPreset::Stretch});
    root->AddChild(std::move(stretch));

    screen->GetRootCanvas()->UpdateLayout();

    const auto& children = root->GetChildren();
    const HUI::UIRect tr = children[0]->GetLayoutRect();
    const HUI::UIRect bl = children[1]->GetLayoutRect();
    const HUI::UIRect ct = children[2]->GetLayoutRect();
    const HUI::UIRect st = children[3]->GetLayoutRect();

    if (!Check(Near(tr.x, W - 100) && Near(tr.y, 0), "TopRight anchored at (W-w, 0)")) local = false;
    if (!Check(Near(bl.x, 0) && Near(bl.y, H - 50), "BottomLeft anchored at (0, H-h)")) local = false;
    if (!Check(Near(ct.x, (W - 200) / 2) && Near(ct.y, (H - 100) / 2), "Center anchored at center")) local = false;
    if (!Check(Near(st.width, W) && Near(st.height, H) && Near(st.x, 0) && Near(st.y, 0), "Stretch fills viewport")) local = false;

    // Vertical box stacks children.
    auto vbox = std::make_unique<HUI::UIVerticalBox>();
    vbox->SetPosition({0, 0});
    vbox->SetSize({300, 300});
    vbox->SetSpacing(10);
    auto a = std::make_unique<HUI::UIPanel>();
    a->SetSize({100, 40});
    auto b = std::make_unique<HUI::UIPanel>();
    b->SetSize({100, 40});
    auto c = std::make_unique<HUI::UIPanel>();
    c->SetSize({100, 40});
    vbox->AddChild(std::move(a));
    vbox->AddChild(std::move(b));
    vbox->AddChild(std::move(c));
    root->AddChild(std::move(vbox));

    screen->GetRootCanvas()->UpdateLayout();
    const auto& vboxChildren = root->GetChildren().back()->GetChildren();
    const float y0 = vboxChildren[0]->GetLayoutRect().y;
    const float y1 = vboxChildren[1]->GetLayoutRect().y;
    const float y2 = vboxChildren[2]->GetLayoutRect().y;
    if (!Check(Near(y1 - y0, 50) && Near(y2 - y1, 50), "VBox stacks children with spacing")) local = false;

    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: input hit-testing uses the same bounds the renderer consumes
// ─────────────────────────────────────────────────────────────────────────────

bool TestHitTesting() {
    bool local = true;
    auto screen = MakeScreen(1280, 720);
    HUI::UIElement* root = screen->GetRootCanvas();

    auto button = std::make_unique<HUI::UIButton>("HitMe");
    button->SetPosition({100, 100});
    button->SetSize({200, 50});
    bool clicked = false;
    bool hovered = false;
    button->SetOnClicked([&]() { clicked = true; });
    button->SetOnHovered([&](bool entered) { hovered = entered; });
    root->AddChild(std::move(button));

    screen->GetRootCanvas()->UpdateLayout();
    const HUI::UIRect btnRect = root->GetChildren()[0]->GetLayoutRect();
    if (!Check(Near(btnRect.x, 100) && Near(btnRect.y, 100) && Near(btnRect.width, 200) && Near(btnRect.height, 50),
               "button bounds")) local = false;

    HUI::UIContext context;
    context.SetViewportSize({1280, 720});
    context.QueueMouseMove({150, 120});
    context.QueueMousePress({150, 120}, 0);
    context.QueueMouseRelease({150, 120}, 0);
    screen->Update(context, context.ConsumeMouseEvents());

    if (!Check(clicked, "button OnClicked fires for in-bounds click")) local = false;
    if (!Check(hovered, "button OnHovered(true) fires for in-bounds move")) local = false;

    clicked = false;
    context.QueueMousePress({500, 500}, 0);
    context.QueueMouseRelease({500, 500}, 0);
    screen->Update(context, context.ConsumeMouseEvents());
    if (!Check(!clicked, "button does not fire for out-of-bounds click")) local = false;

    return local;
}

// Game UI laid out for 1080p fills a 1440p viewport the same way: draw commands come out in viewport pixels and
// mouse input in viewport pixels reaches the right widget.
bool TestResolutionScale() {
    bool local = true;
    HUI::UIContext plain;
    plain.SetViewportSize({1280, 720});
    if (!Check(Near(plain.GetScale(), 1.0f) && Near(plain.GetLayoutSize().y, 720),
               "without a reference height the UI is laid out in viewport pixels")) local = false;

    HUI::UIContext context;
    context.SetReferenceHeight(HUI::kGameUIReferenceHeight);
    context.SetViewportSize({2560, 1440});
    if (!Check(Near(context.GetScale(), 4.0f / 3.0f) && Near(context.GetLayoutSize().x, 1920) &&
               Near(context.GetLayoutSize().y, 1080), "a 1440p viewport is 1080 layout units tall")) local = false;

    HUI::UISystem system;
    auto screen = MakeScreen(1, 1);
    auto button = std::make_unique<HUI::UIButton>("Corner");
    button->SetPosition({1800, 1000});
    button->SetSize({100, 50});
    HUI::UIStyle style;
    style.fontSize = 30.0f;
    button->SetNormalStyle(style);
    button->SetHoveredStyle(style);
    button->SetPressedStyle(style);
    bool clicked = false;
    button->SetOnClicked([&]() { clicked = true; });
    screen->GetRootCanvas()->AddChild(std::move(button));
    system.AddScreen(screen);
    system.Update(context); // lays the screen out, as the frame before a click does

    const HUI::UIVec2 inside{1850.0f * 4.0f / 3.0f, 1025.0f * 4.0f / 3.0f};
    context.QueueMouseMove(inside);
    context.QueueMousePress(inside, 0);
    context.QueueMouseRelease(inside, 0);
    system.Update(context);
    if (!Check(clicked, "a click in viewport pixels reaches the widget laid out in layout units")) local = false;

    HUI::UIRenderer renderer;
    system.Render(renderer);
    const HUI::UIDrawRectCommand* rect = nullptr;
    const HUI::UIDrawTextCommand* text = nullptr;
    for (const HUI::UIDrawCommand& command : renderer.GetDrawCommands()) {
        if (!rect) rect = std::get_if<HUI::UIDrawRectCommand>(&command);
        if (!text) text = std::get_if<HUI::UIDrawTextCommand>(&command);
    }
    if (!Check(rect && Near(rect->rect.x, 2400) && Near(rect->rect.y, 1333.33f) && Near(rect->rect.width, 133.33f) &&
               Near(rect->rect.height, 66.67f), "rectangles are drawn in viewport pixels")) local = false;
    if (!Check(text && Near(text->fontSize, 40.0f), "text is drawn at the scaled size")) local = false;

    context.SetUserScale(1.25f);
    if (!Check(Near(context.GetScale(), 5.0f / 3.0f) && Near(context.GetLayoutSize().y, 864),
               "the player's UI size multiplies the resolution scale")) local = false;
    context.SetUserScale(9.0f);
    if (!Check(Near(context.GetUserScale(), 2.0f), "the player's UI size is kept within range")) local = false;
    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: hidden widgets produce no draw commands
// ─────────────────────────────────────────────────────────────────────────────

bool TestVisibility() {
    bool local = true;
    auto screen = MakeScreen(1280, 720);
    HUI::UIElement* root = screen->GetRootCanvas();

    auto visiblePanel = std::make_unique<HUI::UIPanel>();
    visiblePanel->SetPosition({0, 0});
    visiblePanel->SetSize({100, 100});
    HUI::UIStyle vs;
    vs.backgroundColor = {1, 1, 1, 1};
    visiblePanel->SetOwnedStyle(vs);
    root->AddChild(std::move(visiblePanel));

    auto hiddenPanel = std::make_unique<HUI::UIPanel>();
    hiddenPanel->SetPosition({200, 200});
    hiddenPanel->SetSize({100, 100});
    HUI::UIStyle hs;
    hs.backgroundColor = {1, 1, 1, 1};
    hiddenPanel->SetOwnedStyle(hs);
    hiddenPanel->SetVisible(false);
    auto hiddenText = std::make_unique<HUI::UIText>("Invisible");
    hiddenText->SetPosition({0, 0});
    hiddenText->SetSize({100, 30});
    hiddenPanel->AddChild(std::move(hiddenText));
    root->AddChild(std::move(hiddenPanel));

    auto zeroOpacity = std::make_unique<HUI::UIPanel>();
    zeroOpacity->SetPosition({400, 400});
    zeroOpacity->SetSize({100, 100});
    zeroOpacity->SetOpacity(0.0f);
    HUI::UIStyle zs;
    zs.backgroundColor = {1, 1, 1, 1};
    zeroOpacity->SetOwnedStyle(zs);
    root->AddChild(std::move(zeroOpacity));

    screen->GetRootCanvas()->UpdateLayout();

    HUI::UIRenderer renderer;
    screen->Draw(renderer);
    const auto& commands = renderer.GetDrawCommands();

    // Only the visible panel emits a rect; hidden + 0-opacity emit nothing.
    int rectCount = 0;
    for (const auto& cmd : commands) {
        if (std::get_if<HUI::UIDrawRectCommand>(&cmd)) ++rectCount;
    }
    if (!Check(rectCount == 1, "only the visible panel produces a rect command")) local = false;
    if (!Check(commands.size() == 1, "no text/draw commands from hidden subtree")) local = false;

    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: parent/child draw order
// ─────────────────────────────────────────────────────────────────────────────

bool TestOrdering() {
    bool local = true;
    auto screen = MakeScreen(1280, 720);
    HUI::UIElement* root = screen->GetRootCanvas();

    auto parent = std::make_unique<HUI::UIPanel>();
    HUI::UIStyle ps;
    ps.backgroundColor = {1, 0, 0, 1};
    parent->SetOwnedStyle(ps);
    parent->SetPosition({0, 0});
    parent->SetSize({300, 200});
    HUI::UIElement* parentRaw = root->AddChild(std::move(parent));

    auto childText = std::make_unique<HUI::UIText>("ChildText");
    childText->SetPosition({10, 10});
    childText->SetSize({200, 30});
    parentRaw->AddChild(std::move(childText));

    // A higher-z sibling paints on top (comes later in the command stream).
    auto overlay = std::make_unique<HUI::UIPanel>();
    HUI::UIStyle os;
    os.backgroundColor = {0, 1, 0, 1};
    overlay->SetOwnedStyle(os);
    overlay->SetPosition({0, 0});
    overlay->SetSize({50, 50});
    overlay->SetZOrder(10);
    root->AddChild(std::move(overlay));

    screen->GetRootCanvas()->UpdateLayout();

    HUI::UIRenderer renderer;
    screen->Draw(renderer);
    const auto& commands = renderer.GetDrawCommands();

    // Expected order: parent rect, child text, overlay rect.
    if (!Check(commands.size() == 3, "three commands (parent, child text, overlay)")) local = false;
    if (commands.size() == 3) {
        bool firstIsParent = std::holds_alternative<HUI::UIDrawRectCommand>(commands[0]);
        bool secondIsText = std::holds_alternative<HUI::UIDrawTextCommand>(commands[1]);
        bool thirdIsOverlay = std::holds_alternative<HUI::UIDrawRectCommand>(commands[2]);
        if (!Check(firstIsParent && secondIsText && thirdIsOverlay, "parent background -> child -> overlay order")) local = false;
    }
    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: .hui asset compatibility (existing asset loads and draws)
// ─────────────────────────────────────────────────────────────────────────────

bool TestHuiAssetCompatibility(const std::string& repoRoot) {
    bool local = true;

    const std::string assetPath = repoRoot + "/assets/ui/MainMenu.hui";
    HUI::HUIDocument document;
    HUI::HUIParser parser;
    if (!parser.ParseFile(assetPath, document)) {
        return Check(false, "ParseFile(MainMenu.hui) succeeded");
    }
    Check(true, "ParseFile(MainMenu.hui) succeeded");

    HUI::HUIBuilder builder;
    HUI::HUIBuilder::BuildResult result = builder.Build(document);
    if (!Check(result.success && result.screen != nullptr, "HUIBuilder.Build succeeded")) local = false;
    if (result.screen) {
        result.screen->SetViewportSize({1280, 720});
        result.screen->GetRootCanvas()->UpdateLayout();

        auto title = result.widgetMap.find("title");
        auto start = result.widgetMap.find("btn_start");
        if (!Check(title != result.widgetMap.end(), "widget map contains title")) local = false;
        if (!Check(start != result.widgetMap.end(), "widget map contains btn_start")) local = false;
        if (title != result.widgetMap.end() &&
            !Check(title->second->GetId() == "title", "title id persists on live element")) local = false;
        if (start != result.widgetMap.end() &&
            !Check(start->second->GetId() == "btn_start", "button id persists on live element")) local = false;

        HUI::UIRenderer renderer;
        result.screen->Draw(renderer);
        if (!Check(!renderer.GetDrawCommands().empty(), "MainMenu.hui produces draw commands")) local = false;
    }
    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: semi-transparent panels carry element opacity into draw commands
// ─────────────────────────────────────────────────────────────────────────────

bool TestSemiTransparentOpacity() {
    bool local = true;

    auto screen = MakeScreen(1280, 720);
    HUI::UIElement* root = screen->GetRootCanvas();

    auto panel = std::make_unique<HUI::UIPanel>();
    HUI::UIStyle style;
    style.backgroundColor = {0.5f, 0.2f, 0.7f, 1.0f};
    panel->SetOwnedStyle(style);
    panel->SetPosition({0, 0});
    panel->SetSize({200, 50});
    panel->SetOpacity(0.4f);
    root->AddChild(std::move(panel));

    screen->GetRootCanvas()->UpdateLayout();

    HUI::UIRenderer renderer;
    screen->Draw(renderer);
    const auto& commands = renderer.GetDrawCommands();

    bool found = false;
    for (const auto& cmd : commands) {
        if (const auto* rect = std::get_if<HUI::UIDrawRectCommand>(&cmd)) {
            if (Near(rect->opacity, 0.4f) && Near(rect->fillColor.a, 1.0f)) {
                found = true;
            }
        }
    }
    if (!Check(found, "semi-transparent panel emits a rect with opacity 0.4")) local = false;
    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Font provider for geometry tests (CPU-only)
// ─────────────────────────────────────────────────────────────────────────────

class TestFontProvider final : public HUI::IFontAtlasProvider {
public:
    explicit TestFontProvider(std::string searchPath) : m_SearchPath(std::move(searchPath)) {}

    HUI::UIFontAtlas* GetOrCreateAtlas(const HUI::UIFontKey& key) override {
        auto it = m_Atlases.find(key);
        if (it != m_Atlases.end()) return it->second.get();

        const std::string file = HUI::UIFontAtlas::ResolveFontFile(
            key.family, key.bold, key.italic, {m_SearchPath + "/assets"});
        if (file.empty()) return nullptr;

        auto atlas = std::make_unique<HUI::UIFontAtlas>();
        if (!atlas->LoadFromFile(file, key.size)) return nullptr;
        atlas->SetTextureHandle(m_NextHandle++);
        HUI::UIFontAtlas* raw = atlas.get();
        m_Atlases[key] = std::move(atlas);
        return raw;
    }

private:
    std::string m_SearchPath;
    int64_t m_NextHandle = 1000;
    std::unordered_map<HUI::UIFontKey, std::unique_ptr<HUI::UIFontAtlas>, HUI::UIFontKeyHash> m_Atlases;
};

HUI::UITextureInfo StubResolver(const std::string& imageId) {
    if (imageId == "tex_64x32") return {5, 64, 32};
    return {-1, 1, 1}; // missing
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: .hui fixture anchors (bottom-center / bottom-right) produce expected bounds
// ─────────────────────────────────────────────────────────────────────────────

bool TestFixtureAnchors(const std::string& repoRoot) {
    bool local = true;

    const std::string assetPath =
        repoRoot + "/engine/Tests/Fixtures/PackagePortabilityProject/assets/ui/Portability.hui";
    HUI::HUIDocument document;
    HUI::HUIParser parser;
    if (!parser.ParseFile(assetPath, document)) {
        return Check(false, "ParseFile(Portability.hui) succeeded");
    }
    HUI::HUIBuilder builder;
    auto result = builder.Build(document);
    if (!Check(result.success, "Build(Portability.hui) succeeded")) local = false;
    if (!result.success) return local;

    result.screen->SetViewportSize({1280, 720});
    result.screen->GetRootCanvas()->UpdateLayout();

    auto bar = result.widgetMap.find("semi_transparent");
    auto corner = result.widgetMap.find("corner_indicator");
    if (bar != result.widgetMap.end()) {
        const HUI::UIRect r = bar->second->GetLayoutRect();
        if (!Check(Near(r.x, 510) && Near(r.y, 684) && Near(r.width, 260) && Near(r.height, 36),
                   "BottomCenter bar at (510,684,260,36)")) local = false;
        std::printf("[INFO] bar layout rect = (%.1f, %.1f, %.1f, %.1f)\n",
                    r.x, r.y, r.width, r.height);
    } else {
        Check(false, "widget map contains semi_transparent");
        local = false;
    }
    if (corner != result.widgetMap.end()) {
        const HUI::UIRect r = corner->second->GetLayoutRect();
        if (!Check(Near(r.x, 1190) && Near(r.y, 690) && Near(r.width, 90) && Near(r.height, 30),
                   "BottomRight indicator at (1190,690,90,30)")) local = false;
        std::printf("[INFO] corner indicator layout rect = (%.1f, %.1f, %.1f, %.1f)\n",
                    r.x, r.y, r.width, r.height);
    }

    // Dump the command stream for diagnostic purposes.
    HUI::UIRenderer renderer;
    result.screen->Draw(renderer);
    for (const auto& cmd : renderer.GetDrawCommands()) {
        if (const auto* r = std::get_if<HUI::UIDrawRectCommand>(&cmd)) {
            std::printf("[INFO] rect cmd at (%.1f, %.1f, %.1f, %.1f) fill=(%.2f,%.2f,%.2f,a=%.2f) opacity=%.2f r=%.1f border=%.1f\n",
                        r->rect.x, r->rect.y, r->rect.width, r->rect.height,
                        r->fillColor.r, r->fillColor.g, r->fillColor.b, r->fillColor.a,
                        r->opacity, r->cornerRadius, r->borderWidth);
        } else if (const auto* t = std::get_if<HUI::UIDrawTextCommand>(&cmd)) {
            std::printf("[INFO] text cmd \"%s\" at (%.1f, %.1f, %.1f, %.1f)\n",
                        t->text.c_str(), t->rect.x, t->rect.y, t->rect.width, t->rect.height);
        } else if (const auto* im = std::get_if<HUI::UIDrawImageCommand>(&cmd)) {
            std::printf("[INFO] image cmd \"%s\" at (%.1f, %.1f, %.1f, %.1f)\n",
                        im->imageId.c_str(), im->rect.x, im->rect.y, im->rect.width, im->rect.height);
        }
    }

    // Run the geometry builder over the fixture commands and verify the rounded
    // center panel and the semi-transparent bar produce quads.
    HUI::HUIGeometryBuilder geoBuilder;
    TestFontProvider fonts(repoRoot);
    const HUI::UITextureResolver resolver = [](const std::string&) {
        return HUI::UITextureInfo{-1, 1, 1};
    };
    HUI::UIBatchData data = geoBuilder.Build(renderer.GetDrawCommands(), {1280, 720}, resolver, fonts);
    bool foundCenter = false;
    bool foundBar = false;
    for (const HUI::UIVertex& v : data.vertices) {
        if (Near(v.rectMinX, 430) && Near(v.rectMinY, 250)) foundCenter = true;
        if (Near(v.rectMinX, 510) && Near(v.rectMinY, 684)) foundBar = true;
    }
    if (!Check(foundCenter, "geometry contains center panel quad (430,250)")) local = false;
    if (!Check(foundBar, "geometry contains semi-transparent bar quad (510,684)")) local = false;
    return local;
}

bool TestGeometryConversion(const std::string& repoRoot) {
    bool local = true;

    HUI::HUIGeometryBuilder builder;
    TestFontProvider fonts(repoRoot);

    HUI::UIRenderer renderer;

    // Rect -> single quad.
    HUI::UIDrawRectCommand rect;
    rect.rect = {10, 20, 100, 50};
    rect.fillColor = {1.0f, 0.0f, 0.0f, 1.0f};
    renderer.DrawRect(rect);

    // Opacity 0 -> no geometry.
    HUI::UIDrawRectCommand faded;
    faded.rect = {0, 0, 50, 50};
    faded.fillColor = {1, 1, 1, 1};
    faded.opacity = 0.0f;
    renderer.DrawRect(faded);

    // Missing image -> placeholder solid quad (tinted), no crash.
    HUI::UIDrawImageCommand missing;
    missing.rect = {0, 200, 60, 60};
    missing.imageId = "missing.png";
    missing.tint = {0.5f, 0.5f, 0.5f, 1.0f};
    renderer.DrawImage(missing);

    // Clipped rect -> scissor becomes the clip rect.
    renderer.PushClipRect({50, 50, 120, 120});
    HUI::UIDrawRectCommand clipped;
    clipped.rect = {60, 60, 80, 80};
    clipped.fillColor = {0, 1, 0, 1};
    renderer.DrawRect(clipped);
    renderer.PopClipRect();

    // Text -> glyph quads.
    HUI::UIDrawTextCommand text;
    text.rect = {20, 300, 300, 40};
    text.text = "Runtime UI";
    text.fontSize = 20.0f;
    text.textColor = {1, 1, 1, 1};
    renderer.DrawText(text);

    HUI::UIBatchData data = builder.Build(renderer.GetDrawCommands(), {1280, 720}, StubResolver, fonts);

    // Expected batches: [rect + missing-image placeholder merged] (white texture,
    // full-viewport scissor), [clipped rect] (clip scissor), [text glyphs] (atlas).
    if (!Check(data.batches.size() >= 3, "at least 3 batches (rect+placeholder, clipped, text)")) local = false;
    if (!Check(data.vertices.size() % 4 == 0, "vertex count is a multiple of 4")) local = false;
    if (!Check(data.indices.size() == (data.vertices.size() / 4) * 6, "index count matches quads")) local = false;

    // First batch: the opaque rect merged with the missing-image placeholder
    // (same solid-white texture + full-viewport scissor) -> 12 indices.
    if (!data.batches.empty()) {
        const HUI::UIBatch& b0 = data.batches[0];
        if (!Check(b0.indexCount == 12, "first batch merges rect + placeholder (12 indices)")) local = false;
        if (!Check(Near(b0.scissor.width, 1280) && Near(b0.scissor.height, 720), "first batch scissor is full viewport")) local = false;
        if (!data.vertices.empty()) {
            const HUI::UIVertex& v = data.vertices[0];
            if (!Check(Near(v.posX, 10) && Near(v.posY, 20), "first vertex position")) local = false;
            if (!Check(Near(v.r, 1.0f) && Near(v.g, 0.0f), "first vertex color")) local = false;
        }
    }

    // The clipped batch must use the pushed clip rect as its scissor.
    for (const HUI::UIBatch& batch : data.batches) {
        if (Near(batch.scissor.x, 50) && Near(batch.scissor.y, 50)) {
            if (!Check(Near(batch.scissor.width, 120) && Near(batch.scissor.height, 120), "clipped batch scissor = clip rect")) local = false;
        }
    }

    // Text produced glyph quads.
    bool foundGlyphQuad = false;
    for (const HUI::UIVertex& v : data.vertices) {
        if (Near(v.u, 0.0f) && Near(v.v, 0.0f) && v.a > 0.0f) {
            foundGlyphQuad = true;
            break;
        }
    }
    if (!Check(foundGlyphQuad || data.vertices.empty(), "text produced glyph geometry")) local = false;

    return local;
}

// ─────────────────────────────────────────────────────────────────────────────
// Test: font atlas (metrics, layout, wrapping)
// ─────────────────────────────────────────────────────────────────────────────

bool TestFontAtlas(const std::string& repoRoot) {
    bool local = true;

    const std::string file = HUI::UIFontAtlas::ResolveFontFile(
        "Default", false, false, {repoRoot + "/assets"});
    if (!Check(!file.empty(), "ResolveFontFile finds the bundled font")) local = false;
    const std::string byName = HUI::UIFontAtlas::ResolveFontFile("Roboto-Bold", false, false, {repoRoot + "/assets/fonts"});
    if (!Check(std::filesystem::path(byName).filename() == "Roboto-Bold.ttf",
               "a family names its file, punctuation and all")) local = false;
    const std::string absolute = std::filesystem::absolute(repoRoot + "/assets/fonts/Roboto-Bold.ttf").string();
    if (!Check(HUI::UIFontAtlas::ResolveFontFile(absolute, false, false, {}) == absolute,
               "a family can be an absolute font file path")) local = false;

    HUI::UIFontAtlas atlas;
    if (!Check(atlas.LoadFromFile(file, 32.0f), "LoadFromFile succeeds at 32px")) local = false;
    if (!Check(Near(atlas.GetLineHeight(), 32.0f, 16.0f), "line height is roughly font size")) local = false;

    const HUI::UIGlyphInfo* A = atlas.GetGlyph('A');
    if (!Check(A != nullptr && A->advance > 0.0f, "glyph 'A' has advance")) local = false;
    const HUI::UIGlyphInfo* space = atlas.GetGlyph(' ');
    if (!Check(space != nullptr && space->advance > 0.0f, "space glyph has advance (no bitmap)")) local = false;

    HUI::UITextLayoutResult twoLines = atlas.LayoutText("Alpha\nBeta", 0.0f, false);
    if (!Check(twoLines.ok && twoLines.lines.size() == 2, "LayoutText splits on newlines")) local = false;

    HUI::UITextLayoutResult wrapped = atlas.LayoutText(
        "A very long line of text that should wrap onto multiple lines given a narrow width.",
        120.0f, true);
    if (!Check(wrapped.ok && wrapped.lines.size() >= 2, "word wrap produces multiple lines")) local = false;

    HUI::UITextLayoutResult centered = atlas.LayoutText("Hi", 0.0f, false);
    if (!Check(!centered.lines.empty() && !centered.lines[0].glyphs.empty(), "single line has glyphs")) local = false;

    return local;
}

bool TestMeasureText(const std::string& repoRoot) {
    bool local = true;
    HUI::UIFontKey key;
    key.family = "Roboto";
    key.size = 22.0f;
    key.bold = true;
    const HUI::UITextMeasure quit = HUI::MeasureHUIText(repoRoot, "QUIT", key);
    const float short_ = quit.width;
    const float long_ = HUI::MeasureHUIText(repoRoot, "QUIT TO MENU", key).width;
    if (!Check(quit.inkLeft >= 0.0f && quit.inkRight > quit.inkLeft && quit.inkRight <= quit.width + 2.0f,
               "ink bounds sit inside the advance width")) local = false;
    if (!Check(short_ > 0.0f, "MeasureHUIText measures with a bundled font")) local = false;
    if (!Check(long_ > short_ * 2.0f, "longer text measures wider")) local = false;
    // The width is the game's own layout: the same atlas the renderer draws with.
    HUI::UIFontAtlas atlas;
    atlas.LoadFromFile(HUI::UIFontAtlas::ResolveFontFile("Roboto", true, false, HUI::HUIFontSearchPaths(repoRoot)), 22.0f);
    const HUI::UITextLayoutResult layout = atlas.LayoutText("QUIT", 0.0f, false);
    if (!Check(!layout.lines.empty() && Near(layout.lines[0].width, short_, 0.01f), "measure matches the renderer's layout")) local = false;
    return local;
}

// Per-element font files and letter spacing: two text elements naming different font files in the project lay out
// with different advances, and spacing adds a fixed step after every character but the last.
bool TestFontFilesAndLetterSpacing(const std::string& repoRoot) {
    bool local = true;
    const std::vector<std::string> paths = HUI::HUIFontSearchPaths(repoRoot);
    const std::string regularFile = HUI::UIFontAtlas::ResolveFontFile("fonts/Roboto-Regular.ttf", false, false, paths);
    const std::string boldFile = HUI::UIFontAtlas::ResolveFontFile("fonts/Roboto-Bold.ttf", false, false, paths);
    if (!Check(!regularFile.empty() && !boldFile.empty() && regularFile != boldFile,
               "font files named relative to the project's assets resolve")) return false;

    HUI::UIFontAtlas regular, bold;
    if (!Check(regular.LoadFromFile(regularFile, 24.0f) && bold.LoadFromFile(boldFile, 24.0f), "both font files load"))
        return false;
    int differing = 0, compared = 0;
    for (char c = 'A'; c <= 'Z'; ++c) {
        const HUI::UIGlyphInfo* a = regular.GetGlyph(static_cast<uint32_t>(c));
        const HUI::UIGlyphInfo* b = bold.GetGlyph(static_cast<uint32_t>(c));
        if (!a || !b) continue;
        ++compared;
        if (!Near(a->advance, b->advance, 0.25f)) ++differing;
    }
    if (!Check(compared == 26 && differing > 0, "two fonts give letters different advances (" +
                                                    std::to_string(differing) + " of 26 capitals)")) local = false;

    // The same request through elements: each text's command names its own file, and measures differently.
    auto screen = MakeScreen(400, 200);
    auto first = std::make_unique<HUI::UIText>("PANEL 47");
    first->SetFont(HUI::UIFont("fonts/Roboto-Regular.ttf", 24.0f));
    first->SetSize({300, 40});
    auto second = std::make_unique<HUI::UIText>("PANEL 47");
    HUI::UIFont spaced("fonts/Roboto-Bold.ttf", 24.0f);
    spaced.SetLetterSpacing(3.0f);
    second->SetFont(spaced);
    second->SetPosition({0, 50});
    second->SetSize({300, 40});
    screen->GetRootCanvas()->AddChild(std::move(first));
    screen->GetRootCanvas()->AddChild(std::move(second));
    screen->GetRootCanvas()->UpdateLayout();
    HUI::UIRenderer renderer;
    renderer.SetScale(2.0f);
    screen->Draw(renderer);
    std::vector<HUI::UIDrawTextCommand> texts;
    for (const auto& command : renderer.GetDrawCommands()) {
        if (const auto* text = std::get_if<HUI::UIDrawTextCommand>(&command)) texts.push_back(*text);
    }
    if (!Check(texts.size() == 2, "both texts draw")) return false;
    if (!Check(texts[0].fontFamily == "fonts/Roboto-Regular.ttf" && texts[1].fontFamily == "fonts/Roboto-Bold.ttf",
               "each text keeps its own font file")) local = false;
    if (!Check(Near(texts[0].letterSpacing, 0.0f) && Near(texts[1].letterSpacing, 6.0f),
               "letter spacing scales with the UI like the font size")) local = false;

    HUI::UIFontKey regularKey;
    regularKey.family = texts[0].fontFamily;
    regularKey.size = 24.0f;
    HUI::UIFontKey boldKey = regularKey;
    boldKey.family = texts[1].fontFamily;
    const float regularWidth = HUI::MeasureHUIText(repoRoot, "PANEL 47", regularKey).width;
    const float boldWidth = HUI::MeasureHUIText(repoRoot, "PANEL 47", boldKey).width;
    if (!Check(regularWidth > 0.0f && boldWidth > 0.0f && !Near(regularWidth, boldWidth, 0.5f),
               "the two files measure the same text differently")) local = false;

    // Spacing: +s after each of the n - 1 first characters (the space too), glyphs moved along by it.
    const HUI::UITextLayoutResult plain = regular.LayoutText("AB CD", 0.0f, false);
    const HUI::UITextLayoutResult wide = regular.LayoutText("AB CD", 0.0f, false, 3.0f);
    const bool laidOut = !plain.lines.empty() && !wide.lines.empty() && plain.lines[0].glyphs.size() == 5 &&
                         wide.lines[0].glyphs.size() == 5;
    if (!Check(laidOut, "spaced text lays out every character")) return false;
    if (!Check(Near(wide.lines[0].width, plain.lines[0].width + 12.0f, 0.01f), "spacing widens a line by (n - 1) x s"))
        local = false;
    bool shifted = true;
    for (size_t i = 0; i < 5; ++i) {
        shifted = shifted && Near(wide.lines[0].glyphs[i].x, plain.lines[0].glyphs[i].x + 3.0f * static_cast<float>(i), 0.01f);
    }
    if (!Check(shifted, "each character moves along by the spacing before it")) local = false;
    const HUI::UITextLayoutResult tight = regular.LayoutText("AB CD", 0.0f, false, -1.0f);
    if (!Check(!tight.lines.empty() && Near(tight.lines[0].width, plain.lines[0].width - 4.0f, 0.01f),
               "negative spacing tightens")) local = false;
    if (!Check(Near(HUI::MeasureHUIText(repoRoot, "PANEL 47", regularKey, 2.0f).width, regularWidth + 14.0f, 0.01f),
               "MeasureHUIText takes the spacing too")) local = false;
    // Wrapping counts the spacing: a width that fits the plain words no longer fits the spaced ones.
    const float twoWords = plain.lines[0].width + 0.5f;
    if (!Check(regular.LayoutText("AB CD", twoWords, true).lines.size() == 1 &&
                   regular.LayoutText("AB CD", twoWords, true, 3.0f).lines.size() == 2,
               "word wrap counts letter spacing")) local = false;
    return local;
}

// Runtime-supplied images: published pixels are copied out once per version, then not again until they change.
bool TestDynamicImages() {
    bool local = true;
    auto& store = HUI::UIDynamicImages::Instance();
    const uint8_t red[4] = {255, 0, 0, 255}, blue[4] = {0, 0, 255, 255};
    if (!Check(store.Version("test:frame") == 0, "an unknown dynamic image has no version")) local = false;
    store.Set("test:frame", red, 1, 1);
    HUI::UIDynamicImages::Image image;
    const bool first = store.CopyIfNewer("test:frame", 0, image);
    if (!Check(first && image.width == 1 && image.rgba[0] == 255, "a published image copies out")) local = false;
    if (!Check(!store.CopyIfNewer("test:frame", image.version, image), "an unchanged image does not copy again")) local = false;
    store.Set("test:frame", blue, 1, 1);
    if (!Check(store.CopyIfNewer("test:frame", 1, image) && image.rgba[2] == 255 && image.rgba[0] == 0,
               "a new frame copies out with its pixels")) local = false;
    store.Remove("test:frame");
    if (!Check(store.Version("test:frame") == 0, "a removed image is gone")) local = false;
    return local;
}


// ─────────────────────────────────────────────────────────────────────────────
// Test: filled paths (UIPath) - triangulation and antialiased geometry
// ─────────────────────────────────────────────────────────────────────────────

float TrianglesArea(const std::vector<HUI::UIVec2>& points, const std::vector<uint32_t>& indices) {
    float sum = 0.0f;
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        sum += std::abs(HUI::PolygonSignedArea({points[indices[i]], points[indices[i + 1]], points[indices[i + 2]]}));
    }
    return sum;
}

// Every triangle has the polygon's winding, so none is flipped or flat.
bool SameWinding(const std::vector<HUI::UIVec2>& points, const std::vector<uint32_t>& indices, float polygonArea) {
    for (std::size_t i = 0; i + 2 < indices.size(); i += 3) {
        const float area = HUI::PolygonSignedArea({points[indices[i]], points[indices[i + 1]], points[indices[i + 2]]});
        if (area * polygonArea <= 0.0f) return false;
    }
    return true;
}

bool CheckTriangulation(const std::vector<HUI::UIVec2>& contour, const std::string& name, std::size_t expectedPoints) {
    std::vector<HUI::UIVec2> cleaned;
    const std::vector<uint32_t> indices = HUI::TriangulatePolygon(contour, cleaned);
    const float area = HUI::PolygonSignedArea(cleaned);
    bool ok = Check(cleaned.size() == expectedPoints, name + ": " + std::to_string(expectedPoints) + " points kept");
    ok &= Check(indices.size() == (cleaned.size() - 2) * 3, name + ": n - 2 triangles");
    ok &= Check(Near(TrianglesArea(cleaned, indices), std::abs(area), std::abs(area) * 1e-4f),
                name + ": triangles cover the polygon's area exactly");
    ok &= Check(SameWinding(cleaned, indices, area), name + ": no flipped or flat triangles");
    return ok;
}

std::vector<HUI::UIVec2> Reversed(std::vector<HUI::UIVec2> points) {
    std::reverse(points.begin(), points.end());
    return points;
}

bool TestPathTriangulation() {
    bool local = true;

    // Concave L, clockwise on screen, then the same outline counter-clockwise.
    const std::vector<HUI::UIVec2> l = {{0, 0}, {100, 0}, {100, 30}, {30, 30}, {30, 100}, {0, 100}};
    if (!Check(Near(HUI::PolygonSignedArea(l), 100 * 30 + 30 * 70), "L area is 5100")) local = false;
    if (!CheckTriangulation(l, "L clockwise", 6)) local = false;
    if (!CheckTriangulation(Reversed(l), "L counter-clockwise", 6)) local = false;

    // A bar with a quarter-circle elbow and a concave inner arc, flattened to 16 segments each.
    std::vector<HUI::UIVec2> elbow = {{0, 200}, {0, 60}};
    const float pi = 3.14159265f;
    for (int i = 1; i < 16; ++i) { // outer arc, centre (60, 60), radius 60, from left to top
        const float a = pi + (pi * 0.5f) * static_cast<float>(i) / 16.0f;
        elbow.push_back({60.0f + 60.0f * std::cos(a), 60.0f + 60.0f * std::sin(a)});
    }
    elbow.push_back({60, 0});
    elbow.push_back({300, 0});
    elbow.push_back({300, 40});
    elbow.push_back({70, 40});
    for (int i = 1; i < 16; ++i) { // inner arc, centre (70, 70), radius 30: the concave corner
        const float a = pi * 1.5f - (pi * 0.5f) * static_cast<float>(i) / 16.0f;
        elbow.push_back({70.0f + 30.0f * std::cos(a), 70.0f + 30.0f * std::sin(a)});
    }
    elbow.push_back({40, 70});
    elbow.push_back({40, 200});
    if (!CheckTriangulation(elbow, "arc elbow", elbow.size())) local = false;
    if (!CheckTriangulation(Reversed(elbow), "arc elbow reversed", elbow.size())) local = false;

    // Repeated, closing and collinear points are dropped; what is left is the square.
    const std::vector<HUI::UIVec2> messy = {{0, 0}, {0, 0}, {50, 0}, {100, 0}, {100, 50}, {100, 100},
                                            {100, 100}, {0, 100}, {0, 50}, {0, 0}};
    if (!CheckTriangulation(messy, "square with repeated and collinear points", 4)) local = false;

    // Nothing to fill: all on one line, too few points, or not finite.
    std::vector<HUI::UIVec2> cleaned;
    if (!Check(HUI::TriangulatePolygon({{0, 0}, {10, 10}, {20, 20}, {30, 30}}, cleaned).empty(),
               "collinear points make no triangles")) local = false;
    if (!Check(HUI::TriangulatePolygon({{0, 0}, {10, 0}}, cleaned).empty(), "two points make no triangles")) local = false;
    if (!Check(HUI::TriangulatePolygon({{0, 0}, {10, 0}, {10, NAN}, {0, 10}}, cleaned).size() == 3,
               "a NaN point is dropped")) local = false;

    // A self-crossing bow tie still terminates with some fill rather than hanging.
    const std::vector<uint32_t> bowTie = HUI::TriangulatePolygon({{0, 0}, {100, 100}, {100, 0}, {0, 100}}, cleaned);
    if (!Check(bowTie.size() % 3 == 0, "a self-crossing outline terminates")) local = false;
    return local;
}

std::vector<HUI::UIVec2> Circle(float cx, float cy, float r, int segments) {
    std::vector<HUI::UIVec2> points;
    for (int i = 0; i < segments; ++i) {
        const float a = 6.28318531f * static_cast<float>(i) / static_cast<float>(segments);
        points.push_back({cx + r * std::cos(a), cy + r * std::sin(a)});
    }
    return points;
}

// The fill's triangles cover `area`, none flipped, and every kept contour's outward miters point away from the fill.
bool CheckFilled(const HUI::UIPathGeometry& g, float area, std::size_t contours, const std::string& name) {
    bool ok = Check(g.contourSizes.size() == contours, name + ": " + std::to_string(contours) + " edge contours");
    ok &= Check(Near(TrianglesArea(g.points, g.indices), area, area * 1e-3f),
                name + ": triangles cover " + std::to_string(area) + " (got " + std::to_string(TrianglesArea(g.points, g.indices)) + ")");
    ok &= Check(SameWinding(g.points, g.indices, 1.0f), name + ": no flipped or flat triangles");
    // A point a little outward of each edge point is not inside any triangle; a little inward is.
    const auto inFill = [&](const HUI::UIVec2& p) {
        for (std::size_t i = 0; i + 2 < g.indices.size(); i += 3) {
            const HUI::UIVec2 &a = g.points[g.indices[i]], &b = g.points[g.indices[i + 1]], &c = g.points[g.indices[i + 2]];
            const auto cross = [](const HUI::UIVec2& o, const HUI::UIVec2& u, const HUI::UIVec2& v) {
                return (u.x - o.x) * (v.y - o.y) - (u.y - o.y) * (v.x - o.x);
            };
            if (cross(a, b, p) >= 0 && cross(b, c, p) >= 0 && cross(c, a, p) >= 0) return true;
        }
        return false;
    };
    bool outward = true;
    for (std::size_t i = 0; i < g.points.size(); ++i) {
        const HUI::UIVec2& p = g.points[i];
        const HUI::UIVec2& n = g.outward[i];
        outward &= !inFill({p.x + n.x * 0.5f, p.y + n.y * 0.5f}) && inFill({p.x - n.x * 0.5f, p.y - n.y * 0.5f});
    }
    ok &= Check(outward, name + ": every edge's fringe points away from the fill");
    return ok;
}

bool TestPathHoles() {
    bool local = true;
    const std::vector<HUI::UIVec2> outer = {{0, 0}, {100, 0}, {100, 100}, {0, 100}};
    const std::vector<HUI::UIVec2> inner = {{30, 30}, {70, 30}, {70, 70}, {30, 70}};
    const std::vector<HUI::UIVec2> island = {{45, 45}, {55, 45}, {55, 55}, {45, 55}};

    // Even-odd: a square hole whatever the windings, and a square island inside the hole fills again.
    local &= CheckFilled(HUI::BuildPathGeometry({outer, inner}, HUI::UIFillRule::EvenOdd), 10000 - 1600, 2, "even-odd hole");
    local &= CheckFilled(HUI::BuildPathGeometry({outer, Reversed(inner)}, HUI::UIFillRule::EvenOdd), 10000 - 1600, 2,
                         "even-odd hole, other winding");
    local &= CheckFilled(HUI::BuildPathGeometry({outer, inner, island}, HUI::UIFillRule::EvenOdd), 10000 - 1600 + 100, 3,
                         "even-odd island in a hole");
    // Non-zero: the opposite winding cuts a hole; the same winding fills, and the inner square is no edge.
    local &= CheckFilled(HUI::BuildPathGeometry({outer, Reversed(inner)}, HUI::UIFillRule::NonZero), 10000 - 1600, 2,
                         "non-zero opposite winding");
    local &= CheckFilled(HUI::BuildPathGeometry({outer, inner}, HUI::UIFillRule::NonZero), 10000, 1, "non-zero same winding");
    // Union, the default, keeps the old behaviour: both squares fill.
    const HUI::UIPathGeometry both = HUI::BuildPathGeometry({outer, inner});
    local &= Check(Near(TrianglesArea(both.points, both.indices), 10000 + 1600), "union fills both squares");

    // A dial: a ring of two circles with four round holes in the band, and two separate rings side by side.
    const float pi = 3.14159265f;
    std::vector<std::vector<HUI::UIVec2>> dial = {Circle(200, 200, 100, 96), Circle(200, 200, 60, 96)};
    float area = std::abs(HUI::PolygonSignedArea(dial[0])) - std::abs(HUI::PolygonSignedArea(dial[1]));
    for (int k = 0; k < 4; ++k) {
        dial.push_back(Circle(200 + 80 * std::cos(pi * 0.5f * k + 0.3f), 200 + 80 * std::sin(pi * 0.5f * k + 0.3f), 8, 24));
        area -= std::abs(HUI::PolygonSignedArea(dial.back()));
    }
    local &= CheckFilled(HUI::BuildPathGeometry(dial, HUI::UIFillRule::EvenOdd), area, 6, "dial with holes in its band");
    std::vector<std::vector<HUI::UIVec2>> rings = {Circle(100, 100, 50, 48), Circle(100, 100, 30, 48), Circle(300, 100, 50, 48),
                                                   Circle(300, 100, 30, 48)};
    const float ring = std::abs(HUI::PolygonSignedArea(rings[0])) - std::abs(HUI::PolygonSignedArea(rings[1]));
    local &= CheckFilled(HUI::BuildPathGeometry(rings, HUI::UIFillRule::EvenOdd), 2 * ring, 4, "two rings, each its own hole");

    // SetFillRule re-triangulates the contours already set.
    HUI::UIPath path;
    path.SetContours({outer, inner});
    path.SetFillRule(HUI::UIFillRule::EvenOdd);
    local &= Check(path.GetGeometry() && path.GetGeometry()->fillRule == HUI::UIFillRule::EvenOdd &&
                       Near(TrianglesArea(path.GetGeometry()->points, path.GetGeometry()->indices), 8400),
                   "SetFillRule re-triangulates with holes");
    return local;
}

bool TestPathGeometry() {
    bool local = true;
    auto screen = MakeScreen(400, 300);
    auto path = std::make_unique<HUI::UIPath>();
    path->SetPosition({50, 40});
    path->SetSize({100, 100});
    path->SetFillColor({1.0f, 0.6f, 0.2f, 1.0f});
    path->SetOpacity(0.5f);
    path->SetContours({{{0, 0}, {100, 0}, {100, 30}, {30, 30}, {30, 100}, {0, 100}}, {{200, 0}, {210, 0}, {210, 10}}});
    HUI::UIPath* pathPtr = static_cast<HUI::UIPath*>(screen->GetRootCanvas()->AddChild(std::move(path)));
    if (!Check(pathPtr->GetGeometry() && pathPtr->GetGeometry()->contourSizes.size() == 2,
               "both contours are triangulated when set")) local = false;

    screen->GetRootCanvas()->UpdateLayout();
    HUI::UIRenderer renderer;
    renderer.SetScale(2.0f);
    screen->Draw(renderer);
    const HUI::UIDrawPathCommand* command = nullptr;
    for (const auto& c : renderer.GetDrawCommands()) {
        if (const auto* p = std::get_if<HUI::UIDrawPathCommand>(&c)) command = p;
    }
    if (!Check(command && Near(command->origin.x, 100) && Near(command->origin.y, 80) && Near(command->scale, 2.0f) &&
                   Near(command->opacity, 0.5f),
               "path command sits at the layout origin, scaled to pixels")) {
        return false;
    }
    // The same geometry object is drawn every frame: no re-triangulation.
    if (!Check(command->geometry == pathPtr->GetGeometry(), "draw command shares the cached triangulation")) local = false;

    struct NoFonts : HUI::IFontAtlasProvider {
        HUI::UIFontAtlas* GetOrCreateAtlas(const HUI::UIFontKey&) override { return nullptr; }
    } fonts;
    HUI::HUIGeometryBuilder builder;
    const HUI::UIBatchData data = builder.Build(renderer.GetDrawCommands(), {800, 600},
                                                [](const std::string&) { return HUI::UITextureInfo{}; }, fonts);
    // L: 6 points, 4 fill triangles, 6 fringe quads; triangle: 3 points, 1 triangle, 3 quads.
    if (!Check(data.vertices.size() == (6 + 3) * 2, "an inner and outer vertex per point")) local = false;
    if (!Check(data.indices.size() == (4 + 1) * 3 + (6 + 3) * 6, "fill triangles plus a fringe quad per edge")) local = false;
    if (!Check(data.batches.size() == 1 && data.batches[0].textureSlot == -1 &&
                   data.batches[0].indexCount == data.indices.size(),
               "a path is one untextured batch")) local = false;

    // Corner (0, 0) of the L at 2x: inner vertex half a pixel inside, outer half a pixel outside (diagonal miter).
    const HUI::UIVertex& inner = data.vertices[0];
    const HUI::UIVertex& outer = data.vertices[1];
    if (!Check(Near(inner.posX, 100.5f) && Near(inner.posY, 80.5f) && Near(inner.a, 0.5f),
               "fill edge inset half a pixel at full opacity")) local = false;
    if (!Check(Near(outer.posX, 99.5f) && Near(outer.posY, 79.5f) && Near(outer.a, 0.0f),
               "fringe fades to clear half a pixel outside")) local = false;
    if (!Check(Near(inner.r, 1.0f) && Near(inner.g, 0.6f) && inner.cornerRadius == 0.0f, "path colour, no SDF corner")) local = false;

    // Fill area at 2x (inner outline) plus half the fringe ~= the exact shape area, as for the rounded rects.
    float fillArea = 0.0f;
    for (std::size_t i = 0; i < 15; i += 3) {
        const auto& a = data.vertices[data.indices[i]];
        const auto& b = data.vertices[data.indices[i + 1]];
        const auto& c = data.vertices[data.indices[i + 2]];
        fillArea += std::abs(HUI::PolygonSignedArea({{a.posX, a.posY}, {b.posX, b.posY}, {c.posX, c.posY}}));
    }
    const float exact = (5100.0f + 50.0f) * 4.0f;
    if (!Check(fillArea < exact && fillArea > exact - 0.5f * (400.0f + 40.0f) * 2.0f - 4.0f,
               "inset fill is the shape less half a pixel along its perimeter")) local = false;

    // Hidden or clear paths draw nothing.
    HUI::UIRenderer hidden;
    pathPtr->SetFillColor(HUI::UIColor::Transparent());
    screen->Draw(hidden);
    bool anyPath = false;
    for (const auto& c : hidden.GetDrawCommands()) anyPath |= std::holds_alternative<HUI::UIDrawPathCommand>(c);
    if (!Check(!anyPath, "a transparent path emits no command")) local = false;
    return local;
}

} // namespace

int main(int argc, char* argv[]) {
    const std::string repoRoot = argc > 1 ? argv[1] : ".";

    TestDrawCommandGeneration();
    TestLayoutAnchors();
    TestHitTesting();
    TestResolutionScale();
    TestVisibility();
    TestOrdering();
    TestHuiAssetCompatibility(repoRoot);
    TestSemiTransparentOpacity();
    TestFixtureAnchors(repoRoot);
    TestGeometryConversion(repoRoot);
    TestFontAtlas(repoRoot);
    TestMeasureText(repoRoot);
    TestFontFilesAndLetterSpacing(repoRoot);
    TestDynamicImages();
    TestPathTriangulation();
    TestPathGeometry();
    TestPathHoles();

    if (g_Ok) {
        std::printf("HUIRendererTests: ALL PASSED\n");
        return 0;
    }
    std::printf("HUIRendererTests: FAILURES PRESENT\n");
    return 1;
}
