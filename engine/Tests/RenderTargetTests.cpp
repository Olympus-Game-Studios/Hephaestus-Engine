#include "Gfx/RenderTargets.h"

#include <iostream>
#include <string>

namespace {

bool Check(bool condition, const std::string& message) {
    if (!condition) std::cerr << "[FAIL] " << message << '\n';
    return condition;
}

} // namespace

int main() {
    using Hephaestus::RenderTargetRequest;
    using Hephaestus::RenderTargetRequests;
    bool ok = true;
    RenderTargetRequests& requests = RenderTargetRequests::Instance();
    requests.Clear();
    RenderTargetRequest head;
    head.width = 256;
    head.height = 320;
    head.eye = Vec3(0.0f, 0.0f, 2.0f);
    requests.Set("talkingHead", head);
    auto snapshot = requests.Snapshot();
    ok &= Check(snapshot.size() == 1 && snapshot.at("talkingHead").height == 320, "a target is kept by its image id");
    head.width = 128;
    requests.Set("talkingHead", head);
    ok &= Check(requests.Snapshot().at("talkingHead").width == 128, "setting it again replaces it");
    requests.Set("monitor", head);
    requests.Remove("talkingHead");
    snapshot = requests.Snapshot();
    ok &= Check(snapshot.size() == 1 && snapshot.count("monitor") == 1, "removing one leaves the others");
    requests.Clear();
    ok &= Check(requests.Snapshot().empty(), "clear removes every target");
    if (ok) std::cout << "RenderTargetTests passed\n";
    return ok ? 0 : 1;
}
