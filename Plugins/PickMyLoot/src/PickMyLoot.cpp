// PickMyLoot.cpp - lifecycle and the per-frame pickup tick.
//
// Pick My Loot, originally created by Omer Faruk ARPA
// (https://github.com/omrfarukarpa/poefixer-pickmyloot), maintained by POEFixer.
// Licensed under the GNU General Public License v3.0 (see LICENSE).
//
// Texts follow the program language (PluginI18n.h): lang/<code>.json next to the DLL, English
// compiled in through lang_en.generated.h (python tools/plugin_i18n/gen.py Plugins/PickMyLoot
// after editing lang/en.json). The game's item names stay as the game writes them.
#include "../../../POEFixer/plugin_sdk/PluginSDK.h"
#include "lang_en.generated.h"   // the embedded English: once per DLL, after PluginSDK.h

#include "PickMyLootPlugin.h"

#include "common/GameGates.h"
#include "input/Win32Input.h"

#include <imgui.h>

#include <algorithm>
#include <cmath>

namespace I18n = PluginSDK::I18n;

namespace {
unsigned long long NowMs() { return ::GetTickCount64(); }
}  // namespace

const char* PickMyLootPlugin::GetName() const { return PluginSDK_GetInfo()->name; }

bool PickMyLootPlugin::WantsOverlay() const {
    return m_settings.showOverlay || m_settings.showRangeCircle || m_settings.showEnemyCircle;
}

const char* PickMyLootPlugin::StateText(State s) {
    switch (s) {
        case State::Off:          return I18n::Tr("state_off");
        case State::Binding:      return I18n::Tr("state_binding");
        case State::NotInGame:    return I18n::Tr("state_waiting_game");
        case State::MenuOpen:     return I18n::Tr("state_paused_menu");
        case State::PanelOpen:    return I18n::Tr("state_paused_panel");
        case State::GamePaused:   return I18n::Tr("state_paused_game");
        case State::Dead:         return I18n::Tr("state_paused_dead");
        case State::TownHideout:  return I18n::Tr("state_paused_town");
        case State::EnemyNear:    return I18n::Tr("state_paused_enemy");
        case State::UserClicking: return I18n::Tr("state_paused_clicking");
        case State::NoTarget:     return I18n::Tr("state_nothing");
        case State::Cooldown:     return I18n::Tr("state_picking");
        case State::Aiming:       return I18n::Tr("state_picking");
        case State::Clicked:      return I18n::Tr("state_picking");
    }
    return "";
}

void PickMyLootPlugin::EnsureLoaded() {
    if (m_loaded) return;
    const std::filesystem::path dir = DirectoryPath();
    if (dir.empty()) return;
    const PfIo::LoadStatus st = m_settings.Load(dir);
    m_saveGuard.OnLoad(st);
    if (st == PfIo::LoadStatus::Corrupt)
        ctx()->Log.Warn("Pick My Loot: config/settings.json is not valid JSON - kept as settings.json.corrupt; "
                        "running on defaults, nothing is saved until a setting is changed");
    else if (st == PfIo::LoadStatus::Unreadable)
        ctx()->Log.Warn("Pick My Loot: config/settings.json exists but could not be read - running on defaults "
                        "without overwriting it; it is read again later");
    m_catalog.Load(dir);
    m_loaded = true;
}

void PickMyLootPlugin::MarkDirty() {
    m_dirty = true;
    m_dirtyAt = NowMs();
    m_saveGuard.OnUserChange();  // the user's own change may replace an unreadable file
    PushSettings();
}

void PickMyLootPlugin::PushSettings() {
    m_worker.SetSettings(std::make_shared<const PickMyLootConfig::Settings>(m_settings));
}

void PickMyLootPlugin::RetrySettingsLoad(const std::filesystem::path& dir) {
    PickMyLootConfig::Settings fresh;
    const PfIo::LoadStatus st = fresh.Load(dir);
    if (st == PfIo::LoadStatus::Unreadable) return;  // still locked: try again at the next save
    if (st == PfIo::LoadStatus::Loaded) {
        m_settings = std::move(fresh);
        PushSettings();
        ctx()->Log.Info("Pick My Loot: config/settings.json could be read now - its settings are in use");
    }
    m_saveGuard.OnLoad(st);
}

void PickMyLootPlugin::OnKeyBound(int vk) {
    m_waitReleaseVk = vk;
    MarkDirty();
}

void PickMyLootPlugin::OnEnable(bool) {
    if (!HostCompatible()) {
        ctx()->Log.Error("Pick My Loot: this POEFixer version is not compatible with the plugin - disabled");
        return;
    }
    if (ctx()->ImGuiContext) ImGui::SetCurrentContext(static_cast<ImGuiContext*>(ctx()->ImGuiContext));
    EnsureLoaded();
    m_active = false;
    m_togglePrev = true;  // a key still held at enable time must not start picking
    m_state = State::Off;
    m_areaCounter = ctx()->Game.GetAreaChangeCounter();
    ResetSession();
    m_frame.reset();
    m_learnedSeq = 0;
    m_havePlayer = false;
    m_prices.Clear();
    PushSettings();
    m_worker.Start();

    auto& events = const_cast<PluginSDK::EventsService&>(ctx()->Events);
    if (!m_frameTok.Valid()) m_frameTok = events.OnFrame([this] {
        try {
            FrameTick();
        } catch (...) {
            m_active = false;
            StopPicking(State::Off, NowMs());
        }
    });
    m_enabled = true;
    ctx()->Log.Info("Pick My Loot enabled");
}

void PickMyLootPlugin::OnDisable() {
    auto& events = const_cast<PluginSDK::EventsService&>(ctx()->Events);
    if (m_frameTok.Valid()) events.Unsubscribe(m_frameTok);
    m_frameTok = {};
    m_worker.Stop();  // joined: no host call from the worker after this
    ReleaseButton();
    m_active = false;
    // Disabling from the POEFixer menu: put the cursor back only if the game is
    // in front, and release the aim plugin at once.
    if (m_haveSaved && ctx()->Game.IsForeground()) PfInput::MoveCursorDesktop(m_saved);
    ForgetCursor();
    m_pickBusy.MarkIdle();
    m_busyMarked = false;
    m_phase = Phase::Idle;
    m_targetId = 0;
    m_reaimCount = 0;
    m_state = State::Off;
    m_enabled = false;
    m_frame.reset();
    m_havePlayer = false;
    m_prices.Clear();
    SaveSettings();
    ctx()->Log.Info("Pick My Loot disabled");
}

void PickMyLootPlugin::SaveSettings() {
    if (!m_loaded) return;
    const std::filesystem::path dir = DirectoryPath();
    if (m_saveGuard.ShouldRetryLoad()) RetrySettingsLoad(dir);
    if (m_saveGuard.MayWrite() && m_settings.Save(dir)) m_dirty = false;
    if (m_catalog.Dirty()) m_catalog.Save(dir);
}

void PickMyLootPlugin::ForgetCursor() {
    m_haveSaved = false;
    m_restorePending = false;
}

void PickMyLootPlugin::ReleaseButton() {
    if (m_buttonDown) {
        PfInput::LeftUp();
        m_buttonDown = false;
    }
}

void PickMyLootPlugin::ResetSession() {
    ReleaseButton();
    m_phase = Phase::Idle;
    m_targetId = 0;
    m_reaimCount = 0;
    m_probeIdx = 0;
    m_lastAction = 0;
    m_lastClick = 0;
    m_lastClickedId = 0;
    m_lastClickedAt = 0;
    m_lastClickStartedAt = 0;
    m_lastClickMadeProgress = false;
    m_lastClickTargetDist = 0.f;
    m_lastClickTargetGridX = 0.f;
    m_lastClickTargetGridY = 0.f;
    m_attempts.clear();
    m_skipped.clear();
    m_skippedPos.clear();
    m_wantedVisible = 0;
}

void PickMyLootPlugin::FinishClick(unsigned long long now) {
    ReleaseButton();
    m_pickBusy.MarkBusy(750);
    m_busyMarked = true;
    m_lastAction = now;
    m_lastClick = now;
    m_lastClickedId = m_targetId;
    m_lastClickedAt = now;
    m_lastClickStartedAt = now;
    m_lastClickMadeProgress = false;
    m_lastClickTargetDist = m_armedDist;
    m_lastClickTargetGridX = m_armedGridX;
    m_lastClickTargetGridY = m_armedGridY;
    // An item that is still there after several non-progressing clicks cannot
    // be picked right now (inventory full, label hidden by the loot filter, out
    // of reach): stop clicking it until a nearby pickup shifts the pile, the
    // area changes, or picking is restarted.
    if (++m_attempts[m_targetId] >= kMaxAttemptsPerItem) {
        m_skipped.insert(m_targetId);
        m_skippedPos[m_targetId] = {m_armedGridX, m_armedGridY};
    }
    m_phase = Phase::Idle;
    m_targetId = 0;
    m_reaimCount = 0;
    m_probeIdx = 0;
    m_state = State::Clicked;
}

void PickMyLootPlugin::StopPicking(State s, unsigned long long now) {
    ReleaseButton();
    m_state = s;
    m_phase = Phase::Idle;
    m_targetId = 0;
    m_reaimCount = 0;
    m_probeIdx = 0;
    if (m_busyMarked) {
        m_pickBusy.MarkIdle();
        m_busyMarked = false;
    }
    if (!m_haveSaved) return;
    // Give the game time to take the last click at the item before the cursor
    // goes back; the next tick finishes the restore.
    if (m_lastClick != 0 && now - m_lastClick < kRestoreDelayMs) {
        m_restorePending = true;
        return;
    }
    PfInput::MoveCursorDesktop(m_saved);
    ForgetCursor();
}

void PickMyLootPlugin::LearnFromFrame(const PickMyLoot::LootFrame& frame, unsigned long long now) {
    if (frame.seq == m_learnedSeq) return;
    m_learnedSeq = frame.seq;
    // New league items: a base the catalog does not list joins the category
    // the price service files it under, so it shows up in the lists. Both go by
    // the English identity name; the name the game showed feeds the lists' display.
    for (const auto& g : frame.items) {
        if (g.englishName.empty()) continue;
        m_seenNames.Note(g.englishName, g.baseName);
        if (g.priceCategory == PickMyLoot::Category::Count || m_catalog.Knows(g.englishName)) continue;
        m_catalog.Learn(g.englishName, g.priceCategory);
    }
    if (m_catalog.Dirty() && now - m_catalogSavedAt > 30000) {
        m_catalogSavedAt = now;
        m_catalog.Save(DirectoryPath());
    }
}

namespace {
// PoE pushes ground item labels vertically when multiple items drop near each
// other. Probe these vertical offsets without clicking until the game confirms
// (via Targetable::IsTargetedByPlayer) that the cursor is over a wanted label.
inline constexpr int kProbeDeltas[] = {0, 24, 48, -18, 72, 96, -36};
inline constexpr int kProbeCount = static_cast<int>(std::size(kProbeDeltas));

int ProbeOffsetY(int baseOffsetY, int probeIdx) {
    const int idx = std::clamp(probeIdx, 0, kProbeCount - 1);
    return std::max(0, baseOffsetY + kProbeDeltas[idx]);
}

bool ProjectClickable(const PluginSDK::Context* ctx, const PluginSDK::ScreenSize& disp,
                      const PickMyLoot::GroundItem& g, float& sx, float& sy) {
    if (!ctx->Render.WorldToScreen(g.worldX, g.worldY, g.worldZ, sx, sy)) return false;
    return sx >= 4.f && sy >= 4.f && sx < disp.Width - 4.f && sy < disp.Height - 4.f;
}
}  // namespace

// Render thread, every frame. Every game read (inventory listing, entity
// snapshots, names, prices) happens on the worker (game/LootWorker.h); this
// only reads keys and cheap host scalars, picks the target from the latest
// worker frame and sends the cursor move and the click.
void PickMyLootPlugin::FrameTick() {
    if (!HostCompatible()) return;
    const unsigned long long now = NowMs();
    if (m_waitReleaseVk != 0 && !PfInput::IsKeyDown(m_waitReleaseVk)) m_waitReleaseVk = 0;
    const bool keyJustBound = m_waitReleaseVk != 0;

    const bool foreground = ctx()->Game.IsForeground();
    const bool menu = ctx()->Game.IsMenuVisible();

    if (m_restorePending && m_phase == Phase::Idle && now - m_lastClick >= kRestoreDelayMs) {
        if (foreground) PfInput::MoveCursorDesktop(m_saved);
        ForgetCursor();
    }

    const bool toggleDown = foreground && !menu && !keyJustBound && PfInput::IsKeyDown(m_settings.toggleKey);
    if (toggleDown && !m_togglePrev) {
        m_active = !m_active;
        m_attempts.clear();
        m_skipped.clear();
        m_skippedPos.clear();
        m_lastClickedId = 0;
        if (!m_active) StopPicking(State::Off, now);
    }
    m_togglePrev = toggleDown;

    const bool inGame = foreground && ctx()->Game.IsInGame();
    m_worker.Heartbeat(m_active && !keyJustBound && inGame && !menu);

    if (keyJustBound) { StopPicking(State::Binding, now); return; }
    if (!m_active) { StopPicking(State::Off, now); return; }
    if (!inGame) {
        // Never move the cursor of another window: forget the saved position.
        ReleaseButton();
        ForgetCursor();
        StopPicking(State::NotInGame, now);
        return;
    }
    if (menu) { StopPicking(State::MenuOpen, now); return; }

    // Complete an in-flight held click on exact frame timing (never delayed by
    // actionIntervalMs) so the left button is always released after kClickHoldMs.
    if (m_phase == Phase::Pressing) {
        if (now - m_pressTime >= kClickHoldMs) FinishClick(now);
        return;
    }

    // Complete an armed hover: verify with Targetable::IsTargetedByPlayer that
    // the cursor is actually over a wanted label before clicking, and silently
    // probe vertical offsets when stacked labels push the target off-center.
    if (m_phase == Phase::Armed) {
        if (m_settings.gatePanelOpen && m_worker.PanelOpen(now)) { StopPicking(State::PanelOpen, now); return; }
        if (m_settings.pauseWhileUserClicks && !m_buttonDown && PfInput::IsKeyDown(VK_LBUTTON) &&
            (m_lastClick == 0 || now - m_lastClick > 180)) {
            StopPicking(State::UserClicking, now);
            return;
        }
        const unsigned long long settleMs =
            std::max(static_cast<unsigned long long>(m_settings.hoverSettleMs), kProbeSettleMinMs);
        if (now - m_armTime < settleMs) return;

        const std::shared_ptr<const PickMyLoot::LootFrame> latest = m_worker.Latest();
        if (latest && latest->inGame && latest->itemsScanned && latest->areaCounter == m_areaCounter)
            m_frame = latest;

        const PickMyLoot::GroundItem* armedTarget = nullptr;
        if (m_frame && m_frame->inGame && m_frame->itemsScanned &&
            ctx()->Game.GetAreaChangeCounter() == m_frame->areaCounter) {
            if (m_frame->paused) { StopPicking(State::GamePaused, now); return; }
            if (m_frame->dead) { StopPicking(State::Dead, now); return; }
            if (m_settings.gateTownHideout && m_frame->townOrHideout) { StopPicking(State::TownHideout, now); return; }
            if (m_settings.gateEnemyNear && m_frame->enemyNear) { StopPicking(State::EnemyNear, now); return; }
            for (const auto& g : m_frame->items) {
                if (g.id == m_targetId && g.wanted && !m_skipped.count(g.id)) {
                    armedTarget = &g;
                    break;
                }
            }
        }
        if (!armedTarget) {
            m_phase = Phase::Idle;
            m_targetId = 0;
            m_reaimCount = 0;
            m_probeIdx = 0;
            return;
        }

        const PluginSDK::ScreenSize disp = ctx()->Game.GetScreenSize();
        float sx = 0.f, sy = 0.f;
        if (disp.Width < 16.f || disp.Height < 16.f || !ProjectClickable(ctx(), disp, *armedTarget, sx, sy)) {
            m_phase = Phase::Idle;
            m_targetId = 0;
            m_reaimCount = 0;
            m_probeIdx = 0;
            return;
        }

        const int clickX = static_cast<int>(std::lround(sx));
        const int clickY =
            std::max(0, static_cast<int>(std::lround(sy)) - ProbeOffsetY(m_settings.labelClickOffsetY, m_probeIdx));
        const HWND wnd = ctx()->Game.GetGameWindow();

        // If the character/camera moved while hovering, re-aim first so the game
        // actually highlights the label before checking hover or clicking.
        if ((std::abs(clickX - m_armedX) > kReaimDriftPx || std::abs(clickY - m_armedY) > kReaimDriftPx) &&
            m_reaimCount < kMaxReaims) {
            PfInput::MoveCursorClient(wnd, clickX, clickY);
            m_pickBusy.MarkBusy(750);
            m_armedX = clickX;
            m_armedY = clickY;
            m_armedDist = armedTarget->distance;
            m_armedGridX = armedTarget->gridX;
            m_armedGridY = armedTarget->gridY;
            m_armTime = now;
            ++m_reaimCount;
            return;
        }

        // Check what ground item (if any) the game currently highlights under
        // the cursor so we never click an unwanted item in a dense loot pile.
        const PickMyLoot::GroundItem* clickTarget = nullptr;
        bool unwantedHovered = false;
        bool targetHasValidComp = false;

        if (armedTarget->targetableAddr != 0) {
            const PluginSDK::Targetable t = ctx()->Components.ReadTargetable(armedTarget->targetableAddr);
            if (t.Valid) {
                targetHasValidComp = true;
                if (t.IsTargetedByPlayer) {
                    m_seenTargetableHover = true;
                    clickTarget = armedTarget;
                }
            }
        }
        if (!clickTarget && m_frame) {
            for (const auto& g : m_frame->items) {
                if (g.id == armedTarget->id || g.targetableAddr == 0) continue;
                const PluginSDK::Targetable t = ctx()->Components.ReadTargetable(g.targetableAddr);
                if (!t.Valid || !t.IsTargetedByPlayer) continue;
                m_seenTargetableHover = true;
                if (g.wanted && !m_skipped.count(g.id)) {
                    clickTarget = &g;
                } else {
                    unwantedHovered = true;
                }
                break;
            }
        }

        if (!clickTarget) {
            const bool mustVerify = unwantedHovered || (m_seenTargetableHover && targetHasValidComp);
            if (mustVerify) {
                if (m_probeIdx + 1 < kProbeCount) {
                    ++m_probeIdx;
                    const int nextY = std::max(
                        0, static_cast<int>(std::lround(sy)) - ProbeOffsetY(m_settings.labelClickOffsetY, m_probeIdx));
                    PfInput::MoveCursorClient(wnd, clickX, nextY);
                    m_pickBusy.MarkBusy(750);
                    m_armedX = clickX;
                    m_armedY = nextY;
                    m_armTime = now;
                    m_reaimCount = 0;
                    return;
                }
                // Exhausted all probe offsets without landing on any wanted item
                // (label hidden by loot filter or buried in pile): count one
                // failed attempt without blind-clicking a wrong item.
                if (++m_attempts[armedTarget->id] >= kMaxAttemptsPerItem) {
                    m_skipped.insert(armedTarget->id);
                    m_skippedPos[armedTarget->id] = {armedTarget->gridX, armedTarget->gridY};
                }
                m_lastAction = now;
                m_phase = Phase::Idle;
                m_targetId = 0;
                m_reaimCount = 0;
                m_probeIdx = 0;
                return;
            }
            // Fallback before IsTargetedByPlayer has been observed on this host:
            // click at the base offset (never when an unwanted item is hovered).
            clickTarget = armedTarget;
        }

        m_targetId = clickTarget->id;
        m_armedDist = clickTarget->distance;
        m_armedGridX = clickTarget->gridX;
        m_armedGridY = clickTarget->gridY;
        PfInput::LeftDownClient(wnd, clickX, clickY);
        m_buttonDown = true;
        m_pressTime = now;
        m_pickBusy.MarkBusy(750);
        m_busyMarked = true;
        m_phase = Phase::Pressing;
        m_state = State::Clicked;
        return;
    }

    const unsigned long long interval = static_cast<unsigned long long>(m_settings.actionIntervalMs);
    if (now - m_lastAction < interval) return;
    m_lastAction = now;

    if (m_lastClick != 0 && now - m_lastClick < static_cast<unsigned long long>(m_settings.pauseBetweenClicksMs)) {
        m_state = State::Cooldown;
        return;
    }
    // Fail safe: until the worker has read a fresh inventory listing (picking
    // just started, the host has not scanned yet), a panel counts as open.
    if (m_settings.gatePanelOpen && m_worker.PanelOpen(now)) { StopPicking(State::PanelOpen, now); return; }

    const std::shared_ptr<const PickMyLoot::LootFrame> frame = m_worker.Latest();
    const unsigned long long maxAge = std::max(kFrameMaxAgeMs, interval * 3);
    if (!frame || now < frame->timeMs || now - frame->timeMs > maxAge) {
        // No fresh scan yet (picking just started or the worker is behind).
        StopPicking(State::NoTarget, now);
        return;
    }
    m_frame = frame;
    if (!frame->inGame) {
        m_havePlayer = false;
        StopPicking(State::NotInGame, now);
        return;
    }
    m_havePlayer = true;
    m_playerWX = frame->playerWX;
    m_playerWY = frame->playerWY;
    m_playerWZ = frame->playerWZ;

    if (frame->areaCounter != m_areaCounter) {
        m_areaCounter = frame->areaCounter;
        ForgetCursor();
        StopPicking(State::NoTarget, now);
        ResetSession();
    }
    // A frame from the area the player just left: its items and positions
    // belong to another map. Wait for the worker's next pass.
    if (ctx()->Game.GetAreaChangeCounter() != frame->areaCounter) { StopPicking(State::NoTarget, now); return; }
    if (frame->paused) { StopPicking(State::GamePaused, now); return; }
    if (frame->dead) { StopPicking(State::Dead, now); return; }
    if (m_settings.gateTownHideout && frame->townOrHideout) { StopPicking(State::TownHideout, now); return; }
    if (m_settings.gateEnemyNear && frame->enemyNear) { StopPicking(State::EnemyNear, now); return; }
    // Our own click is a left-button press too: ignore the button right after it.
    if (m_settings.pauseWhileUserClicks && !m_buttonDown && PfInput::IsKeyDown(VK_LBUTTON) &&
        (m_lastClick == 0 || now - m_lastClick > 180)) {
        StopPicking(State::UserClicking, now);
        return;
    }
    if (!frame->itemsScanned) { StopPicking(State::NoTarget, now); return; }

    const PluginSDK::ScreenSize disp = ctx()->Game.GetScreenSize();
    if (disp.Width < 16.f || disp.Height < 16.f) { StopPicking(State::NotInGame, now); return; }

    LearnFromFrame(*frame, now);

    // Wait for a post-click snapshot and let the character finish walking to
    // the item we just clicked before switching to another item in a pile.
    // Switching targets mid-walk interrupts pickup and ping-pongs between items
    // until they hit kMaxAttemptsPerItem and stop getting picked up.
    if (m_lastClickedId != 0) {
        if (frame->timeMs <= m_lastClick) {
            m_state = State::Cooldown;
            return;
        }
        const PickMyLoot::GroundItem* lastItem = nullptr;
        for (const auto& g : frame->items) {
            if (g.id == m_lastClickedId) {
                lastItem = &g;
                break;
            }
        }
        if (!lastItem) {
            m_attempts.erase(m_lastClickedId);
            m_skipped.erase(m_lastClickedId);
            m_skippedPos.erase(m_lastClickedId);
            const float r2 = kUnskipRadiusCells * kUnskipRadiusCells;
            for (auto it = m_skippedPos.begin(); it != m_skippedPos.end();) {
                const float dx = it->second.first - m_lastClickTargetGridX;
                const float dy = it->second.second - m_lastClickTargetGridY;
                if (dx * dx + dy * dy <= r2) {
                    m_skipped.erase(it->first);
                    m_attempts.erase(it->first);
                    it = m_skippedPos.erase(it);
                } else {
                    ++it;
                }
            }
            m_lastClickedId = 0;
        } else {
            if (lastItem->distance + 2.0f < m_lastClickTargetDist &&
                now - m_lastClickStartedAt < kWalkProgressMaxMs) {
                m_lastClickTargetDist = lastItem->distance;
                m_lastClickedAt = now;
                if (!m_lastClickMadeProgress) {
                    m_lastClickMadeProgress = true;
                    auto attIt = m_attempts.find(m_lastClickedId);
                    if (attIt != m_attempts.end() && attIt->second > 0) --attIt->second;
                    m_skipped.erase(m_lastClickedId);
                    m_skippedPos.erase(m_lastClickedId);
                }
            }
            if (!m_skipped.count(m_lastClickedId) && now - m_lastClickedAt < kSameItemRetryDelayMs) {
                m_state = State::Cooldown;
                return;
            }
            if (m_skipped.count(m_lastClickedId)) m_lastClickedId = 0;
        }
    }

    // The worker's screen positions are as old as its snapshot; the camera
    // follows the player, so every wanted candidate is projected live here
    // (one matrix multiply per candidate, no entity read).
    const PickMyLoot::GroundItem* target = nullptr;
    float targetX = 0.f, targetY = 0.f;
    m_wantedVisible = 0;
    for (const auto& g : frame->items) {
        if (!g.wanted) continue;
        if (m_skipped.count(g.id)) continue;
        float sx = 0.f, sy = 0.f;
        if (!ProjectClickable(ctx(), disp, g, sx, sy)) continue;
        ++m_wantedVisible;
        if (target) continue;
        target = &g;
        targetX = sx;
        targetY = sy;
    }
    if (!target) {
        StopPicking(State::NoTarget, now);
        return;
    }

    const int clickX = static_cast<int>(std::lround(targetX));
    const int clickY =
        std::max(0, static_cast<int>(std::lround(targetY)) - ProbeOffsetY(m_settings.labelClickOffsetY, 0));
    const HWND wnd = ctx()->Game.GetGameWindow();

    m_restorePending = false;
    if (m_settings.restoreCursor && !m_haveSaved) m_haveSaved = PfInput::GetCursorDesktop(m_saved);
    m_pickBusy.MarkBusy(750);
    m_busyMarked = true;
    m_targetId = target->id;
    m_armedX = clickX;
    m_armedY = clickY;
    m_armedDist = target->distance;
    m_armedGridX = target->gridX;
    m_armedGridY = target->gridY;
    m_reaimCount = 0;
    m_probeIdx = 0;

    // Always hover-verify when hoverSettleMs > 0 or when multiple items are in
    // range (a pile of drops) so we never blind-click the wrong item.
    const bool useHoverVerify = m_settings.hoverSettleMs > 0 || frame->items.size() > 1 || m_seenTargetableHover;
    if (useHoverVerify) {
        PfInput::MoveCursorClient(wnd, clickX, clickY);
        m_armTime = now;
        m_phase = Phase::Armed;
        m_state = State::Aiming;
    } else {
        PfInput::LeftDownClient(wnd, clickX, clickY);
        m_buttonDown = true;
        m_pressTime = now;
        m_phase = Phase::Pressing;
        m_state = State::Clicked;
    }
}

extern "C" PLUGIN_API PluginSDK::Plugin* CreatePlugin() { return new PickMyLootPlugin(); }
extern "C" PLUGIN_API void DestroyPlugin(PluginSDK::Plugin* p) { delete p; }

// Plugin info: the host checks it before CreatePlugin; the publish tool reads it.
POEFIXER_PLUGIN_INFO(
    "PickMyLootPlus",
    "Pick My Loot Plus",
    "1.3.1",
    "Omer Faruk ARPA, POEFixer, kokochan7",
    "Picks up ticked ground items, Rare/Unique items by rarity, or anything above a price you set, nearest first, using POEFixer prices; pauses on panels, enemies, town or menu.")
