# Changelog

## 1.3.1

- Added all missing Lesser / base / Greater PoE 2 runes (including **Greater Storm Rune**) to the Runes catalog, and made price-category matching case-insensitive with slug aliases (`rune`/`runes`/`socketables`, etc.).
- Fixed wrong-item clicks and stalls on dense drop piles:
  - Verified the hovered ground item via `Targetable::IsTargetedByPlayer` before clicking: refuses to click when an unwanted item is under the cursor and silently probes vertical label offsets (`+0, +24, +48, -18, +72, +96, -36 px`) until a wanted label is highlighted.
  - Waits for a post-click scan and lets the character finish walking to the clicked item instead of ping-ponging between items in a pile until they get skipped.

## 1.3.0

- Added configurable minimum rarity pickup (`Off` / `Rare & Unique` / `Unique only`, defaulting to `Rare & Unique`) under **What to pick**, reading item rarity directly from the POEFixer SDK.
- Fixed missed pickups:
  - Replaced zero-duration atomic clicks with a non-blocking held click (`LeftDown` + 25 ms hold + `LeftUp`) and guaranteed button release on any pause/disable/focus loss.
  - Completed `hoverSettleMs` on exact frame timing instead of stretching it to `actionIntervalMs`, re-aiming automatically if the camera moves while hovering.
  - Tracked walking progress toward the last-clicked item so far items are not skipped mid-walk, and added a vertical label-offset sweep across retries to hit stacked ground labels.
  - Automatically retried nearby skipped items whenever a pickup succeeds and shifts the label pile.
  - Sorted in-range items by distance before spending the per-pass name/price lookup budget (raised to 64), removed the stale worker-time `onScreen` pre-filter, and raised `PanelGate` staleness tolerance to avoid false `PanelOpen` pauses under heavy load.

## 1.2.8

- Built with the current plugin SDK headers (desktop 398: Path of Exile 2 1.0). Nothing changes in what the plugin does.

## 1.2.7

- Built with the current plugin SDK headers (desktop 396: the Well of Souls offers; desktop 395: merchant tab listings and item granted skills). Nothing changes in what the plugin does.

## 1.2.6

- Built with the current plugin SDK: a controller that is not XInput reports no port (-1) even when ready.

## 1.2.5

- Follows the program language (ten languages).
- Works in every game language (POEFixer 371 and later): ticks, prices and new league items go by each item's English name, and an item seen on the ground is listed as the game words it.
- Waystones and Precursor Tablets the item list does not know are filed by their game path, whatever the game language.
- An item on the ground the program could not name yet (its item data still downloading) is asked again a second later, so it is picked by its English name once that arrives instead of by the game's name until the next area.

## 1.2.4

- Works with the separate menu window (POEFixer 366): the host hands the plugin the right drawing context for its settings tab and for its overlay.

## 1.2.3

- Rebuilt with the updated plugin SDK headers (POEFixer 365 adds optional calls for UI control names, stash objects and tabs, wider entity scans and the host automation flag). No change in what the plugin does.

## 1.2.2

- The "?" next to a section title now sits in its own gap instead of on the section's line.
- Diagnostics now looks the same as in the other POEFixer plugins.
- The bottom of the settings tab names the plugin's original author, as in the other plugins maintained by POEFixer.

## 1.2.1

- Now maintained by POEFixer: new settings tab in the POEFixer style (cards, clear labels, explanations on every option).
- Prices now come from POEFixer's own price list: no separate downloads, and unique-item prices no longer leak onto plain bases.
- New league items appear in their category by themselves once you have seen one on the ground.
- Clicks now land correctly when the game runs in a window or on a second monitor.
- An item that cannot be picked (full inventory, hidden label) is no longer clicked forever: it is skipped after 4 tries.
- The cursor returns once after a whole pile instead of after every item, and Auto My Aim resumes right after picking ends.
- The enemy check no longer counts friendly or hidden monsters, and less work is done per frame.
- "An item panel is open" now really notices an opened inventory, stash or vendor window (it could miss one and click into it), and picking waits until it has checked.
- All reading of the game (ground items, monsters, inventories, prices) moved to a background thread: picking no longer costs frame time.
- Settings are saved right after a change and can no longer be lost or half-written.
- A settings file that cannot be read (a typo after a hand edit, or another program holding the file) is no longer replaced by the defaults: a broken file is kept as `settings.json.corrupt`, and nothing is saved until you change a setting.
- The start key is set with a click, then a key press (Esc cancels, Clear removes it); the left and right mouse buttons are refused.
- On a wide settings pane the item categories sit in two columns.

## 1.2.0

- One-click speed profiles: Slow, Medium, Fast, Instant and Custom.
- The enemy gate is opt-in by default.
