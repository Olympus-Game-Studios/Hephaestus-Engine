#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

namespace Hephaestus {

/**
 * Which lights light the scene when it has more of a kind than a setting allows: the nearest, never more than the limit.
 * A light that is lit stays until another is clearly nearer, and one takes over from the other by fading: the old light
 * goes out before the new one comes up, so none appears or disappears whole as the camera moves. A light that was not
 * in the scene before (a muzzle flash) is lit at once.
 */
class NearestLights {
public:
    struct Candidate {
        uint32_t id = 0;
        float distanceSquared = 0.0f;
    };
    /// Once per frame with every enabled light. fade: the share of a fade that passes with this call; 1: at once (a
    /// camera cut).
    void Select(std::span<const Candidate> lights, uint32_t limit, float fade)
    {
        m_ranked.clear();
        for (const Candidate& light : lights) {
            // About a tenth nearer in distance before another takes a lit light's place.
            m_ranked.push_back({light.id, light.distanceSquared * (find(light.id) ? 0.8f : 1.0f)});
        }
        const auto nearer = [](const Candidate& a, const Candidate& b) {
            return a.distanceSquared != b.distanceSquared ? a.distanceSquared < b.distanceSquared : a.id < b.id;
        };
        if (m_ranked.size() > limit) {
            std::nth_element(m_ranked.begin(), m_ranked.begin() + limit, m_ranked.end(), nearer);
            m_ranked.resize(limit);
        }
        std::sort(m_ranked.begin(), m_ranked.end(), nearer);

        for (Lit& lit : m_lit) {
            lit.wanted = std::any_of(m_ranked.begin(), m_ranked.end(), [&](const Candidate& c) { return c.id == lit.id; });
            const bool there = lit.wanted || std::any_of(lights.begin(), lights.end(), [&](const Candidate& c) { return c.id == lit.id; });
            lit.strength = lit.wanted ? std::min(lit.strength + fade, 1.0f) : there ? lit.strength - fade : 0.0f;
        }
        std::erase_if(m_lit, [](const Lit& lit) { return lit.strength <= 0.0f; });
        while (m_lit.size() > limit) m_lit.erase(weakest()); // the limit was lowered

        for (const Candidate& light : m_ranked) {
            if (std::any_of(m_lit.begin(), m_lit.end(), [&](const Lit& lit) { return lit.id == light.id; })) continue;
            const bool known = std::find(m_known.begin(), m_known.end(), light.id) != m_known.end();
            if (m_lit.size() >= limit) {
                if (known) continue; // waits for one that is going out
                m_lit.erase(weakest());
            }
            m_lit.push_back({light.id, known ? std::min(fade, 1.0f) : 1.0f, true});
        }
        std::sort(m_lit.begin(), m_lit.end(), [](const Lit& a, const Lit& b) { return a.id < b.id; });
        m_known.clear();
        for (const Candidate& light : lights) m_known.push_back(light.id);
    }
    /// How far the light is faded in, 0 (not lit) to 1.
    float Strength(uint32_t id) const
    {
        const Lit* lit = find(id);
        return lit ? lit->strength : 0.0f;
    }

private:
    struct Lit {
        uint32_t id = 0;
        float strength = 0.0f;
        bool wanted = false;
    };
    const Lit* find(uint32_t id) const
    {
        const auto at = std::lower_bound(m_lit.begin(), m_lit.end(), id, [](const Lit& lit, uint32_t value) { return lit.id < value; });
        return at != m_lit.end() && at->id == id ? &*at : nullptr;
    }
    /// The lit light to do without first; one that is still wanted only when nothing else is left.
    std::vector<Lit>::iterator weakest()
    {
        return std::min_element(m_lit.begin(), m_lit.end(), [](const Lit& a, const Lit& b) {
            return a.wanted != b.wanted ? b.wanted : a.strength < b.strength;
        });
    }

    std::vector<Lit> m_lit;       ///< by id
    std::vector<uint32_t> m_known; ///< the last call's lights
    std::vector<Candidate> m_ranked;
};

} // namespace Hephaestus
