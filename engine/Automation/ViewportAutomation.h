#pragma once
namespace Hephaestus::Automation {
class AutomationService;
void RegisterViewportAutomation(AutomationService& service);
void RegisterRuntimeCapture(AutomationService& service);
// renderer.get_stats and renderer.profile, for editor and packaged hosts.
void RegisterRendererDiagnostics(AutomationService& service);
}
