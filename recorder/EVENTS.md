# Recorder events

The `d` object holds observations from the game at the time of the event.
Form fields hold `{"key":"…","name":"…"}`. Names are display names. A missing
form is omitted. An event pointer that fails the form check is written as
an address string in the corresponding `…Raw` field when the event meets
its recording filter. Unresolved numeric form IDs appear as numbers in
`…Id` fields. `spell.learned` instead writes a null `spell` with an `unknown`
reason. A field named `worldspaceId` holds the discovery event's
worldspace string.

Static keys use the defining plugin and its local hexadecimal form ID.
Plugin filenames use the lossless percent encoding in `probe/src/Text.h`.
Dynamic forms use `dyn:<formID>`. Other forms without a defining plugin use
`id:<formID>`. Actor keys use `ref=<ref key>;base=<base key>` when a base
exists. The player key is `player`.

| `t` | Class | Fields in `d` |
| --- | --- | --- |
| `baseline` | critical | `name`, `race`, `sex` (engine enum), `level`, `location`, `cell`, `worldspace`, `interior`. The first observation requires player 3D. A new game also records the finalized character after `RaceSex Menu` closes. A baseline dropped by the queue is retried on the next poll. |
| `quest.completed` | critical | `completedQuests`, an array of up to 100 quest form objects. A load without a readable recorder co-save submits the list once, after its first accepted baseline. Dropped batches appear in gaps. |
| `quest.state` | critical | `quest`, `instance`, `source`. `startStop` has `started` and `failed`. `status` has the engine `status` enum (0 completed, 1 started, 2 reset). |
| `quest.stage` | critical | `quest`, `instance`, `stage`, `item` (stage item index). |
| `quest.journal` | critical | `quest`, `instance`, `stage`, `item`, and resolved journal `text`. The outer `ref` points to `quest.stage`. The journal stage and item must match both before and after the engine text lookup. |
| `quest.objective` | critical | `quest`, `instance`, `index`, original display `text`, `old` and `new` objective state enums. |
| `quest.instance` | critical | `quest`, `instance`, `aliases` (`aliasId`, `aliasName`, `name`) and `globals` (`key`, `editorId`, `value`). The outer `ref` points to a `quest.objective` whose text contains a substitution marker. |
| `location` | critical | `old`, `new` location, `cell`, `worldspace`. |
| `discovered` | critical | The event's `worldspaceId` and marker `name`. When the name is unavailable, `mapMarkerDataRaw` holds the event's raw pointer value alongside `worldspaceId`. |
| `cleared` | critical | `location`, `cell`, `worldspace`, `interior`, `source: "currentLocation"`, `confidence: "inferred"`. |
| `cell` | critical | `cell`, `interior`, `worldspace`, current player `location`. The poll compares the player location to the last accepted observation and records interior cell entry, interior–exterior transitions and worldspace changes. |
| `fastTravel` | critical | Travel `hours`, or null for a nonfinite engine value. A matching map departure adds `from` with the origin's `location`, `cell`, and `worldspace` where available. The map menu keeps only their form IDs; the travel event looks them up again by type, so a field is omitted if its form is no longer in the form map, and names are read at travel time. On AE 1.6.1170 the arrival `location` row precedes `fastTravel`, and the arrival `cell` row follows the loading screen closing. |
| `death` | critical or normal | `dying`, `killer`, `unique`, `playerSide`. A killer can be a reference such as a trap. Only actors contribute to `playerSide`. Death is critical when `unique` or `playerSide` is true. |
| `bleedout` | critical | `actor` (player or teammate). |
| `level` | critical | `level` (new level). |
| `soul` | critical | `souls` (value from the event). |
| `book` | critical | `book`, `skillBook`. |
| `skill` | low | `skill` (actor value enum), `value` (player's base value). |
| `spell.learned` | critical | `spell`, `source`, and on AE `confidence`. The engine sends the event from `Actor::AddSpell` when it adds, or fails to add, a spell of type 0 or 9 to the player; another plugin can also send it directly. It is not necessarily a first-time learn. On SE (`source` `event`) `spell` is the event's spell. AE builds send an unwritten stack slot, so there (`source` `addedSpells`, `confidence` `inferred`) `spell` is the last entry of the player's added spells, which `AddSpell` appends just before sending. That entry is the previous spell if the append failed or the event came from elsewhere, can be a later spell if another event sink adds one while handling this event, and can be stale while another thread changes the array. Without a spell, `spell` is null and `unknown` is `noPlayer`, `empty`, `unreadable` (the last entry could not be copied), `null`, `notSpell` (not a live spell form: unreadable, unregistered or another form type), or `type` with `spellType`. |
| `combat` | normal | `actor`, `target`, `state` (0 none, 1 combat, 2 searching). An enemy's state 0 is not written: no stored state 0 row has a `target`, so the row passes the filter only when `actor` is on the player's side. An enemy that starts a fight writes state 1, even while the game still reports it as searching. An enemy that gives up writes state 2 and state 1 within 1 ms as its fight ends. State 2 followed by state 1 at least 15 ms later also occurs during a melee, so it does not mean that the enemy found the player again. |
| `damage` | detail or critical | `target`, `attacker` (entity or null), signed `reported`, `hpAfter`, `hpMax` (includes temporary modifiers). Health is read at hook entry. A valid player-side target hit by a supplied attacker that failed verification has `attacker: null` and `attackerUnverified: true`. For a call without an attacker and not a small tick (see `damage.dot`), full health without a decrease from the preceding sample yields `ignored: true`. Other damage is critical with `bigHit: true` when `-reported / hpMax` reaches `BigHitPct`. Nonfinite inputs or nonpositive `hpMax` produce a detail row without `ignored` or `bigHit`. Nonfinite numbers appear as null. |
| `damage.dot` | detail | `target`, `attacker` (entity or null), `ticks`, signed `total`, `minHpAfter`, `hpMax` (last tick), and optional `partial`. With finite inputs and positive `hpMax`, two kinds of ticks are grouped for each target and attacker pair in a 5-second window starting at the first grouped tick: small ticks (strictly between −0.5 and 0) and ticks of an established stream. A stream is damage from one attacker to one target whose consecutive ticks are at most 75 ms apart and differ in size by at most a factor of two. It is established 100 ms after its first tick, so its first ticks of 0.5 or more stay `damage` rows. A pair can have several streams of different sizes at once, and a separate blow during a breath attack stays a `damage` row if it differs by more than a factor of two or reaches `BigHitPct` when the stream does not. Ticks that reach `BigHitPct` form their own stream: its first ticks are `damage` rows with `bigHit`, and later ones are grouped. `ignored` calls never join a stream. A save and the start of a load close every open window first, so each tick before a save is within its cutoff. A window closed before its 5 seconds passed has `partial: true`, and later ticks open a new one. Every tick is counted once, either in a `damage` row or in a summary, except that ending the game or returning to the main menu drops the open windows (up to 5 seconds, always after the last save). `attacker` is null when absent, unverified, or unavailable at polling time. Unverified sources have distinct windows by their hook address. A verified attacker at the time of damage is the source and the row omits `healthEffects`, even if the attacker disappears before polling. Other windows have a `healthEffects` array with up to eight active, nonzero-magnitude effects whose primary or secondary actor value is health. Each has `effect`, `spell` (possibly null), `archetype`, `magnitude`, `detrimental`, `inactive` (false), `elapsed`, and `duration`. The ninth eligible effect sets `healthEffectsTruncated: true`. A missing target is null and its effect array, when present, is empty. |
| `crisis` | critical | `band` (50, 25 or 10), `hpAfter`, `hpMax`, `attacker` (possibly null). Player damage below a band's percentage of maximum health emits that band once, including DoT. The 500 ms player poll rearms bands at 55%, 30% and 15%, respectively, when no player damage was evaluated after the poll began sampling health. |
| `hit` | detail | `target`, `cause`, `source`, `projectile`, and booleans `power`, `sneak`, `bash`, `blocked`. A loaded `HitTagPlugins` match adds `modHit: true` and `modPlugin` with the adapter's plugin filename. |
| `parry` | normal | `target` and the signal's numeric `sourceId`. An explosion from the loaded `ParryPlugin` replaces the hit. An identified ParryAll explosion adds `grade` (`perfect` or `normal`), `shield` (boolean), and `who` (`player` or `npc`). Each subsequent signal for the same target within 50 ms of the preceding signal extends the debounce window. |
| `crit` | critical | `aggressor`, `weapon`, `sneakHit`. The aggressor identifies the side. |
| `disarm` | critical | `source`, `target`. |
| `kill` | critical | `killer`, `victim`. Use the sampled `player.state` `killMove` interval when linking a kill to a finishing move. |
| `bowShot` | detail | Player `weapon`, `ammo`, and boolean `fullDraw`. A player `kBowDraw` or `BowDrawn` must occur after the latest `bowDrawStart` and the previous shot boundary, and before the current release or shot. A shot supplies the boundary when no release is available. |
| `action` | detail | `actor`, `source`, numeric SKSE `type` (0 weapon swing, 1 spell cast, 2 spell fire, 3 voice cast, 4 voice fire, 5 bow draw, 6 bow release, 7 begin draw) and `slot` (0 left, 1 right, 2 voice). |
| `spell.cast` | detail | `caster`, `spell`. |
| `shout` | normal | `shout` from the player's shout notification. |
| `effect` | detail | `target`, `caster`, `effect`, and `classification` (`detrimental`, `restore`, `invisibility`, `werewolf`, `vampireLord`, `etherealize`, or `buff`). `restore` covers nondetrimental value modifiers that raise health, magicka, or stamina as their primary value. The apply event carries no magnitude, so an effect counts as raising when at least one spell, potion, enchantment, scroll, or ingredient applies it with a positive magnitude, or when none of them applies it. Items without a positive magnitude at load are read again at each event, because scripts can set the magnitude later. A nondetrimental modifier of those three values that raises nothing or is `Hostile` leaves no row. Remaining nondetrimental effects qualify as `buff` when they have a name, are visible in the UI, use a casting type other than `ConstantEffect`, and target the player or a current teammate. `detrimental` covers effects with the `Detrimental` flag, and effects that would qualify as `buff` but are `Hostile`, such as paralysis. A loaded `EffectIgnorePlugins` match suppresses the event before classification. Repeat applications of the same target, caster, and effect are suppressed for two seconds from the first application in the window. At 4,096 live windows, untracked combinations pass without opening a window. Each run epoch starts with an empty window set. `werewolf` and `vampireLord` mean that the effect was applied. They do not prove that the race changed, and no dedicated row marks a race change. In the five transformations and five returns tested, an `item` row moved the transformation armor (`Skyrim.esm:F6002` or `Dawnguard.esm:11A84`) to and from the player. One `werewolf` row had no race change and no such `item` row. |
| `soul.trap` | normal | `trapper`, `target`. |
| `anim` | detail | `id` (`"player"` or the enemy's eight-digit uppercase runtime FormID), `tag` (up to 128 bytes from the graph), and numeric `lagMs` (milliseconds from capture to submission by the background worker). `gt` uses the latest game-day sample from the main-thread poll in the same epoch. |
| `anim.actor` | detail | `id` (eight-digit uppercase runtime FormID) and `actor` (entity object). Submitted after the first successful attachment. A tracked enemy with a pending mapping can retry every poll. A rejection postpones further mapping submissions until the next poll. The recorder accepts at most one mapping per enemy per run. Join enemy tags to this row using run and `id`. |
| `item` | normal | `item`, signed `count`, `from`, `to`. Either end can be the player. A match between the item's originating plugin and a loaded `ItemNoisePlugins` row adds `noise: true` and increments that row's `hits`. |
| `consume` | normal | `actor` (player or a loaded teammate), `item`, `kind` (`potion`, `food`, or `poison`), `hpPct`, `mpPct`, and `spPct`. The ratios use the current value divided by `GetActorValueMax` at the equip notification. In the tested mod list, one timed potion was used up about a second after the key press, and the row held the health from before it started to heal. An invalid ratio is null. One item used by the player leaves two outgoing `item` rows. |
| `poison.apply` | normal | Empty object. The player's `PoisonedWeapon::Event` carries no fields. The recorder emits for each notification it receives. Applying a poison leaves no `consume` row. The poison is in the outgoing `item` rows at the same time. |
| `equip.combat` | detail | Player `actor`, `item` (weapon, shield, or arrow), and boolean `equipped`. The player must be in combat at the equip or unequip notification. Skyrim's automatic unarmed weapon (`Skyrim.esm:1F4`) is excluded. |
| `barter.merchant` | normal | `merchant`, from the first reference that passes validation among the BarterMenu target, dialogue speaker, and last dialogue speaker. Only the menu opening can emit this row. If no candidate passes on an active barter opening, `health.json`'s `barterMerchantMissing` increases. |
| `activate` | detail | `target` reference and boolean `sneaking` for a player activation. |
| `lock` | normal | `target` reference, boolean `locked` after the change, and engine lock `level` when locked. The player and target must be in the same interior cell or in exterior cells of the same worldspace, within 1024 units inclusive. |
| `lock.picked` | normal | Empty object from `LocksPicked::Event`. |
| `pickpocket` | normal | Signed `numItems` from `ItemsPickpocketed::Event`. |
| `chest` | detail | Empty object from `ChestsLooted::Event`. In the two containers tested, it came with the first item taken, within 2 ms of that `item` row, and not when the container was emptied. |
| `furniture` | detail | `furniture` reference, boolean `entering`, and optional numeric `benchType` for a workbench. Types are 1 create object, 2 weapon smithing, 3 enchanting, 4 enchanting experiment, 5 alchemy, 6 alchemy experiment, and 7 armor smithing. |
| `stat` | normal | `stat` name and signed `value` from `TESTrackedStatsEvent`. The game raises some stats, such as `Chests Looted` and `Items Pickpocketed`, without sending this event. |
| `stat.baseline` | normal | `stats` object mapping engine stat names to signed values. On 1.5.97, 1.6.1170 and 1.7.104, the main-thread poll reads the initialized stat table and queues one row per run after `baseline`. It skips null and unreadable names. `health.json` reports `pending` while waiting, `recorded` after queue acceptance, `unsupportedRuntime` for other runtimes, or `failed` if a table or queue submission stays unavailable after five seconds of retries following the first attempt. |
| `craft` | normal | `item`, raw type flags `f08`, `f09`, `f0a`, occupied `furniture` reference. |
| `party` | normal | `current` and `loadedFormer` arrays, emitted when the sampled membership changes. Teammates enter the list when observed in location, combat, death, bleedout or player inventory transfer events. Their form IDs remain eligible for polling within the run. Equipment events use the resulting loaded teammate snapshot. |
| `rest` | normal | `mode` (`sleep` or `wait`), `interrupted`. The `Sleep/Wait Menu` opening supplies the start observation. |
| `menu` | low | Engine menu `name`, `opening`. Covers map, loading, dialogue, barter, container, crafting, lockpicking, sleep/wait, console and gift menus. |
| `world.time` | normal | `year`, `month` (zero-based), `day`, `hour`, `timescale`, `baseline`, and `deltaHours` after the first sample. Emitted at whole-hour changes and clock jumps. |
| `weather` | normal | `weather` and optional `previous` form keys, `editorId`, comma-separated `kinds`, `skyMode`, and `baseline`. The first sample and changes in the weather form are recorded. `skyMode` is the mode when the weather row was recorded. `weather` is null when the current form is missing. `previous` is null when the prior sample had no weather form. |
| `equip.snapshot` | normal | `actor`, `rightHand`, `leftHand`, `power`, `worn`, and `baseline`. A worn item has `key`, `name`, `type`, and may include `shown`, `health`, `slots`, `hand`, and `playable`. `worn` combines instances of the same base form into one item. It uses the first display name found for `shown` and the last health value found for `health`. Gear is sampled for the player and observed loaded teammates, then again after an equip burst settles for 1.5 seconds, with a 5-second cap on the scheduled time. An unavailable teammate is rescheduled when it becomes available again within the run. Books and alchemy items do not schedule a snapshot. |
| `player.state` | low or normal | `what`, boolean `value`, and `baseline`. Sampled every 500 ms and written initially and on change. `killMove` and `godMode` are normal. `sneaking`, `mounted`, and `swimming` are low. |
| `external` | critical | The validated UTF-8 JSON object from the SKSE ModEvent below. |

Damage can pass the teammate filter once an event such as a location change adds the teammate to the run's known list and a poll publishes their loaded actor.
The combat sinks use that same teammate snapshot with either `DamageHook`
setting. Run transitions clear the snapshot. `DamageHook=0` disables hook
installation, expired DoT output, and crisis recovery polling. The adapter hit
count includes every applicable parry signal, including signals grouped into an
earlier parry, and effects the ignore adapter suppresses.

NPC parries of player attacks go unrecorded because the parry signal omits the
attacker. Player bow tags supply draw state even when omitted from `AnimTags`.

Graph tags match `[Adapters] AnimTags` and count toward the matching adapter
row's `hits` during active capture, including matches lost to the animation
ring or recorder limits. Load, revert and new game callbacks pause capture
until the periodic task observes an active epoch. An epoch change discards
buffered captures from the preceding epoch.

Combat notifications identify opponents targeting the player or a teammate.
An enemy must be alive, loaded and in combat to enter the tracked set of up to
32. A tracked enemy keeps its slot during 3D loss and can reattach when 3D
returns. A changed graph triggers reattachment for an enemy or the player.
Each poll checks up to four tracked enemies in rotation. Checking all 32
takes eight polls (two seconds at 250 ms per poll). Newly admitted enemies
join at the end of the rotation so existing turns stay in order.
At capacity, new candidate notifications are deferred without an actor lookup,
and existing deferred candidates wait. When a slot opens, the poll retries
deferred candidates in arrival order before new ones, stopping when tracking
is full. A retry removes a candidate whose reference cannot be resolved, who
is dead, who left combat, or who joined the player side. A candidate without
3D can wait for it to return. The deferred list holds up to 32 candidates for
the current epoch and evicts the oldest on overflow. The SKSE log reports the
first time capacity holds a candidate back and can report again after a slot
opens. The queue holds up to 256 distinct candidates between polls. A dropped
candidate needs another combat notification to enter.

With `N` queued notifications, a poll can look up enemy actors for up to four
rotation checks, 32 existing mapping retries, 32 deferred candidates, and `N`
new candidates. If tracking is full after rotation, candidate lookups are zero
and the total is at most 36. If a slot is open, at most 31 tracked enemies can
retry a mapping, so the total is at most `67 + N`, with `N` at most 256.
A player race switch also schedules reattachment in the next SKSE main-thread
task pass.

The animation ring holds 512 captures and drains in reservation order.
The background worker runs every 250 ms. Each drain submits at most
`max(1, DetailPerSec / 8)` `anim` events, using integer division. Ring
overflow contributes `anim` to a gap with `reason: "queue"`. Captures
discarded by the drain limit contribute to `reason: "budget"`.
The worker reports both losses before formatting and submitting samples.

Send `TulliusNovelist_Event` with `numArg=1.0` and a UTF-8 JSON object of up
to 4,096 bytes in `strArg`. The engine interns the ModEvent name and `strArg`
in its case-insensitive string pool. The name matches regardless of case.
Payloads that differ only in case can share the spelling interned first, so
each `occurrenceId` must be unique even when compared case-insensitively.

Keys must be unique within each object. Objects and arrays can nest to a
maximum depth of 32, counting the outer object as depth 1. Numbers that
convert to positive or negative infinity as doubles are rejected as `badJson`.
Underflow to zero is allowed. Raw U+2028 and U+2029 in strings are stored as
`\u2028` and `\u2029`.
The required fields are `v` (a JSON number equal to 1, such as `1`, `1.0`, or
`1e0`), `kind` (`intimate`, `defeat`, or `custom`),
`occurrenceId` (nonempty string), `rating` (`general` or `adult`), `certainty`
(`fact` or `estimate`), and `source` (nonempty string). Optional `text` is a
string of up to 200 Unicode code points. `health.json` reports the
`externalRejected` counters `oversize`, `badJson`, `badVersion`, and
`badSchema`. For quest supplements it reports journal stage or item mismatches,
including an instance that disappears during lookup (`journalMismatch`),
matched entries with empty or unreadable engine text (`journalEmpty`), missing quests or
instances (`questTextMissing`), and rejected task submissions (`journalDropped`).
The 64-task cap spans all epochs. A journal instance that disappears during
the engine lookup counts as both `journalMismatch` and `questTextMissing`.
A stage with no journal entry, such as a quest completion stage, can also
count as `journalMismatch` when the engine retains the previous journal stage.

The queue accepts `critical` up to 100% of configured bytes, `normal` up to
70%, `low` up to 50%, and `detail` up to 30%. `DetailPerSec` sets the number
of detail events admitted in the preceding second. It defaults to 200, accepts
0 for unlimited, and applies a minimum of 20 to positive values. A gap's
`reason` is `queue`, `budget`, or `oversize`. Queue limits take precedence
over the detail budget. Consecutive drops with the same reason share a gap
until the next accepted event, save cutoff, or run end. Earlier records
without a reason are interpreted as `queue`. When the reason changes, the
recorder queues the current gap if it fits within the byte limit. Otherwise
it keeps accumulating drops in the current gap and sets its reason to `queue`.

Below 25% of `QueueKB`, non-critical events and gap rows use the writer's
periodic drain. The writer is notified after the queue lock is released for
a run start or end, an enqueued save row, shutdown, a `critical` event, a
queue-limit rejection, or an append that leaves the charged queue bytes at
or above 25%. Its next wait expires at the earliest of the scheduled flush,
the scheduled health report, and 50 ms from the start of the wait. A game
crash or exit to desktop can therefore lose non-critical events that spent
up to 50 ms waiting for an idle writer. Windows timer resolution and
scheduling stretch this in practice: the core test measured 82 ms from
enqueue to file for an ordinary event. Slow I/O can add latency. The periodic disk flush and the immediate flush on a save row
still apply.

The save callback writes the co-save cutoff and returns without waiting for
the run file. The writer drains earlier events before it writes and flushes
the save row. With periodic draining, more events can still be queued when
the save arrives, extending the window in which a crash immediately after
save can leave the co-save cutoff ahead of the last row in the run file.

Timing values in `health.json` are process-wide microseconds. Percentiles
use 1 µs buckets through 1024 µs, followed by doubling upper bounds. Counts
and queue high-water mark are cumulative. `poll` times the periodic task.
`animPoll` times the animation work inside `poll`. `anim` times the graph sink
and `race.switch` covers the race event and the scheduled player reattachment.
`animDrain` times the background worker's ring drain and submission.
These metrics appear in both the measurement trace and `health.json`.
The trace report displays `animDrain` separately and excludes it from frame
totals and the skipped-frame and outside-frame call counts. The store
checker exempts it from the 20 µs game-thread p99 warning.
`save` and `writeRecord` time the recorder save callback and its SKSE write
call. Each successful `save` row also carries `saveUs` and `writeUs` in
microseconds. `saveUs` is sampled just before the recorder enqueues the save
row, while the callback is still running. It includes the wait to reacquire
the recorder mutex after the write. These fields are optional when reading
older stores.

In the release build, the `health.json` metric `damage` starts after the player
and teammate address filter accepts the call and ends before the chained
function runs. The measurement build writes one depth-zero trace row per hook
call with a non-null target, starting before the filter and ending after recorder work, before
calling the chained function. Calls that pass the address filter use
`damage`. Fast returns from the address filter use `damage.skip`.

The `damage` trace's `checkNs` measures attacker validation. In the `sub`
object shared with menu traces, `entityCacheHits` and `entityCacheMisses` count
entity lookups per traced call. `nameNs` includes the name pointer lookup and any
name copy. `recordLockedNs` measures work under the recorder mutex after it is
acquired, `recordPostNs` measures the unlock, and `notifyNs` measures the
separate writer notification after the unlock. It is zero when the producer
skips the notification. A menu trace's `woke` flag marks a notification
after an append to a previously empty queue.

The `statBaseline` field in `health.json` starts at `pending` for each new run,
including publications before the first poll. `recorded` indicates queue acceptance,
`unsupportedRuntime` indicates that the lookup was skipped for the current runtime,
and `failed` indicates that retries expired.

An outer `ref` points to an earlier event's `seq` in the same run. The
`quest.journal` and `quest.instance` rows require this reference.

`ms` is elapsed milliseconds and `gt` is game days. Both are finite numbers.

`tools/check_store.py STORE --point RUN:CUTOFF` reads an individual story.
Exit 0 indicates an intact story, 1 indicates damage, and 2 indicates a queue
gap, missing run, or missing tail at the requested point. The story summary
counts budget drops as `folded` and oversize drops as `rejected`. Without a
point, gaps are compatible with exit 0. A point in a store with no
`store.json` is reported as a missing run. The checker warns when the largest
recorded `saveUs` exceeds 1,000 microseconds.

## Hooks and adapters

Missing or blank values use the built-in defaults. Lists are comma-separated.
A value replaces the defaults of its key, so a list must repeat every default
entry that should stay. The packaged INI sets `EffectIgnorePlugins` to
`HeightSizeFix.esp, Smooth Moveset.esp`. `Smooth Moveset.esp` switches
animations with zero-magnitude health effects. The `restore` rule rejects
those effects too. The entry drops them before classification.
The parser trims surrounding whitespace and skips empty list entries. For
invalid values or entries, the log identifies the key and the reason. Logged
values use at most 64 input bytes, with the original byte count after a
truncated value. The startup log reports `StorePath=default` or
`StorePath=custom` and omits paths.

| Section | Key | Default | Invalid value handling |
| --- | --- | --- | --- |
| `Hooks` | `DamageHook` | `1` | Values other than `0` or `1` use the default. |
| `Hooks` | `BigHitPct` | `0.25` | Values outside `(0, 1]` and unparseable numbers use the default. |
| `Adapters` | `ParryPlugin` | `ParryAll.esp` | A comma or `*` in the filename restores the default. |
| `Adapters` | `HitTagPlugins` | `ProjectBroHesThere.esp`, `ParagonPerks.esp`, `CalamityAffixes.esp`, `DynamicBlockHit.esp` | An entry containing `*` is skipped. |
| `Adapters` | `EffectIgnorePlugins` | `HeightSizeFix.esp` | An entry containing `*` is skipped. |
| `Adapters` | `ItemNoisePlugins` | `hideQuestItems.esp`, `buy and sell torches.esp` | An entry containing `*` is skipped. |
| `Adapters` | `AnimTags` | The 35 tags in section 3.3 of the [stage 1-2 plan](../docs/stage1-2-plan.md). | A wildcard must appear once, after a nonempty prefix. An invalid entry is skipped. |

`AnimTags` supports exact tags and `prefix*`. Both comparisons ignore ASCII
case. Plugin entries use full filenames including extensions. All adapter
names must be valid UTF-8. An invalid `ParryPlugin` uses the default, and
invalid list entries are skipped. Within each list, the first spelling wins
when names differ only in ASCII case. An earlier `prefix*` also takes
precedence over later tags and patterns it covers. The startup log records
the applied settings and the load state of each adapter row.

`health.json` includes `adapters` once the table is published at `kDataLoaded`.
It groups each row by INI key and the name's original spelling. Plugin rows
report `loaded` from Skyrim's loaded full and light plugin lists. Tag rows
report `null`. `hits` is a process-wide unsigned 64-bit counter per row.
A plugin configured for two roles has an independent row and counter for
each role.

```json
{
  "adapters": {
    "ParryPlugin": {
      "ParryAll.esp": {"kind": "plugin", "loaded": true, "hits": 0}
    },
    "EffectIgnorePlugins": {
      "HeightSizeFix.esp": {"kind": "plugin", "loaded": false, "hits": 0}
    },
    "AnimTags": {
      "BowDrawn": {"kind": "tag", "loaded": null, "hits": 0}
    }
  }
}
```
