#pragma once

#include "../Gfx/EditorIcon.h"

#include <entt/entt.hpp>

#include <optional>

namespace Hephaestus {

// The icon for an entity, or nothing. Cameras show their mesh instead, and entities with a mesh, a character or a
// physics body are already visible or belong to something that is, and so are script objects with visible children.
std::optional<EditorIcon> EditorIconFor(const entt::registry& registry, entt::entity entity);

} // namespace Hephaestus
