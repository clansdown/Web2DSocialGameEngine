# Ravenest Client

The game client built with Vite + Svelte 5 + TypeScript.

## Overview

This is the browser-based game client that:
- Uses Vite for development and production builds
- Serves as the UI layer for the Ravenest game engine
- Integrates Bootstrap 5.3.8 for UI components with dark mode support
- Uses OPFS (Origin Private File System) for local storage

## Age-relative content

The server is authoritative for safe/custom content. The client must render the
fields it receives and must never filter raw custom content itself. In
particular:

- Safe messages are authored with `safe_message_id` IDs from
  `getSafeContent`; free-text composer is adult-only.
- Reactions/GIFs are server catalog IDs, not arbitrary emoji/JSON.
- Group creation/invites and custom avatars are hidden/disabled for minors.
- Barony create/honor selection uses the safe name/tag catalogs; custom text is
  adult-only.
- Combat names are server-projected safe names; voice is adult-only.

See `docs/minor_content_visibility.md`.

## Project Structure

```
client/
├── SimpleGame/ui/src/lib/     # Game engine library (imported via file: protocol)
├── src/
│   ├── App.svelte            # Main Svelte component
│   ├── main.ts               # Application entry point
│   ├── combat/               # Realtime combat game (NOT a mini-game)
│   │   ├── CombatScreen.svelte   # Top-level journey: mission → lobby → deploy → battle → results
│   │   ├── CombatNetClient.ts    # WebSocket client (auth, reconnect, typed sends)
│   │   ├── protocol.ts           # Wire protocol types + combat_codec interface
│   │   ├── MissionPick.svelte    # Opportunity browse + create + join-by-code + Store entry
│   │   ├── RosterSelect.svelte   # Fieldable-member toggles (knight locked)
│   │   ├── MatchLobby.svelte     # In-lobby roster + ready + code share
│   │   ├── DeployView.svelte     # Deploy-zone placement + facing + Ready
│   │   ├── CombatGame.svelte     # Battle canvas: sprites, selection, camera, damage ledger
│   │   ├── CombatCommandBar.svelte # Selection info + order buttons + stance/construct/formation
│   │   ├── CombatHud.svelte      # Bootstrap battle bar (timer, counts, actions)
│   │   ├── CombatChat.svelte     # Team text chat over the WS
│   │   ├── CombatVoice.svelte    # WebRTC mesh voice (WS-relayed signaling)
│   │   ├── ResultsView.svelte    # Victory/defeat/draw + XP/level-ups/wounds
│   │   └── StorePanel.svelte     # Premium store + loadout (Platinum cosmetics)
│   ├── components/           # Shared UI + manor board
│   │   ├── ManorMenu.svelte      # Manor board (roads, water power, construction)
│   │   ├── LandPatentPanel.svelte # Baron-track patent/create UI
│   │   ├── DialogOverlay.svelte  # Form-dialog shell (not for story/game text)
│   │   ├── GameText.svelte       # Text-system markdown (vellum)
│   │   ├── StoryText.svelte      # Narrative markdown (silk)
│   │   ├── TextOverlayFrame.svelte # Dark backdrop for textured text overlays
│   │   └── TextOverlayButton.svelte # Optional image-backed dismiss button
│   ├── minigames/            # Mini-game screens
│   │   ├── tower_defense/
│   │   └── weeding/
│   └── lib/
│       ├── router.ts         # Hash-based in-app router (hub/activity/game routes)
│       ├── public_urls.ts    # API/asset/WebSocket origin resolution
│       └── storage.ts        # OPFS storage utilities
├── index.html                # Bootstrap 5.3.8 CDN (dark mode enabled)
├── package.json              # References simplegame via "file:./SimpleGame/ui"
├── .env.example              # Local origin overrides (copy to .env.development.local)
└── vite.config.ts            # Vite configuration (proxies /api, /images, /ws)
```

## Realtime Combat

The combat game is a server-authoritative RTS (see `docs/combat_protocol.md`).
It is **not** a mini-game: it mounts from `HubScreen.svelte` as its own activity
(`activity_combat`, gated behind `land_patent`) and communicates over WebSocket
`/ws/combat` instead of REST turns.

- **Journey**: `CombatScreen` drives the design's flow — `MissionPick`
  (opportunities + open lobbies + join-by-code, plus a Store button) →
  `RosterSelect` → `MatchLobby` (roster/ready) → `DeployView` (placement in the
  team `deploy_zone`, facing, Ready/auto-deploy) → `CombatGame` +
  `CombatCommandBar` → `ResultsView`.
- **Networking**: `CombatNetClient` opens the socket, authenticates with the
  REST session token in its first message, and auto-reconnects with backoff.
  The client uses `VITE_WS_BASE_URL` (or derives it from `VITE_API_BASE_URL`);
  with empty values the vite dev server proxies `/ws` → `localhost:2290`
  (`ws: true`). Production uses a Cloudflare Tunnel or nginx with the upgrade
  headers.
- **State**: 10 Hz `match_state`/`match_update` messages; `CombatGame`
  maintains a local entity store with a pending-damage ledger (damage numbers
  land with the drawn projectile, reconciled on full snapshots) and interpolates
  positions at rAF speed. Tick gaps trigger `request_state`.
- **Rendering**: the battle canvas uses SimpleGame's engine loop and
  `afterDraw` for custom rendering (no engine classes needed — units are
  server-simulated): structures, procedural class sprites, mandatory team ring /
  HP bar / facing chevron overlays, AoE blasts, hold-fire icons. Cosmetics render
  as appearance descriptors (palette/pattern/emblem) from the welcome snapshot.
  Do not modify files under `SimpleGame/`.
- **Controls**: LMB select / drag-box, RMB context order (move/attack/Lob),
  drag-pan, wheel zoom, WASD, minimap click-jump, Ctrl+1..9 control groups; a
  select/pan touch toggle. Order buttons live in `CombatCommandBar`.
- **Store**: `StorePanel` browses the Platinum catalog, buys/equips/deassigns
  cosmetics, and mock-tops-up Platinum. All strings come from the text system.
- **Voice**: WebRTC mesh (browser standard) — the server only relays
  signaling; media flows peer-to-peer. STUN is a placeholder; configure TURN
  in `CombatVoice.svelte` for production.

## Manor (ManorMenu)

The manor is a SimpleGame canvas board reached as a hub activity
(`#/activity/manor`). All logic lives in `src/components/ManorMenu.svelte`
(the engine under `SimpleGame/` is never modified).

- **Entry & construction**: on first entry the client auto-places `home_base`
  at (0,0) and starts its construction timer. Building progress bars
  re-evaluate live every frame (`setProgressBar` getter); mill-pond bars
  resolve per-pond-type `construction_times` (`getConstructionTimes` —
  timber/stone ponds have their own build times).
- **HUD**: Main, Build, Economy, and Production are screen-space HUD objects
  fixed to the viewport (top-right column) with text-system labels.
- **Build palette**: buttons are ordered by `manor_ui.json` `build_order`
  (config-driven; the client's display/level/affordability filters are never
  overridden). Buttons grey out (`setDisabled`) when level-locked,
  prerequisite-unmet, or unaffordable. Placement uses a ghost with click or
  drag-and-release, and rejects river cells and occupied squares. Prerequisite
  checks are **stage-chain-aware** (`stageChain`/`satisfiedLevel`) — a
  villein/yeoman satisfies a `peasant` prerequisite.
- **Building info card**: clicking a completed building (including the manor
  house) opens a Bootstrap card showing its stage position, level, and actions —
  **Upgrade** (within-stage), **Convert to <successor>** (with the computed
  convert cost, mirroring the server's 80%-refund discount), **Upgrade Pond
  Type** (mill ponds), and **Demolish** (with confirm). Wired to the
  `upgrade`/`convert`/`demolish`/`upgrade_pond_type` Build actions.
- **Roads & morale**: roads auto-tile via `road_tiles_canonical` connectivity
  masks (procedural canvas tiles); buildings with `road_morale` radiate bonus
  points along connected road tiles, shown as "+X% production" in the
  Production panel.
- **Water power**: the river renders as procedural water tiles; head/tail
  races auto-tile like roads (`race_tiles_canonical`); water-powered buildings
  show a green (powered) / red (unpowered) dot; mill ponds show a
  `Type · load/capacity` label (e.g. "Earthen · 1/2").
- **Panels**: Economy (silver balance, imports/exports) and Production
  (per-output rate sliders, reserves) are toggleable HUD panels.

## Navigation (hash router)

In-app navigation uses a small hash router (`src/lib/router.ts`), so the
browser Back/Forward buttons and reload work naturally:

- `#/` → hub grid
- `#/activity/<id>[/…]` → hub activity (manor, tasks, chat, …); trailing
  segments are nested sub-routes (e.g. `#/activity/chat/thread/42`)
- `#/game/<game>/<level>` → mini-game level

Components read `route_store` and navigate with `navigate()` / `replace_route()`
(redirects) / `return_to_route()` (leave a game back to the screen it was
launched from) / `go_home()` (mini-game Home buttons) / `go_back()` (in-app Back
buttons). `return_to_route()` reuses the previous history entry when it already
matches the destination, so finishing a mini-game does not create a duplicate
tasks entry that makes Back appear to do nothing. Mini-game screens use
`go_home()`, which always lands on the hub grid and never creates a duplicate
hub entry; ongoing setup screens keep a secondary “Back to games” link to the
card list. Entering an activity or game from an empty/foreign URL pushes a `#/`
hub entry first, so the browser Back button always returns to the hub grid
before leaving the app. Reloading restores the current screen from the URL;
mobile app-switching fires no hash events and never disturbs the open screen.

## Mini-game viewport and forced landscape

`src/components/MiniGameViewport.svelte` wraps the Tower Defense and Assarter
flows. It provides:

- a full-screen `100dvh` shell with aspect-preserving canvas fitting
- a rotate-to-landscape button on touch devices in portrait
- a forced-landscape mode that stays active when the device is rotated

The shell can be CSS-rotated 90° while the physical browser viewport is still
portrait. SimpleGame maps pointer coordinates with the canvas's rendered rect by
default, so the games install `src/lib/rotated_input.ts` while the shell is
rotated. That module maps physical pointer positions into canvas-local
coordinates and installs them through SimpleGame's native `setInputTransform()`
hook.

The rotate button shows a full label for 15 seconds, then collapses to a small
tappable icon. It disappears once the game is forced to landscape.

## Tower Defense HUD lifecycle

`src/minigames/tower_defense/TowerDefense.svelte` builds its HUD once and keeps
two update categories deliberately separate:

- `apply_canvas_size_layout()` is the rare legibility pass. It runs at initial
  HUD setup and when the canvas HTML element's displayed size changes
  (including orientation). It applies minimum sizes for the copper readout,
  lives, menu, and wave/pause controls, then positions the top row and picker
  columns.
- `set_copper_display()`, `set_lives_display()`,
  `set_round_button_display()`, and `set_sidebar_visible()` are direct content
  and visibility updates. They never apply minimums, size controls, or reflow
  the HUD/pickers.

The Tower Defense help control is a standalone HUD button anchored immediately
left of the copper readout. It is **not** a child of the top HUD row, so hiding
it with `set_sidebar_visible()` cannot reflow the row or picker columns. It
opens `GameText` in `overlay` mode with the translated `td_help` document and
does **not** pause the game. The button label is `ui_td_help` (`?` in English)
and the dismiss label is `ui_td_help_close` (`Close`). Player-facing Tower
Defense copy says **wave**, while internal round names/API fields remain
unchanged.

HUD text ink comes from the Tower Defense-scoped
`game/config/tower_defense/ui_theme.json`, delivered as `ui_theme` with the
kickoff/resume payload. `src/minigames/tower_defense/ui_theme.ts` normalizes the
theme, resolves semantic surfaces (`copper_readout`, `cost_badge`,
`picker_label`, etc.) to ink roles, and applies paint-only SimpleGame text
effects. Affordable cost badges and the copper readout share the copper `money`
role; unaffordable badges override to the configured `danger` role and keep the
red button tint. Theme dimensions are canvas units: the fixed virtual canvas is
CSS-scaled as a whole, so effects scale naturally and are **not** part of
`apply_canvas_size_layout()` or any browser-resize relayout. The cost badge is
manually drawn in `afterDraw` and uses the same outline/shadow ordering as
SimpleGame.

The copper readout reserves a four-digit minimum-width sample
(`{img:copper} 0000`) so routine gold changes do not reflow the row. The sample
is a floor, not a display cap: SimpleGame still measures the actual content and
may grow the readout beyond four digits. Actual text measurement, invalidation,
and wrapping remain SimpleGame's responsibility.

`fit_canvas_to_viewport()` caches the last applied canvas CSS size. Redundant
viewport events, such as `visualViewport.scroll` without a size change, return
before writing styles, running the HUD pass, or redrawing a paused frame.

## Staff and support

- `src/staff/StaffScreen.svelte` is the staff console (hub card `staff`, only
  added by the server for staff accounts). Sub-sections are driven by the
  `#/activity/staff/<section>[/<id>]` route: accounts, baronies, support,
  invitations, audit, unstick, chats. `staff_api.ts` wraps the
  capability-checked endpoints.
- `src/support/SupportScreen.svelte` is the muted player Support utility
  (`#/activity/support[/<ticket_id>]`); it is a utility, not a hub grid card.
- `src/invitations/InvitationPanel.svelte` is the muted player Invitations
  utility (`#/activity/invitations`). It is visible only while
  `getPlayerState().invitations.can_generate` is true. `invitation_api.ts`
  wraps `getInvitationStatus` / `createInvitationCode`.
- `src/staff/StaffInvitationsPanel.svelte` lists/generates/revokes invitation
  codes for staff with `registration.invites.view/generate/revoke` and, in
  `global_code` mode, shows the active shared global code with a copy button.
- `src/support/NotificationInbox.svelte` is the hub bell drawer. Notifications
  persist until read; `text_id` + `text_args` are rendered through the text
  system.
- The Chat screen shows a Staff toggle for accounts with `chat.moderate_any`.
  The toggle persists a UI preference only; server authorization is always on.
- The staff card, Support link, Invitations link, and bell are driven by
  `getPlayerState` (`is_staff`, `unread_notifications`, `unread_support`,
  `invitations`).

## Player identity (Profile)

The hub **Profile** activity (`src/components/ProfilePanel.svelte`) manages the
character's layered portrait, mirroring the safe/custom name model:

- **Safe portrait** (`avatar_safe_id`): always present; shown to minors and used
  as the fallback for every viewer. Picked from the approved, **gender-split**
  pool in `game/images/avatars/safe/{male,female}/`; the client requests the
  character's own sex's pool (scanned at server startup and auto-rescanned when
  the pool directory changes — no restart needed).
- **Custom portrait** (`avatar_custom_id`): an optional 18+ upload, shown only to
  adult viewers of adult owners. The client center-crops to a square, scales to
  256x256, and encodes WebP when the canvas supports it (else JPEG) before
  uploading. Stored server-side outside the static tree using a content-addressed
  key; `avatar_storage` selects local (`/api/avatar/<id>`) or R2 (absolute public
  asset URL). The client passes both through unchanged.

Any change is rate-limited to once per 24h per character (the creation pick is
exempt). The safe pool grid is shared with the creation picker
(`SafeAvatarGrid.svelte`). Helpers live in `src/lib/avatars.ts`
(`file_to_avatar_payload`, `avatar_cooldown_remaining`, `with_avatar_auth`).

## Getting Started

### Development

```bash
npm run dev    # Start dev server at http://localhost:8120
npm run build  # Production build to dist/
npm run preview  # Preview production build
```

Public origins are build-time Vite variables:

- `VITE_API_BASE_URL`
- `VITE_ASSETS_BASE_URL`
- `VITE_WS_BASE_URL`

Leave them empty to use the dev proxy. To override locally, copy
`client/.env.example` to `client/.env.development.local` (gitignored). Production
values come from `.deploy` via `tools/install.sh`; `tools/push_app.sh` rebuilds
and publishes only the Pages shell. Never commit real deployment values.

### Type Checking

```bash
npm run check   # Run svelte-check and TypeScript compiler
```

## PWA installation

The client ships a web app manifest, generated PWA icons, and device-local
install guidance. Installation is optional and per browser/device; it does not
change account or character data.

- `public/manifest.webmanifest` is the committed manifest.
- `public/icons/` is generated from
  `game/images/ui/pwa_icon_1600x1600.webp` and is gitignored.
- Generate icons with `python3 tools/generate_pwa_icons.py`.
- The Hub card is dismissable and stored in `localStorage`; the Settings card is
  permanent.
- The service worker remains push-only with a navigation-only passthrough fetch
  handler. It does not cache or provide offline play.

See `docs/pwa.md` for generation, deploy, and verification details.

## Storage (OPFS)

The client uses the Origin Private File System for persistent local storage. All storage functions are in `src/lib/storage.ts`.

### Basic File Operations

```typescript
import * as storage from './lib/storage';

// Write file
await storage.writeFile('data/sample.txt', 'Hello, world!');

// Read file
const content = await storage.readFile('data/sample.txt');  // string | null

// Delete file
await storage.deleteFile('data/sample.txt');

// List directory contents
const files = await storage.listDirectory('');  // string[]
```

### Directory Operations

```typescript
// Ensure directory exists (creates parents recursively)
const dirHandle = await storage.ensureDirectory('data/subdir/nested');

// Delete directory and all contents
await storage.deleteDirectory('data');
```

### Config Storage (Key-Value)

Config values are stored as JSON files in `config/CONFIG_KEY.json`:

```typescript
// Set config value (generic type)
interface UserSettings {
    theme: 'light' | 'dark';
    soundEnabled: boolean;
    volume: number;
}

await storage.setConfig('userSettings', {
    theme: 'dark',
    soundEnabled: true,
    volume: 75
});

// Get config value with optional default (generic type)
// Returns the config value if exists and valid, otherwise returns defaultValue or null
const settings = await storage.getConfig<UserSettings>('userSettings', {
    theme: 'light',
    soundEnabled: false,
    volume: 50
});  
// Result: { theme: 'dark', soundEnabled: true, volume: 75 } if valid
//         { theme: 'light', soundEnabled: false, volume: 50 } if missing/invalid

// Type-safe helpers for primitive types
const volume = await storage.getConfigNumber('volume', 75);      // number
const username = await storage.getConfigString('username', '');  // string
const enabled = await storage.getConfigBoolean('enabled', false); // boolean

// Delete config
await storage.deleteConfig('userSettings');

// List all config keys
const keys = await storage.listConfigs();  // string[]

// Clear all configs
await storage.clearConfigs();
```

**Error Handling:**
- File not found: returns `null` (or default value if provided to `getConfig`)
- Invalid JSON: returns `null` (or default value if provided to `getConfig`)
- Type-safe helpers validate runtime types and return default on mismatch

### OPFS Notes

- OPFS is browser-origin-private: data persists per site
- Not user-visible like the regular file system
- Storage quota varies by browser (typically 5-10% of free disk space)
- Data is cleared when user clears site data
- All paths use POSIX-style forward slashes (`/`)

## Game Engine Integration

The SimpleGame engine is imported as a local dependency:

```typescript
import { simplegame, GameObject, gameClasses } from 'simplegame';
```

Engine files are in `SimpleGame/ui/src/lib/` and are hot-reloaded automatically when modified.

### Available Engine Modules

From `SimpleGame/ui/src/lib/`:
- `simplegame.ts` - Main game loop and state management
- `gameclasses.ts` - GameObject, Player, Enemy, Projectile, Item classes
- `collision.ts` - Collision detection system
- `layout.ts` - Layout and positioning utilities
- `button.ts` - Button component
- `audio.ts` - Audio handling
- `util.ts` - Utility functions (Position2D, box2, matrix2 types)

## UI Framework

Bootstrap 5.3.8 is loaded via CDN with dark mode enabled:

```html
<html lang="en" data-bs-theme="dark">
```

Bootstrap is bundled in `index.html` with:
- CSS: `https://cdn.jsdelivr.net/npm/bootstrap@5.3.8/dist/css/bootstrap.min.css`
- JS: `https://cdn.jsdelivr.net/npm/bootstrap@5.3.8/dist/js/bootstrap.bundle.min.js`

## Display Components

The client provides three reusable display components for showing text and content:

| Component | File | Role |
|-----------|------|------|
| **`DialogOverlay`** | `src/components/DialogOverlay.svelte` | Form-dialog shell — dark backdrop, solid panel, title, Continue button. Use for forms and confirmations, **not** for story/game text. |
| **`StoryText`** | `src/components/StoryText.svelte` | Silk-texture background, aspect-selected and 9-sliced. Use for narrative/story text (king's messages, intro lore). Supports markdown via `text` prop or arbitrary content via `children` snippet. |
| **`GameText`** | `src/components/GameText.svelte` | Vellum-texture background, aspect-selected and 9-sliced. Use for game text (descriptions, tooltips, UI text). Supports markdown via `text` prop or arbitrary content via `children` snippet. |
| **`TextOverlayFrame`** | `src/components/TextOverlayFrame.svelte` | Internal dark backdrop for `StoryText`/`GameText` overlay mode. Paints no panel of its own. |
| **`TextOverlayButton`** | `src/components/TextOverlayButton.svelte` | Dismiss button rendered inside the texture; optional image plaque / 9-slice. |

**Usage guidelines:**
- For narrative overlays (king's messages, story reveals): `<StoryText overlay on_dismiss={...} text={...} />`
- For game-text overlays (mission intros): `<GameText overlay on_dismiss={...} text={...} />`
- For inline story text on a page: use `StoryText` alone
- For game descriptions and tooltips: use `GameText`
- Pass markdown content via the `text` prop, or use `children` for custom HTML/Svelte content
- The overlay's background, text, and Continue button scroll together as one textured panel. Do not put `max-height`/`overflow` on the texture container.
- Textures are selected from the **content size**, not the currently applied frame: each candidate's final panel height is derived from the content height and safe padding, then scored by aspect ratio (with a mild height tiebreak). This keeps selection deterministic and prevents texture/height feedback loops. Textures are drawn with CSS `border-image` 9-slicing, so narrow mobile panels don't squash the ornate border. Per-file insets live in `ui_textures.json` `texture_slice_px`; see `client/src/lib/text_texture.ts`.
- Optional button images come from `ui_textures.json` `button.image` (bare filename under `images/ui`) or the `button` prop. Set `button.image_slice_px` to use a 9-slice plaque.
- `Book.svelte` uses the required `book` block in `ui_textures.json` for its opened image, trigger image, page rectangles, single-page crop, and width threshold. Viewports at least `single_page_max_width_px` wide use the two-page spread; only narrower displays show one cropped page (the crop ends at the book's actual gutter). Geometry is fetched through `getUITexturesRequest('book')`; there are no runtime geometry fallbacks, and the trigger stays hidden until valid config arrives. Swipe-to-turn uses Pointer Events; the Book scroll containers (`.book-overlay`, `.book-panel`, `.book-page`) set `touch-action: pan-y pinch-zoom` (with a `pan-y` fallback), and window-level `pointerup`/`pointercancel` listeners catch releases outside the panel and browser-cancelled gestures. There is no drag animation.

## Text System

All user-facing text comes from the text system — never hardcode display strings.

- Text files live in `game/text/<lang>/<id>.txt` (Markdown format; English is the source, other languages fall back to it).
- **Fetching**: use `loadTexts(textIds)` / `loadText(textId)` from `src/lib/text.ts`. They read the current language and character stores, route to the correct endpoint, and cache results.
  - With a selected character → authenticated `getCharacterTexts` (server substitutes `{male|female}` gender tokens and `{character_name}`).
  - No character (pre-auth screens) → public `getTexts`.
- **Auto-fetch rendering**: `GameText` and `StoryText` accept an `id` prop (`<GameText id="td_ongoing_info" />`) that fetches the text reactively and renders its Markdown as HTML. Optional `tokens` prop replaces `{key}`/`<key>` placeholders before rendering.
- **New strings**: create `game/text/en/<id>.txt`, then fetch it with `loadTexts` (or pass the ID to `GameText`/`StoryText`).
- The client never sends `sex` or the character name — the server applies those substitutions itself.

## IDE Setup

**Recommended:** VS Code + Svelte extension

TypeScript configuration uses strict mode with Svelte 5 support. See `tsconfig.json` and `tsconfig.app.json` for full configuration.

## Build Output

Production builds output to `dist/` with:
- Minified and bundled JavaScript
- Optimized assets
- Source maps for debugging
