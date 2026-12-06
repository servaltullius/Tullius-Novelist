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
| `quest.objective` | critical | `quest`, `instance`, `index`, original display `text`, `old` and `new` objective state enums. |
| `location` | critical | `old`, `new` location, `cell`, `worldspace`. |
| `discovered` | critical | The event's `worldspaceId` and marker `name`. When the name is unavailable, `mapMarkerDataRaw` holds the event's raw pointer value alongside `worldspaceId`. |
| `cleared` | critical | `location`, `cell`, `worldspace`, `interior`, `source: "currentLocation"`, `confidence: "inferred"`. |
| `cell` | critical | `cell`, `interior`, `worldspace`, current player `location`. The poll compares the player location to the last accepted observation and records interior cell entry, interior–exterior transitions and worldspace changes. |
| `death` | critical or normal | `dying`, `killer`, `unique`, `playerSide`. A killer can be a reference such as a trap. Only actors contribute to `playerSide`. Death is critical when `unique` or `playerSide` is true. |
| `bleedout` | critical | `actor` (player or teammate). |
| `level` | critical | `level` (new level). |
| `soul` | critical | `souls` (value from the event). |
| `book` | critical | `book`, `skillBook`. |
| `skill` | low | `skill` (actor value enum), `value` (player's base value). |
| `spell.learned` | critical | `spell`, `source`, and on AE `confidence`. The engine sends the event from `Actor::AddSpell` when it adds, or fails to add, a spell of type 0 or 9 to the player; another plugin can also send it directly. It is not necessarily a first-time learn. On SE (`source` `event`) `spell` is the event's spell. AE builds send an unwritten stack slot, so there (`source` `addedSpells`, `confidence` `inferred`) `spell` is the last entry of the player's added spells, which `AddSpell` appends just before sending. That entry is the previous spell if the append failed or the event came from elsewhere, can be a later spell if another event sink adds one while handling this event, and can be stale while another thread changes the array. Without a spell, `spell` is null and `unknown` is `noPlayer`, `empty`, `unreadable` (the last entry could not be copied), `null`, `notSpell` (not a live spell form: unreadable, unregistered or another form type), or `type` with `spellType`. |
| `combat` | normal | `actor`, `target`, `state` (0 none, 1 combat, 2 searching). |
| `item` | normal | `item`, signed `count`, `from`, `to`. Either end can be the player. |
| `craft` | normal | `item`, raw type flags `f08`, `f09`, `f0a`, occupied `furniture` reference. |
| `party` | normal | `current` and `loadedFormer` arrays, emitted when the sampled membership changes. Teammates enter the list when observed in location, combat, death, bleedout or player inventory transfer events. Their form IDs remain eligible for polling within the run. |
| `rest` | normal | `mode` (`sleep` or `wait`), `interrupted`. The `Sleep/Wait Menu` opening supplies the start observation. |
| `menu` | low | Engine menu `name`, `opening`. Covers map, loading, dialogue, barter, container, crafting, lockpicking, sleep/wait, console and gift menus. |

Timing values in `health.json` are process-wide microseconds. Percentiles
use 1 µs buckets through 1024 µs, followed by doubling upper bounds. Counts
and queue high-water mark are cumulative. `poll` times the periodic task.
`save` and `writeRecord` time the recorder save callback
and its SKSE write call.

The event format still accepts an optional outer `ref` for references to
earlier events in the run.

`ms` is elapsed milliseconds and `gt` is game days. Both are finite numbers.

`tools/check_store.py STORE --point RUN:CUTOFF` reads an individual story.
Exit 0 indicates an intact story, 1 indicates damage and 2 indicates gaps in
the story. Without a point, gaps are compatible with exit 0.
A point in a store with no `store.json` is reported as a gap.
