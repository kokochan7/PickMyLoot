// LootScanner.h - ground items in pickup range, nearest first, with their base
// names. Names are resolved once per item (a world item's inner entity and its
// base type name) and cached until the area changes; an item whose name cannot
// be read yet is retried at most once a second instead of every tick. Used by
// the scan worker only (LootWorker.h).
#pragma once

#include "../../../../POEFixer/plugin_sdk/PluginSDK.h"

#include "LootTypes.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <vector>

namespace PickMyLoot {

class LootScanner {
public:
    void ClearCache() { m_cache.clear(); }

    // snap must hold the player and the items (GetSnapshot(EntityType::Item)).
    // Fills `out` (reused between calls to avoid reallocating). englishBudget: the most host
    // lookups of English identity names in this pass (each is a price lookup on the host).
    void Scan(const PluginSDK::Context* ctx, const PluginSDK::Snapshot& snap, int pickupRange, float dispW, float dispH, unsigned long long nowMs, std::vector<GroundItem>& out,
              int englishBudget = 32) {
        out.clear();
        if (!ctx || !snap.Player.IsValid) return;
        if (m_cache.size() > 4096) m_cache.clear();

        const float px = snap.Player.GridPositionX;
        const float py = snap.Player.GridPositionY;
        const float range = static_cast<float>(pickupRange);
        const float range2 = range * range;

        struct Candidate {
            size_t index;
            float  d2;
        };
        std::vector<Candidate> candidates;
        candidates.reserve(snap.Entities.size());
        for (size_t i = 0; i < snap.Entities.size(); ++i) {
            const PluginSDK::Entity& e = snap.Entities[i];
            if (!e.IsValid || e.EntityType != PluginSDK::EntityType::Item) continue;
            if (!e.Components.HasWorldItem() || e.Address == 0) continue;
            const float dx = e.GridPositionX - px;
            const float dy = e.GridPositionY - py;
            const float d2 = dx * dx + dy * dy;
            if (d2 > range2) continue;
            candidates.push_back({i, d2});
        }
        // Nearest first BEFORE resolving names/prices so dense loot piles never
        // starve the closest items of the per-pass lookup budget.
        std::sort(candidates.begin(), candidates.end(),
                  [](const Candidate& a, const Candidate& b) { return a.d2 < b.d2; });

        for (const Candidate& cand : candidates) {
            const PluginSDK::Entity& e = snap.Entities[cand.index];
            CacheEntry* r = Resolve(ctx, e, nowMs);
            if (!r || (r->baseName.empty() && r->rarity < 2)) continue;

            GroundItem g;
            g.id = e.Id;
            g.address = e.Address;
            g.targetableAddr = e.Components.Targetable;
            g.gridX = e.GridPositionX;
            g.gridY = e.GridPositionY;
            g.worldX = e.WorldX;
            g.worldY = e.WorldY;
            g.worldZ = e.WorldZ;
            g.baseName = r->baseName;
            g.englishName = r->fallbackName ? std::string() : EnglishName(ctx, e.Address, *r, englishBudget, nowMs);
            g.path = r->path;
            g.distance = std::sqrt(cand.d2);
            g.rarity = r->rarity;
            float sx = 0.f, sy = 0.f;
            if (ctx->Render.WorldToScreen(e.WorldX, e.WorldY, e.WorldZ, sx, sy)) {
                g.screenX = sx;
                g.screenY = sy;
                g.onScreen = sx >= 0.f && sy >= 0.f && sx < dispW && sy < dispH;
            }
            out.push_back(std::move(g));
        }
    }

    // An item the host could not name is asked again this long after (once a second at most).
    static constexpr unsigned long long kEnglishRetryMs = 1000;
    // Retry delay when a freshly dropped item's base name could not be read yet.
    static constexpr unsigned long long kResolveRetryMs = 250;

private:
    struct CacheEntry {
        uintptr_t   address = 0;
        unsigned long long retryAt = 0;  // for an unresolved or fallback entry
        std::string baseName;
        // The English identity name, once the host gave it (the shown name on an older host); ""
        // until then. A failed lookup is never kept: englishRetryAt says when to ask again.
        std::string englishName;
        unsigned long long englishRetryAt = 0;   // 0 = no lookup failed
        std::string path;
        int         rarity = 0;
        bool        fallbackName = false;
    };

    static std::string FallbackNameFromPath(const std::string& path, int rarity) {
        const size_t slash = path.find_last_of('/');
        if (slash != std::string::npos && slash + 1 < path.size()) return path.substr(slash + 1);
        return rarity >= 3 ? "Unique Item" : "Rare Item";
    }

    // The English identity name of an item for this pass: the host prices it by identity and
    // names it in English (desktop 371+), so the lists and ticks (English game names) work in
    // every game language; an older host keeps the name the game shows, as before. Each host
    // call is a price lookup, so a pass makes at most `budget` of them; "" = not asked yet (the
    // item waits for a later pass). An item the host could not name (its item data still
    // downloading) goes by the name the game shows meanwhile and is asked again after
    // kEnglishRetryMs: the shown name is never remembered as its English one.
    static std::string EnglishName(const PluginSDK::Context* ctx, uintptr_t entity, CacheEntry& c, int& budget,
                                   unsigned long long nowMs) {
        if (!c.englishName.empty()) return c.englishName;
        if (!ctx->Prices.CanLookupByItem()) {
            c.englishName = c.baseName;
            return c.englishName;
        }
        const bool failedBefore = c.englishRetryAt != 0;
        if ((failedBefore && nowMs < c.englishRetryAt) || budget <= 0) return failedBefore ? c.baseName : std::string();
        --budget;
        std::string english;
        ctx->Prices.LookupPriceByItem(entity, &english);
        if (!english.empty()) {
            c.englishName = english;
            c.englishRetryAt = 0;
            return english;
        }
        c.englishRetryAt = nowMs + kEnglishRetryMs;
        return c.baseName;
    }

    CacheEntry* Resolve(const PluginSDK::Context* ctx, const PluginSDK::Entity& e, unsigned long long nowMs) {
        auto it = m_cache.find(e.Id);
        if (it != m_cache.end() && it->second.address == e.Address) {
            if ((!it->second.baseName.empty() && !it->second.fallbackName) || nowMs < it->second.retryAt)
                return &it->second;
        }
        CacheEntry c;
        c.address = e.Address;
        const auto inner = ctx->Entities.GetWorldItemInner(e.Address);
        if (inner && inner->IsValid && inner->Address != 0) {
            c.path = ToNarrow(inner->Path);
            c.baseName = ctx->Inventory.ReadItemBaseTypeName(inner->Address);
            int rarity = ctx->Inventory.ReadItemRarity(inner->Address);
            if (rarity <= 0 && inner->Components.HasMods()) {
                rarity = ctx->Components.GetItemRarity(inner->Components.Mods);
            }
            if (rarity <= 0 && inner->Rarity > 0) {
                rarity = inner->Rarity;
            }
            c.rarity = rarity;
        }
        if (c.baseName.empty()) {
            c.retryAt = nowMs + kResolveRetryMs;
            if (c.rarity >= 2) {
                c.baseName = FallbackNameFromPath(c.path, c.rarity);
                c.fallbackName = true;
            }
        }
        CacheEntry& slot = m_cache[e.Id];
        slot = std::move(c);
        return &slot;
    }

    std::unordered_map<uint32_t, CacheEntry> m_cache;
};

}  // namespace PickMyLoot
