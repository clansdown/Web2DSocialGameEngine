# AGENTS.md

## Documentation Policy

When working on this project:

1. **Consult component-specific README files first**:
   - See `server/README.md` for server architecture, auth system, and design decisions
   - Component READMEs are the primary source of architectural context

2. **API documentation required for all endpoints**:
   - Every new API endpoint MUST have a corresponding `.md` file in `api/`
   - Document request format, response format, and error cases
   - See existing `api/*.md` files for format reference

3. **Update documentation when making changes**:
   - Endpoint changes → update both endpoint file AND server README
   - Authentication changes → update server README auth section
   - Schema changes → update `server/tables/*.md` files
   - New dependencies → update CMakeLists.txt AND dependencies list

4. **Document your decisions**:
   - Explain WHY choices were made (not just WHAT)
   - Include tradeoff considerations for future reference
   - Mark unimplemented features with "TODO: ..." placeholder

This maintains living documentation that grows with the codebase.

## TODO List

`TODO.md` in the repository root is the canonical backlog of actionable
deferred work.

1. **After any build/verification cycle**, read `TODO.md`.
2. **In the final response**, report the open-item count and list the relevant
   open items, or explicitly say there are none.
3. **If the current change completes an item**, check it off and mention it.
4. **Never silently delete an open item.** Remove completed items only after
   recording the completion in the relevant docs or commit.
5. **Use `docs/` for design decisions and `TODO.md` for actionable deferred
   work.** Do not use the TODO list as a design document.

Optional helper: `tools/todo_check.sh` prints the open items.

## Server

The server is a C++23 application built with CMake that:
- Uses uWebSockets for HTTP endpoint handling and realtime combat WebSocket
- Uses nlohmann/json for JSON request/response parsing
- Uses PostgreSQL (libpq) for all persistent storage
- Uses Argon2id (libargon2) for passwords
- Runs blocking work on bounded worker pools, never on the uWS loop
- Listens on port 2290 for incoming HTTP/WS (TLS terminates at the reverse proxy)

### Dependencies
- **uWebSockets**: High-performance async web server framework
- **nlohmann/json**: Modern JSON library for C++
- **PostgreSQL / libpq**: Four independent logical databases
- **libargon2**: Argon2id password hashing
- **OpenSSL**: SHA-256, HMAC, random bytes
- **libcurl**: translation sidecar, R2, Web Push

### Documentation References

- **uWebSockets**: https://unetworking.github.io/uWebSockets.js/generated/index.html
- **nlohmann/json**: https://github.com/nlohmann/json
- **PostgreSQL libpq**: https://www.postgresql.org/docs/current/libpq.html
- **Argon2**: https://github.com/P-H-C/phc-winner-argon2

### Table Documentation

The `server/tables/` directory contains detailed schema documentation for each SQL table:
- `server/tables/users.md` - users table (Argon2id hash, invitation ledger)
- `server/tables/invitation_codes.md` - invitation codes (`ravenest_invites`)
- `server/tables/characters.md` - characters table
- `server/tables/fiefdoms.md` - fiefdoms table
- `server/tables/fiefdom_buildings.md` - fiefdom_buildings table (level, x/y, construction, `pond_type`, `output_rates`)
- `server/tables/fiefdom_river.md` - fiefdom_river table (water-power river cells)
- `server/tables/player_game_state.md` - game phases, honor name, join cooldown
- `server/tables/character_letters.md` - in-game letters
- `server/tables/character_milestones.md` - per-character progression milestones
- `server/tables/character_counters.md` - generic per-character counters
- `server/tables/character_tour_progress.md` - per-character guided-tour progress/version state
- `server/tables/character_mission_completions.md` - completed one-shot PvE offerings
- `server/tables/combat_mission_attempts.md` - finished combat attempts + warband state
- `server/tables/game_sessions.md` - TD wave state (`round_gold_limit`, placements snapshot)
- `server/tables/character_identity_history.md` - prior names/avatars
- chat tables under `server/tables/` - `ravenest_chat`
- `server/tables/staff.md`, `support.md`, `notifications.md`, `banned_avatar_hashes.md` - `ravenest_staff`
- `server/tables/platinum_ledger.md`, `platinum_transactions.md`, `character_cosmetics.md`,
  `character_loadout.md`, `character_monthly_pass.md`, `character_monthly_pass_log.md`
- New: `server/tables/user_sessions.md` - refresh sessions

Each `.md` file documents the table's purpose, schema, field descriptions, indexes, relationships, and usage notes. See `server/tables/README.md` for guidance.

### Database Architecture

The server uses **one PostgreSQL cluster with four independent logical databases**:

1. **`ravenest_game`** - Game state and persistent data
   - `users`, `user_sessions`, `characters`, `safe_name_registry`
   - `fiefdoms`, `fiefdom_buildings`, `fiefdom_walls`, `fiefdom_river`
   - `retinue_members`, `combat_mission_attempts`, progression tables
   - `baronies`, `barony_members`, `character_letters`
   - monetization tables (`platinum_*`, `character_cosmetics`, `character_loadout`,
     `character_monthly_pass*`)

2. **`ravenest_chat`** - The chat system
   - `chats`, `chat_members`, `chat_invites`, `messages`, `message_versions`,
     `message_translations`, `message_reactions`, `bookmarks`
   - Social graph, moderation, rate limiting, push, language prefs
   - Full reference: `server/docs/chat.md`

3. **`ravenest_staff`** - Staff, audit, support, notifications
   - roles/capabilities/accounts/preferences
   - `staff_action_journal`, `staff_action_events`, `staff_action_links`
   - support tickets, notifications, banned avatar hashes

4. **`ravenest_invites`** - Registration invitation codes
   - `invitation_codes` (plaintext recall, single use)
   - The hard redemption ledger is `ravenest_game.users.invitation_code_id`
     (partial unique index).

**Design Notes:**
- No joins or foreign keys across databases
- Concurrent writes possible to all four databases
- One connection per worker thread per database
- Connection URLs come from `RAVENEST_{GAME,CHAT,STAFF,INVITES}_DB_URL`
- Schema baseline lives in `server/db/BaselineSchema.hpp`; see `docs/database.md`

### PostgreSQL Schema

The full baseline is in `server/db/BaselineSchema.hpp`. Representative tables:

```sql
CREATE TABLE users (
    id BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY,
    username TEXT NOT NULL,
    password_hash TEXT NOT NULL,
    created_at BIGINT NOT NULL,
    adult INTEGER NOT NULL DEFAULT 0,
    language TEXT NOT NULL DEFAULT 'en',
    invitation_code_id TEXT
);
CREATE UNIQUE INDEX users_username_lower_unique ON users (LOWER(username));

CREATE TABLE user_sessions (
    id UUID PRIMARY KEY,
    account_id BIGINT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    refresh_token_hash TEXT NOT NULL UNIQUE,
    created_at BIGINT NOT NULL,
    last_used_at BIGINT NOT NULL,
    revoked_at BIGINT
);

CREATE TABLE characters (
    id BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY,
    user_id BIGINT NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    display_name TEXT NOT NULL,
    safe_display_name TEXT NOT NULL,
    level INTEGER NOT NULL DEFAULT 1
);

CREATE TABLE fiefdoms (
    id BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY,
    owner_id BIGINT NOT NULL REFERENCES characters(id) ON DELETE CASCADE,
    gold DOUBLE PRECISION NOT NULL DEFAULT 0,
    silver_pence DOUBLE PRECISION NOT NULL DEFAULT 0,
    manor_level INTEGER NOT NULL DEFAULT 0
);
```

**Note:** The full `fiefdoms` schema (see `server/tables/fiefdoms.md`) also includes resource
columns — `gold, silver_pence, grain, wood, steel, bronze, leather, mana, charcoal, iron,
ironwork, fancy_ironwork, beams, boards` (the `stone` column is **retired** — stone costs were
removed from the game, no building produces or consumes it, and it stays 0) — plus `wall_count`, `morale`, `last_update_time`, and `import_settings`. `gold` is
read/written as a double (fractional values allowed); `silver_pence` is fractional-capable (REAL)
to support half-penny prices (beams 4d/1d, boards 1.5d/0.5d). `charcoal` is produced by the collier and
consumed by the blacksmith and bloomery; `iron` is produced by the bloomery and consumed by the
blacksmith; `ironwork` is produced by the blacksmith and consumed by building upkeep and unit
upkeep; `fancy_ironwork`
is produced by the blacksmith's level-2+ `fancy_ironwork` output; `beams` is produced by the wood
hewer chain (`wood_hewer`→`hewing_shop`→`master_hewer`, consuming wood) and `boards` by the sawyer
chain (`sawyer`→`saw_yard`→`saw_mill`, consuming wood) — both consumed as build materials
(`beams_cost`/`boards_cost`). Craft buildings are self-contained
households: each (peasant cottage, blacksmith, collier, woodcutter, wood_hewer) produces **18 grain/day**
(subsistence plot) and consumes **36 grain/day** via `daily_cost`, plus a small `daily_cost` of
`ironwork` (tools: home_base 20, peasant 1, woodcutter 5, wood_hewer 5, miller 5, collier 2). One
blacksmith produces **100 ironwork/day** (input-gated on charcoal 100 + iron 40 per day),
covering ~50 peasants + 2 woodcutters + 2 woodhewers + a miller + a few colliers + the home base.
All production
and consumption share a fixed **1-day period** (`amount` = per day, scaled by fractional elapsed
days — no per-cycle `periodicity`/`amount_multiplier` fields). Production is defined by the
`outputs` array — the **only** production schema: each output has its own `inputs`, a `min_level`
unlock, and a per-player rate (0..1) stored in `fiefdom_buildings.output_rates` (set via
`/api/setBuildingOutputRate`). Flat `<resource>: {amount}` fields and a building-level `inputs`
map are disallowed (config lint enforces this). Inputs are consumed **once per building per
day** (not multiplied by the number of outputs), and each output is gated by its own
input-satisfaction ratio.
**Arable land** (`arable_acres` per building type) is an **abstract resource**
limiting manor growth — never rendered and no DB column. Total acres scale with
`manor_level` via `economy.json` `arable_land_by_level` (index 0–10: 0 at level 0,
400 at level 1, → 1000 at level 10). The **manor house's `max_level` is 10** and
`manor_level` = the home_base's level, so `manor_level` ranges **0–10** (new
fiefdoms default to 0; home_base under construction). Used = Σ each completed
building's `arable_acres` (15 villein, 30 freeholder/yeoman, 7 for the
18-grain craft households — blacksmith/collier/woodcutter/wood_hewer/sawyer +
upgraded stages, 0 for infra/industrial/modifier). `/api/Build` and stage
**convert** reject with `insufficient_arable_land` when available < claimed;
demolishing frees acres. `/api/getFiefdom` returns `arable_land:
{ total, used, available }`; `/api/getBuildingConfigs` injects `arable_acres`.
**Forest land** (`forest_acres` per type) is the same off-map mechanism for the
wood producers only (woodcutter 80, coppicer 60, timber_hauler 70); total scales
with `manor_level` via `forest_land_by_level` (200 at level 1 → 600 at level 10),
gated by `insufficient_forest_land`, reported as `forest_land: { total, used,
available }`, and injected as `forest_acres`. **Every building type carries a
`class` string** grouping it definitively (independent of the `built_from` chain):
`peasant` = villein/freeholder/yeoman, `flourmill` = miller/windmill/watermill
(`mill`), etc. — modifiers and prerequisites match a `class` target in addition
to chain matching. Stage chains gate later stages by manor level (stage 2 = 3,
stage 3 = 6).
`reserves` (a JSON object)
stores per-resource stockpile minimums; excess above a reserve is auto-sold at the resource's
export price — `export_prices[resource]` (explicit), else `export_sell_multipliers[resource]`
(per-resource ratio), else `export_sell_multiplier` (0.5) × import price.
`import_prices` values are plain numbers (gold-denominated) or money objects `{gold, shillings,
pence}` — the latter are **penny-market** resources paid in `silver_pence` (grain is `{"shillings":
1}`, imported at 1 shilling / sold at 6 pence). Import prices **deflate as production scales up**
(anchored to grain, 1 shilling ≈ 0.05 gold): wood 0.03, charcoal 0.03, iron 0.06, ironwork 0.02.
`ironwork` exports sell at **25% of its import price** (`export_sell_multipliers.ironwork = 0.25`);
other resources sell at 50%. Currency ratios are standard medieval:
12 pence/shillng, 20 shillings/pound, 240 pence/gold.
`economy.json.starting_resources` defines the per-resource starting balances for a **newly created
fiefdom** (currently `gold: 5`, all others 0) — the single source of truth shared by the server's
fiefdom creation and the balance analyzer's `--sim`.

**Money is fungible**: `gold` and `silver_pence` are one wallet at 1 gold = 240 pence (the `currency`
block), so a cost or import denominated in one can be paid from the other (converting at that rate).
Penny-market resources (grain, wood, beams, boards, ironwork, ...) can therefore be bought with gold
when a fiefdom has no silver. **Build/upgrade/convert auto-import material shortfalls**: missing
physical build materials are purchased at their import price with fungible money (respecting the
per-resource `import_settings` toggle), and the economy tick's penny-market imports can draw on gold.
This applies consistently in the server (`hasEnoughResources`/`deductResources`/`supply_need`) and the
balance analyzer's `--sim` (`is_feasible`/`commit_build`/`supply_need`). The single source of truth is
the **generic money layer** in `server/Money.hpp/.cpp` (`money::wallet`, `money::load_currency`,
`money::affordable`, `money::pay`, `money::take_pence`/`take_gold`, `money::price_to_pence`):
`Validation::hasEnoughResources`/`deductResources` and the economy-tick import/export/gold-upkeep math
delegate to it, and hire fees route through the same fungible, auto-importing path.

### `ravenest_chat` Schema

Chat lives in its own database with ~21 tables (chats, members, messages,
translations, reactions, the social graph, moderation, rate limiting, push, and
language prefs). The full DDL and design are documented in `server/docs/chat.md`
and the per-table files under `server/tables/`. `character_identity_history`
(admin identity lock) lives in **`ravenest_game`**.

Key cross-cutting primitive: every mutated chat row carries a global `change_id`
(from `change_counter`), so one integer cursor drives delta polling.

### Additional game tables

```sql
CREATE TABLE game_sessions (
    id BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY,
    character_id BIGINT NOT NULL REFERENCES characters(id) ON DELETE CASCADE,
    mini_game TEXT NOT NULL,
    level_id INTEGER NOT NULL DEFAULT 0,
    started_at BIGINT NOT NULL,
    last_activity BIGINT NOT NULL,
    total_rounds INTEGER NOT NULL DEFAULT 1,
    current_round INTEGER NOT NULL DEFAULT 0,
    difficulty INTEGER NOT NULL DEFAULT 1,
    lives INTEGER NOT NULL DEFAULT 20,
    gold INTEGER NOT NULL DEFAULT 100,
    round_gold_limit INTEGER NOT NULL DEFAULT 1000,
    state TEXT NOT NULL DEFAULT 'active',
    current_spawn_schedule TEXT DEFAULT NULL,
    placements TEXT NOT NULL DEFAULT '[]',
    last_td_request_id TEXT NOT NULL DEFAULT '',
    last_td_response TEXT NOT NULL DEFAULT '',
    map_json TEXT NOT NULL DEFAULT ''
);
```

Used for ongoing tower defense game sessions. Created on tdRound kickoff,
updated on completion. `round_gold_limit` is the per-wave gross bounty cap,
resolved at kickoff and fixed for the session; `placements` is the wave-start
snapshot used by the placement-cost diff. `last_td_request_id`/
`last_td_response` make completion reports replay-safe, and `map_json` pins the
exact map used at kickoff. See `server/tables/game_sessions.md`.

```sql
CREATE TABLE fiefdom_river (
    id BIGINT GENERATED BY DEFAULT AS IDENTITY PRIMARY KEY,
    fiefdom_id BIGINT NOT NULL REFERENCES fiefdoms(id) ON DELETE CASCADE,
    x INTEGER NOT NULL,
    y INTEGER NOT NULL,
    UNIQUE (fiefdom_id, x, y)
);
```

Per-fiefdom river cells for the water-power system (mill pond + head/tail races
+ water-powered buildings). Seeded lazily from `manor_river.json` templates
(rotated 0/90/180/270° per fiefdom) by `FiefdomFetcher::ensureFiefdomRiver`.
Buildings may never overlap river cells. See `server/tables/fiefdom_river.md`.

**Water-power model** (`Water::computeWaterPower`): a `water_source` building
(the 8×8 `mill_pond`, types earthen/timber/stone with capacity 2/4/6) is active
when its footprint touches a river cell; head races (wooden, `2w + 2d`, 10s
build) BFS-reach water-powered buildings from the pond; tail races (`1d`,
instant) must reach the river. A `water_powered` building is powered iff
head-reached from a pond with spare capacity AND tail-reached from the river;
unpowered water buildings produce nothing (daily_cost still applies).
`fiefdom_buildings.pond_type`
stores the pond's type; `level` is within the type (type upgrade = `/api/Build`
action `upgrade_pond_type`). Pond cost/construction arrays resolve from
`pond_types[pond_type]` via `Validation::getBuildingArrayField` /
`getNextLevelCost` / `getBuildingMaxLevel`.

**Stage chains (`built_from`)**: production building lines are chains of
independent building types linked by the config field `built_from` (unbounded
depth; "3 stages" is a design default, not a limit — the peasant chain is 4 deep:
peasant → villein → freeholder → yeoman). Every stage is independently buildable
(gated by its own `prerequisites[0]`); a completed building can be converted in
place to its successor via the `/api/Build` action `convert` at
`max(0, successor_lvl1_cost − 80% × old_cumulative_cost)` per resource (any
level 1–5). Prerequisite/dependency/modifier-target counting is **chain-aware**:
a building satisfies requirements for itself and every lower stage in its chain
(a villein/yeoman counts as a peasant; never the reverse). Production amounts and
inputs are **level-indexed arrays** (authoring convention: +5%/level, +20%/stage);
`daily_cost` and the 18-grain household outputs stay flat.
`amount` accepts numbers, money objects `{gold, shillings, pence}` (normalized to
gold), or arrays of either. Build costs support the production resources too
(`charcoal_cost`, `iron_cost`, `ironwork_cost`, `fancy_ironwork_cost`). The
fiefdom's `manor_level` is set to the manor house's (`home_base`) level on
construction completion, gating `{"manor_level": N}` prerequisites.

### API Endpoints

All endpoints accept POST requests with JSON bodies and respond with:
- Success: `{ "status": "ok", "data": {...} }`
- Session issuance (login / createAccount / auth refresh only):
  `{ "status": "ok", "data": {...}, "session": { "access_token": "..." } }`
- Error: `{ "error": "error_message_string" }`

`data` is domain payload only and must never contain auth fields. Ordinary
authenticated requests do not echo an access token. The refresh token is
HttpOnly-cookie-only. Full contract: `server/docs/api_contract.md`.

**IMPORTANT:** Each API endpoint has corresponding documentation in `api/` directory:
- See `api/login.md` for `/api/login` documentation
- See `api/getCharacter.md` for `/api/getCharacter` documentation
- See `api/Build.md` for `/api/Build` documentation
- See `api/getWorld.md` for `/api/getWorld` documentation
- See `api/getFiefdom.md` for `/api/getFiefdom` documentation
- See `api/getReeveReport.md` for `/api/getReeveReport` documentation
- See `api/sally.md` for `/api/sally` documentation
- See `api/campaign.md` for `/api/campaign` documentation
- See `api/hunt.md` for `/api/hunt` documentation
- See `api/updateUserProfile.md` for `/api/updateUserProfile` documentation
- See `api/updateCharacterProfile.md` for `/api/updateCharacterProfile` documentation
- See `api/tdRound.md` for `/api/tdRound` documentation
- See `api/getTexts.md` for `/api/getTexts` documentation
- See `api/getCharacterTexts.md` for `/api/getCharacterTexts` documentation
- See `api/getUITextures.md` for `/api/getUITextures` documentation
- See `api/getTourCatalog.md` for `/api/getTourCatalog` documentation
- See `api/getTourProgress.md` for `/api/getTourProgress` documentation
- See `api/updateTourProgress.md` for `/api/updateTourProgress` documentation
- See `api/setFiefdomReserve.md` for `/api/setFiefdomReserve` documentation
- See `api/setBuildingOutputRate.md` for `/api/setBuildingOutputRate` documentation
- See `api/combatCreate.md` for `/api/combatCreate` documentation
- See `api/combatJoin.md` for `/api/combatJoin` documentation
- See `api/combatList.md` for `/api/combatList` documentation
- See `api/combatGetConfigs.md` for `/api/combatGetConfigs` documentation
- See `api/getCombatOfferings.md` for `/api/getCombatOfferings` documentation
- See `api/combatMatchmaking.md` for `/api/combatMatchmaking` documentation
- See `api/getRetinue.md` for `/api/getRetinue` documentation
- See `api/listRecruitCandidates.md` for `/api/listRecruitCandidates` documentation
- See `api/hireRecruit.md` for `/api/hireRecruit` documentation
- See `api/setRetinuePriority.md` for `/api/setRetinuePriority` documentation
- See `api/getTechTrees.md` for `/api/getTechTrees` documentation
- See `api/learnTechNode.md` for `/api/learnTechNode` documentation
- See `api/startForgeOrder.md` for `/api/startForgeOrder` documentation
- See `api/getRetinueGear.md` for `/api/getRetinueGear` documentation
- See `api/equipGear.md` for `/api/equipGear` documentation
- See `api/deassignGear.md` for `/api/deassignGear` documentation
- See `api/sellItem.md` for `/api/sellItem` documentation
- See `api/buyGearCity.md` for `/api/buyGearCity` documentation
- See `api/hireTeacher.md` for `/api/hireTeacher` documentation
- See `api/applyBookItem.md` for `/api/applyBookItem` documentation
- See `api/getStore.md` for `/api/getStore` documentation
- See `api/getCosmetics.md` for `/api/getCosmetics` documentation
- See `api/purchasePremiumItem.md` for `/api/purchasePremiumItem` documentation
- See `api/purchasePlatinum.md` for `/api/purchasePlatinum` documentation
- See `api/settlePlatinum.md` for `/api/settlePlatinum` documentation
- See `api/equipCosmetic.md` for `/api/equipCosmetic` documentation
- See `api/deassignCosmetic.md` for `/api/deassignCosmetic` documentation
- See `api/refundPremiumItem.md` for `/api/refundPremiumItem` documentation
- See `api/getAvatarPool.md` for `/api/getAvatarPool` documentation
- See `api/getPortraitFrames.md` for `/api/getPortraitFrames` documentation
- See `api/getSafeContent.md` for `/api/getSafeContent` documentation
- See `api/setBaronyAcceptsMinors.md` for `/api/setBaronyAcceptsMinors` documentation
- See `api/staff.md` for the staff console endpoint family
- See `api/invitations.md` for registration/invitation player + staff endpoints
- See `api/getRegistrationConfig.md` for the public registration mode endpoint
- See `api/support.md` for player support + notifications
- See `api/getNotifications.md` for `/api/getNotifications` documentation
- Legacy `api/admin*.md` files document removed endpoints; use the `staff*`
  equivalents
- See `api/setCharacterAvatar.md` for `/api/setCharacterAvatar` documentation
- See `api/uploadCharacterAvatar.md` for `/api/uploadCharacterAvatar` documentation
- See `api/removeCustomAvatar.md` for `/api/removeCustomAvatar` documentation
- See `api/getCharacterAvatar.md` for the `GET /api/avatar/<character_id>` docs

#### Endpoint Overview

- **/api/login**: Authenticate user and return all characters
- **/api/createAccount**: Create an account; in `global_code`/`invite_only` registration modes requires `invitation_code`. Accounts always start non-adult and have no character (`characters: []`).
- **/api/createCharacter**: Authenticated character creation (safe-name words + sex); creates the character and initial player state. The client shows this after account creation.
- **/api/getRegistrationConfig**: Public registration mode/flags (never returns the global code)
- **/api/getInvitationStatus**: Player invitation allowance + own codes
- **/api/createInvitationCode**: Player generates a single-use invitation code (config-limited)
- **/api/getCharacter**: Retrieve character information
- **/api/getTourCatalog**: Public guided-tour catalog from `game/config/tours.json`
- **/api/getTourProgress**: Per-character guided-tour seen/version/status rows
- **/api/updateTourProgress**: Record a tour start/complete/skip with version/status precedence
- **/api/updateUserProfile**: Update non-age account settings; adult status is rejected here (CS/DC only via `staffSetAdultStatus`)
- **/api/updateCharacterProfile**: Update custom/safe display names from Profile (`display_name`, `clear_display_name`, `word1` + `word2`; adult-only custom names, `name_locked` respected)
- **/api/Build**: Building construction/management (actions: `build`/`create`, `demolish`, `move`, `upgrade`, `upgrade_pond_type`; buildings may never overlap river cells)
- **/api/getWorld**: Get world state (STUB - TODO: implement)
- **/api/getFiefdom**: Get fiefdom information (buildings, economy report, `building_status`, `river_cells`, `water_power`, `road_morale`, `arable_land`)
- **/api/getReeveReport**: The Reeve's structured overview + exactly one recommendation (text ids only; actions: build/upgrade/convert/build road link/set reserve/set import/set output rate)
- **/api/sally**: Sally forth/battle actions (STUB - TODO: implement)
- **/api/campaign**: Campaign management (STUB - TODO: implement)
- **/api/hunt**: Hunting activities (STUB - TODO: implement)
- **/api/tdRound**: Tower defense round lifecycle (kickoff + completion)
- **/api/getTexts**: Public text fetch (pre-auth screens, no substitution)
- **/api/getCharacterTexts**: Character-context text fetch (server applies gender + `{character_name}` substitution)
- **/api/setFiefdomReserve**: Set per-resource stockpile reserves (excess above reserve is auto-sold at the resource's export price — explicit `export_prices`, else `export_sell_multipliers` ratio, else 50% of import price)
- **/api/setBuildingOutputRate**: Set a building output's production rate (0..1) per building instance — scales that output and its inputs; validates the output exists and is unlocked at the building's level
- **/api/combatCreate**: Create a realtime combat lobby (PvE) — returns a shareable match code; takes an auto-generated `offering_id` (or an authored `opportunity_id`)
- **/api/combatJoin**: Join a combat lobby by code
- **/api/combatList**: List open combat lobbies
- **/api/combatGetConfigs**: List combat rulesets and maps
- **/api/getCombatOfferings**: The character's current-hour auto-generated PvE mission offerings (tiers + board, minus completed)
- **/api/combatMatchmaking**: PvP matchmaking (STUB — challenges/acceptances later)
- **/api/getRetinue**: Fetch the character's retinue (knight + soldiers + capacity)
- **/api/listRecruitCandidates**: List the current hire market (named candidate offers)
- **/api/hireRecruit**: Hire a candidate (verified offer, capacity, fee from fiefdom stores)
- **/api/setRetinuePriority**: Reorder the roster by strict priority (maintenance + infirmary-bed order; an ordered permutation of the non-knight members)
- **/api/getTechTrees**: Tech trees + per-building XP/learned nodes/active forge & training
- **/api/learnTechNode**: Spend building tech XP to learn a node (prereq-gated, saves)
- **/api/startForgeOrder**: Start a forge order at a tech-capable building (pays materials)
- **/api/getRetinueGear**: The fiefdom's armory (gear) + general storage (items)
- **/api/equipGear**: Equip an armory item to a member (level/slot/class checked)
- **/api/deassignGear**: Return a member's equipped slot to the armory
- **/api/sellItem**: Sell an armory item or storage item at the config sell discount
- **/api/buyGearCity**: Buy gear from the city at an extreme markup (gold-sink bypass)
- **/api/hireTeacher**: Start a training timer on a tech building (on-demand, pays gold)
- **/api/applyBookItem**: Consume a training item from storage to start a training timer
- **/api/getStore**: Premium store catalog (cosmetics + bundles + products) + Platinum balance + owned set
- **/api/getCosmetics**: Character-owned cosmetics + equipped loadout + Platinum balance
- **/api/purchasePremiumItem**: Buy a cosmetic/bundle with Platinum (idempotent, server-authoritative)
- **/api/purchasePlatinum**: Start a real-money Platinum purchase (gateway stub → pending intent/transaction)
- **/api/settlePlatinum**: Mock gateway webhook — settle a pending purchase, granting Platinum exactly once
- **/api/equipCosmetic**: Equip an owned cosmetic into a validated loadout slot
- **/api/deassignCosmetic**: Clear a loadout slot (item stays owned)
- **/api/refundPremiumItem**: Refund (revoke) a cosmetic — flags it revoked, clears the loadout, credits no Platinum (support action)
- **/api/getAvatarPool**: Safe PFP pool for the requested `gender` (gender-split `images/avatars/safe/{male,female}/`, scanned + sorted at startup and **auto-rescanned on directory change** — no restart needed; returned in a per-user shuffled display order seeded from the username, canonical pool stays sorted) + viewer adult flag
- **/api/getPortraitFrames**: Decorative portrait-frame geometry (`game/config/portrait_frames.json`): overlay image + pixel size + portrait destination rect per variant
- **/api/getSafeContent**: Server-owned safe catalogs for the viewer (messages, barony names/tags, reactions, GIFs, ban reasons); minors receive only `minor_safe` reactions/GIFs
- **/api/setBaronyAcceptsMinors**: Owner/admin toggle; rejects `false` while a minor is a member
- **/api/staffGetContext**: Staff roles/capabilities + unread support/notification counts
- **/api/staffSetAdultStatus**: Staff adult-status change; `false` runs the demotion scrub + forensic message deletion (not reversible)
- **/api/staffGrantMonthlyPass** / **/api/staffRevokeMonthlyPass**: Per-character monthly-pass grant (31-day months or permanent) / revoke, journaled + undoable with an append-only grant/revoke/restore log
- **/api/staffGetDeletedMessages**: Staff forensic message_deletions reader
- **/api/staffSetBaronyIdentity**: Staff reassignment of a barony's safe name/tags (and optional custom text)
- **/api/staffListJournal** / **/api/staffPreflightUndo** / **/api/staffUndo**: Shared action journal, preflight, and compensating undo (requires `staff.undo`)
- **/api/staffListInvitationCodes** / **/api/staffCreateInvitationCode** / **/api/staffRevokeInvitationCode**: Staff invite management (`registration.invites.view/generate/revoke`); the list returns the active `global_code` in `global_code` mode; journaled without plaintext codes
- **/api/staff* support/unstick**: Queue, ticket replies/notes, session unstick, phase/march/construction/resource corrections
- **/api/getSupportContext**, **/api/listSupportTickets**, **/api/getSupportTicket**, **/api/createSupportTicket**, **/api/replySupportTicket**, **/api/reopenSupportTicket**: Account-level support tickets
- **/api/getNotifications**, **/api/markNotificationRead**, **/api/markAllNotificationsRead**: Account-level notification inbox
- **/api/setCharacterAvatar**: Set the character's safe-pool PFP (validated against the character's own sex pool; always present; shown to minors and as the fallback; 24h cooldown, creation pick exempt; does not clear a custom upload)
- **/api/uploadCharacterAvatar**: 18+-only custom PFP upload (format/size/dimension checks; surfaced by the hub Profile activity; moderation TODO)
- **/api/removeCustomAvatar**: 18+-only removal of a custom PFP (reverts to the safe pick)
- **GET /api/avatar/<character_id>**: Age-gated custom-PFP stream (never served statically; owner or adult viewer)
- **/api/foundFreehold**: Found an Outlying Freehold (lone manor, no barony) — `land_patent` → `freehold`
- **/api/leaveBarony**: Leave a barony (founder names a successor, or a solo barony is tombstoned; stamps the join cooldown) — back to `freehold`/`freehold_qualified`
- **/api/applyForMesneLord**: A qualified freeholder founds an Honor (barony + `mesne_lord` membership, reusing the manor) → `sandbox`
- **/api/getLetters**: List the character's in-game letters, newest first
- **/api/markLetterRead**: Mark a letter read (idempotent)
- **/api/getBaronyMembers**: List a barony's members in join order (requester must be a member)

### Chat

Server-authoritative chat (direct/group/barony/dukedom/wildlands), per-character
membership, aggregate delta polling, integrated translation, Web Push, and admin
identity locks. Full reference: `server/docs/chat.md`. Config:
`game/config/chat.json`, `chat_admins.json`, `translation.json`, `push.json`.
Web Push setup and the deploy gate: `server/docs/web_push.md`.

- **Core**: `getChats`, `getChatMessages`, `pollChats`, `pollWildlands`,
  `sendChatMessage`, `editChatMessage`, `deleteChatMessage`, `markChatRead`,
  `setChatSettings`, `openDirectChat`, `searchChatCharacters`
- **Translation**: `requestTranslations`, `getChatLanguagePrefs`,
  `setChatLanguagePref`
- **Reactions/bookmarks**: `addChatReaction`, `removeChatReaction`,
  `addChatBookmark`, `removeChatBookmark`, `getChatBookmarks`
- **Social**: `sendFriendRequest`, `acceptFriendRequest`,
  `declineFriendRequest`, `unfriend`, `blockUser`, `unblockUser`,
  `muteCharacter`, `unmuteCharacter`, `getFriends`
- **Groups**: `createGroupChat`, `inviteToGroup`, `acceptGroupInvite`,
  `declineGroupInvite`, `leaveChat`, `transferGroupOwnership`,
  `setGroupModerator`, `kickMember`, `renameGroup`, `setGroupInvitePolicy`
- **Moderation**: `banFromChat`, `unbanFromChat`, `getModerationLog`
- **Presence**: `chatHeartbeat`, `getFriendPresence`, `setChatTyping`
- **Push**: `getPushConfig`, `getPushPreferences`, `subscribePush`,
  `unsubscribePush`, `setPushPreferences`
- **Staff**: `staffGetIdentityHistory`, `staffLockIdentity` (see `api/staff.md`)

Each endpoint has a doc in `api/`; the SQL tables are documented under
`server/tables/`; the translation sidecar lives in `server/translation/`.

### Minor Content Visibility

Canonical policy: `docs/minor_content_visibility.md`. Viewer-relative projection
lives in `server/Visibility.{hpp,cpp}` and `server/chat/ChatService.cpp`.

- Minors receive only safe names, safe avatars, `safe_message_id` messages, safe
  barony names/tags, and `minor_safe` reactions/GIFs. Custom content is never
  sent to a minor.
- Minors author only server-owned safe catalog ids. Custom names/avatars,
  free-text messages, custom reactions/GIFs, group chats, and voice are
  adult-only. **Support tickets are the explicit exception**: a minor may write
  free text in a private support ticket and staff may reply in kind. Ticket
  bodies are never projected into public surfaces or notifications.
- Hidden custom messages produce no unread count, preview, mention, bookmark, or
  push for minors.
- Adult status is account-level, set by Digital Credentials or
  `staffSetAdultStatus`; there is no client age override.
- `accepts_minors` gates barony joins. Minor founders/successors force it true.
- On demotion, identity/titles are scrubbed, group memberships are removed, and
  all messages authored by every character on the account are tombstoned with an
  admin-only forensic copy (`message_deletions`).
- Fiefdoms are unnamed. Dukedom naming stays pinned until dukedoms exist.
- Safe catalogs: `game/config/safe_messages.json`, `safe_barony_names.json`,
  `safe_barony_tags.json`, `safe_reactions.json`, `safe_gifs.json`,
  `safe_ban_reasons.json`; served by `/api/getSafeContent`.

### Realtime Combat

The combat game (PvE 1–8; PvP 2–64 later) is a server-authoritative RTS over
**WebSocket `/ws/combat`** on port 2290 — **not** a mini-game. Design and
protocol: `docs/combat_protocol.md`; mission rules: `docs/combat_rulesets.md`;
map format: `docs/combat_maps.md`.

- Matches live **entirely in RAM** (`server/combat/`); PostgreSQL is only touched
  after a battle ends (casualty persistence deferred to the uWS loop thread).
- One worker thread per battle from a bounded pool (`--combat-sim-threads`);
  the loop thread only enqueues commands and relays chat/voice.
- 10 ticks/s simulation; entity-level deltas + full snapshots every 25 ticks;
  clients interpolate and can `request_state`.
- Codec is pluggable (`combat_codec`); `json_codec` default, `binary_codec`
  placeholder. Never build wire format inside game logic.
- Retinue: `retinue_members` table (knight = character). Units are created by
  the manor game's `train_troops` (stub). See `server/tables/retinue_members.md`.
- **Strength primitive**: `server/RetinueStrength.{hpp,cpp}` computes one
  TTK-accurate per-unit power (`DPS × effective HP`; front-arc weighted defense
  and dodge; AoE + ranged-engagement bonuses) and an army aggregate
  `S = (Σ power) × N^(β−1)` (β = 2 — the N-vs-1 effect). The **same formula**
  prices a player retinue and an enemy warband. Stats come from the shared
  resolver `combat::resolve_combatant_stats`
  (`server/combat/CombatantStats.{hpp,cpp}`), also used by the sim, so they can
  never drift. Tuning lives in `offerings.json` `encounter`.
- **Warband assembly** (`mission_gen::assemble_warband`): the party's `S` sets a
  target `T = ρ·S` (ρ drawn from the offering-id seed), a horde/elite
  coefficient `e` (party size vs. retinue size) weights classes by
  `w ∝ (p_L1/p_ref)^e`, each pick rolls its unmet `requires` prerequisites
  (depth-first, config-driven), and units are added at a level drawn in
  `[1, L_fit]` under `T + p_min`. The first unit that cannot fit ends the round;
  the assembly ends on a dry pass. The **realized** power drives danger/XP.
  Combatant level arrays follow `m(L) = 1 + 0.1·(L−1)` (√m on damage and HP,
  flat everything else). See `server/docs/combat_system.md` → "PvE Mission
  Offerings".
- Voice chat: WebRTC mesh; server relays signaling only. TURN required in prod.

### Building

#### Quick Compile Check

Run with **no arguments** (default/normal output) to test compilation:

```bash
./compile_server.sh          # Compile with normal output (default)
./compile_server.sh -q       # Compile silently (quiet mode)
./compile_server.sh -v       # Compile with verbose output
./compile_server.sh --help   # Show all options
```

Exit codes:
- `0`: Compilation successful
- `1`: Build failure

#### Manual Build

```bash
cd server
mkdir -p build && cd build
cmake ..
make
./server
```

### Docker

The production image is built from `server/` (the build context) by the
multi-stage `server/Dockerfile`. It contains the server, `invite_admin`, and
`staff_admin`; game content and uploads are mounted at runtime.

```bash
./tools/build_server_image.sh ravenest-server:dev
docker run --rm -p 127.0.0.1:2290:2290 \
  -v "$PWD/game:/app/game:ro" \
  -v "$PWD/test_run/uploads:/app/uploads" \
  --env-file test_run/ravenest.env \
  ravenest-server:dev
```

Local development can use the `app` profile in the root `docker-compose.yml`
(PostgreSQL + optional API server):

```bash
RAVENEST_DB_PASSWORD=ravenest_dev docker compose --profile app up -d --build
```

Production deployment is Docker by default. `tools/install.sh` deploys a
prebuilt, already-published `SERVER_IMAGE:SERVER_IMAGE_TAG`; the root
`install.sh` is a compatibility launcher for it. It never builds or pushes the
server image and needs no registry credentials or local Docker. It writes
`deploy/docker-compose.yml` plus `compose.env` and pulls the image on the API
server first (`SERVER_PULL_CMD` overrides the default `docker pull`).
`SERVER_IMAGE_TAG` must be explicit (`latest` or a pinned immutable tag);
`tools/install.sh` never derives one. In Docker mode it also copies the read-only
`tools/verify_deployment.sh` to `${SERVER_PATH}/tools/verify_deployment.sh`
(mode `755`) without running it; run it on the host to verify image/content
mounts, health, port 2290, and bundled PostgreSQL. It installs the restart
helper as `${SERVER_PATH}/tools/restart_deployment.sh` and uses it as the
default `SERVER_RESTART_CMD`; it converges the compose stack and restarts the
app so mounted config is reread. It also installs `staff_admin.sh` and
`invite_admin.sh` wrappers under `${SERVER_PATH}/tools/`; they execute the
image binaries via `docker compose exec`. Config reloads are production-safe:
`${SERVER_PATH}/tools/reload_deployment.sh` sends SIGHUP and waits for the
`[GameConfigCache] Reload complete:` marker; the reload is all-or-nothing across
`GameConfigCache`, `TowerDefenseMapCache`, and `CombatMapCache`, and clears the
`TextManager` cache. The `tools/push_config_files.sh` and `tools/push_text.sh`
wrappers mirror one content tree and trigger the reload. See
`docs/config_reload.md`. With `SERVER_DB_MODE=bundled`
(default), it also writes `deploy/docker-compose.bundled.yml` and the
idempotent `db-init` SQL, so PostgreSQL runs in the same stack on the internal
network. With `SERVER_DB_MODE=external`, only the app compose file is used and
the four `SERVER_*_DB_URL` values point at managed/external PostgreSQL.
`systemd` app deployments must use `external`.

Publishing the engine server image is a separate developer-only workflow:
`./publish_engine_server_image.sh` reads `.publish_engine`, refuses a dirty git
tree, builds `linux/amd64` by default, and pushes an immutable
`<UTC timestamp>-<sha>` tag plus `latest`. It prints the immutable tag for
pinning in `.deploy`. GHCR is supported via
`ghcr.io/<owner>/<lowercase-package>`; image paths must be lowercase, and a
public package needs no server-side `docker login`. If a push is denied, run
`tools/diagnose_ghcr_push.sh` (add `--push-test` for a real throwaway push).
See `docs/publishing.md`.

### Local Development Databases

`./run_server.sh` uses the isolated dev PostgreSQL cluster in `dev_run/`
(127.0.0.1:5433) and runs the server from `dev_run/`. Smoke tests use a separate
test PostgreSQL cluster in `test_run/` (127.0.0.1:5432). The two clusters have
different Docker Compose projects, data directories, ports, and env files.

```bash
bash tools/dev_postgres.sh up|status|down|reset
bash tools/test_postgres.sh up|status|down|reset
```

See `DIRECTORIES.md` for every runtime directory and its owner. Smoke tests and
local reset/test scripts require a host `psql` client (`postgresql-client`).

Local reset/test scripts resolve the game DB URL from an explicit argument,
then `RAVENEST_GAME_DB_URL`, then `dev_run/dev_postgres.env`, so they work after
`run_server.sh` without exporting it. `reset_tower_defense_for_testing.sh`
resets all Wolf Warden progress and the `td_first_steps` tour;
`reset_weeding_for_testing.sh` (alias `reset_assarter_for_testing.sh`) resets
all Assarter progress and the `wd_*` tours; `tools/reset_character.sh` resets
one character, including all of that character's guided-tour progress.

### Testing the Server

When testing or verifying the server, use the `agent_test_server.sh` script for automated testing:

```bash
./agent_test_server.sh -N 100        # Process 100 requests then exit
./agent_test_server.sh -M 30         # Run for 30 seconds then exit
./agent_test_server.sh -N 50 -M 60   # Exit on whichever limit reached first
```

**Script Options:**
- `-N N`: Exit after N requests (required or use -M)
- `-M M`: Exit after M seconds (required or use -N)
- `-p PORT`: Port to bind (default: 3290)
- `-l FILE`: Write logs to file
- `-q`: Quiet mode (minimal output)
- `-v`: Verbose mode
- `--keep-db`: Keep scratch databases and the `test_run/agent/` run directory after exit (default: cleanup)

**Exit Codes:**
- `0`: Success (limit reached and server exited cleanly)
- `1`: Build failure
- `2`: Server startup failed

**Behavior:**
- Uses the isolated test PostgreSQL cluster (`test_run/postgres`, 127.0.0.1:5432) and `test_run/agent/` as its run directory (automatically wiped and recreated), running the server with `--content game/`
- Runs on port 3290 by default
- Exits immediately when request or time limit is reached
- Cuts off in-flight requests on timeout
- Cleans up test databases automatically (use `--keep-db` to preserve)

**Usage Examples:**
- Test specific number of requests: `./agent_test_server.sh -N 50`
- Run for fixed duration: `./agent_test_server.sh -M 60`
- Combined limits: `./agent_test_server.sh -N 100 -M 120`
- With logging: `./agent_test_server.sh -N 25 -l test.log`
- Verbose debugging: `./agent_test_server.sh -N 10 -v`
- Keep databases for inspection: `./agent_test_server.sh -N 5 --keep-db`

**Combat smoke test** (`tools/combat_smoke.sh [PORT]`): end-to-end realtime combat
verification — createAccount → login → combatGetConfigs → combatCreate → WS auth
→ roster → deploy placement → construct (structure builds) → battle (move +
attack events) → match_ended with XP persisted to `retinue_members`. Env knobs:
`SMOKE_OPPORTUNITY` (mission id; default `goblin_raiders`) and `SMOKE_AOE_CHECK=1`
(assert the AoE splash path — e.g. `SMOKE_OPPORTUNITY=troll_march SMOKE_AOE_CHECK=1`).
Exits 0 on pass, 2 on failure; uses an isolated per-port scratch DB and cleans up.

**Offerings smoke test** (`tools/offerings_smoke.sh [PORT]`): the auto-generated
PvE mission offering flow — createAccount → login → `getCombatOfferings` (asserts
the solo tier + a non-empty board, and that a non-barony character sees solo
only) → `combatCreate` with an `offering_id` (asserts the id round-trips and a
`danger_band` is returned) → a malformed id is rejected. Exits 0 on pass, 2 on
failure; isolated per-port scratch DB.

**Config reload smoke test** (`tools/config_reload_smoke.sh [PORT]`): starts the
server with a writable copy of `game/config` and verifies Wolf Marche level 1
uses the authored `wolf_marche.json` (dire rats only, counts 16/24/20), the
`getAllConfigs` tower-defense keys, a building-config edit applied via SIGHUP, a
malformed config aborting the reload with the old state active, a dynamic spawn
schedule edit applied via SIGHUP, a malformed schedule keeping the old state,
and an in-place combat map edit reloading. Exits 0 on pass, 2 on failure;
isolated per-port scratch DB.

**TD wave-gold projection test** (`tools/td_wave_gold_test.mjs`): bundles
`client/src/minigames/tower_defense/wave_gold.ts` with the client's esbuild and
asserts the per-wave cap, spend-after-cap behavior, `upgrade_cost[old_level]`,
and the 80% refund. Run from `client/` with
`npm run test:td-wave-gold` (or `node tools/td_wave_gold_test.mjs` from the
repository root).

**TD picker order test** (`tools/td_picker_order_test.mjs`): bundles
`client/src/minigames/tower_defense/picker_order.ts` and asserts introduction
ordering from the server `piece_order`, missing/duplicate id handling, and
catalog-order fallback. Run from `client/` with
`npm run test:td-picker-order` (or `node tools/td_picker_order_test.mjs` from
the repository root). Wired into `npm run check`.

**Auth retry classification test** (`tools/auth_retry_test.mjs`): bundles
`client/src/lib/auth_retry.ts` and asserts empty/non-JSON 401s, auth flags, and
token errors are refreshable while ordinary domain errors are not. Wired into
`npm run check`.

**Authenticated API guard** (`tools/check_authenticated_api.py`): scans
`client/src/lib/api.ts` and the client tree to fail if an authenticated helper
takes a `{username, token}` snapshot or calls `apiPost` directly outside the
public/credential allowlist. Wired into `npm run check` as `npm run
test:api-auth`.

**Transparent auth retry test** (`tools/auth_transparent_retry_test.mjs`):
bundles `client/src/lib/api.ts` with mocked `fetch` and asserts expired-token
helpers refresh once and retry, concurrent requests share one refresh, domain
errors throw `ApiDomainError` without refreshing, missing tokens refresh from
the cookie, invalid refresh cookies throw `SessionExpiredError`, non-JSON 401s
refresh, and Reeve actions preserve `error_code`. Run from `client/` with
`npm run test:auth-transparent`. Wired into `npm run check`.

**Completion overlay sequencing test** (`tools/completion_overlay_sequence_test.mjs`):
bundles `client/src/minigames/completion_overlay_sequence.ts` and asserts the
completion overlay order for Land Patent + unlock, unlock-only, Land-Patent-only,
and results-only outcomes. Run from `client/` with
`npm run test:completion-overlays`. Wired into `npm run check`.

**Guided-tour auto-start test** (`tools/tour_auto_start_test.mjs`): bundles
`client/src/lib/tours/tour_auto_start.ts` and asserts no-row/older-version
re-arm, same-version `started` reload re-arm, terminal `completed`/`skipped`
suppression, and newer-row suppression. Run from `client/` with
`npm run test:tour-auto-start` or `node tools/tour_auto_start_test.mjs` from the
repository root. Wired into `npm run check`.

**Tower Defense tour-area test** (`tools/tour_areas_test.mjs`): bundles
`client/src/minigames/tower_defense/tour_areas.ts` and asserts active-map
spawn/destination bounds, path padding, board-edge clamping, primary-spawn
selection, and missing-map fallbacks. Run from `client/` with
`npm run test:tour-areas` or `node tools/tour_areas_test.mjs` from the
repository root. Wired into `npm run check`.

**Tour config policy test** (`tools/tour_config_test.mjs`): reads
`game/config/tours.json` and `game/config/weeding/wildlands_marche.json` and
asserts read-only Assarter `blocked-target` usage, pointer opt-ins, the `0.45`
tour dim, the deferred `first_cut` advance (with its manual escape), and the
level-8 Wildlands rock debut. Run from `client/` with
`npm run test:tour-config` or `node tools/tour_config_test.mjs` from the
repository root. Wired into `npm run check`.

**Assarter text policy test** (`tools/assarter_text_test.mjs`): scans
`game/text/en/wd_*.txt` and `tour_wd_*.txt` and rejects combat and weapon
vocabulary (kill/strike/blow/hit/aim/swing/arsenal/shatter), asserting the
sickle card names the tool and the line-clearing result. Run from `client/` with
`npm run test:assarter-text` or `node tools/assarter_text_test.mjs` from the
repository root. Wired into `npm run check`.

**Manor building image test** (`tools/manor_building_images_test.mjs`): bundles
`client/src/manor/manor_building_images.ts` and asserts level-indexed completed
art lookup, kept-row-level target resolution under construction (0 → 1,
1 → 2), clamping/fallbacks, and URL/state cache-key changes. Run from `client/`
with `npm run test:manor-building-images` or `node
tools/manor_building_images_test.mjs` from the repository root. Wired into
`npm run check`.

**Building image convention test** (`tools/building_images_test.sh`): runs the
pure `building_images_test` executable covering ordered `level_images`
fallback, explicit `construction_image` baseline vs per-level derived
`<stem>-construction.<ext>` detection (extension-independent, same-extension
first then fixed priority), degenerate configs, and safe `/images/...` path
mapping. No database or network.

**Manor tour target test** (`tools/manor_tour_targets_test.mjs`): bundles
`manor_tour_targets.ts` with the shared registry, registers the manor IDs
against sentinel objects, and asserts every `target_id` authored for
`manor_first_steps` in `game/config/tours.json` resolves (and that the
`manor.building` family rejects an unknown type). Catches a config/registry
rename before a player reaches the manor. Run from `client/` with
`npm run test:manor-tour-targets` or `node tools/manor_tour_targets_test.mjs`
from the repository root. Wired into `npm run check`.

**JSON helper tests** (`tools/json_helpers_test.sh`): runs the pure
`json_helpers_test` executable covering missing/null/wrong-type/correct-type
values, non-object receivers, object/array helpers, safe object iteration, and
parse fallbacks. No database or network.

**TD gold diff test** (`tools/td_gold_calculator_test.sh`): runs the pure
`td_gold_calculator_test` executable covering `"becomes": null`, same-config
placements, and null/non-object placement entries. No database or network.

**TD completion gold test** (`tools/td_completion_gold_test.sh`): runs the pure
`td_completion_gold_test` executable covering `spawned - leaked - despawned`
bounty accounting, combined clamping, death-child expansion from kills only,
the per-wave cap, and malformed count maps. No database or network.

**Mob bounds test** (`tools/mob_bounds_test.mjs`): bundles
`client/src/minigames/tower_defense/mob_bounds.ts` and asserts the off-board
margin from mob dimensions (minimum 80, padding above the largest mob),
edge-spawn tolerance, off-board removal on all four sides, and non-finite
coordinate handling. Wired into `npm run check` and runnable from `client/`
with `npm run test:mob-bounds`.

**Guided-tour smoke** (`tools/tours_smoke.sh [PORT]`): creates an account and
character, fetches the `td_first_steps` catalog and the nine level-scoped
weeding tours, verifies their `level_ids`/no-skip contract, checks empty
progress, then checks start/completed/skipped precedence, replay
non-downgrade, unknown-tour, future-version, invalid-step-index, and ownership
rejections. Exits 0 on pass, 2 on failure; isolated per-port scratch DB.

**TD completion idempotency smoke** (`tools/td_idempotency_smoke.sh [PORT]`):
starts a scratch server, reports one TD wave twice with the same `request_id`,
and asserts the replay returns the stored response and the resumed session is
still on the next wave (not advanced twice). Exits 0 on pass, 2 on failure.

**TD general-template smoke** (`tools/td_general_template_smoke.sh [PORT]`):
starts a scratch server, enters `baron_track`, kicks off Great Wolf Marche
level 10, and verifies it uses `wave_templates.json` with 10 rounds, 120
starting copper, preserved display metadata, template waves through advance and
resume, and zero Great Wolf reward overrides. Exits 0 on pass, 2 on failure.

**TD unspent-copper smoke** (`tools/td_unspent_copper_smoke.sh [PORT]`):
plays a 20-round difficulty-3 ongoing game to completion and verifies the
unspent-copper bonus breakdown, full reward-pool multiplier, combined silver
reward, and final-completion replay idempotency. Exits 0 on pass, 2 on failure.

**Mob anchor geometry test** (`tools/mob_anchor_test.mjs`): bundles
`client/src/minigames/tower_defense/mob_anchor.ts` and asserts the mob default
anchor `{0.5, 0.95}`, fallback resolution, padded-source geometry, anchor-to-
centre mapping, visual-size preservation, and padded display dimensions. Wired
into `npm run check` as `npm run test:mob-anchor`.

**TD wave progression checker** (`tools/td_wave_progression_check.py [--samples N] [--template-path FILE]`):
DB/network-free checker for `game/config/tower_defense/wave_templates.json`.
Models the unique 2- and 3-spawn-point Great Wolf map layouts (point count plus
shortest/longest route indices), including `spawn_point_mode: "each"` expansion
with independently sampled per-lane counts/delays and per-spawn interval gaps,
explicit `spawn_point` pinning
(`first`/`last`/`shortest`/`longest` and 1-based clamped numeric indices), and
least-used spawn-point assignment. Verifies current wave 1/2/3 canonical
snapshots (W1 frozen; W2 compact intro with per-spawn rat/wolf runs and a
3-boar run; W3 compact with per-spawn rats/wolves, boosted early great wolves,
and two spaced boar runs), introduction
waves/continuity/intro spacing (`matted_wolf` W4 ≥10 s, `triboar` W6 ≥12 s,
`dire_wolf` W7), wave-relative low-level sets (`great_wolf` from W4, `boar`
from W6, `matted_wolf` from W8; W5+ low-level groups must use `"each"` or
declare `spawn_point`, with boar required from W5), wave-relative mixed groups
(multi-mob groups use only that wave's low-level pool), per-mob interval floors
(`dire_rat` 650, `wolf` 800, `great_wolf` 550, `boar` 1000, `matted_wolf`
1200, `triboar` 2000, `dire_wolf` 3000 ms), W4+ bounty-cap saturation
(conservative minimum nominal bounty ≥1000 for every modeled layout; no upper
limit), low-level run variety (distinct groups, mixed candidates,
toughness-scaled appearance count), W5+ overlapping-track targets
(near-continuous wolves, great-wolf start delay/count ratio/coverage, boar
coverage, triad coverage, ≥3 low-level types), W8+ matted-wolf volume and
coverage while respecting its floor, low-diversity lull limits (no stretch
with <2 or <3 distinct alive types over 3 s within the W3–W13 spawn schedule),
and sampled proportional support, top-tier-only board, pacing, tail, low-level
lane-gap (≤8 s), concurrency, and heavy-margin checks using a half-crossing
effective lifetime (2000 px reference path × 0.5 kill-zone fraction). Wave 3
checks its trailing rat-only spawn run and low-diversity lulls. Pinned waves
skip allocator-balance spread checks; merge-point arrival convergence is not
modeled. Default 2000 samples/wave per layout; exits 0 on pass, 1 on breach.
`--template-path` accepts a fixture file. Run from the repository root.

**TD spawn-point selector test** (`tools/td_spawn_selector_test.sh`): runs the pure `td_spawn_selector_test` executable covering board-space path-length resolution, selector parsing/clamping/first/last/shortest/longest, tie and missing-geometry fallbacks, pinned vs automatic allocator ordering, `"each"` expansion, selector+`"each"` rejection, and empty-map fallback. No database or network.

**Spawn cadence test** (`tools/spawn_cadence_test.mjs`): bundles `client/src/minigames/tower_defense/spawn_cadence.ts` and asserts interval-range resolution, fixed `interval_ms`/1000 ms fallbacks, reversed-bound normalization, inclusive sampling bounds, deterministic independent draws, and degenerate ranges. Wired into `npm run check` as `npm run test:spawn-cadence`.

**Config reload stress test** (`tools/config_reload_stress.sh [PORT] [SECONDS]`):
runs 8 concurrent config readers while sending SIGHUP at 10 Hz against a
ThreadSanitizer build; fails on any TSan report or request error. Exits 0 on
pass, 2 on failure.

**Monetization smoke test** (`tools/monetization_smoke.sh [PORT]`): end-to-end
premium-store verification — createAccount → login → getStore → unaffordable
purchase rejected → `purchasePlatinum` (pending → duplicate) → `settlePlatinum`
(grants exactly once → `already_settled`) → buy a cosmetic (ok → duplicate →
`already_owned`, one debit only) → equip/deassign → `getCosmetics` →
`refundPremiumItem` (revokes + clears the loadout, replay `not_owned`). Exits 0
on pass, 2 on failure; isolated per-port scratch DB.

**Profile smoke test** (`bash tools/profile_smoke.sh [PORT]`): creates an adult
test account and a minor account, then verifies safe-name regeneration, custom
name set/clear, safe-name-follows-visible behavior, mutual-exclusion and
word-pair validation, and minor custom-name rejection. Exits 0 on pass, 2 on
failure; isolated per-port scratch DB.

**Staff/support smoke test** (`tools/staff_smoke.sh [PORT]`): creates a staff and
player account, grants staff with `staff_admin`, then verifies staffGetContext,
non-staff denial, social/support restrictions, staff-created support tickets +
player notifications, the shared journal, preflight + undo, chat moderation
delete → journal → undo (message restored), and account search by mixed-case
username and character display name. Exits 0 on pass, 2 on failure; isolated
per-port scratch DB.

**Invitation smoke test** (`bash tools/invites_smoke.sh [PORT]`): uses a temporary
content root to exercise `off` (no invitation input/`ravenest_invites` is not
created), `global_code` (shared + existing individual code), `invite_only`
(staff-generated bootstrap, player generation/limits, single-use redemption),
staff generate/revoke + journal/undo without plaintext codes, and the bounded
rate limiter (X-Forwarded-For networks + LRU eviction). Exits 0 on pass, 2 on
failure.

**Avatar smoke test** (`bash tools/avatar_smoke.sh [PORT]`): createAccount(adult)
→ login avatar fields → content-addressed upload → age-gated fetch → cooldown /
invalid-format errors. Defaults to the local backend; exporting
`RAVENEST_AVATAR_STORAGE=r2` plus the R2 env runs the same flow against a test
bucket. Exits 0 on pass, 2 on failure; isolated per-port scratch DB.

**Auth refresh smoke test** (`bash tools/auth_refresh_smoke.sh [PORT]`):
createAccount → login → `/api/auth/refresh` with no cookie (`invalid_refresh_token`,
never `token_missing`) → bogus cookie → valid cookie (200 + new access token +
re-issued cookie) → `/api/auth/logout` (clearing `Set-Cookie`) → old cookie
rejected. Exits 0 on pass, 2 on failure; isolated per-port scratch DB.

**API contract smoke test** (`bash tools/api_contract_smoke.sh [PORT]`):
createAccount/login/refresh return `session.access_token` with no `data.token`;
`getMiniGameConfig` data contains exactly `tower_defense` and `weeding`; ordinary
authenticated requests return no session. Exits 0 on pass, 2 on failure;
isolated per-port scratch DB. Static guard: `python3 tools/check_api_contract.py`.

**Account-first signup smoke test** (`bash tools/account_first_signup_smoke.sh [PORT]`):
createAccount returns `characters: []`; an account-level support request works
before character creation; createCharacter creates the first character; login
and getPlayerState see it. Exits 0 on pass, 2 on failure; isolated per-port
scratch DB.

**Combat determinism / replay** (`tools/replay_combat.sh [SEED] [PORT]`):
records a scripted match with `--combat-replay-dir` + `--combat-seed`, then
re-runs the tick-exact command/ready log through `--combat-replay` and asserts
the final `state_hash` matches — same seed + same command log → identical
outcome. Exits 0 on match, 2 on mismatch. (`--combat-seed N` and
`--combat-replay-dir DIR` are server CLI flags; `SMOKE_SEED=N` /
`SMOKE_REPLAY_DIR=DIR` are passed through by `combat_smoke.sh`.)

### March Progress Testing

Use `tools/set_march_progress.sh` to set a character's march progress to an exact point for testing campaign/phase flows. It edits the PostgreSQL game database directly via psql (no API calls), so the server can be running or stopped.

```bash
./tools/set_march_progress.sh                                          # List characters (find id)
./tools/set_march_progress.sh <target> <mini_game> <next_level>        # Set progress
./tools/set_march_progress.sh 12 tower_defense 5                       # Wolf marche, level 5 next
./tools/set_march_progress.sh player_one weeding 10                    # Wildlands marche, all 9 done
./tools/set_march_progress.sh --reset-tours 12 tower_defense 5         # Also re-arm td_first_steps
```

- `<target>`: numeric character id, username (exact), or display/safe name (substring). Ambiguous matches list matching rows and exit.
- `<mini_game>`: `tower_defense`/`wolf_marche`/`wolf`/`td` or `weeding`/`wildlands_marche`/`assarter`/`wd`
- `<next_level>`: the next level the player will play, relative to the current marche; levels `1..next_level-1` of that marche are marked completed
- `<db_url>`: optional fourth argument; otherwise the script uses `RAVENEST_GAME_DB_URL`, then `dev_run/dev_postgres.env`
- `--reset-tours`: also delete the matching guided-tour progress row (`tower_defense` → `td_first_steps`; `weeding` levels 1–9 → that level’s `wd_*` tour). `weeding` barony levels 10–25 have no tour, so it is a no-op there. Default behavior is unchanged.
- Track is derived from the character's current `game_phase`:
  - `initial_mission` → levels 1–9 (`next_level` 1–10; 10 = all 9 done, server auto-advances to `land_patent`)
  - `baron_track` → levels 10–25 (`next_level` 1–17 relative to the barony marche: 1 = its first level [absolute 10], 17 = all 16 done; levels 1–9 also filled)
- By default the script only touches `mini_game_progress`; with `--reset-tours` it also touches `character_tour_progress` for the matching game. It never changes `game_phase`, sessions, or unlocks. Onboarding tours are server-side; use `--reset-tours` to re-arm the relevant one.

### Deployment Notes

1. **HTTP Only**: The server listens on HTTP (port 2290). TLS/HTTPS is handled by a reverse proxy (nginx, etc.)
2. **Databases**: PostgreSQL holds `ravenest_game`, `ravenest_chat`, `ravenest_staff`, and `ravenest_invites`. Connection URLs come from `RAVENEST_{GAME,CHAT,STAFF,INVITES}_DB_URL`. The baseline schema is applied on startup; `invites` is opened lazily only when registration mode is `global_code`/`invite_only` and an invite operation actually runs.
3. **Concurrent Access**: Each worker thread opens one connection per logical database; the four databases remain independent.
4. **Error Handling**: All errors return JSON with format `{ "error": "description" }`
5. **API Documentation**: Every endpoint has a corresponding `.md` file in `api/` directory with detailed request/response examples
6. **Assets vs working directory**: the read-only assets `config/`, `images/`, and `text/` are read from the `--content` root (default: the working directory). `run_server.sh` runs the server from `dev_run/` and passes `--content <repo>/game`, so dev uploads land in `dev_run/uploads` and `game/` stays pristine for `push_to_production.sh`. Smoke tests use their own `test_run/...` run directories. Image paths like `images/ui/` resolve under the content root, so assets at `game/images/ui/book.png` are served from `/images/ui/book.png`. The client resolves API/asset/WebSocket origins from `VITE_API_BASE_URL`, `VITE_ASSETS_BASE_URL`, and `VITE_WS_BASE_URL` at build time (`install.sh` fills them from `.deploy`); empty values fall back to same-origin, which keeps the Vite dev proxy (`/api`, `/images`, `/ws` → `localhost:2290`) working. Production serves the client from Pages, the API from `api.<zone>`, and assets from `assets.<zone>`; the API uses `RAVENEST_CORS_ORIGINS` (see `docs/publishing.md`).

### Coding Standards

**Complete, Functional Code:**
- Code written MUST always be complete and functional
- Do NOT write stubs, placeholders, or "TODO: implement" code unless the user explicitly requests it
- When implementing a feature, ensure it works end-to-end
- If unsure about a design, ask the user rather than writing incomplete code
- Test your code before committing
- This ensures the codebase is always in a working state

**Naming Conventions:**
- Use snake_case for ALL names (variables, functions, classes, types)
- Examples:
  - `function_name()` not `functionName()`
  - `class_name` not `ClassName`
  - `struct_name` not `StructName`
  - `const session_token = ...` not `sessionToken`

**Code Organization:**
- Put logically separate chunks of code into their own functions
  - Unless this would require an absurd number of arguments
- Put closely related functions that are not closely related to other functions into their own files
- Use extremely descriptive variable and function names
- Do not use short names unless they are sufficiently descriptive
  - Exception: iteration variables like `i`, `j`, `k` are acceptable

**Memory Management:**
- Use RAII (Resource Acquisition Is Initialization) wherever possible
- Create RAII wrappers for memory management of code that doesn't natively support RAII
- Follow C++ standard best practices for resource management

**Filesystem Caching:**
- `std::filesystem::file_time_type` is broken on Linux — comparisons against a default-constructed value always produce incorrect results
- When comparing file modification times for cache invalidation, use POSIX `stat()` and `time_t` instead
  - Use `stat(path, &st)` to get `st.st_mtime` (a plain `time_t`)
  - Store the last-scan time as `time_t` initialized to `0`
  - Compare: `st.st_mtime <= last_scan_time_` for simple integer comparison
- The `TowerDefenseMapCache` (`server/TowerDefenseMapCache.cpp`) demonstrates the correct pattern

**Rationale:** These standards ensure:
- Consistent, readable code across codebase
- Automatic resource cleanup via RAII prevents leaks
- Logical code organization improves maintainability
- Descriptive names serve as inline documentation

## Client

The client is a Vite + Svelte 5 + TypeScript application that provides the game UI.

**Documentation:** See `client/README.md` for complete information about:
- Project structure and development workflow
- Game engine integration (simplegame)
- OPFS storage (Origin Private File System)
- Bootstrap 5.3.8 integration with dark mode
- Available storage functions and config storage API

### Authenticated REST requests

Every authenticated REST helper in `client/src/lib/api.ts` must call
`authenticatedPost` so expired access tokens refresh transparently and retry.
Do not add `{ username, token }` helper parameters, read `getSessionToken()` in
components for REST auth, or call `apiPost` directly outside the public/
credential-in-body helpers (`login`, `createAccount`, `getRegistrationConfig`,
`getTexts`, `getUITextures`). `tools/check_authenticated_api.py` enforces this
and `tools/auth_transparent_retry_test.mjs` covers the refresh-and-retry path;
both run in `npm run check`. WebSocket combat auth and legacy `with_avatar_auth`
query-token URLs remain outside this REST rule (tracked in `TODO.md` AUTH-1).

### PWA installation

The Pages shell is installable as a PWA. `client/public/manifest.webmanifest` is
committed; `client/public/icons/` is generated from
`game/images/ui/pwa_icon_1600x1600.webp` by
`tools/generate_pwa_icons.py` and is gitignored. Pages-enabled installs generate
the icons before the client build and into `client/dist/icons`, then run
`tools/check_pwa.py`; the manifest is always revalidated by `_headers`.

Install guidance lives in `InstallAppCard.svelte` and
`client/src/lib/pwa.ts`. The Hub card is dismissable permanently per browser
via `localStorage` and never hides the Settings card; installation is
device-local and never stored in the database. The existing push worker is
registered at startup and keeps its navigation-only passthrough fetch handler:
no offline shell, no asset/API caching, and no notification permission is
requested at startup. Full behavior and iOS manual checks: `docs/pwa.md`.

### Coding Standards

**Complete, Functional Code:**
- Code written MUST always be complete and functional
- Do NOT write stubs, placeholders, or "TODO: implement" code unless the user explicitly requests it
- When implementing a feature, ensure it works end-to-end
- If unsure about a design, ask the user rather than writing incomplete code
- Test your code before committing
- This ensures the codebase is always in a working state

**Naming Conventions:**
- Use snake_case for ALL names (variables, functions, classes, types, interfaces)
- Examples:
  - `function_name()` not `functionName()`
  - `user_store` not `userStore`
  - `interface auth_response` not `AuthResponse`
  - `type api_options` not `ApiOptions`
  - `const session_token = ...` not `sessionToken`

**Styling - Bootstrap First:**
- All UI styling MUST use Bootstrap 5.3.8 classes (loaded via CDN in `index.html`)
- Custom CSS is ONLY permitted for styling that Bootstrap does not provide
- Bootstrap is required for all common UI patterns it supports:
  - Forms, inputs, buttons
  - Cards, alerts, modals
  - Grid, layout, spacing
  - Navigation, dropdowns
  - Loading spinners, badges
- Use Bootstrap's dark mode via `data-bs-theme="dark"` on `<html>` tag
- Reference: https://getbootstrap.com/docs/5.3/

**No Hardcoded User-Facing Text — Use the Text System:**
- ALL user-facing strings MUST come from the text system — never embed display text in Svelte markup, component `<script>`, error messages, or fallbacks
- Text lives in Markdown files at `game/text/<lang>/<id>.txt` (English is the source; other languages fall back to it)
- Fetch via `loadTexts(textIds)` / `loadText(textId)` from `client/src/lib/text.ts` (reads language + character stores, routes to the correct endpoint, caches). NEVER call `getTextsRequest`/`getCharacterTextsRequest` directly from components
- Render Markdown as HTML automatically with the `id` prop on `GameText`/`StoryText` (e.g. `<GameText id="td_ongoing_info" />`); use the `tokens` prop to substitute `{key}`/`<key>` placeholders
- Gender tokens (`{male|female}`) and `{character_name}` are substituted SERVER-SIDE by `getCharacterTexts` — the client never sends `sex` or the character name
- **English translation context is required.** Every English text family must resolve to free-form English context:
  - `game/text/en/classes/<prefix>.meta` for a shared family, and/or
  - `game/text/en/<id>.meta` for one text.
  Class prefixes match `text_id == prefix` or `text_id.startswith(prefix + "_")`; all matching classes are inherited broadest-first, then the per-file `.meta` adds specifics. Context is wrapped in `<context>` by the offline translator, is never served/translated, and exists only under `en/`.
- Adding a new string: (1) create `game/text/en/<id>.txt`, (2) ensure it resolves to a class `.meta` or add `game/text/en/<id>.meta`, (3) fetch with `loadTexts` or render via a `GameText`/`StoryText` `id` prop, (4) run `python3 tools/check_text_meta.py`
- Text IDs use lowercase snake_case; prefix UI strings with `ui_`
- Full authoring guide: `game/text/README.md`. Static text is translated offline by `tools/generate_translations.py` (mtime-based missing/stale detection + `<context>`); chat translation is a separate runtime sidecar and never reads `.meta`.

**SimpleGame (client/SimpleGame/):**
- **NEVER modify any file under `client/SimpleGame/`** under any circumstances
- SimpleGame is an imported engine project (local package via `file:./SimpleGame/ui` in package.json)
- If SimpleGame changes are needed for integration:
  1. Document the required changes in `docs/SimpleGame_changes.md` as a feature request to the engine project
  2. Only implement workarounds in our own code that avoid relying on the missing features
- Our integration uses SimpleGame's class definitions (`EnemyClass`, `GameObjectClass`, `ProjectileClass`, etc.) and collections (`gameObjects`, `enemies`, `projectiles`) as a library
- We do NOT call `initEngine()` — we run our own game loop via requestAnimationFrame

**TypeScript - Strict Typing:**
- Everything must have explicit types - no implicit or inferred types except in trivial cases
- All function parameters must have type annotations
- All function return values must have type annotations
- All variables must have type annotations when the type is not immediately obvious
- Use `interface` or `type` for complex data structures
- Use generic types where appropriate (`<T>`, `<K, V>`, etc.)

**The `any` Type:**
- `any` may ONLY be used when absolutely necessary
- When `any` is used, it MUST be documented with a comment explaining:
  - WHY it's necessary (what prevents using a proper type)
  - WHAT the expected structure is
  - WHY alternatives were not sufficient
- Example of properly documented `any`:
  ```typescript
  // any: Required because this config is loaded dynamically from server
  // Structure matches ApiResponse<T> but T is unknown at compile time
  const response: ApiResponse<any> = await fetchData();
  ```

**Code Organization:**
- Use extremely descriptive variable and function names
- Do not use short names unless they are sufficiently descriptive
  - Exception: iteration variables like `i`, `j`, `k` are acceptable

**Code Documentation:**
- All TypeScript functions MUST have JSDoc-style comments explaining:
  - What the function does (1-2 sentences)
  - All parameters with their types and purpose
  - Return value type and description
  - Usage notes or important behavior details
- All Svelte component functions MUST have comments explaining:
  - What the function does
  - Parameters and their purpose
  - Side effects or state changes
- Comments should be detailed enough that another developer can use the function without reading its implementation
- Example comment format:
  ```typescript
  /**
   * Attempts to automatically log in using stored credentials.
   * Checks OPFS for saved username/password, authenticates with server,
   * and restores user session state if credentials are valid.
   * Shows auth screen if no stored credentials or login fails.
   * 
   * @param none - Uses stored credentials from OPFS
   * @returns Promise<void> - Updates auth stores on success
   * 
   * Usage: Called from onMount when app initializes
   */
  async function attemptAutoLogin() {
    // ...
  }
  ```

**Rationale:** These standards ensure:
- Consistent, readable code across codebase
- Type safety catches bugs at compile time
- Explicit types serve as documentation
- Limited `any` usage prevents type safety erosion
- Code is self-documenting and maintainable

When working on the client, always consult `client/README.md` first for architectural context and usage patterns.

## API Documentation Files

Detailed API documentation is provided in the `api/` directory:
- Each API endpoint has its own corresponding `.md` file
- Complete request/response examples included
- Error codes and edge cases documented separately

## Config Linting

### `tools/check_configs.py`

Validates all JSON configuration files against their schema rules. Written in Python 3.13 with full static type annotations.

**Usage:**
```bash
./tools/check_configs.py              # Show errors and warnings
./tools/check_configs.py --no-warnings  # Show warnings suppressed, errors still shown
./tools/check_configs.py --quiet      # Quiet success; print errors only
./tools/check_configs.py -h           # Show help
```

**Options:**
- `--no-warnings, -w`: Suppress warnings, only show errors
- `--config-dir, -c`: Directory containing config files (default: `game/config`)

**Exit Codes:**
- `0`: All configs valid (no errors found)
- `1`: Errors found (warnings return 0)

**What It Validates:**
- JSON syntax with helpful line numbers
- Required fields for each config type
- Field type validation (integers for levels, numbers for costs, etc.)
- Value range validation (max_level >= 1, positive speeds, etc.)
- Cross-reference validation (damage types must be defined in damage_types.json)
- Naming convention suggestions (lowercase snake_case IDs)
- Duplicate ID detection
- Missing required damage types (melee, ranged, magical)
- Money costs (`gold_cost` on buildings and walls) accept either a plain number (gold) or a `{ gold, shillings, pence }` object (non-negative, at least one key)
- Building `silver_pence_cost` must be a non-negative number array (penny-market cost, deducted from `fiefdoms.silver_pence`)
- Building `image` (optional) and `construction_image` (optional) must be non-empty strings; optional `level_images` must be a non-empty array no longer than `max_level` of non-empty strings or `null` (index 0 = level 1; `null`/omitted levels inherit the nearest lower image). Construction art is auto-derived from each completed path as `<stem>-construction.<ext>` (source extension first, then `.png`, `.webp`, `.jpg`, `.jpeg`, `.avif`) unless an explicit level-1 `construction_image` applies; see `server/docs/fiefdom_building_types.md`
- Building `road_morale` must be an object with a positive `boost` (number, or a non-empty level-indexed array of positive numbers whose length equals `max_level`) and integer `distance >= 1` (road-network morale source)
- Building `road_tiles` must be a non-empty object of tile-key → image path; `road_tiles_canonical` a non-empty object of tile-key → `n`/`e`/`s`/`w` direction array (road auto-tiling)
- Building `water_source`/`water_powered` must be booleans; `pond_types` a non-empty array of `{id, capacity, max_level, ...}` pond type definitions; `race_tiles`/`race_tiles_canonical` follow the same tile-key → path / direction-array shape as `road_tiles` (channel auto-tiling)
- Building `arable_acres` must be a non-negative integer (optional; 0 = no arable land claimed)
- Building `forest_acres` must be a non-negative integer (optional; wood producers claim 80/60/70)
- Building `class` must be a lowercase snake_case string (optional; definitive grouping independent of `built_from`)
- Building `descriptions` must be an array of non-empty strings (optional; formal in-config design notes — never user-facing, stripped from client responses by the server)
- `economy.json` `starting_resources` must be an object of valid fiefdom resource keys → non-negative numbers
- `economy.json` `arable_land_by_level` must be an array of exactly 11 non-negative, non-decreasing numbers (index 0–10 for manor levels; 0 at level 0, 400 at level 1 → 1000 at level 10, following the 10-tier manor-house ledger — 400/465/530/600/670/740/800/870/935/1000)
- `economy.json` `forest_land_by_level` must be an array of exactly 11 non-negative, non-decreasing numbers (index 0–10 for manor levels; 0 at level 0, 200 at level 1, 600 at level 10)
- Combatant `requires_manor_level` must be a positive integer (optional; gates which classes appear on the recruit market)
- Building `recovery_multiplier` must be a non-negative number (optional; infirmary healing-rate bonus), `exclusive_group` a non-empty lowercase snake_case string (optional; at most one building from the group per fiefdom — see `fiefdom_building_types.md`), `tech_trees` an array of non-empty strings, `tech_xp_per_day` a non-empty non-negative int array, `max_concurrent_orders` a positive integer
- Combat RTS combatant fields (`size` (**required**, normalized body radius `> 0` and `<= 0.2`), `max_hp`/`attack_range`/`attack_interval` per-level arrays, `attack_type`, `turn_rate`, `direction_defense`/`dodge` triples, `aoe` splash block, optional `animations` clips with `fps`/`views` (`{set, mirror}`; the frame count is discovered from the set directory, so `frames` is not declared)) are validated; `combat/warbands.json` warband entries cross-reference enemy combatant ids and carry valid `tactic`/`aggro_model`
- Tower-defense `mobs.json`/`projectiles.json` sprite frames: `forward_vector` and `sprite_up_vector` are required, each a 2-element `-1/0/1` array, not `[0,0]`, and perpendicular (the engine maps that local frame to movement direction + screen-up). Mob entries may also carry optional normalized `anchor` `{x, y}` in `[0,1]`, defaulting to `{x:0.5, y:0.95}` (5% above the sprite bottom); the client renders mobs via transparent image padding so the anchor sits on the path (`client/src/minigames/tower_defense/mob_anchor.ts` + `mob_sprite_loader.ts`).
- Tower Defense reward entries (`mini_games.json` TD levels/baron levels, TD quest `levels.<id>`/`default_unspent_copper_bonus`, and `tower_defense/ongoing.json` `size_options[]`) accept optional `unspent_copper_bonus` maps keyed by positive-integer difficulty strings (1 = easy, 2 = medium, 3 = hard) to positive integer copper-per-penny rates. TD campaign levels all use `difficulty: 1`; Wolf/Great Wolf Marche omit the bonus. See `server/docs/mini_game_rewards.md`.
- `cosmetics.json` items are validated by a **deny-by-default whitelist** (`id, name, slot, tier, price_platinum, source, description, appearance, sort`; appearance keys `palette/pattern/emblem/trim`) — any unknown key is an ERROR, so a cosmetic can never carry a gameplay key (no pay-to-win; rts_design.md §15.5.1)
- `portrait_frames.json` `frames` entries must carry `image` (a served `/images/...` path), positive integer `image_width`/`image_height`, and a `portrait` rect (`x,y >= 0`, `width,height > 0`, contained within the image); a missing frame image is a WARN until the art is authored
- `ui_textures.json` component padding values must be non-negative integers; `texture_slice_px` is an optional object keyed by exact image filename whose `vertical`/`horizontal` values are positive integers (CSS `border-image` slices); the optional `book` block must supply positive image dimensions, page rectangles contained in the opened image, a `single_page.crop` contained in the image, and `single_page.page` as `left`/`right`
- `progression.json` must carry a `mesne_lord.requirements` object (`manor_level` a non-negative integer, `milestones` an array of non-empty strings); `milestones` (optional) is an array of counter-based conditions (`{id, counter, min}`; a `slain.<class>` counter is cross-checked against `enemy_combatants.json`, unknown class = WARN); `barony.join_cooldown_days` (optional) a non-negative integer; `intro_campaign_switch` (optional) is `{mode: "switch"|"abandon", repeatable: bool}`
- `mini_games.json` `tower_defense.starting_gold` and per-level `starting_gold` (campaign and baron levels) must be non-negative integers when present; resolution is level override → `tower_defense.starting_gold` → `100`. `tower_defense.round_gold_limit` and per-level overrides (campaign and baron levels) must be non-negative integers when present; resolution is level override → `tower_defense.round_gold_limit` → `1000`. `tower_defense.cost_suffix` must be a non-empty string and is the display suffix for picker costs (currently `c`). Every Tower Defense `levels[]` and `baron_levels[]` entry must declare a `map` that exists under `tower_defense/maps/` and a positive integer total `rounds`. Spawn-schedule levels validate optional authored `rounds`; missing or empty rounds use the general `wave_templates.json` generator.
- `registration.json` `mode` must be `off`/`global_code`/`invite_only`; `global_code` a string (non-empty in `global_code` mode); `players_can_generate` a bool; both player limits non-negative ints (either `0` disables generation); `create_account_rate_limit` an object with bool `enabled`, positive `window_seconds`/`max_attempts_per_network`/`max_entries`/`prune_interval_seconds`, and `ipv6_prefix_bits` in 1..128. `max_entries` has **no upper bound**.
- `reeve.json` `default_style` must exist in `styles`; each style carries numeric `category_weights` (safety/continuity/constraint/growth/polish), numeric `action_weights` (build/upgrade/convert/build_road_link/set_reserve/set_import/set_output_rate), positive `road_first_weight`, `corridor_spacing >= 1`, and `max_road_link` within `hard_limits.max_road_link`; `producer_chains` values are non-empty arrays of real building ids; `tracked_resources` are valid fiefdom resources; `breadth_target` is a positive integer; thresholds are numeric.

**Config Files Validated:**
- `game/config/damage_types.json` - Damage type definitions
- `game/config/player_combatants.json` - Player unit definitions (level arrays follow the `m(L) = 1 + 0.1·(L−1)` curve: `√m` on `damage` and `max_hp`, flat defense/range/interval/speed)
- `game/config/enemy_combatants.json` - Enemy unit definitions (includes the boss-tier `ettin`, source of the `ettin_slain` milestone); the same level curve, plus optional `requires: [{unit_class, count}]` prerequisites that warband assembly rolls up recursively
- `game/config/progression.json` - Progression gates: `mesne_lord.requirements` (`manor_level` + `milestones`), counter-based `milestones` (`{id, counter, min}`; `slain.<class>` cross-checked against `enemy_combatants.json`), `barony.join_cooldown_days`, and `intro_campaign_switch` (`mode` switch/abandon, `repeatable`)
- `game/config/mini_games.json` - Campaign level grids/maps/rewards plus Tower Defense starting gold, per-wave bounty cap, and picker suffix: every Tower Defense `levels[]` and `baron_levels[]` entry carries a required `map` resolved against `tower_defense/maps/` and a positive integer total `rounds`; Tower Defense campaign levels all use `difficulty: 1` (no selectable campaign difficulty; `difficulty 1/2/3` = easy/medium/hard is used by ongoing play and bonus keys). `tower_defense.starting_gold` (optional non-negative integer, normal-play default), `tower_defense.round_gold_limit` (optional non-negative integer, default `1000`), optional per-level `levels[].starting_gold` / `baron_levels[].starting_gold`, optional per-level `round_gold_limit`, optional per-level `unspent_copper_bonus`, and `tower_defense.cost_suffix` (required non-empty display string); gold resolution is level override → mini-game default → `100`, bounty resolution is level override → mini-game default → `1000`
- `game/config/tours.json` - Guided-tour catalog: unique snake_case tour IDs, `game`, positive `version`, `priority`, `auto_start`, `pause`, optional `level_ids` (positive level IDs that scope the tour; absent applies to every level of the game), optional `controls` (`back`/`next`/`skip`/`progress` visibility and label text IDs), theme/camera, and non-empty steps. Steps carry `id`, `text_id`, optional target (`target_id` or `board_rect`/`screen_rect`), placement/interaction/keyboard enums, camera/highlight/pointer config, target bounds, and optional per-step `controls`. Target IDs use `game.category[:instance]`; composite IDs such as `td.unit:swordsman` use a game-config ID suffix. Step and control-label text files must exist at `game/text/en/<text_id>.txt`; rect dimensions must be finite and positive. Validated by `validate_tours` in `tools/check_configs.py`.
- `game/config/registration.json` - Registration gate: `mode` (`off`/`global_code`/`invite_only`), shared `global_code`, player-generation flag + UTC daily/lifetime limits, and the bounded in-memory `create_account_rate_limit` block (IPv6 prefix, max entries, prune interval). Server-only: never included in `getGameInfo`/`getAllConfigs`.
- `game/config/reeve.json` - Server-only Reeve advisor config: `default_style`, `hard_limits` (`max_road_link`, `max_site_scan_radius`), `tracked_resources`, `breadth_target`, `thresholds`, `producer_chains` (resource → building stage chain), and `styles` (category/action weights, `road_first_weight`, `corridor_spacing`, `max_road_link`, style text ids). Producer chains are cross-checked against `fiefdom_building_types.json`. Never included in `getGameInfo`/`getAllConfigs`.
- `game/config/fiefdom_building_types.json` - Building type definitions
- `game/config/heroes.json` - Hero definitions with equipment, skills, and status effects
- `game/config/fiefdom_officials.json` - Fiefdom official templates with stats and roles
- `game/config/tower_defense/mobs.json` - Mob definitions (sprite local frame: `forward_vector` + `sprite_up_vector`; optional normalized `anchor`, default `{0.5, 0.95}` in `client/src/minigames/tower_defense/mob_anchor.ts`)
- `game/config/tower_defense/projectiles.json` - Projectile definitions (sprite local frame: `forward_vector` + `sprite_up_vector`); includes `ballista_bolt` (`speed: 800`, reusing `war_arrow.png`) alongside longbow's `war_arrow` (`speed: 650`)
- `game/config/tower_defense/units.json` / `towers.json` - Tower Defense piece catalogs. Optional `path_snap_distance` is a non-negative board-unit engage distance; `0`/absent disables near-path snapping. Optional `anchor` is a normalized sprite anchor `{x, y}` defaulting to bottom-centre `{0.5, 1.0}`; the anchor is the logical placement/snap point. Optional `path_clearance` overrides the path-centreline distance used by both placement collision and snapping (otherwise derived from the path buffer and `exclusion_radius`). Optional `projectile_id` / `projectile_ids` must reference entries in `projectiles.json`. The ballista is single-target (`area_of_effect: false`), cost `500`, damage `[150, 225]`, `attack_rate: 0.3`, range `420`, and uses `projectile_id: "ballista_bolt"`.
- `game/config/tower_defense/unit_unlocks.json` - Tower Defense starting units/towers and `levels_completed` milestone rewards; IDs cross-check against `units.json`/`towers.json`. See `server/docs/tower_defense_units.md`.
- `game/config/tower_defense/ui_theme.json` - Tower Defense-scoped HUD text ink + cost-badge theme: semantic `ink` roles (`primary`/`money`/`danger`) with outline/shadow paint and a `surfaces` map; dimensions are canvas units, and the theme never participates in browser-resize relayout. See `server/docs/tower_defense_ui_theme.md`.
- `game/config/tower_defense/spawn_schedules/*.json` - Campaign quest metadata and optional authored enemy rounds (`display_name_key` and `levels` required; top-level rewards/completion bonus and optional `default_unspent_copper_bonus` / per-level `unspent_copper_bonus` overrides validated; any present `rounds` entries validated against `mobs.json`). A level with no authored enemies (missing/empty `rounds` or only empty rounds) falls back to `wave_templates.json` general generation while retaining the configured total wave count and schedule metadata. Great Wolf Marche levels 10–25 use this fallback.
- `game/config/tower_defense/wave_templates.json` - General Tower Defense wave templates: required non-empty `mob_unlocks` with at least one mob at threshold 0; every template mob must exist in `mobs.json` and appear in `mob_unlocks`; non-empty `difficulty_templates` with non-empty rounds containing mob groups. Multi-mob groups are disallowed before wave 5; from W5 they may use only the wave's low-level pool (`dire_rat`/`wolf`/`great_wolf`, `boar` from W6, `matted_wolf` from W8), and non-low-level heavies stay solo. Groups may set optional `spawn_point_mode`: `"single"` (default) or `"each"` (one stream per map spawn point; mob chosen once per group, per-lane count/interval/delay sampled independently, distinct spawn points). Optional `spawn_point` pins one stream to a positive 1-based map index (values above the map count clamp to the last) or `"first"`/`"last"`/`"shortest"`/`"longest"` (route polyline length in client board space 1400×780; ties use lowest index); it is invalid with `"each"`. Server spawn-point assignment is least-used biased (priority breaks ties); pinned streams resolve deterministically and increment usage; authored/escalated missing ids use the same allocator. Generated template entries also carry `interval_ms_min`/`interval_ms_max`; the client samples each inter-spawn gap independently (fixed `interval_ms` fallback for old/authored entries). Difficulty template `1` freezes wave 1, keeps the accepted compact wave 2 (two later dire_rat runs and the first wolf run use `"each"`; first wolf at 2–4 s; three boars 10 s apart from ~30 s) and compact wave 3 (all dire_rat runs and first/last wolf runs use `"each"`; great-wolf counts 12–14/15–17 starting ~0/1 s; two 8–10-boar runs at 2800 ms starting ~8/49 s, ≥15 s apart), and rewrites 4–13: `matted_wolf` debuts W4 (widely spaced), `triboar` W6, `dire_wolf` W7; low-level is wave-relative (`great_wolf` W4, `boar` W6, `matted_wolf` W8); every W5+ low-level group uses `"each"` or an explicit `spawn_point` (boar required from W5); W4 boars are single-mode and W5+ boars use `"each"`. W5–W13 target 85–95 s on the modeled two-sigma last arrival (worst-case start/count, normal sum of uniform interval draws by CLT) with a great-wolf/boar cadence ladder (W5 1200/1500 ms; W6+ single-mob caps tightening stepwise to 940/1100 ms at W13, with backdrop counts raised so the tracks cover the wave), W6 matted starting 8–12 s and sustaining late-wave coverage, W6 tri-boars 6–8 starting 20–30 s (no `"each"`), W7 tri-boars 30+ (no `"each"`), W8 first tri-boar `"each"` with rising totals, and W7+ first dire wolf 20–30 s (W10 12–30 s; its three 9-unit runs start 12/30/48 s at 3–4 s intervals) with W8+ dire totals strictly escalating. There is no fixed introduction-spacing floor. W5–W13 expanded midpoint spawn rate must strictly rise each wave, and great wolves and boars must each cover ≥95% of the first-to-last-heavy-spawn window with no effective-alive gap over 2 s. W1/W2 are the accepted hand-edited frozen snapshots. `mob_unlocks` thresholds are unchanged. Validated invariants: per-mob interval floors (`dire_rat` 650, `wolf` 800, `great_wolf` 550, `boar` 1000, `matted_wolf` 1200, `triboar` 2000, `dire_wolf` 3000 ms; no interval/group-size monotonicity), W4+ conservative-minimum nominal bounty reaches the 1000 cap on every modeled spawn-point count (above cap allowed), W5+ overlapping tracks (near-continuous wolves, great wolves shortly after and nearly as many, boars later overlapping, triad/3-low-type coverage), W8+ matted large-volume streams respecting its floor, low-level run variety with tougher low-level mobs in at least as many distinct groups, no duplicate mixed low-level group signatures in W6+, no <2/<3-type effective-alive lull over 3 s within W3–W13 spawn schedules, support/top-tier/pacing checks using a half-crossing effective lifetime, modeled two-sigma trailing single-type/low-tier tails from W4, ≥4-type and wolf/great_wolf/boar concurrency, bounded rat-only/low-level lane gaps (≤8 s), and no top-tier-only board seconds. The checker reports `Cnt/s`, `ArrMean`/`Arr2s`/`Gov`/`Tail2s` modeled arrivals (`--summary` for one compact wave table (defaults to 1 sample unless `--samples` is given), `--errors-only` for failures/pass only, `--status` for one OK/FAIL line per wave plus global, `--wave N` for actionable grouped diagnostics with concrete times/mobs/missing support and friendly layout names (no seeds/internal IDs) that simulates only wave N, `--runs` for per-run detail), heavy-window support coverage/gap (`GSup/GGap/BSup/BGap`), and expanded tri-boar/dire-wolf minimum totals per layout. `tools/td_wave_progression_check.py` verifies these (including current W1/2/3 snapshot hashes); see `server/docs/mini_game_rewards.md`. The server has no internal TD mob fallback: missing/invalid template data returns a `Tower Defense wave template missing or invalid` error.
- `game/config/manor_ui.json` - Manor UI config (`build_order` governs the build-palette button order only — it never overrides the client's display/level/affordability filters)
- `game/config/ui_textures.json` - Textured text-panel padding + optional per-file `texture_slice_px` border-image insets for `StoryText`/`GameText`, plus the required `book` geometry block (opened/trigger images, page rectangles, single-page crop, width threshold) used by the shared bestiary; there are no runtime geometry fallbacks
- `game/config/manor_river.json` - River templates (meandering polylines `points` + band `width`; seeded per-fiefdom with 0/90/180/270° rotation — see `server/tables/fiefdom_river.md`)
- `game/config/portrait_frames.json` - Decorative portrait overlay geometry: per-variant overlay `image`, `image_width`/`image_height`, and the pixel `portrait` rect the portrait is mapped into (frame drawn on top — see `server/docs/portrait_frames.md`)
- `game/config/retinue.json` - Retinue tuning: `retinue_capacity_by_level` (11 entries, manor levels 0-10; the knight is free), market params (candidates per class, max candidate level offset, grace buckets), recovery (max hours, min-deploy HP), morale contributors, sell discount, `armory_capacity`/`storage_capacity`, training (teacher/book XP grants + durations)
- `game/config/equipment.json` - Gear items: slots, member-level requirements, per-item daily upkeep, `armory_slots`, `base_value`, `city_price`, and optional `craft` (materials + duration + `tech_node`)
- `game/config/items.json` - General-storage items (books etc.): `source` (`drop`/`purchase`), `xp_grant`, `training_duration_hours`
- `game/config/tech_trees.json` - Technology trees: nodes with `xp_cost`, `prerequisites`, and `effects` (start: `unlock_recipe`)
- `game/config/combat/warbands.json` - Mission opportunities: ruleset + map + fixed warband composition + tier + `xp_base` + flavor; per-group `tactic`/`aggro_model`
- `game/config/combat/structures.json` - Temporary combat structures (barricade/spikes/wall/tower): footprint, hp, build time, per-player caps, `blocks_physical_ranged`/`blocks_magical_ranged`, garrison buff
- `game/config/combat/formations.json` - Formation shapes (line/column/wedge/circle) with spacing/rotation params
- `game/config/combat/profiles.json` - Enemy AI: per-class fight styles + group behavioral axes (tactic/aggro/engagement/retreat/siege)
- `game/config/combat/rewards.json` - Rewards pipeline: `xp_curve`, `victory_multiplier`, draw = base, morale flags, empty gold/equipment/cosmetics slots
- `game/config/combat/offerings.json` - Auto-generated PvE mission offerings: `board` (`per_tier`, `validity_hours`), `power_scale` (quantizer), `difficulty` (`band_min`/`band_max`, drawn as `ρ`), `tiers` (party ranges + barony requirement), `encounter` (`max_units`, `prerequisite_depth`, strength tuning, `eliteness` seed range/coefficients), `xp` (`per_power`/`min`), `danger_bands`, `map_pool`; monster prerequisites (`requires`) live on `enemy_combatants.json` and are validated there
- `game/config/cosmetics.json` - Premium-variety catalog (rts_design.md §15): six slots, tiers, `price_platinum`, `source`, `appearance` descriptors; **whitelist-validated** so no item can carry a gameplay key (no pay-to-win)
- `game/config/chat.json` - Chat limits/policy: per-type `limits` (max chars/lines), group policy, friend caps, `mods_see_blocked`, and the `rate_limit` block (1/s, 30/min, 100/5min + escalation/decay)
- `game/config/chat_admins.json` - Admin account-id allowlist (`account_ids`) for the chat moderation/admin endpoints
- `game/config/tower_defense/ongoing.json` - Ongoing/custom Tower Defense setup: `difficulty_options` (`1/2/3` = easy/medium/hard), `size_options[]` (`value`, `reward_pence`, optional `unspent_copper_bonus` keyed by difficulty), default difficulty/size, and difficulty coefficient.
- `game/config/translation.json` - Translation sidecar connection (`sidecar_url`, `enabled`, `detection_confidence_threshold`, `request_timeout_ms`)
- `game/config/push.json` - Web Push VAPID keyring (`vapid.current` + `vapid.keys` with optional `created_at`/`retire_at`), inert `vapid.archived` invalid-key archive, `sub`, `default_ttl`, required `notification.icon`/`badge`, and optional `delivery` (queue/workers, coalescing, 60s/hourly retry/backoff, 24h message age, 7d/domain-aware prune/tombstone, daily stats, endpoint caps, standard-domain rate-limit exemptions, per-backend domain token buckets, test-mode loopback). Keys are generated once with `tools/generate_vapid_keys.py`, repaired with `--repair` (archives invalid active entries and generates a new current key when needed), and rotated with `tools/rotate_vapid_keys.py`; server config/content deploys run `tools/check_push_config.py --require-keys`, refuse missing/invalid/mismatched keys/assets, and reject `allow_insecure_test_endpoints`. `RAVENEST_PUSH_CONFIG_JSON` / `RAVENEST_PUSH_CONFIG_PATH` override the file. See `server/docs/web_push.md`.
- `game/config/analyzer_manor_strategies.json` - **Analyzer-only** config: weighted manor build policies (heuristics) with optional min-ratio constraints, consumed by `game_balance_analyzer --sim`. Not a game config — see the `analyzer_` prefix convention below.

**`analyzer_` prefix convention:** Config files used **only** by the `game_balance_analyzer` tool (never by the game/server) live in `game/config/` and MUST be prefixed with `analyzer_` (e.g. `analyzer_manor_strategies.json`) so they are not confused with real game config. Any future analyzer-only config follows the same convention and is added to this list + validated in `tools/check_configs.py`.

**Image Directory Validation:**
- `game/images/` - Game images (auto-detected from directory structure; the `combatants/`, `buildings/`, `heroes/`, `portraits/` entity directories are validated, plus the retinue/avatar portrait pools)
- Linter validates: required directories exist and are non-empty, file naming convention
- **Portrait pools** (no catalog config; scanned + sorted at startup, **auto-rescanned when the pool directory's mtime changes** — no restart needed): `images/retinue/headshots/{male,female}/` (required, non-empty), `images/retinue/frames/{recruit,management}.png` (warn until authored; geometry in `game/config/portrait_frames.json`), `images/avatars/safe/{male,female}/` (warn until authored; gender-split). Accepted formats: png/jpg/jpeg/webp/avif. Custom PFPs live outside `images/` at `uploads/avatars/` and are never statically served.
- See README.md "Images" section for directory structure specification

### `tools/check_art.py`

Reports which art referenced by the config files is missing on disk, and exactly
where each missing file/directory belongs. Read-only — it never creates art (use
`tools/generate_placeholder_art.py` for generation). Buildings are reported
most-likely-built-first (manor-level gate, then level-1 gold-equivalent build
cost from `economy.json` import prices), so early-game art surfaces first, before
the per-category display truncation. Run from the repo root:

```bash
python3 tools/check_art.py                 # human report (missing only)
python3 tools/check_art.py --all           # also list present assets/categories
python3 tools/check_art.py --category manor
python3 tools/check_art.py --paths-only    # just the missing paths
python3 tools/check_art.py --json          # machine-readable
```

- Covers explicit config references: `fiefdom_building_types.json`
  (`image`, `level_images`, `construction_image`, convention-derived
  `<stem>-construction.<any supported extension>` candidates, `road_tiles`,
  `race_tiles`),
  `portrait_frames.json`, `mini_games.json`, `ui_textures.json` (including the
  bestiary `book` images)
  (`texture_prefix`), tower-defense mobs/towers/units/projectiles (`image_file`,
  incl. `area_effect.image_file`) + maps (`imageFilename`), weeding
  plants (`sprite.image_file` + `damage_sprites` variants)/tools/specials/maps,
  and combat maps (`image_filename`).
- Also reports the data-driven pools (`images/retinue/headshots/{male,female}/`,
  `images/avatars/safe/`) and — in a clearly-marked **legacy** group — the
  server-scanned entity directories (`combatants/`, `buildings/` without an
  explicit `image`, `heroes/`, hero skills, `portraits/`).
- By default only categories with missing art (and only the missing items) are
  printed; `--all` expands fully-covered categories and present assets.
- Exits `1` when anything is missing (CI-friendly); `--no-fail` forces `0`.

### Text context tools

`tools/check_text_meta.py` validates `game/text/en` context: every `.txt`
resolves to a class or per-file `.meta`, every `.meta` has a matching text and
non-empty content, class prefixes are lowercase snake_case, and translated
retinue name pools match the English line count with unique names. Missing
context is a warning; `--strict` makes it an error.

```bash
python3 tools/check_text_meta.py
python3 tools/check_text_meta.py --strict
```

`tools/backfill_text_meta.py` seeds missing class/per-file context from
prefix/size/content heuristics and never overwrites existing context unless
`--force`. Use `--dry-run` to preview. Review generated prose context manually;
class contexts cover the mechanical bulk.

## Config File Changes Rule

**When any JSON config file is modified:**

1. Run `./tools/check_configs.py` to verify validity before committing
2. If errors exist, fix them before proceeding
3. Update the corresponding documentation in `server/docs/`:
   - `fiefdom_building_types.json` → `server/docs/fiefdom_building_types.md`
   - `damage_types.json` or combatant files → `server/docs/combat_system.md`
   - `heroes.json` → `server/docs/heroes.md`
   - `fiefdom_officials.json` → `server/docs/fiefdom_officials.md`
   - Campaign quest files (`tower_defense/spawn_schedules/*.json`, `weeding/*_marche.json`) → `server/docs/mini_game_rewards.md`
4. Update AGENTS.md if the change affects config structure or validation rules
5. **Tower defense maps:** If adding or modifying tower defense maps:
   - Map metadata JSON files go in `config/tower_defense/maps/`
   - Map background images go in `images/tower_defense/maps/`
   - Map files follow the format in `tower_defense_map_metadata_format.md`
   - `mini_games.json` level entries reference maps by filename (e.g. `"map": "td_level_1.json"`)
   - Maps are loaded dynamically at runtime — no server restart needed
6. **Image directory updates required:** If adding new combatants, buildings, heroes, or officials:
   - Combatants: optional directional art at `images/combatants/{class}/{clip}/{set}/1.png…` (frame count discovered from the directory; `idle` = the standing pose) — see `server/docs/combat_system.md` → "Combatant Art (RTS)"; legacy flat `images/combatants/{id}/idle/1.png`
   - Buildings: config-driven manor art lives at `images/manor/buildings/` (`image` + optional `level_images`; construction art is derived as `<stem>-construction.<ext>` independently of the completed extension); legacy directory-scanned buildings use `images/buildings/{id}/construction/`, `idle/` subdirectories
   - Heroes: Create `images/heroes/{id}/idle/`, `attack/` subdirectories and `skills/{skill_id}/` for icons
   - Officials: Create `images/portraits/{portrait_id}/` directories with portrait images
   - Add at least one image file (1.png, etc.) to each required subdirectory
   - Linter will warn if required directories are missing or empty
7. **Config data-path checklist** (required for every new or changed config block):
   - Record the exact access path: config file key → server reader → API field → client reader.
   - Make every reader use that same shape: server handler, client loader, `tools/check_configs.py`, `tools/check_art.py`, and docs.
   - Add a smoke/API assertion that a non-default config value reaches the consumer; a client fallback that duplicates the shipped value is not verification.
   - When a fallback exists, prove the configured path is active separately (for example, assert the API response or change a value outside the fallback).
   - Run the config linter, art checker, and the relevant smoke test after the change.

This ensures:
- Config files remain syntactically valid
- Documentation stays synchronized with actual config structure
- The linter accurately reflects validation requirements
- Config readers (server, client, linter, art checker) agree on one access path
- A fallback cannot hide a broken config integration
- Images directory matches config changes

## Current Session Context

### Goal
Build the full game progression and content system with a working tower defense minigame and polished gameplay loop.

### Progress

#### Done
- **TD per-wave gold cap + client/server alignment**: `mini_games.json`
  `tower_defense.round_gold_limit` (per-level overrides, default `1000`) is
  resolved at kickoff and persisted in `game_sessions.round_gold_limit`
  (game migration `0002`). The server sends `round_gold_limit` and the
  wave-start `placements` snapshot on kickoff/resume/advance/game-over. The
  client projects the HUD from `max(0, wave_start_gold +
  min(earned_this_wave, limit) - placement_cost + refund)`; selling refunds
  80% everywhere, upgrades use `upgrade_cost[old_level]`, and death-spawn
  kills count in real time. On a won wave the server derives the bounty from
  the schedule, `leaked_enemies`, and the `spawn_on_death` tree, capped at the
  session limit. Resume restarts the wave, restores OPFS placements, and
  charges in-wave placements by the exact diff; gold/lives/kills are not
  persisted. Forfeit always ends the server session, so the next attempt
  starts at wave 1. Placement IDs reserve `max(restored)+100` and advance by `100`
  each wave. Basic server placement validation now scales normalized map data
  to board units and checks config lookup, bounds, exclusion zones, path
  corridor, and overlap. Help text mentions the per-wave bounty cap. Docs:
  `server/docs/tower_defense_gold.md`, `server/tables/game_sessions.md`,
  `api/tdRound.md`.
- **Transparent auth refresh + TD completion recovery**: `authenticatedPost`
  now treats any HTTP 401/auth body as refreshable, uses token generations so a
  late 401 retries with an already-refreshed token instead of refreshing twice,
  and waits through transient refresh failures behind a global reconnect
  overlay. Only `invalid_refresh_token` reaches the app as `SessionExpired`.
  `tdRound` completions carry a stable `request_id`; `game_sessions` stores
  `last_td_request_id`/`last_td_response` (game migration `0003`) so a replay
  returns the stored response and cannot advance twice. The kickoff map is
  pinned in `map_json` for resume and completion validation. TD advance/end
  requests are retried idempotently, split from the post-success UI apply, and
  never route to tasks/hydes on auth/transport failure. Per-wave flags are reset
  in `setupGame`, and resume now resolves projectile image URLs. Docs:
  `docs/auth.md`, `api/tdRound.md`, `server/tables/game_sessions.md`.
- **Null-safe JSON field helpers + TD completion hardening**: new
  `server/JsonHelpers.hpp` provides `null_safe_json_field`, `try_json_field`,
  `json_field_or_default`, string/object/array helpers, safe object iteration,
  and non-throwing loose JSON parsing. It distinguishes missing/null (default or
  `nullopt`) from wrong-type (strict, optional, or lenient) so required fields
  can still fail closed. The TD completion path now reads `request_id`,
  `lives_lost`, `leaked_enemies`, `placements`, persisted placements, pinned map
  JSON, placement fields, map zones/waypoints, and `becomes` through the helper;
  `"becomes": null` now means "no upgrade" instead of throwing
  `type_error.302`. Reserve/import handlers, fiefdom import settings, TD image
  URLs, `cost_suffix`, and unit-unlock milestones were migrated. Tests:
  `server/JsonHelpersTest.cpp` (`json_helpers_test`) and
  `server/TDGoldCalculatorTest.cpp` (`td_gold_calculator_test`). SRV-1 is
  complete: request/WebSocket/persisted boundaries now use helpers or explicit
  same-field guards. The build action payloads, Weeding board cells, retinue/
  loadout/forge/training blobs, staff/chat request text, invitation filters,
  combat command fields, and WS auth payload were included. Trusted
  linter-validated config, generated JSON, and typed codec structures were left
  unchanged. Docs: `server/docs/json_helpers.md`.
- **Guided tours**: SimpleGame's tour primitive is wrapped by an ID-based
  Ravenest tour engine. `game/config/tours.json` owns tour content, optional
  `level_ids` scoping, and step target descriptors; the engine maps
  `td.spawn_area`, `td.destination_area`, `td.wave_button`,
  `wd.tool:<config_id>`, `wd.first_weed`, and board/screen rectangles to live
  SimpleGame targets. Per-character
  `character_tour_progress` records version/status (`started`/`completed`/
  `skipped`); version bumps re-arm auto-start, a same-version `started` row
  re-arms auto-start after a reload, and terminal status never downgrades.
  `GuidedTourHost` loads catalog/text/progress, filters by level, mounts
  `TourOverlay`, and handles auto-start/replay. Control labels resolve
  through the text system, and all tours disable Skip and Escape skip. Read-only
  Assarter targets use SimpleGame's `blocked-target` mode (visible spotlight
  hole, blocked canvas input); pointers are opt-in and only used on actionable
  steps; all tours use `dim_color: rgba(8, 10, 14, 0.45)`. A step may set
  `advance_on_action` to defer its advance to a game signal instead of the press
  that starts the action: the engine maps it to SimpleGame's
  `completion: "host"`, `first_cut` waits for `tool_action_complete`, and
  `WeedingGame` opens/closes an action window with the host's
  `begin_action`/`complete_action`, which suspend and resume the overlay around
  the tool animation. Suspension removes the dimmer, card, and input shield, so
  the game gates cells and every HUD button on one `is_input_locked()` predicate.
  A rejected completion leaves the step with Next available. `wd_first_furrow`
  closes on `par` (par plus the cover-crop note); a separate non-auto
  `wd_first_harvest` is started from the level-1 win branch via
  `start_tour_once`, highlights `wd.finish_button`, and is suppressed by
  terminal progress (`should_show_tour_once`). The initial tours are
  `td_first_steps` for Tower Defense and nine level-scoped `wd_*` tours for
  Assarter; the old OPFS `td_intro_seen`/`wd_intro_seen` paths are removed.
  Docs: `server/docs/guided_tours.md`; APIs:
  `api/getTourCatalog.md`, `api/getTourProgress.md`,
  `api/updateTourProgress.md`; table:
  `server/tables/character_tour_progress.md`.
- **Manor onboarding**: `ManorMenu` (hub activity `#/activity/manor`; a
  standalone SimpleGame screen, not a `MiniGameContainer` game) now has two
  sequential one-shot onboarding gates. The story card ("Your Manor", body
  `manor_intro`, `ui_manor_intro_title`/`ui_manor_intro_begin`) is gated by
  `player_game_state.manor_intro_seen`, dismissed via
  `/api/acknowledgeManorIntro` and returned by `/api/getPlayerState` (game
  migration 5, `game-manor-intro-seen`); the old browser-local
  `manor_intro_seen` OPFS flag is gone, so the card shows once per character.
  The read-only `manor_first_steps` tour (game `manor`) auto-starts only when
  that card is dismissed **and** the manor house has finished building
  (`manor_level >= 1`), via a derived `tour_ready` that the host may flip
  minutes after the screen opens. Seven steps: intro card, manor house, HUD
  column, Build, Economy, Production, Reeve. Every targeted step is
  `blocked-target` with no pointer, and `on_tour_started` clears panels and any
  placement ghost first. A new `rearm_on_version: false` tour field makes this a
  true one-shot (any terminal row suppresses it, even after a version bump); it
  has no replay control. Targets live in
  `client/src/manor/manor_tour_targets.ts` (`manor.board`, `manor.manor_house`,
  `manor.hud`, the HUD button ids, and the `manor.building:<type_id>` family),
  all resolved on demand because `renderBuildings()` recreates board objects.
  Docs: `server/docs/guided_tours.md`, `api/acknowledgeManorIntro.md`;
  regression: `tools/manor_tour_targets_test.mjs` (config IDs resolve against
  the registry).
- **Wolf Marche starter swap + near-path snapping**: `unit_unlocks.json` now starts with the swordsman and grants the shortbow archer at level-1 completion; `ui_unit_shortbow_archer` text added. Optional `path_snap_distance` (board units, `0`/absent off) enables near-path placement snapping; swordsman/alchemist are set to `50`. `client/src/minigames/tower_defense/path_snap.ts` resolves the closest legal offset on the pointer's side only, with engage/release hysteresis and no opposite-side fallback. A blocked pointer-side position holds the last valid same-side snap for placed-unit drags; new placements do not snap when the pointer side is blocked. `TowerDefense.svelte` applies it to the palette ghost/release, click-to-place, native click-drag, and placed-unit drags; saved placements are not re-snapped. Optional normalized `anchor` (`{x, y}`, default bottom-centre `{0.5, 1.0}`) makes the logical placement/snap point configurable; the swordsman uses `{0.5, 0.97}` so the snap point sits between its feet. Optional `path_clearance` overrides the path-centreline distance used by both collision and snapping; the swordsman uses `34` (derived would be `36`), the alchemist stays derived. `client/src/minigames/tower_defense/piece_anchor.ts` holds the pure anchor math; `tools/check_configs.py` validates `unit_unlocks.json`, `path_snap_distance`, `anchor`, and `path_clearance`; docs: `server/docs/tower_defense_units.md`. No server/unlock-calculator change.
- **Staff account navigation**: the staff account detail view now has an **All accounts** breadcrumb, and the route is the source of truth for list/detail: browser Back, the Accounts tab, and the breadcrumb clear `selected_account`; `#/activity/staff/accounts` always shows the list. Async account loads are sequenced so a stale response cannot reopen a detail view. `stafflist` is now recognized by route sync, so reloading it no longer falls back to Accounts. Docs: `docs/staff_console.md`.
- **Account-first signup + character creation**: `/api/createAccount` now creates only the account and returns `characters: []`; authenticated `/api/createCharacter` creates the first character (safe-name words + sex) and initial player state. `CreateCharacterPage` is shown for authenticated accounts with no characters; it hosts the name, sex, and shared 18+ verification request before the portrait/path steps. `ProfilePanel` reuses `AdultVerificationRequest`; the explanation now explicitly covers user-supplied names and profile pictures. Existing smoke helpers create a character after account creation, and `tools/account_first_signup_smoke.sh` covers the flow.
- **API session contract cutover**: access tokens are no longer written into endpoint `data`. Login, account creation, and auth refresh return `session.access_token`; ordinary authenticated responses carry no session. The REST handler signature and `ApiHandler` map no longer carry `new_token`, and all `data["token"]` writes/helpers were removed. Client auth reads `session.access_token`; refresh stores the in-memory token and `authenticatedPost` consumes future rotations. Contract: `server/docs/api_contract.md`; smoke: `tools/api_contract_smoke.sh`.
- **PWA installation + install guidance (F13)**: the Pages shell now has a committed manifest, generated 192/512/maskable PWA icons, Apple touch/favicon outputs, iOS standalone metadata, and always-revalidate manifest headers. `tools/generate_pwa_icons.py` derives every size from `game/images/ui/pwa_icon_1600x1600.webp`; `client/public/icons/` is gitignored, and Pages-enabled installs regenerate icons into `client/dist` and run `tools/check_pwa.py`. `InstallAppCard.svelte` shows a permanent Settings card and a Hub card that is permanently dismissable per browser via `localStorage` (never account/DB state). The existing push worker registers at startup and keeps a navigation-only network passthrough fetch handler; it has no offline shell or asset/API caching. Docs: `docs/pwa.md`; iOS installed-app Web Push remains a documented manual release check because no iOS device is available here.
- **Standalone textured text overlays**: `StoryText`/`GameText` gained `overlay` mode (`on_dismiss`, `continue_label`, `button`) and now render inside `TextOverlayFrame` instead of `DialogOverlay`. The Continue button lives inside the silk/vellum texture and can use an optional image plaque (`ui_textures.json` `button`, with `image_slice_px` for a CSS `border-image` 9-slice) or the `button` prop. The backdrop scrolls the whole textured panel so background, text, and button stay in sync. `DialogOverlay` remains for form dialogs; unused `ParchmentOverlay` removed.
- **Text texture 9-slice + content-driven selection**: `StoryText`/`GameText` choose the texture whose native aspect best matches the panel, but selection is driven by the **content size**, not the currently applied frame: each candidate's final panel height is derived from content height + safe padding, then scored (mild height tiebreak + current-texture hysteresis). This makes selection deterministic and prevents the texture/height feedback loop that could alternate between short and tall silk textures. The panel is rendered with CSS `border-image` rather than stretching the whole image. Per-file `texture_slice_px` in `ui_textures.json` supplies the source-pixel insets; `/api/getUITextures` returns `slice_vertical_px`/`slice_horizontal_px` per texture. Component padding remains the text safe area, and the client uses `max(padding, slice)` as the total inset, so thick frames never overlap text. Shared math lives in `client/src/lib/text_texture.ts`; measurement writes are idempotent (plain last-texture/last-layout caches + field-by-field layout comparison). `check_configs.py` validates the new config field; `story_text` now declares `texture_prefix` so `check_art.py` checks the silk pool. This also fixes the mobile border squashing caused by the old height-only selection + `background-size: 100% 100%` path.
- **Non-adult account creation + Profile identity editors**: `/api/createAccount` no longer accepts `adult`, `displayName`, or `digitalCredential`; new accounts always start non-adult with their safe name. The removed creation-time Digital Credentials design (including the Brave `brave://flags/#web-digital-credentials` caveat, protocol list, request/verifier shapes, error codes, and UI copy) is preserved in `docs/adult_verification.md`. Profile now hosts adult custom-name and safe-name editors alongside custom/safe portraits; custom sections appear first for adults and are hidden for minors. `updateCharacterProfile` supports `clear_display_name`, unique safe-name regeneration without self-renaming, `name_locked`, and keeps the visible name following the safe name when no custom name is set. New `tools/profile_smoke.sh`/`.mjs`.
- **PostgreSQL portability audit fixes**: staff account search uses `EXISTS` instead of `LEFT JOIN + DISTINCT` (PostgreSQL rejects `DISTINCT` with an unselected `ORDER BY` column); chat relation/read counters use `GREATEST` instead of SQLite scalar `MAX(a,b)`; platinum transaction IDs are read back by idempotency key instead of `LASTVAL()` after `INSERT OR IGNORE`; user-facing staff/chat searches use `ILIKE`; invitation generation takes a transaction-scoped advisory lock so count-then-insert limits remain serialized, and invitation insertion retries use `ON CONFLICT DO NOTHING` because a PostgreSQL unique violation aborts the transaction. Documented in `docs/database.md`; staff smoke covers mixed-case and character-name search.
- **Auth refresh route + logging**: `/api/auth/<action>` is normalized to `auth<Action>`, so `/api/auth/refresh` and `/api/auth/logout` reach their handlers instead of falling through to `token_missing`. Server logs `[authRefresh]` start/rejected/ok lines (IP, cookie/token presence, reason, account/session, duration; tokens never logged) and warns on unrouted auth paths; the client logs `[auth]` refresh attempts, statuses, retry delays, and terminal failures. Regression: `tools/auth_refresh_smoke.sh`.
- **Operational diagnostics**: `fetch_logs.sh` (generic filtered/redacted compose/container logs), `diagnose_auth.sh` (refresh-cookie classification), and `deployment_status.sh` (fast app/DB/HTTP/log status) are installed under `${SERVER_PATH}/tools/`; they share `_deploy_common.sh`.
- **Staff CLI role presets**: `staff_admin roles` prints a concise preset table, `role <id>` / `roles --verbose` show capabilities, `superuser` and `staff` aliases map to `superadmin` and `customer_service`, and schema-init `NOTICE` spam is suppressed.
- **Resilient auth refresh + hub/profile polish + server tools**: the client retries transient `/api/auth/refresh` failures with backoff, preserves the session on network/5xx/429, and clears it only on `401 invalid_refresh_token`; Hub Support moved to a footer and every activity blurb is text-system driven; Profile has a required-note 18+ verification support request plus a browser-local months/years dismissal; `install.sh` installs `verify_deployment.sh`, `restart_deployment.sh`, and `staff_admin`/`invite_admin` wrappers under `${SERVER_PATH}/tools/`.
- **PostgreSQL + threading rewrite (Phase 1)**: SQLite is gone. Four PostgreSQL databases (`ravenest_game/chat/staff/invites`) use the baseline in `server/db/BaselineSchema.hpp`; the legacy streaming SQL adapter and the typed `db::` layer (`value/result/row/connection_like/transaction`, `postgres_connection`, bounded per-DB executors) are in place. API handlers run on an 8-thread pool and return through `loop_dispatcher`; the refresh-cookie auth flow uses Argon2id + `user_sessions`; invite-only pre-alpha has `invite_admin`; local avatars use content-addressed capability URLs; voice is STUN-only with explicit failure text. Ops/docs: `docker-compose.yml`, `ravenest.env.example`, `tools/init_postgres.sh`, `tools/backup_postgres.sh`, `docs/database.md`, `docs/threading.md`, `docs/auth.md`, `docs/postgres_operations.md`, `docs/translation_sidecar.md`. Runtime verification awaits a host with PostgreSQL; compile + client/text checks pass.
- **Reeve advisor**: a manor HUD panel backed by `/api/getReeveReport` (text ids only). The endpoint runs a lazy real tick, then projects one full day through the economy engine in a rolled-back transaction so advice never advances the fiefdom. Reports cover treasury, stores, production, land, water, morale, retinue, and trade with card/panel drill-downs, plus exactly one style-weighted recommendation (build/upgrade/convert/road link/set reserve/set import/set output rate) or an informational hold. Placement avoids reserved road corridors, prefers road-connected sites, and anchors speculative roads via dangling road ends. `economy_report.building_status` feeds both the Reeve and the building card; `demand` distinguishes consumed from unsupplied. Config: `game/config/reeve.json`; engine: `server/Reeve*.{hpp,cpp}`; client: `ReevePanel.svelte`, `ReeveText.svelte`, `reeve_text.ts`, `reeve_actions.ts`; docs: `api/getReeveReport.md`, `server/docs/reeve.md`; smoke: `tools/reeve_smoke.sh`.
- **Offline translation context + localized retinue names**: free-form English
  `.meta` context lives beside English text and in prefix-based
  `game/text/en/classes/*.meta`; all matching classes inherit broadest-first,
  then the per-file sidecar adds specifics. `tools/generate_translations.py`
  wraps the combined context in `<context>`, detects missing **and stale**
  translations via mtimes (source, class/per-file context, global context), and
  validates proper-name pools. `tools/check_text_meta.py` validates resolution
  and name-pool line counts. At runtime `RetinueMarket` reads
  `names_<class>_<gender>` through `TextManager` in the account language
  (English fallback); offers carry `name_language`, hire validation uses that
  pool, and existing hired names stay fixed. Docs: `game/text/README.md`,
  `docs/retinue_design.md`, API/table docs; smoke:
  `tools/retinue_names_smoke.sh`.
- **Game staff console, shared audit journal, support tickets, and notifications**:
  staff are normal accounts with `ravenest_staff` records and capability roles
  (`staffGetContext`, `staff_admin` CLI grant/revoke only). The shared
  append-only journal covers staff actions and scoped chat moderation, with
  preflight + compensating undo (`staff.undo`), pending recovery, sensitive-read
  events, and reversal notifications. Support is account-level/text-only
  (`support_tickets`, internal notes, read cursors, support lock), and
  notifications are system-generated with unread badges. Staff hub card is
  visible only to staff; Support is a muted utility. Exact avatar SHA-256 bans
  block byte-identical re-uploads. Docs: `docs/staff_*.md`, `docs/support_tickets.md`,
  `docs/notifications.md`; smoke: `tools/staff_smoke.sh`.
- **Staff monthly-pass tooling**: staff can grant a per-character monthly pass
  for arbitrary 31-day months or mark it permanent, and revoke it
  (`character.manage_monthly_pass`; `staffGrantMonthlyPass` /
  `staffRevokeMonthlyPass`). The current entitlement lives in
  `character_monthly_pass`; every grant, revoke, and undo restore appends to
  `character_monthly_pass_log` with source (`staff_grant`, `staff_revoke`,
  `staff_undo`, future `purchase`/`promo`) and reason. Both actions are in the
  shared staff journal and undoable. Purchase fulfilment, player-facing status,
  and monthly-pass content remain deferred. Docs:
  `server/tables/character_monthly_pass.md`,
  `server/tables/character_monthly_pass_log.md`; smoke: `tools/staff_smoke.sh`.
- **Minor content visibility (server-enforced)**: viewer-relative projection in
  `server/Visibility.{hpp,cpp}` + `server/chat/ChatService.cpp`. Minors receive
  only safe names/avatars/messages/barony names+tags/`minor_safe` reactions+GIFs;
  minors author only safe catalog IDs. Hidden custom messages do not affect
  unread/preview/mention/push. Group chats are adult-only; minors never use voice.
  Barony `accepts_minors` + safe name/tags are mandatory; custom text is
  adult-only. Fiefdoms are unnamed. Adult status is CS/DC only via
  `staffSetAdultStatus` (public override removed). Demotion scrubs identity and
  tombstones every message by every account character with staff-only forensic
  copies in `message_deletions`. New catalogs `safe_messages.json`,
  `safe_barony_names.json`, `safe_barony_tags.json`, `safe_reactions.json`,
  `safe_gifs.json`, `safe_ban_reasons.json`; new endpoints `getSafeContent`,
  `setBaronyAcceptsMinors`, `staffSetBaronyIdentity`, `staffSetAdultStatus`,
  `staffGetDeletedMessages`. Canonical policy:
  `docs/minor_content_visibility.md`. Smoke: `tools/minor_visibility_smoke.sh`.
- **Multi-round system**: Each level in `mini_games.json` has a configurable `rounds` field (3-8 per level). Server tracks current_round in game_sessions. On win, if more rounds remain, server returns `next_round: true` with fresh `spawn_schedule` instead of ending the game. Client shows "Round N/M" indicator, clears enemies between rounds, and offers "Next Round" button or auto-advance after 2s delay.
- **Campaign reward overrides + payout**: Campaign quest files (`tower_defense/spawn_schedules/*.json`, `weeding/*_marche.json`) may define `default_level_reward` and `completion_bonus`, plus per-level `reward`, overriding the `mini_games.json` defaults. Campaign rewards pay once on first completion to the fiefdom via `credit_fiefdom_resource_map`; replays are server-allowed but return `rewards: {}` and pay nothing. All four current campaign quests configure zero rewards/completion bonuses; regular/replay mini-game events keep their reward pools. The client hides zero reward entries and locks completed campaign levels (grid + route guard). Docs: `server/docs/mini_game_rewards.md`.
- Created `text/` directory with translation system
- Created `game/config/` with tower defense configs (mobs, towers, units, projectiles, maps)
- Built server with auth, game sessions, TD round lifecycle
- Built client with Svelte 5 + SimpleGame engine integration
- **SimpleGame collision system**: Projectiles now use `onCollisionWithEnemy()` callbacks instead of manual `dist < 12` — engine's quadtree handles bounding-box overlap detection
- **Projectile config**: New `game/config/tower_defense/projectiles.json` with width, height, speed (1600 = 4×), image_file, `forward_vector`, and `sprite_up_vector`. Server sends it in TD kickoff response
- **Engine movement**: Projectiles move via `doMovement()` using `direction_x/direction_y` + `velocity` (set by `setOrientationTowards()`). `projTick()` only updates homing direction
- **Mob sprite mirroring**: each mob class gets both `defaultSpriteForwardVector` and `defaultSpriteUpVector` from the config `forward_vector` / `sprite_up_vector`, defining the source art's local frame. SimpleGame maps that frame to the movement direction and screen-up on every draw, so source art may face any direction (the dire rat faces left). The two vectors must be perpendicular and non-zero; `tools/check_configs.py` enforces this for TD mobs/projectiles. No opt-in flag (the old `mirrorOnDirection` no longer exists in the engine)
- **Soldier sizes**: Bumped +50% (archers 48×48, others 54×54)
- **NaN destination fix**: Removed `rename_field(wp, "x", "x")` self-rename that destroyed waypoint x coordinates
- **Pause button**: Added sidebar pause button using SimpleGame's exported `togglePause()`/`isPaused()`/`onPause`/`onResume` API
- **Forfeit handling**: `forfeitGame()` now always ends the server session so a forfeit cannot resume the old wave; the next attempt starts at wave 1
- All `console.debug` → `console.log` for visible debug output
- **Barony honor naming**: Capturing the aspiring barony's honor name up front. `player_game_state.honor_name` (new column + migration) is captured by `/api/startBaronTrack` (required, ≤ 64 chars, **hard** case-insensitive uniqueness against `baronies.name` — not a warning), prefilled (editable) into `/api/createBarony`, substituted for `{honor_name}` server-side in `getCharacterTexts`, and shown on `barony_patent_earned.txt` via a `DialogOverlay` on `baron_right_earned` before the create form. Name dialog lives in `LandPatentPanel` (text-system strings); `createBarony` duplicate check now `LOWER(name)=LOWER(?)`.
- **Penny market + peasant economics**: Peasant Cottage produces **74 grain/day** and costs **36 grain/day** upkeep (net +38/day, auto-sold above reserve). Grain is a **penny-market** resource: `import_prices.grain = {"shillings": 1}`, so imports deduct from `fiefdoms.silver_pence` and excess auto-sells to it at 6 pence/unit (50%). Engine now loads/uses `silver_pence` in the economy tick (imports+exports+persist), reports `net_silver` and `{amount, pence}` export entries. Currency switched to standard medieval: **12 pence/shillng, 20 shillings/pound, 240 pence/gold** (`economy.json`, `Money.hpp`, mini-game reward formatting). Client shows the silver balance + pence-aware export/reserve labels.
- **Per-commodity export pricing**: Export price resolves per resource with precedence `export_prices[resource]` (explicit gold/pence sell price) → `export_sell_multipliers[resource]` (ratio of import price) → global `export_sell_multiplier` (0.5). Engine resolves the unit sell value in the resource's market currency; linter validates both new maps in `economy.json`.
- **Multi-output buildings + per-output rates**: A building may define an `outputs` array — each output with its own `inputs`, a `min_level` unlock, and a per-player rate (0..1). The blacksmith now produces `ironwork` (level 1+) and `fancy_ironwork` (level 2+, 2× iron input), both simultaneously at level 2+. Engine uses per-output plans: each output is gated by its own input-satisfaction ratio, rates scale output + inputs (0 = off). `fancy_ironwork` added as a real fiefdom resource (column + migration + full plumbing). Rates stored in `fiefdom_buildings.output_rates` (JSON), set via `/api/setBuildingOutputRate`; client has a Production Rates panel in `ManorMenu` with per-output sliders.
- **Metalworking economy + household grain**: Every craft building (peasant, blacksmith, collier, woodcutter, wood_hewer) is a self-contained household — produces **18 grain/day** and consumes **36 grain/day** via `daily_cost`, plus a small `ironwork` tool upkeep (home_base 20, peasant 1, woodcutter 5, wood_hewer 5, miller 5, collier 2). Blacksmith output scaled to **100 ironwork/day** (input-gated on charcoal 100 + iron 40 per day; no separate charcoal `daily_cost`, so one collier's 120 charcoal nets ~+20 vs one blacksmith); collier charcoal 120 (wood 80 input), bloomery iron 20 (charcoal 30 input), woodcutter wood 20 — so ~5 bloomeries + ~9 colliers feed one full blacksmith, and one blacksmith covers ~50 peasants + 2 woodcutters + 2 woodhewers + a miller + a few colliers + the home base. **Prices deflate with production** (anchored to grain at 1 shilling ≈ 0.05 gold): wood 0.03, charcoal 0.03, iron 0.06, ironwork 0.02 import. **Ironwork exports sell at 25% of import** (`export_sell_multipliers.ironwork = 0.25`), other resources at 50%. `default_reserves` scaled up (grain 150, wood 100, steel 50, bronze 25, leather 25, mana 10, charcoal/iron/ironwork 50, fancy_ironwork 10).
- **Realtime combat scaffold**: Server-authoritative RTS over WebSocket `/ws/combat` (same port 2290) — matches live entirely in RAM (`server/combat/`), one worker thread per battle from a bounded pool (`--combat-sim-threads`), 10 ticks/s with entity-level deltas + full snapshots every 25 ticks, pluggable codec (`combat_codec`; `json_codec` default with hand-rolled fast serializer, `binary_codec` placeholder), uWS pub/sub topics for broadcast (`match:<id>`, team chat, per-player voice signaling), PostgreSQL writes deferred to the loop thread (`Loop::defer`). REST surface: `combatCreate`/`combatJoin`/`combatList`/`combatGetConfigs`/`combatMatchmaking` (stub)/`getRetinue`. **Retinue defined now**: new `retinue_members` table (knight = character, auto-created; units come from the manor's `train_troops` stub later), casualties persisted after matches per ruleset death handling. Configs: `combat/rulesets.json` (skirmish PvE **wounded**/no-death + scrimmage PvP respawn) and `combat/maps/meadow.json` (16×16 with normalized spawn points, tile_costs cost grid for future pathfinding, lenient parse — unknown fields preserved, linter warns not errors). Client: `src/combat/` — CombatScreen (lobby→battle→results), CombatNetClient (first-message auth, backoff reconnect), CombatGame (SimpleGame canvas, entity store + interpolation, select/move), CombatHud, CombatChat (team), CombatVoice (WebRTC mesh, WS-relayed signaling, STUN placeholder), MatchLobby (create/join by code). No hub cards — combat is reached through game flow later (module kept for future integration). Vite proxies `/ws` (ws:true); nginx needs Upgrade headers + long timeouts (server README).

- **Hash-based history routing**: In-app navigation is URL-driven via `client/src/lib/router.ts` — `#/` hub, `#/activity/<id>[/…]` (arbitrary-depth nested sub-routes, e.g. `#/activity/chat/thread/42`), `#/game/<game>/<level>`. Components read `route_store` and call `navigate()` / `replace_route()` (redirects: game complete/error replaces the game entry so Back doesn't re-enter it) / `go_back()` (in-app Back buttons). Entering an activity/game from an empty/foreign URL pushes a `#/` hub entry first so browser Back always lands on the hub grid. Reload restores the screen from the URL; mobile app-switch fires no hash events and never disturbs the open screen. The old OPFS `last_activity` restore is gone; barony create/join → hub, baron-track start → `#/activity/tasks`. Backing out of a mini-game mid-round leaves an active session that the server resumes on next kickoff (existing logic).
- **Manor loading fixed**: Two bugs kept the manor at an infinite "Loading Manor…" spinner. (1) `/api/getBuildingConfigs` is authenticated; the client now sends `auth` (it previously called without credentials, got a `needs_auth` response with no `error`/`data`, silently returned `undefined`, and `Object.entries(undefined)` in `ManorMenu.setupGame` threw). (2) `whenLoaded(setupGame)` was registered *after* `initEngine(canvasEl, debugDiv, false, () => {})` — initEngine's synchronous first loop closes the one-shot "all classes loaded" gate, so a late-registered `whenLoaded` never fires and `loading` stays true. Fixed by passing `setupGame` as initEngine's 4th argument (the documented pattern in SimpleGame/Embedding.md, matching TowerDefense/WeedingGame/CombatGame) and removing the `whenLoaded` call. The server now also serves `/images/manor/*` (background + building sprites). `getBuildingConfigsRequest` takes `{ username, token }` and throws on missing data; the manor loading spinner has a Back button as an escape hatch.
- **Manor auto-build + construction**: On first entry, `ManorMenu.initialize` checks the fiefdom state and, if no `home_base` building exists, auto-places one at (0,0) — free (config `*_cost[0] = 0`), with `construction_start_ts` set to now so the construction timer starts on first entry and the server auto-levels to 1 after `construction_times[0]` on the next fiefdom time-update. `/api/Build` requires `character_id` (ownership check against `fiefdoms.owner_id`); `buildRequest` sends `$currentCharacter.id` from both the auto-place and toolbar `placeBuilding`. Construction progress bars compute live time via the `setProgressBar` getter (re-evaluated every frame), so the manor house visibly builds over 60s. Auto-place failures are `console.log`-ed (not silent).
- **Manor roads**: `road` is a 1×1 building type (max_level 1, instant build via `construction_times[0] = 0`, costs 1 silver pence via `silver_pence_cost`). Roads auto-tile: the client picks a base image from `road_tiles` using the connectivity masks in `road_tiles_canonical` (n/e/s/w per side) and rotates it with `setOrientation` (procedural canvas tiles in `ManorMenu.svelte`; `tools/generate_road_tiles.py` can emit PNGs for real art later). Road-network morale: buildings with `road_morale` (`boost` + `distance`) radiate points along orthogonally-connected road tiles (BFS in `Morale::computeRoadMoralePoints`); each building touching an in-range road tile gets `boost` points, stacking additively (a source never boosts itself), and the economy tick multiplies that building's outputs by `1 + points × economy.json.morale_production_multiplier` (default 0.02). `boost` is either a flat scalar or a level-indexed array (index `level - 1`), so sources like the `well` chain scale with upgrades while legacy sources stay flat. `getFiefdom` returns `road_morale` (building_id → points) and `morale_production_multiplier` when buildings are included; the Production panel shows the resulting "+X.X% production". Silver-pence build costs are deducted/refunded through the full build/demolish/move/upgrade cost paths.
- **Well chain (road-morale utility)**: 1×1 utilities sharing `class: well` and `exclusive_group: well` (max 1 per fiefdom), each `max_level: 5`, linked by `built_from`: `well` (Simple Well, manor 1, boost `[1.0, 1.05, 1.1, 1.15, 1.2]`) → `stone_well` (Stone Well, manor 3, `[1.5, 1.55, 1.6, 1.65, 1.7]`) → `covered_stone_well` (Covered Stone Well, manor 6, `[2.0, 2.05, 2.1, 2.15, 2.2]`); distance 10, yielding +2.0%→+2.4% / +3.0%→+3.4% / +4.0%→+4.4% at `morale_production_multiplier: 0.02`. `road_morale.boost` accepts scalar or level-indexed arrays; scalar legacy sources stay flat. `getFiefdom` also returns `morale_production_multiplier`, and the Production panel displays fractional percentages (2%, 2.1%, ...). Conversion uses the standard `built_from` 80% credit. Art: `well.webp`, `well-construction.webp` (Simple Well); `stone_well.webp`, `stone_well-construction.webp` (Stone Well); `covered_stone_well.webp`, `covered_stone_well-construction.webp` (Covered Stone Well).
- **Water power scaffold**: Per-fiefdom rivers (lazy-seeded from `manor_river.json` templates — meandering polylines in a corner band, rotated 0/90/180/270° deterministically by fiefdom id; stored in `fiefdom_river`), the 8×8 **mill_pond** (water_source; `pond_types` earthen 2 / timber 4 / stone 6 capacity, each with levels; type upgrade via new `/api/Build` action `upgrade_pond_type`), **head_race** (wooden, 2w + 2d, 10s build) and **tail_race** (1d, instant) 1×1 auto-tiling connectors (`race_tiles`/`race_tiles_canonical`), the `water_powered` building flag + a sample **mill** (grain output gated on power). `Water::computeWaterPower` (new `server/WaterNetwork.cpp`): active pond = footprint touches river; head-reach BFS over head-race cells from the pond; tail-reach BFS over tail-race cells from the river; powered = drained ∧ fed by a pond with spare capacity (greedy by building id). Economy tick skips outputs of unpowered water buildings (daily_cost still applies); `getFiefdom` returns `river_cells`, `water_power`, `water_power_detail` (powered_by + pond_load). Buildings can't overlap river cells (build-time rejection). Pond cost/construction arrays resolve from `pond_types[pond_type]` (new `Validation::getBuildingArrayField`/`getNextLevelCost`/`getBuildingMaxLevel` used by upgrade, construction-completion, refund, and cumulative-cost paths — this also **fixes a latent bug** where `/api/Build` upgrade costs used `gold_cost`-style keys instead of resource names, so upgrades effectively never charged/deducted). Client: procedural water tiles + race auto-tiling (generalized channel tile helper), river-overlap rejection in the placement ghost, green/red powered dot on water-powered buildings, a `Type · load/capacity` label on ponds, and construction progress bars that resolve per-pond-type `construction_times` (`getConstructionTimes` in `ManorMenu.svelte`).
- **Manor rendering fixed**: The manor now uses SimpleGame's newer `setViewportSize`/`setCameraPosition` (canvas = displayed size → no aspect distortion; camera centered on the board = manor house). `g2b`/`getRect` were changed so a building's **center** sits on its cell — `home_base` at cell (0,0) is exactly at the board center (was corner-at-center). The world-space `resText`/`mlText` HUD text was removed; the **Main** button (returns to hub; text id `manor_main_btn`), **Build** toolbar toggle (text id `ui_manor_build_btn`), and the **Economy**/**Production** panel toggles (text ids `ui_manor_economy`/`ui_manor_production`) are all SimpleGame **HUD** objects (`obj.hud = true`, screen-space, `simplegame.ts` commit 9df44fc) fixed to the viewport regardless of panning. All four live in one top-right `Column` (`actionCol`, 140×40 each, stack order Economy → Production → Build → Main), styled with the engine's newer button APIs to match Bootstrap `btn-outline-light` but with a **semi-opaque** fill — `color '#212529'` at `backgroundOpacity 0.55`, `foregroundColor '#f8f9fa'`, `cornerRadius 6`. The Economy/Production buttons highlight to Bootstrap primary `#0d6efd` while their panel is open (`setBackgroundColor`, which re-derives hover/click). The panel cards anchor below the stack via a `panelTop` bound to `apply_viewport()`. The build column is **hidden by default** and revealed by the Build toggle; its buttons are 280×56 with the icon **left** of the text, sized to a **fixed height of 32px preserving aspect ratio** (`setAspectIconSize` reads `naturalWidth`/`naturalHeight` — building art is not square), same glassy style, and labels come from the text system (`ui_building_<type_id>`, e.g. `ui_building_blacksmith`) with the **level-1 cost appended** (compact `10s 10w` via `formatCost`: gold in shillings + non-zero pence via `formatShillingsPence`, e.g. `12s`/`30s 6d` — never fractional gold; wood→`w`). Buttons **grey out via `setDisabled`** when the building can't be built — `canBuild` mirrors the server: manor level (level-locked types are hidden from the palette entirely), `max_per_fiefdom` reached, level-1 `prerequisites[0]` non-`manor_level` keys unmet (e.g. `wood_hewer`/`collier` require a level-1 `woodcutter`), or costs unaffordable against the fiefdom's current resources. States refresh via `updateBuildButtonStates()` on every `loadFiefdomData`. The `house` type (no `display_name`/`image`) is excluded by the `display_name && image` guard in the `buildableIds` filter. Placement toggles via re-clicking the building button or Esc; the ghost places on a valid square via **click** or **drag-and-release** (`ghostBuilding.onClick(0, …)` + `onDragEnd(0, …)`, gated on `ghostValid` — never on mid-drag `onDragMap` moves); the loading/intro/error panels are absolute overlays so the canvas is always measurable. Board panning stays enabled; the viewport re-applies on window resize without re-centering (panned position survives). **Palette button order is config-driven** via `game/config/manor_ui.json` `build_order` (injected by `/api/getBuildingConfigs`; the client sorts `buildableIds` by it, unlisted ids sort last) — it governs order only and never overrides the display/disable logic; reordering is a one-file edit.

- **Arable land**: An abstract, un-rendered resource limiting manor growth (no DB column — derived from `manor_level` + the building inventory). The manor house's `max_level` is now **10** (was 32) and `manor_level` = home_base level, so `manor_level` ranges **0–10**; new fiefdoms default to 0 (home_base under construction). Total acres = `economy.json` `arable_land_by_level[manor_level]` (400 at level 1 → 1000 at level 10, pretty-round linear). Each building optionally claims `arable_acres` (15 peasant/villein, 30 freeholder/yeoman, 7 for the 18-grain craft households, 0 for infra/industrial/modifier). `/api/Build` and stage **convert** gate on `available ≥ claimed` (`insufficient_arable_land`), converting only on the delta; demolishing frees acres. Server: `Validation::getUsedArableAcres`/`getTotalArableAcres`/`getAvailableArableAcres` (ActionHandlers.cpp), `GameConfigCache::getBuildingArableAcres`/`getArableLandByLevel`. `/api/getFiefdom` returns `arable_land: { total, used, available }`; `/api/getBuildingConfigs` injects `arable_acres`. Client: `canBuild`/`checkVal` mirror the gate and the Economy panel shows "Arable land: used/total" (`ui_manor_arable`). Linter validates `arable_acres` (non-negative int) and `arable_land_by_level` (11-entry non-decreasing array). Analyzer: `building_type::arable_acres`, `manor_economy::arable_land_for_level`, the sim hard-gates `is_feasible` on acres (400 at level 1), and the network report emits `arable_acres`/`arable_total` + a warning when exceeding the level-10 max.
- **Money fungibility + build auto-import**: `gold` and `silver_pence` are now fungible (1 gold = 240 pence, the `currency` block) everywhere — a penny-market cost/import can be paid with gold and vice versa. Fixed a bootstrap deadlock where a new fiefdom's 5 gold (= 1200d) couldn't pay the first peasant's penny-market materials (wood/ironwork/beams/boards ≈ 247d) because gold and silver were treated as separate wallets, so the sim built nothing. Build/upgrade/convert now **auto-import material shortfalls** at import price with fungible money (respecting per-resource `import_settings`), and the economy tick's penny-market imports can draw on gold. Server: `hasEnoughResources`/`deductResources` (now `GameConfigCache&`-taking, import-aware + fungible, all ~12 callers updated) and `game_logic.cpp` `supply_need`. Analyzer `--sim`: `is_feasible` (gold-equivalent demand vs `total_gold_equivalent`), `commit_build` (`spend_gold`/`spend_silver` with cross-currency conversion), and `manor_economy.cpp` `supply_need` (silver+gold×240 pool). Verified: sim now builds (arable-capped land-using buildings hit 397/400 acres; 0-arable modifier/industrial buildings like miller/bloomery with no `max_per_fiefdom` build unboundedly, a separate pre-existing characteristic).
- **Fiefdom building overhaul**: every type now carries a **`class`** string (definitive grouping — `peasant` = villein/freeholder/yeoman, `flourmill` = miller/windmill/watermill, etc.); modifiers/prerequisites match a class in addition to the `built_from` chain (`counts_as` in game_logic.cpp, `buildingSatisfiesRequirement`, analyzer `satisfies`). The `peasant` type was **renamed to `villein`** (old duplicate `villein` deleted). Stage chains now gate **stage 2 = manor 3, stage 3 = manor 6** (water-powered stage 3s keep `mill_pond:1`). Flourmills: miller = flour_milling ×1.1/max100 + grain daily_cost 144 (36 family + 108 horse); windmill ×1.3/max200, watermill (`mill`) ×1.3/max300, both grain daily_cost 36; the watermill is now a flour_milling modifier (was a standalone 30-grain producer) and its modifier is **water-power gated** (`computeBuildingModifiers` now takes `water_powered_ok`). Woodchain normalized to +20%/stage (woodcutter 20 → coppicer 24 → timber_hauler 28.8); blacksmith chain ironwork normalized (100 → 120 → 144, inputs scaled with outputs). **Forest land** added as an off-map resource analogous to arable: `economy.json` `forest_land_by_level` (200→600), `forest_acres` on woodcutter 80 / coppicer 60 / timber_hauler 70, server gate `insufficient_forest_land` (build + convert delta), `getFiefdom` `forest_land`, `getBuildingConfigs` injects `forest_acres`/`class`, client gate + Economy panel (`ui_manor_forest`), linter validation, analyzer forest gate + network `forest_acres`/`forest_total`. **Sim now enforces `manor_level` requirements and can upgrade the manor** as a weighted action (`upgrade_manor`, weight 1.0 default / MC random / heuristic `weights["upgrade_manor"]`): `is_feasible` takes `manor_level`, land totals scale with the current manor level, and the trace shows `[ml=N]` per day. **Analyzer modifier model matches the server's `modifier_id` non-stacking rule**: `manor_economy` groups modifier sources by `modifier_id` (each target boosted at most once per group, strongest source — level then multiplier — covers the population), and `network.cpp`'s `flows_for` does the same in its aggregate model (slot-weighted mean over covered targets) — so a miller and windmill never stack on the same grain output in the sim or the network report.

- **Manor-house ledger + stone removal + `descriptions`**: The manor house (`home_base`) upgrade costs now follow the 10-tier ledger (`~/Downloads/manor_house_upgrade_costs.md`): level-indexed arrays resized 14 → 10 entries; build (level 1) is **free** (a gift from the lord's family — the ledger's "Loaned Carpenter + Grant"); levels 2–10 charge the ledger's guild-contract gold (`gold_cost` 0.5/1.75/28/44/130/275/490/820/1350), `wood_cost` (cords), `beams_cost`/`boards_cost`, `iron_cost` (blooms), and `ironwork_cost` (forged ironwork) per tier. **`stone_cost` is removed from the game**: deleted from all 13 stone-cost buildings, the mill-pond top level + its three `pond_types` (earthen/timber/stone — type names kept as physical descriptors), and `wall_config.json`; `stone` dropped from `economy.json` `import_prices`/`default_reserves`/`starting_resources` and from both mini-game `completion_bonus` grants; the linter's resource/cost sets, client import/label/format maps, and analyzer resource lists no longer reference it. The DB `stone` column + C++ plumbing are **retired** (stays 0) — config-driven removal, zero server economy changes. `construction_times` trimmed to 10 entries; upgrade **tenant gates** (`dependencies`) now require the manor ~⅔ full of villeins (level 2 = 15 → level 10 = 34; target renamed `peasant` → `villein`). `arable_land_by_level` follows the ledger's Arable Farmland column: 400/465/530/600/670/740/800/870/935/1000.
- **`descriptions` internal-note field**: every building type may carry a `descriptions` array — formal in-config design notes (JSON has no comments). Linter validates it (array of non-empty strings); the server **strips it** from `/api/getBuildingConfigs` and the `getGameInfo` `fiefdom_building_types` branch so the notes never reach the client. `home_base` carries the full ledger rationale; the stone-removal buildings carry one-line notes.
- **RTS combat implemented (M0–M6 of `docs/rts_implementation_plan.md`; design: `docs/rts_design.md`)**: the `/ws/combat` game is now a real squad-tactics simulator. **Simulation core** (`server/combat/`): per-unit stats resolved from the combatant config snapshot at spawn (HP bridge `match_hp = class_max_hp × roster_health%`), base speed 0.04 × movement_speed, A* pathing over `tile_costs` with structure-aware blocking (`CombatPathfinding`), hard-body collision, directional arcs (front ±90°/side 45°/back ±45°), `final = dmg × 100/(100 + def×arc_mult)`, per-arc dodge (seeded PRNG), acquisition stances (Move never auto-engages), seeded `--combat-seed` PRNG. **Missions**: opportunities (`combat/warbands.json`; `combatGetConfigs` lists them, `combatCreate` takes `opportunity_id`, warband fixed at create), roster select (WS `roster`, knight always fielded), deploy phase (placements in `deploy_zones`, per-player Ready, 25s auto-deploy, facing defaults toward enemy camp), XP persistence (`retinue_members.xp` migration + `grant_experience`, victory multiplier, draw = base XP + no morale stamp). **Structures** (channeled construct, solid immediately, ~2 builders, HP ramp, interrupt aborts, ranged-block flags, arrow-slit towers with garrison melee-immunity + expel/empty). **Enemy AI** (profiles.json styles; group tactics/aggro; contact → battle state; goblin surround, orc guard/retreat, flask-lobber range-keeping, siege on walls). **AoE/alchemist** (safe-center over-throw with hold-fire, explicit Lob ground point, wall shelter, uniform splash incl. building-state structures, enemy flask-lobber). **Formations** (line/column/wedge/circle offset slots + rotation via the persistent `formation` command). Client: battle view renders team colors + **facing chevrons**, deploy auto-ready placeholder, results show per-member XP; combat is a hub activity (`activity_combat`, gated behind `land_patent`). **Regression tooling**: `tools/combat_smoke.sh`/`.mjs` verify the full loop (create → roster → deploy → construct → battle → match_ended → XP persisted) and the AoE path (`SMOKE_OPPORTUNITY=troll_march SMOKE_AOE_CHECK=1`). Wire deltas (facing, structures, deploy phase, attack `result`, winner 1/0/-1, xp payload) are live; `docs/combat_protocol.md`/`combat_maps.md`/`combat_rulesets.md`/`server/docs/combat_system.md`/`server/tables/retinue_members.md` reflect them.

- **Premium variety / cosmetics (M11 of `docs/rts_implementation_plan.md`; design: `docs/rts_design.md` §15)**: real money buys **variety, never power**. **Platinum** is a separate ledger (`platinum_ledger`), completely non-fungible with `gold`/`silver_pence` (no conversion either direction, no economy use, no normal-play earning, no trading). **Character-bound** cosmetics (`character_cosmetics` + `character_loadout`) in six slots (banner/knight/squad_uniform/unit/structure/flourish). The catalog `game/config/cosmetics.json` is validated by a **deny-by-default whitelist** — any non-appearance key is a lint ERROR (rts_design.md §15.5.1), so a cosmetic can never carry a gameplay stat (the no-pay-to-win proof). Store REST: `getStore`/`getCosmetics`/`purchasePremiumItem`/`purchasePlatinum`/`settlePlatinum`/`equipCosmetic`/`deassignCosmetic`; purchases are **idempotent** (`platinum_transactions.idempotency_key UNIQUE`), server-authoritative, with a pluggable payment-gateway stub. `rewards.json` gains an empty `cosmetics` seam for the deferred paid-adventure rewards. Verified by `tools/monetization_smoke.sh` (settle grants exactly once; duplicate/re-buy guarded; `refundPremiumItem` revokes + clears the loadout) plus a seeded gameplay-key lint rejection.
- **RTS client + monetization close (M7/M8/M10/M12/M13)**: the client now delivers the full journey — `MissionPick` (opportunities + open lobbies + join-by-code), `RosterSelect`, in-lobby roster/ready, `DeployView` (drag placement in the team `deploy_zone`, facing, Ready/auto-deploy), and `ResultsView` (XP + level-ups + wounds). `CombatGame` renders structures, procedural class sprites with **mandatory team ring + HP bar + facing chevron** overlays, a **pending-damage ledger** (arrow-synced damage numbers), AoE blasts, hold-fire icons, a **risky-Lob friendly-fire preview**, blocked-arrow-to-wall tracers, box/shift/double-click/control-group selection, a camera kit (drag/zoom/WASD/**edge scroll**/minimap), **smart-tap vs context-panel touch** with long-press pan, and `CombatCommandBar` (Move/Attack-Move/Patrol/Attack/Lob/Stop/Hold/Stance/Construct/Formation + queue). Cosmetics render through `StorePanel` + procedural appearance descriptors (palette/pattern/emblem) with the overlays intact; the `banner` renders in lobby/deploy/results and above the knight. Server: host roster subset applied at create; welcome sends the fielded roster + `banner` + per-member `cosmetic`; `combatGetConfigs` sends structures/formations. Determinism: `--combat-seed` + `state_hash` in `match_ended` + **tick-exact `--combat-replay-dir`/`--combat-replay`** + `tools/replay_combat.sh`. `refundPremiumItem` added.
- **RTS design-conformance pass**: forfeit now **withdraws units unwounded** and stamps the leaver a defeat (no XP) regardless of team outcome; a new explicit order or builder death **aborts a build and resets its progress** (`build_aborted`); **Patrol is a real ping-pong** that engages en route and `attack_move` is a first-class command; **deploy placement is per-unit and non-overlapping**; enemy groups move on **shared flow fields** (§8.1); structures can't be placed on map obstacles; **cost>1 terrain slows movement**; and the banner cosmetic renders. `fieldable` was verified already correct via `getRetinue` (the welcome snapshot carries only fieldable members).
- **Combat unit wire row** now carries `attack_type` + `def_front/side/back` + `dodge_front/side/back` (class constants) for the selection card, plus `radius` (per-class `size`, normalized) for the drawn size; `combatGetConfigs` also returns `structures`, `formations`, and `combatant_radius`.
- **Per-class combatant size**: `player_combatants.json`/`enemy_combatants.json` now carry a **required** `size` (normalized board units; 0.03 = one standard soldier; goblin 0.025, knight 0.035, troll 0.065). The server resolves it into `combat_unit_stats.radius` and uses it as the physical body radius — hard-body collision contact distance (`sum of radii`), deploy spacing (largest body placed), and structure-adjacency reach — replacing the old global `k_unit_radius`. It rides each in-battle unit row as `radius` and is cataloged per class in `combatGetConfigs.combatant_radius`. Client: `CombatGame.svelte` sizes the drawn body/ring/chevron/sprite box from `unit.radius` (`body_radius_px`, 0.03 ≈ 13 px) and the pick radius, and `DeployView.svelte` sizes deploy tokens from `combatant_radius`, so bigger units read bigger **independent of source image dimensions**. Validated by `tools/check_configs.py` (`size` required, number `> 0` and `<= 0.2`).
- **RTS walk cycles (directional combatant art)**: each combatant may declare an `animations` block (`player_combatants.json`/`enemy_combatants.json`) — clips with `fps` and per-direction `views` (a set name, or `{ set, mirror }` for an opt-in horizontal flip across the vertical axis; the shipped configs use identity views — all 8 directions authored, no mirroring). Frames live at `game/images/combatants/<class>/<clip>/<set>/<n>.png` starting at 1, and the **frame count is discovered from the directory contents** (never declared — so an animation may have any number of frames). `walk` (10 fps) and a single-image `idle` **standing pose** are shipped (`attack`/`die` reserved). `handleCombatGetConfigs` emits `combatant_art` **only for clips/sets with an authored directory on disk**, discovering `frames` and narrowing `views`, so the client never requests missing art. Client: `unit_sprites.ts` gained a per-(class, clip, set) cache + `set_combatant_art`/`preload_unit_sprites`/`resolve_frame`/`resolve_body_frame`/`direction_index`/`is_moving`; a shared `combat_configs.ts` caches `combatGetConfigs` for `CombatGame` + `DeployView`. `CombatGame.tick_effects(dt)` accumulates a per-entity `anim_time` while the lerp is still closing on its target; `draw` renders the 8-way sector unrotated (mirrored as configured) with the facing chevron snapped to the sector, resting on the `idle` standing frame (walk frame 1 when no idle art), falling back to the legacy rotated `idle/1.png` then the procedural circle. `DeployView` uses the same rest frame. Tooling: `check_configs.py` validates `animations` (`fps`/`views`; a stale `frames` warns as ignored) and treats combatant art as optional; `check_art.py` reports `<class>/<clip>/<set>/` directories that are **missing or empty** (never frame counts). Docs: `server/docs/combat_system.md`, `api/combatGetConfigs.md`, `rts_design.md` D24, AGENTS image-directory section.
- **Retinue identity + PFP**: every retinue member now has a persistent `headshot_id` (path under `game/images/retinue/headshots/{male,female}/`, scanned + sorted at startup by `server/AvatarPool.*` — no catalog config). Recruit generation rolls `class → sex → level → name → headshot`, deterministically re-rolling names/headshots past identities already in the roster (and past earlier offers in the same list); hire validation is now **structural** (class/level/bucket + pool membership) with the exact-offer regeneration and name-uniqueness gate removed. **Names are language-localized**: `RetinueMarket` reads `names_<class>_<gender>` through `TextManager` in the account's `users.language` (English fallback), each offer carries `name_language`, and hire validation checks that pool; existing hired names stay fixed at hire time. `getRetinue` returns `headshot_id` + a server-resolved `portrait_url` (knight → owner PFP). Client: `RetinuePortrait.svelte` renders the frame as a transparent overlay **on top** of the headshot and maps the portrait through a config-driven rect (`game/config/portrait_frames.json` → `/api/getPortraitFrames`: overlay image + pixel size + pixel `portrait` rect); the headshot is **stretched** `object-fit: fill` into that rect so non-square/ornamental frame openings work. It also adds a recruit card grid, an all-members **management grid** with a health bar + Ready/Infirmary badge, and a per-member **management detail** (`RetinueMemberDetail.svelte`) hosting equipment, priority reorder, and armory/storage; the old top-level roster/gear tabs are gone. **Player PFP** (variety only, layered like safe/custom names): `characters.avatar_safe_id` (always present; shown to minors and as the fallback) / `avatar_custom_id` (optional 18+ overlay for adult viewers) / `avatar_changed_at`; forced safe pick at creation from the character's own **gender-split** pool (`images/avatars/safe/{male,female}/`; `AvatarPicker.svelte`/`ProfilePanel.svelte` request the character's `sex`, skips when that pool is empty), 24h per-character cooldown (creation exempt), 18+-only custom upload (`uploadCharacterAvatar`, surfaced by the hub **Profile** activity `ProfilePanel.svelte`; the client pre-scales to 256×256 WebP/JPEG; moderation TODO) stored outside the static tree and served solely by the age-gated `GET /api/avatar/<character_id>` (owner or adult viewer; under-18 always gets the safe pick). Portrait URL resolution is shared (`server/AvatarUrl.cpp`, `resolve_avatar_url`) and viewer-aware everywhere — `getCharacter`, retinue, and **chat** (`CharacterDirectory`/`search_characters`). New endpoints `getAvatarPool`/`getPortraitFrames`/`setCharacterAvatar`/`uploadCharacterAvatar`/`removeCustomAvatar`; new static routes `/images/retinue/*` and `/images/avatars/safe/*` (MIME for png/jpg/jpeg/webp/avif). RTS intentionally uses no portraits. Content still owed: `retinue/frames/{recruit,management}.png` (geometry already cataloged in `game/config/portrait_frames.json`), the `images/avatars/safe/` pool, and the mage name top-up (alchemist pools authored). Docs: `docs/retinue_design.md` §13, `server/tables/retinue_members.md`, `server/tables/characters.md`, new `api/*Avatar*.md`.

- **Exclusive building groups**: new optional `exclusive_group` field on a building type — at most one building from the group per fiefdom (distinct from `max_per_fiefdom`, which caps a single type). Config: `chapel`/`church`/`parish_church` share `"chapel"`; the three infirmary stages share `"infirmary"` (so their `recovery_multiplier` bonuses no longer stack). Server: `GameConfigCache::getBuildingExclusiveGroup`, `Validation::countBuildingsInExclusiveGroup(cache, fiefdom_id, group, exclude_building_id = 0)`, enforced on **build** and stage **convert** (convert excludes the row being upgraded, so `chapel → church` works) → error `exclusive_building_exists`; `getBuildingConfigs` injects `exclusive_group`. Client: `ManorMenu.svelte` computes `candidateIds` (all display-able types, buttons + texts created once), `computeBuildableIds()` (manor level + exclusive-group filter), and `syncBuildColumn()` (reconciles the SimpleGame `Column` children — `Column.layout()` does not skip invisible children, so hiding requires remove/re-add), called from `loadFiefdomData`. The other members of an occupied group are **hidden** from the build palette; affordability/prereq/`max_per_fiefdom` still grey out; the convert path is unaffected. Linter validates `exclusive_group`; the analyzer models it (`building_type::exclusive_group_`, `is_feasible` group check, network warning).
- **webp/avif parity (detect + serve)**: every path that handled png now handles webp/avif too. `server/images/ImageCache.cpp` extension checks accept `.webp`/`.avif`; `server/ImageReader.cpp` `get_image_dimensions` parses WebP (VP8/VP8L/VP8X) and AVIF (ISOBMFF `ispe`) dimensions (fixes `handleGetUITextures` skipping them and the oversized-upload guard for webp/avif custom PFPs); the five static image routes (`/images/ui|tower_defense|weeding|manor|combatants/*`) now use the webp/avif-aware `serve_image_subtree`; `tools/check_configs.py` accepts `.avif`. (Combatant art stays png-only — the client's `unit_sprites.ts` builds `.png` frame URLs; a follow-up.)
- **Image pools auto-rescan (no restart)**: `AvatarPool` and `ImageCache` now lazily rescan when a watched directory's mtime changes, mirroring the `TowerDefenseMapCache`/`CombatMapCache` pattern (POSIX `stat()` + `time_t`; `std::filesystem::file_time_type` is broken on Linux). `AvatarPool` tracks the four pool-dir mtimes and re-scans on access (now returns by value under a mutex); `ImageCache` records every directory's mtime and rebuilds the tree on any change. Directory mtime bumps on add/remove/rename (not in-place content edits) — new art appears without a restart.
- **Player avatars split from retinue portraits**: new `client/src/components/PlayerAvatar.svelte` renders the player's own PFP in a **1:1.5** portrait box with `object-fit: contain` (whole image, aspect preserved) and a mat background, separate from `RetinuePortrait.svelte` (retinue-only: square, framed). `ProfilePanel.svelte`'s "current portrait" now uses `PlayerAvatar`; the custom-upload preview is `64×96 contain`. `SafeAvatarGrid.svelte` (shared by the creation picker and the Profile panel) renders each pool entry in a 1:1.5 area with `contain` + mat.
- **Warband assembly implemented** (`mission_gen::assemble_warband`): replaces the placeholder role/fraction generator. The offering id now freezes `(players, troop_count, power_bucket)` (7 fields), the board combines the character with the strongest `max_players − 1` barony members into one aggregate `S`, and assembly draws `ρ` (target `T = ρ·S`) and a horde/elite `e` (seed + party-size − log2 retinue-size), weights classes by `(p_L1/p_ref)^e`, rolls unmet `requires` prerequisites depth-first, and adds units at a random level in `[1, L_fit]` under `T + p_min` (first failure ends the round; dry pass ends assembly; 10 000-iteration backstop). Realized `R` drives `danger_ratio`/`danger_band`/XP. `encounter.composition`, `level_reference_power`, and `level_per_ratio` are gone; tier `anchor`s are gone; configs now carry `eliteness` + `prerequisite_depth`, and enemy classes carry `requires`. Combatant level arrays were reauthored to `m(L) = 1 + 0.1·(L−1)` (`√m` on damage/HP). New API fields: `target_power`, `realized_power`, `difficulty`, `eliteness`. Docs: `server/docs/combat_system.md` → "PvE Mission Offerings", `api/getCombatOfferings.md`, `api/combatCreate.md`.

- **Custom avatar storage (local/R2)**: `characters.avatar_storage` selects `local`
  (`uploads/avatars/`) or `r2` (public assets bucket). Keys are content-addressed
  (`<character_id>/<sha256>.<ext>`); uploads validate/decode/hash/dimension-check
  on a bounded `thread_pool`, write through a minimal SigV4 `r2_client`, and
  complete on the uWS loop before updating PostgreSQL. Authorized adults receive the
  absolute `https://assets.../avatars/...` URL; minors always get the safe pick.
  Local mode still serves via age-gated `GET /api/avatar/<id>`; R2 redirects to
  the public capability URL. Replacement/removal deletes the old object and
  purges the exact Cloudflare URL (browser copies accepted). `install.sh` writes
  `RAVENEST_AVATAR_*`/`RAVENEST_R2_*` into `SERVER_ENV_PATH`; `.deploy` holds a
  separate scoped token. No migration (no existing avatars). F7 age-isolation is
  a separate production release gate.
- **Tower Defense help + wave terminology**: the TD HUD now has a standalone `?`
  help button anchored left of the copper readout. It is deliberately **not** a
  child of `top_hud_row`, so its visibility follows `set_sidebar_visible()`
  (unit/forfeit controls) without reflowing the HUD or picker columns. It opens
  `GameText` in overlay mode with `td_help` and never pauses the game; focus
  returns to the canvas on dismissal. New text: `ui_td_help` (`?`),
  `ui_td_help_close` (`Close`), `td_help`, and `td_help.meta`. Player-facing
  Tower Defense text now says **wave** instead of round (`ui_td_rounds_label`,
  intro/custom/ongoing copy, validation error, and translation context);
  internal `round*` identifiers and API fields remain unchanged. The help copy
  combines copper and hiring into “The Guild's Purse,” uses **copper** rather
  than gold, says men are hired from the royal wolf guild, omits upgrades/lives/
  rounds/help sections, and states that one escaped beast loses the hunt.
- **Tower Defense HUD ink theme**: `game/config/tower_defense/ui_theme.json` is a
  TD-scoped, single-theme config served as `ui_theme` on kickoff/resume. Semantic
  `ink` roles (`primary`, `money`, `danger`) carry a fill, a required dark-umber
  outline, and an optional subordinate shadow; `surfaces` maps the copper/lives
  readouts, picker/context/wave/forfeit/help/menu labels, and the manually drawn
  cost badge to roles. Costs and the coin readout use the copper `money` role,
  not gold. Effect dimensions are canvas units and **do not participate in
  `apply_canvas_size_layout()`**; the fixed virtual canvas is CSS-scaled as a
  whole. `client/src/minigames/tower_defense/ui_theme.ts` normalizes the config,
  resolves surfaces, applies paint-only SimpleGame effects, and draws the cost
  badge with the same outline/shadow ordering. Missing/malformed data falls back
  to a readable built-in theme. Affordable cost badges use `money`; unaffordable
  badges override to `danger` and keep the red button tint (the coin-with-slash
  marker is gone). Schema/rationale:
  `server/docs/tower_defense_ui_theme.md`; API field: `api/tdRound.md`.
- **Responsive bestiary + initial campaign switching**: `Book.svelte` now reads
  its opened/trigger images, page rectangles, and single-page crop from the
  `book` block in `ui_textures.json` via `getUITextures`. The block is required;
  the trigger stays hidden until valid config arrives and there are no runtime
  geometry fallbacks. Viewports at least `single_page_max_width_px` wide use the
  two-page spread; only narrower displays crop the left page at the actual
  gutter, fit `100dvh`, lock background scroll, and close on a window-level
  Escape with focus restoration. Swipe-to-turn uses Pointer Events with
  `touch-action: pan-y pinch-zoom` on the Book scroll containers (plus a
  `pan-y` fallback), window-level `pointerup`/`pointercancel`, and one-shot
  post-swipe click suppression; there is no drag animation. New
  `POST /api/switchInitialCampaign` changes the intro path during
  `initial_mission`; `progression.json` `intro_campaign_switch` selects
  `switch` (preserve progress) or `abandon` (clear the leaving campaign) and
  `repeatable` (default true). The switch abandons active sessions without
  recording a loss, clears `current_mini_game`, and increments
  `character_counters["campaign.switch_count"]`; `setCharacterArchetype` is now
  initial-selection-only. `getPlayerState.campaign_switch` drives the
  bottom-of-campaign control. **PROG-1** is complete. The `book` config is
  top-level: `getUITextures('book')` returns `ui_textures.json`'s `book` block
  directly (not a nested key), and both the server and `check_art.py` use that
  same access path. API: `api/switchInitialCampaign.md`,
  `api/getUITextures.md`; smoke: `tools/campaign_switch_smoke.sh` plus
  `tools/book_config_smoke.mjs`.
- **Text cache misses are not cached**: `TextManager::get_text_resolved()` only
  caches non-empty results, and the client `loadTexts()` refuses to cache a
  batch when any requested ID is empty. A newly created `game/text` file is
  therefore read on the next lookup without SIGHUP/restart; closing and
  reopening an overlay can pick it up without a page reload. Existing text
  edits, deletions, and new translations that previously fell back to English
  still require SIGHUP (`tools/push_text.sh`). See `docs/config_reload.md`.
  `GameText`/`StoryText` also render `htmlContent` when `id` is set; previously
  `id`-only text was fetched but the markup guarded on `text`, so the help body
  rendered blank with only the button.
- **Assarter N×M boards, procedural rocks, and generation-first levels**:
  `game/config/weeding/board.json` holds the global aspect tolerance, dimension
  bounds, default rock probability, minimum open bottom cells, and campaign
  shape default. Maps are now image + live-area `grid_bounds` only; the level
  definition chooses a `cols × rows` shape (exact or generated base/deltas) and
  may override `rock_probability`, `rocks`, and `initial_plants`. Campaign
  shapes are deterministic per level; ongoing mode receives generated
  `board_options`. The server generates rocks at session start (or applies
  authored rocks), accepts procedural rock placements only while every non-rock
  cell remains reachable from the bottom and the bottom-entry minimum holds, and
  stores the result as per-cell `is_blocked`. Wildlands levels 1–7 set
  `rock_probability: 0`; level 8 is the first level to use the default `0.08`.
  `WeedingGameLogic` now threads
  `weeding_board::dimensions` through accessibility, spread, win, par, actions,
  and board diffs; sessions require `grid_cols`/`grid_rows`. The client renders
  rectangular boards, draws rocks from the configured
  `images/weeding/rocks/<rock_image_file>` with a grey-circle fallback, sizes
  them from `board.json` `rock_sprite` through the shared
  `client/src/minigames/weeding/sprite_box.ts` formula (the same box plants
  occupy, never aspect-fit), scales
  tool animations from cell size, rejects mid-session dimension changes, and
  offers generated ongoing board shapes. Kickoff logs the resolved generation
  (`[weeding] level=… rock_probability=… rocks=… min_open_bottom=…`) and warns
  when a campaign level definition does not resolve. **Tool sprite frames**:
  `game/config/weeding/tools.json` declares `forward_vector` (raw-art facing)
  and `sprite_up_vector` (raw-art up, perpendicular) in image space; the client
  draws tool objects with `spriteAlignmentMode = "rotate"` so the engine never
  mirrors a swing mid-arc. The retired `animation_forward_vector` is a lint
  error. Docs:
  `docs/assarter_design.md`, `server/docs/weeding_levels.md`; smoke:
  `tools/weeding_smoke.sh`.
- **TODO backlog workflow**: root `TODO.md` is the canonical deferred-work
  backlog. `AGENTS.md` requires agents to read it after build/verification and
  report open items; `tools/todo_check.sh` prints them. The remaining entries
  are the Assarter par/spread follow-ups and map-art review, and the deferred
  F21 push-key verification.

#### In Progress
- (none)

#### Blocked
- (none)

### Key Decisions
- **Textured text overlays are standalone**: `StoryText`/`GameText` have an `overlay` mode that renders their silk/vellum panel inside `TextOverlayFrame` (a dark backdrop with no panel of its own) and puts `TextOverlayButton` inside the texture. `DialogOverlay` is for form dialogs/confirmations only. The backdrop scrolls the whole textured panel so the background, text, and button stay in sync. Optional button images come from `ui_textures.json` `button.image` (with `image_slice_px` for a CSS `border-image` 9-slice) or the `button` prop.
- **SimpleGame collision system**: Using `onCollisionWithEnemy()` for projectile-enemy hit detection. Fires every tick bounding boxes overlap, but `p.destroy()` in the callback prevents re-triggering. This is more accurate than manual `dist < 12` and follows engine patterns.
- **Engine movement for projectiles**: `doMovement()` handles position updates via `direction_x/direction_y * velocity * delta_t`. `projTick()` only updates homing direction each frame (1-frame lag, standard).
- **Speed from config**: Projectile speed in `projectiles.json`, set via `p.setSpeed(cfg.speed)` at spawn. No hardcoded 400 anymore.
- **`setOrientationTowards()`** is used for both visual rotation AND movement direction — it sets `orientation` (for `ctx.rotate`) and `direction_x/direction_y` (for `doMovement`).
- **`rename_field` self-rename bug**: `rename_field(wp, "x", "x")` with `from == to` destroys the field (self-move + erase). Solution: just delete these no-op calls.
- **Sprite mirroring**: SimpleGame builds a local frame from `spriteForwardVector` (which way the raw art faces) and `spriteUpVector` (which way is up in the raw art), then maps that frame to the movement direction and `worldUpVector` on every draw. Source art may face any direction; the two vectors must be perpendicular and non-zero. When facing and world-up are parallel (e.g. a side-view sprite moving vertically), the engine falls back to a simple rotation.

### Next Steps
- Add more map JSONs for levels 2–9 in `mini_games.json`
- Fill in narrative placeholder text in `text/en/` with gender-substituted content
- Create arrow/bolt projectile images at `game/images/tower_defense/projectiles/`
- Generate parchment background and path icon images
- RTS: PvP matchmaking (challenges/acceptances/handicaps); per-user team selection
- RTS: barony-invite UI via the messaging system; `combatList` browser already surfaced in `MissionPick`
- RTS: TURN relay for voice chat; WebRTC peers on late-joiners; per-player fog of war
- RTS: `train_troops` manor integration (units with weapons/armor/abilities from `player_combatants.json`/`heroes.json`)
- RTS: balance pass against real playtests (tuning constants; the determinism replay is now tick-exact via `--combat-replay`)
- RTS: M7 polish — hand-authored sprite/cosmetic art behind the same appearance API; touch parity beyond smart-tap/context-panel + long-press pan
- Monetization: real payment-gateway integration (replace the `purchasePlatinum`/`settlePlatinum` stub); adventure-access purchase + monthly-pass fulfilment (deferred — `rts_design.md` §18)

### Critical Context
- **Server compiles** with `./compile_server.sh` (no arguments). Client `npm run check` passes with 0 errors (5 pre-existing a11y/self-closing-tag warnings in `RetinuePanel.svelte`, `SimpleGame/.../tour-overlay.svelte`, `TowerDefense.svelte`, and `GameBoard.svelte`).
- **SimpleGame is never modified** — all changes in our code (`TowerDefense.svelte`). `docs/SimpleGame_changes.md` currently lists no outstanding upstream requests.
- **Tower defense maps** live in `game/config/tower_defense/maps/` as JSON. Only `map_1.json` exists (level 1). Map metadata normalized server-side from camelCase to snake_case.
- **`TowerDefenseMapCache`** uses POSIX `stat()` with `time_t` (not `std::filesystem::file_time_type` — broken on this Linux).
- **`enemies.delete(e)` required manually** — SimpleGame's `EnemyClass.destroy()` doesn't remove from the global `enemies` set, only from `gameObjects`.
- **Projectile collision flow**: `combatTick()` (spawn) → `doMovement()` (engine moves) → `doCollisionDetection()` (engine detects overlap, fires callback) → `everyTick()` (our `projTick` updates homing direction).
- **Projectile images** referenced at `/images/tower_defense/projectiles/hunting_arrow.png` and `war_arrow.png` — these files don't exist on disk yet.
- **Login debug**: Conditional on `static const bool login_debug = false` in main.cpp (off by default).
- **`rename_field` self-rename bug**: `rename_field(obj, "x", "x")` with `from == to` destroys the field. Fixed by removing these calls.
- **Level ID** threaded through: `App.svelte → MiniGameContainer → TowerDefense` (not hardcoded 0).
- **Combat is not a mini-game**: it never routes through `MiniGameContainer`/`startMiniGame`; the `client/src/combat/` module is kept for future game-flow entry (hub cards were removed — combat is no longer launched from `available_activities`).
- **Combat threading**: match sim runs on its own worker thread; the uWS loop thread only enqueues commands and relays chat/voice. **uWS is single-threaded — the only thread-safe entry point is `Loop::defer`.** Worker broadcasts are posted to the loop (which calls `App::publish` on the loop thread); the App address is held in a shared atomic slot nulled before destruction. PostgreSQL writes are also loop-dispatched back to the loop thread. Worker threads are **joinable**; on shutdown (SIGINT/SIGTERM or `--shutdown-after-ms`) the server falls through (close sockets + listener → `App::run()` returns) and `combat_match_manager::shutdown()` stops + joins the pool *before* the App is destroyed. `ClientInfo` owns `std::string`s (never uWS request views, which die with the handler). Regression: `tools/combat_shutdown_test.sh`, `tools/combat_broadcast_stress.sh`, TSan via `./compile_debug-server.sh --tsan`.
- **Combat maps are lenient**: `CombatMapCache` preserves unknown fields; the linter warns (not errors) on them so the format can evolve (see `docs/combat_maps.md`).

### Relevant Files
- `game/config/tours.json` - guided-tour catalog and step target descriptors
- `client/src/lib/tours/` - catalog/progress/auto-start/target-registry/tour-engine layer
- `client/src/components/GuidedTourHost.svelte` - generic SimpleGame tour host + overlay
- `tools/tour_auto_start_test.mjs` - auto-start reload/terminal regression
- `client/src/minigames/tower_defense/td_tour_targets.ts` - TD target-ID bindings
- `client/src/minigames/tower_defense/tour_areas.ts` - active-map spawn/destination tour geometry
- `tools/tour_areas_test.mjs` - TD tour-area geometry regression
- `tools/tour_config_test.mjs` - tour interaction/pointer/dim/rock policy regression
- `tools/assarter_text_test.mjs` - Assarter combat-vocabulary and retone regression
- `tools/manor_tour_targets_test.mjs` - manor tour target registry/config agreement
- `client/src/minigames/weeding/wd_tour_targets.ts` - Assarter target-ID bindings
- `client/src/manor/manor_tour_targets.ts` - Manor target-ID bindings (resolver-based, incl. the manor house)
- `api/acknowledgeManorIntro.md` - manor story-card acknowledgement endpoint
- `server/TourProgress.*` / `server/tables/character_tour_progress.md` - catalog lookup + per-character progress
- `server/docs/guided_tours.md` / `api/getTourCatalog.md` / `api/getTourProgress.md` / `api/updateTourProgress.md` - schema, API, and lifecycle reference
- `server/BuildingImages.hpp` / `.cpp` - level-image + convention-derived construction-image resolver (`prepare_client_building_config`), used by `getBuildingConfigs`/`getGameInfo`
- `server/BuildingImagesTest.cpp` - pure resolver/path-mapping regression; wrapper `tools/building_images_test.sh`
- `client/src/manor/manor_building_images.ts` - client level/target-level sprite + cache-key resolver; test `tools/manor_building_images_test.mjs`
- `server/JsonHelpers.hpp` - null-safe `nlohmann::json` field, collection, iteration, and loose-parse helpers
- `server/docs/json_helpers.md` - helper semantics and migration policy
- `server/JsonHelpersTest.cpp` / `server/TDGoldCalculatorTest.cpp` - pure helper/TD-gold regressions; wrappers `tools/json_helpers_test.sh` / `tools/td_gold_calculator_test.sh`
- `client/src/components/StoryText.svelte` / `GameText.svelte` - textured text (inline + standalone `overlay` mode)
- `client/src/components/Book.svelte` - config-driven responsive bestiary (spread + narrow-display single-page crop, Pointer Events swipe, window Escape)
- `client/src/lib/book_layout.ts` - book config normalization, crop/page CSS geometry, layout mode/page-step helpers
- `client/src/minigames/CampaignSwitchControl.svelte` - bottom-of-campaign intro switch control + confirmation
- `server/docs/campaign_switch.md` - intro campaign switch config, server behavior, and data effects
- `tools/book_config_smoke.mjs` - public `getUITextures('book')` geometry regression assertion
- `client/src/components/TextOverlayFrame.svelte` / `TextOverlayButton.svelte` - text-overlay backdrop and optional image-backed dismiss button
- `game/config/ui_textures.json` / `api/getUITextures.md` - texture padding, per-file `texture_slice_px` border-image insets, optional `button` plaque config, and the bestiary `book` geometry block
- `client/src/lib/text_texture.ts` - shared content-driven texture selection + 9-slice layout math
- `client/src/components/StoryText.svelte` / `GameText.svelte` - textured panels using `border-image` 9-slicing
- `tools/install.sh` - deployment only: builds the client, uploads R2/Pages, mirrors game content, pulls the prebuilt server image, writes compose/env, restarts
- `install.sh` - compatibility launcher that execs `tools/install.sh`
- `tools/push_everything.sh` - full deploy wrapper (`tools/install.sh`)
- `tools/push_app.sh` - no-argument client build + Pages-only deploy
- `tools/push_server.sh` - no-argument full server deploy (no client/R2/Pages)
- `tools/push_r2_assets.sh` - no-argument R2-only asset upload
- `tools/push_config_files.sh` - config validation preflight (`check_configs.py --quiet`, refuses to push on errors) + `game/config/` mirror + reload
- `tools/push_assets.sh` - R2 assets (`images`, `sounds`, `music`) + server `game/images/`
- `tools/push_text.sh` - `game/text/` mirror + reload (clears the text cache)
- `tools/push_server_content.sh` - all `game/` content mirror + reload
- `tools/generate_vapid_keys.py` / `tools/check_push_config.py` / `tools/push_config.py` - Web Push VAPID generation, shared validation, and the server-deploy key gate
- `tools/push_config_smoke.sh` - VAPID generator/checker regression (empty keys, force, malformed material, delivery-block validation, production test-mode rejection)
- `tools/push_policy_test.sh` - focused endpoint classification, standard-domain matching, test-mode loopback, and token-bucket regression
- `tools/push_sender_test.sh` - standalone OpenSSL EC key import, RFC 8291 encryption, VAPID signing, and loopback POST regression
- `server/docs/web_push.md` - Web Push setup, deploy gate, multi-server key consistency, rotation rules, F7 subscription lifecycle, and F19 account-level dedupe/JSON envelope
- `client/src/components/SettingsPanel.svelte` / `client/src/chat/push.ts` - account settings device push controls, per-character preferences, permission-first enable, account-scoped disable
- `client/src/chat/push_state.ts` / `push_lifecycle.ts` - device-local IndexedDB markers, app-load reconciliation, SW rotation consumption, key-drift replacement
- `client/public/sw.js` - push display/click routing plus `pushsubscriptionchange` capture
- `client/src/lib/hub_attention.ts` / `client/src/components/HubAttention.svelte` - generic advisory hub dot/count markers
- `api/getPushPreferences.md` / `api/setPushPreferences.md` - effective/partial per-character push preference API
- `publish_engine_server_image.sh` - developer-only image publishing: clean-tree check, build, immutable tag + `latest`, print tag/digest
- `.deploy.example` / `.publish_engine.example` - deployment config vs developer publishing credentials templates
- `tools/verify_deployment.sh` - read-only Docker deployment verifier (mounted content, uploads, health, port, bundled PostgreSQL); copied to `${SERVER_PATH}/tools/` by `tools/install.sh`
- `tools/restart_deployment.sh` - Docker compose converge + app restart helper; copied to `${SERVER_PATH}/tools/` by `tools/install.sh` and used as the default `SERVER_RESTART_CMD`
- `tools/reload_deployment.sh` - SIGHUP config reload helper; waits for the reload marker and exits non-zero on abort; installed under `${SERVER_PATH}/tools/`
- `tools/config_reload_smoke.sh` / `tools/config_reload_smoke.mjs` - production-safe reload regression (dynamic schedule, building config, abort rollback, combat map)
- `tools/config_reload_stress.sh` / `tools/config_reload_stress.mjs` - concurrent reader + SIGHUP stress against a TSan build
- `tools/staff_admin.sh` / `tools/invite_admin.sh` - host wrappers that execute the image's admin CLIs via `docker compose exec`; installed under `${SERVER_PATH}/tools/`
- `tools/_admin_common.sh` - shared compose/env discovery for the host-side admin wrappers
- `tools/_deploy_common.sh` - shared compose/env/container discovery for operational scripts
- `tools/fetch_logs.sh` - generic filtered/redacted compose or container log fetcher
- `tools/diagnose_auth.sh` - refresh-cookie diagnostic (`/api/auth/refresh` classification + recent logs)
- `tools/deployment_status.sh` - fast app/database/HTTP/log status check
- `docs/config_reload.md` - immutable snapshot + SIGHUP reload design (production-safe, all-or-nothing)
- `docs/TODO_config_reload.md` - remaining snapshot-signature migration follow-up
- `tools/diagnose_ghcr_push.sh` - GHCR token/package/repository diagnostic (reads `.publish_engine`)
- `game/config/tower_defense/projectiles.json` - Projectile config (width, height, speed, image_file, forward_vector, sprite_up_vector)
- `game/config/tower_defense/mobs.json` - Mob config with forward_vector + sprite_up_vector per mob
- `game/config/tower_defense/units.json` - Soldier/unit config with width/height, optional `path_snap_distance`, normalized `anchor`, and `path_clearance`
- `game/config/tower_defense/towers.json` - Tower config
- `game/config/tower_defense/unit_unlocks.json` - Starting units/towers + milestone rewards
- `game/config/tower_defense/ui_theme.json` - Tower Defense HUD text ink + cost-badge theme
- `client/src/minigames/tower_defense/path_snap.ts` - Pure near-path candidate geometry + snap selection
- `client/src/minigames/tower_defense/piece_anchor.ts` - Pure normalized sprite-anchor/origin/ghost math
- `client/src/minigames/tower_defense/ui_theme.ts` - Theme normalization, surface→ink resolution, SimpleGame paint helpers, manual cost-badge text painter
- `server/docs/tower_defense_units.md` - Unit/tower catalogs, unlock milestones, and path snapping
- `server/docs/tower_defense_ui_theme.md` - HUD theme schema/design (canvas units, copper costs, no resize reapplication)
- `game/config/tower_defense/maps/map_1.json` - Only map file (level 1)
- `game/config/mini_games.json` - Level grids, map references, default campaign rewards, Tower Defense starting gold, and the picker cost suffix
- `server/docs/mini_game_rewards.md` - Campaign reward override precedence, first-completion payout, ongoing-mode separation, and client lockout policy
- `server/GameConfigCache.hpp/.cpp` - Config loading, includes projectiles and the Tower Defense HUD theme
- `server/main.cpp` - All API handlers, TD kickoff/resume sends projectiles and HUD theme config
- `server/TowerDefenseMapCache.cpp` - Map loading/normalization (fixed self-rename bug)
- `client/src/minigames/tower_defense/TowerDefense.svelte` - Main TD game: engine collision, homing, mirroring, projTick cleanup
- `client/SimpleGame/Embedding.md` - SimpleGame API docs (pause, mirroring, collision, movement)
- `game/config/combat/rulesets.json` - Combat mission rules (skirmish PvE / scrimmage PvP)
- `game/config/combat/maps/meadow.json` - First combat map (tile_costs grid + spawn points)
- `server/combat/` - CombatTypes, CombatCodec (json/binary), CombatMatch, CombatMatchManager, CombatMapCache
- `server/RetinueDB.hpp/.cpp` - Retinue persistence (knight auto-create, casualties)
- `client/src/combat/` - CombatScreen, CombatNetClient, protocol.ts, CombatGame, CombatHud, CombatChat, CombatVoice, MatchLobby
- `docs/combat_protocol.md` - WS protocol contract (envelope, messages, replication, topics)
- `docs/combat_rulesets.md` / `docs/combat_maps.md` - Ruleset + map format specs
- `server/tables/retinue_members.md` - Retinue table schema
- `server/WaterNetwork.hpp/.cpp` - `Water::computeWaterPower` (pond activation, head/tail reach, capacity gating)
- `game/config/manor_river.json` - River templates (meandering polyline `points` + band `width`)
- `client/src/components/ManorMenu.svelte` - Manor board: roads, water power, construction, HUD, panels, building info card (upgrade/convert/demolish/pond-type)
- `server/tables/fiefdom_river.md` - River table schema (lazy seeding, rotation)
- `server/avatars/` - Avatar storage abstraction, SigV4 R2 client, upload manager, purge
- `server/ThreadPool.hpp/.cpp` - Bounded worker pool for avatar upload/maintenance
- `tools/avatar_smoke.sh` / `tools/avatar_smoke.mjs` - Local/R2 avatar smoke test
- `tools/auth_refresh_smoke.sh` / `.mjs` - Refresh/logout route + cookie smoke test
- `game/config/fiefdom_building_types.json` - Building types incl. stage chains (`built_from`), level-indexed production arrays, production-resource build costs
- `server/ActionHandlers.cpp` - Convert action, chain-aware counting, cost-system extension (charcoal/iron/ironwork/fancy_ironwork)
- `server/docs/fiefdom_building_types.md` - Stage chains, level-scaled production, money-object amounts
- `game/text/README.md` - Static text authoring, `.meta` class/per-file context, name pools, offline translation
- `tools/generate_translations.py` - Offline OpenRouter translator (mtime missing/stale detection, `<context>`, name-pool validation)
- `tools/check_text_meta.py` - Text-context/name-pool validator
- `tools/backfill_text_meta.py` - Context backfill/scaffolding tool
- `tools/retinue_names_smoke.sh` / `.mjs` - Language-aware recruit name smoke test