#pragma once
namespace Hephaestus::Automation {
class AutomationService;
void RegisterViewportAutomation(AutomationService& service);
void RegisterRuntimeCapture(AutomationService& service);
// renderer.get_stats and renderer.profile, for editor and packaged hosts.
void RegisterRendererDiagnostics(AutomationService& service);
// render.stats: the last frame in one flat object, for both hosts.
void RegisterRenderStats(AutomationService& service);
}
