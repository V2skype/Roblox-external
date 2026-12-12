# Offsets diff — `tea external` (v4 + v3) vs `roblox-external`

Read-only comparison. No code was changed.

Files compared:

| label | path |
|---|---|
| **ours** | `roblox-external/src/offsets_roblox.hpp` (values plus the matching third-party dump `roblox-external/docs/offsets.json`) |
| **tea v4** | `.scratch/refs/tea-v4/tea external/tea external/src/roblox/offsets.h` (57 named entries) |
| **tea v3** | `.scratch/refs/tea-v3/tea external/tea external/src/roblox/offsets.h` (52 named entries) |

---

## 1. Bottom line

**Nothing in either tea file can be adopted into our build without a new dump.** They do have four constants that equal ours (`RealDataModel 0x1F8`, `ChildrenStart 0x70`, `NameContainer 0x68`, `ScriptContext 0x440`), but every one of those is also identical in the unrelated `maple` build (`version-9ac8595712b447a7`), so the agreement is structural stability, not proof of a shared build, and it teaches us nothing our own dump does not already give us.

The two values they could have "confirmed" for us and instead contradict us — the fake-DataModel static pointer and the `GameLoaded` field — are off by `0xB700` and `0x10`. Two of the three static pointers in their file disagree with ours.

**And the categories asked about are simply not in their files at all.** Their `offsets.h` is an *internal-executor* table (call `print`/`task_defer`, Luau VM internals, a signature/signer block, `luavm_load`). It contains **zero** camera, humanoid, visual-engine, team, tool, place-id, job-id or ping offsets. So there is no camera/tool/place-id knowledge in these files to import, correct build or not.

---

## 2. Build claims (version strings)

**ours** — claims a build, explicitly, in the header and enforced at runtime:

```
inline constexpr char kBuild[] = "version-a6be0dc9d0dd480e";
// Dumper : RbxDumperV2 2.2.5, dumped 19:53 01/12/2026 (GMT), 394 offsets
// Source : https://offsets.imtheo.lol/version-a6be0dc9d0dd480e/offsets.json
```
`src/app.cpp:661` refuses to run on any other client (`"allow_other_build=1 is set"`), and `build/Release/roblox_external_diagnostics.txt:10-11` records the live client as `version-a6be0dc9d0dd480e` with the table matching.

**tea v4** — claims **no build at all**. There is no version string, no date, no dumper name, no comment about a client build anywhere in the tree (grepped `version`, `build`, `0x8f`, `0x8d` across `src/`, `main.cpp`, `env.luau`, `hooks.cpp` — no hit). Its only implicit identity is that it is a bag of module-relative RVAs (`rebase()` adds `globals::base`), which are valid for exactly one unnamed build.

**tea v3** — same: **no build claim anywhere**.

| file | version string | build identifiable? |
|---|---|---|
| ours | `version-a6be0dc9d0dd480e` | yes, stated + enforced + measured live |
| tea v4 | none | **unknown build, and demonstrably not ours** (see §4) |
| tea v3 | none | **unknown build, and demonstrably not ours** |

### Which build tea v4 actually is (inference, clearly labelled)

Cross-referencing the workspace's other tables, tea v4's values line up with the `maple` tree, which does carry a version string — `version-9ac8595712b447a7` (`.scratch/refs/maple/src/source/game/offsets/offsets.h:6`):

| value | tea v4 | maple (`9ac859…`) | ours (`a6be0dc9…`) |
|---|---|---|---|
| `print` / `Misc::Print` | `0x1d071a0` | `0x1d071a0` | not present |
| `TaskScheduler::Pointer` | `0x8f026a8` | `0x8f026a8` | `0x8F17A58` |
| `TaskScheduler::MaxFPS` / `scheduler::fps` | `0xb0` | `0xb0` | dump says `4096` (not a usable offset) |
| `DataModel::GameLoaded` | `0x5c8` | `0x5c8` | dump says `0x5B8` (1464) |
| `FakeDataModel::Pointer` | `0x8f59810` | `0x8bcfd50` | `0x8F64F10` |
| `RealDataModel` | `0x1f8` | `0x1f0` | `0x1F8` |

Four of six match `maple`'s build exactly and disagree with ours. The two that do not match `maple` (the fake-DataModel static and `RealDataModel`) **are** the ones that match ours. That is contradictory: a single build cannot have both. Conclusion stated conservatively:

* **Certain:** tea v4 is **not** our build — its fake-DataModel pointer is `0xB700` away and its `GameLoaded` is `0x10` away from ours.
* **Likely:** tea v4's file is a hand-assembled table, mostly from a build near `version-9ac8595712b447a7`, with at least one field carrying a value from a later build (ours or one near it). Treat it as an **unlabelled, internally inconsistent** table. Do not treat any single entry as authoritative for any build, including its own.
* **Certain:** tea v3 is a different build from tea v4 — its Instance layout is `+8` (name `0x70`, children `0x78` vs v4's `0x68`/`0x70`) and its Luau ABI is almost entirely different (`l_userdata` `0x8` vs `0x28`, `g_mainthread` `0x60` vs `0x1a0`, `tbl_node` `0x28` vs `0x20`, `l_gt` `0x80` vs `0x8`, `core::identity` `0x30` vs `0x60`). v4 is the newer of the two (it adds the scheduler block, `signer::verify`/`key`, and the post-shift Instance layout). Neither is dated relative to ours.

---

## 3. Constants present in both files

Values are as written in each file. "Delta" is `theirs − ours`.

| # | what it is | ours | tea v4 | tea v3 | verdict |
|---|---|---|---|---|---|
| 1 | static fake-DataModel pointer (module-relative) | `FakeDataModelPointer = 0x8F64F10` | `data_model::fake_data_model = 0x8f59810` | `0x8dc8000` | **DISAGREE — do not take.** v4 is `0xB700` (46,848 bytes) lower than ours; v3 is `0x19CF10` (1,691,408) lower |
| 2 | fake DataModel → real DataModel field | `FakeDataModelRealDataModel = 0x1F8` | `real_data_model = 0x1f8` | `0x1f8` | agree, all three |
| 3 | DataModel → ScriptContext | `DataModelScriptContext = 0x440` | `script_context = 0x440` | `0x440` | same number, **different access path** (see §4.3); ours is declared but not used anywhere in `src/` |
| 4 | child list of an Instance / of the DataModel | `InstanceChildrenStart = 0x70` | `data_model::children = 0x70` | `children = 0x78` | v4 **agrees**; v3 is `+0x8` (8 bytes) — **DISAGREE** |
| 5 | Instance name | `InstanceNameContainer = 0x68` | `instance::name = 0x68` | `name_container = 0x70` **+** `name = 0x8` | v4 **agrees** (both: `0x68` holds a pointer to a `std::string`-shaped object). v3 differs: container is `0x70` (+8 from ours) and the string is then at container`+0x8` |
| 6 | string length / capacity field inside that name object | `StdStringSize = 0x10`, `StdStringCapacity = 0x18` | `string::string_length = 0x18` | `0x18` | same constant `0x18`, **different meaning** (see §4.1) |
| 7 | static TaskScheduler pointer | `TaskSchedulerPointer = 0x8F17A58` (declared, unused) | `scheduler::task_scheduler = 0x8f026a8` | not present | **DISAGREE by `0x153B0`** (86,960 bytes) |

One more field is present in tea v4 and in our *dump* but not as a constant in our header, and it is the strongest build-divergence evidence, so it is listed here rather than hidden:

| # | what it is | ours (dump `offsets.json`) | tea v4 | verdict |
|---|---|---|---|---|
| 8 | DataModel → GameLoaded | `"GameLoaded":1464` = `0x5B8` | `game_loaded = 0x5c8` | **DISAGREE by `0x10`** (16 bytes) — the two builds are not the same build |

Everything else in either tea file has no counterpart in `offsets_roblox.hpp` at all (§5).

---

## 4. Traps in the entries that look compatible

### 4.1 `0x18` means different things in the two code bases

tea reads the name length at `string + 0x18` and calls it `string_length`:

```cpp
const auto length = memory->read<int>(string + offsets::string::string_length); // 0x18
if (length >= 16u) { string = memory->read<uint64_t>(string); }                 // heap pointer at +0
```

For MSVC `std::string` the layout is `{char buf[16]; size_t size; size_t capacity}` — `0x10` is size, `0x18` is **capacity**. Our code reads both (`StdStringSize 0x10`, `StdStringCapacity 0x18`) and bounds the copy by the real size. `maple`'s table also calls the size `StringLength = 0x10`. So the number matches ours by coincidence of layout; the *semantics* they attach to it are wrong. Our `ReadStdString` is the correct one — no change justified, and nothing to learn here.

### 4.2 The four agreeing constants prove nothing

`RealDataModel 0x1F8`, `ChildrenStart 0x70`, `NameContainer 0x68`, `ScriptContext 0x440` are also all identical in the `maple` build `9ac859…`, which differs from ours in `RealDataModel` (`0x1f0`), `Player::ModelInstance` (`0x290` vs our `0x2C0`), `Player::Team` (`0x2d0` vs our `0x300`), `Workspace::World` (`0x3f8` vs our `0x408`), `World::Primitives` (`0x2a8` vs our `0x298`), `Primitive::Owner` (`0x218` vs our `0x220`). These four fields are simply stable across recent builds. Do not read their agreement as corroboration of the build, and do not use them to "bridge" any of the disagreeing entries.

### 4.3 Their `script_context` path is not ours and should not be copied

tea v4 finds ScriptContext as:

```cpp
children_start = *(data_model + 0x70);   // 0x70 -> pointer to the child-list block
first_child    = *(children_start);      // first slot
script_context = *(first_child + 0x440); // 0x440 read from the FIRST CHILD, not from the DataModel
```

Our measured layout for `0x70` agrees (offset `0x70` holds a pointer to a `{begin, end, capacity}` block, `0x10`-byte slots, object at slot`+0`), and our dump plus `maple` both place `ScriptContext` at **DataModel**`+0x440`, not at a child`+0x440`. So the constant is the same and the dereference chain is one level off in their code. Reading a ScriptContext out of `DataModel->children[0]+0x440` on our build would return whatever happens to live at that offset inside Workspace. We do not use `DataModelScriptContext` today; if it is ever needed, resolve it as `DataModel + 0x440` and validate the result, not with their chain.

### 4.4 The two tea files are not interchangeable

`v3` and `v4` disagree with each other on name (`0x70`+`0x8` vs `0x68`), children (`0x78` vs `0x70`), every Luau frame offset, `core::identity`/`capabilities` (`0x30`/`0xA0` vs `0x60`/`0x50`) and `l_gt` (`0x80` vs `0x8`). Mixing entries from the two — or from either into ours — produces a silently wrong read, not a crash, because `Read()`/`Canonical()` will happily accept a plausible pointer.

---

## 5. Constants only tea has

### 5.1 The categories that were asked about

For each of these the answer is the same: **tea has no entry at all**, in either version. Nothing to diff, nothing to adopt, no delta. The column "our nearest" is given so the gap is on record.

| category | tea v4 / v3 | our nearest value | delta |
|---|---|---|---|
| camera | **absent** | `WorkspaceCurrentCamera 0x4A8`, `CameraPosition 0x1A0`, `CameraSubject 0xB0`, `CameraFieldOfView 0x128` | n/a — nothing to compare |
| humanoid fields | **absent** | `HumanoidHealth 0x184`, `HumanoidMaxHealth 0x1A0`, `HumanoidWalkSpeed 0x1C8`, `HumanoidWalkSpeedCheck 0x39C`, `HumanoidJumpPower 0x19C`, `HumanoidRootPart 0x460`, `HumanoidMoveDirection 0x134`, `HumanoidEvaluateStateMachine 0x1D1`, `HumanoidPlatformStand 0x1D5` | n/a |
| visual engine | **absent** (no static VisualEngine pointer, no `ViewMatrix`, no `Dimensions`) | `VisualEnginePointer 0x8A07518`, `VisualEngineFakeDataModel 0xAF0`, `VisualEngineViewMatrix 0x1B0`, `VisualEngineDimensions 0xB10` | n/a |
| DataModel children | present — see §3 row 4 | `InstanceChildrenStart 0x70` | v4 `0`, v3 `+8` |
| name | present — see §3 row 5 | `InstanceNameContainer 0x68` | v4 `0`, v3 `+8` |
| team | **absent** | `PlayerTeam 0x300` | n/a |
| tool | **absent** | no tool field; nearest used are `PlayerModelInstance 0x2C0`, `BasePartPrimitive 0x178`, `PrimitiveOwner 0x220` | n/a |
| place id | **absent** | none in our header; our dump records `PlaceId 0` (unresolved) | n/a |
| job id | **absent** | none in our header; our dump records `JobId 0x108` (264) | n/a |
| ping | **absent** | none in our header and nothing in the dump; the only stats-shaped entry is `StatsItem::Value 0x98` (152), which is not ping | n/a |

That is 0 of 10 categories with anything usable. The whole value of these files to us is the four structural constants in §3, and we already have all four from our own dump with a stated build.

### 5.2 Executor-side entries (no counterpart in our tree, out of our scope)

Listed for completeness, so it is clear the file was read in full and nothing was skipped. None of these exist in `roblox-external`, which has no internal code-execution path at all.

* tea v4 only, function RVAs: `print 0x1d071a0`, `task_defer 0x43c38d0`, `get_global_state 0x425f7a0`, `luau::luavm_load 0x42560b0`.
* tea v3 only, same slot: `print 0x1CE58F0`, `task_defer 0x4323E50`, `get_global_state 0x41ACDB0`, `luavm_load 0x41A3610`. (All four differ from v4 ⇒ different build; `luavm_load 0x41A3610` happens to equal `maple`'s `Bytecode::LuaVMLoad`, another sign these RVAs are stable across builds and cannot fingerprint one.)
* `scheduler::fps 0xb0` (v4) — `TaskScheduler` FPS field; we have no equivalent, and our dump's `MaxFPS 4096` cannot be used as an offset.
* `instance::name`/`name_container` local string reader, `string::string_length` — covered in §3/§4.1.
* Luau VM / stack ABI (v4): `l_userdata 0x28`, `l_global 0x78`, `lua_top 0x70`, `g_mainthread 0x1a0`, `g_registry 0x618`, `tbl_tt 0x2`, `cl_isc 0x3`, `cl_proto 0x18`, `cl_func 0x28`, `p_userdata 0x38`, `p_nested 0x30`, `p_sizep 0xa8`, `tv_value 0x0`, `tv_tt 0xC`, `tv_size 0x10`, `t_tbl 7`, `t_function 8`, `max_capabilities 0x3FFFFFFFFFFFFFFF`.
* Luau VM / interpreter structs (v4): `t_string 6`, `t_userdata 9`, `ts_hash 0x10`, `ts_len 0x14`, `ts_data 0x18`, `tbl_lsizenode 0x6`, `tbl_node 0x20`, `node_key_value 0x10`, `node_key_tt 0x1C`, `udata_tag 0x3`, `udata_data 0x10`, `l_gt 0x8`, `g_udatadirect 0x920`, `udatadirect_stride 0x48`, `udatadirect_namecalltm 0x20`, `udatadirect_namecall 0x40`, `udatadirect_slots 130`.
* `core::identity 0x60`, `core::capabilities 0x50` (v4).
* Signature / signer block (v4): `verify 0x42fd780`, `key 0x670f264`, `key_value 0x74171870`, `marker {0x32,0xC4,0x6A,1}`, `minimum_payload 256`, `maximum_payload 64 MiB`, `trailer_size 24`. v3 has only `key_value`, `marker`, payload bounds and trailer size.

---

## 6. Loud disagreements, in one place

1. **`FakeDataModelPointer`**: ours `0x8F64F10`, tea v4 `0x8f59810`, tea v3 `0x8dc8000`. Off by `0xB700` and `0x19CF10`. Because `0x8F59810` is *inside the same module* and only 47 KB from our real pointer, a "port" of their value would still read a non-null value from our image's data section and could pass a null/plausibility check while pointing at the wrong object — a silent wrong DataModel, not a visible failure. Never substitute it.
2. **`TaskSchedulerPointer`**: ours `0x8F17A58`, tea v4 `0x8f026a8`, off by `0x153B0`. Same hazard. (Ours is currently unused, so nothing depends on it yet.)
3. **`GameLoaded`**: our dump `0x5B8`, tea v4 `0x5c8`, off by `0x10`. One hex digit apart — exactly the kind of value that gets "fixed" by hand and then reads a neighbouring field for ever.
4. **Children start**: tea v3 `0x78` vs our `0x70` (and tea v4 `0x70`). If anyone ever imports v3 as "the other copy", the child walk reads the wrong slot.
5. **ScriptContext access path** (§4.3): same constant, wrong chain on their side.
6. **Name chain**: tea v3 `0x70`+`0x8` vs our `0x68`; tea v4 agrees with us. Do not take v3's pair.
7. **`0x18` string field** (§4.1): same number, different field (capacity vs length).

---

## 7. Can we adopt their camera / tool / place-id knowledge?

No — and not because of a build mismatch, but because **they have none**. There are no camera, humanoid, visual-engine, team, tool, place-id, job-id or ping offsets in `tea-v4` or `tea-v3`, in any form (no constants, no literals, no comments; grepping `camera|humanoid|visualengine|placeid|place_id|jobid|job_id|ping|team|workspace` across both trees yields exactly one hit, an unrelated `"Workspace"` string in the Luau globals list of `execution.cpp`). The only entries we could in principle reuse are the four stable structural constants, which we already have, and one of them (`script_context`) comes with a broken dereference chain.

Consequences for the porting plan:

* No new dump is *saved* by these files. Camera, tool, place id, job id and ping still need our own dump on `version-a6be0dc9d0dd480e` (or a live probe), exactly as before.
* The build gate in `src/app.cpp` should keep rejecting any other build, and no value from `.scratch/refs/tea-*` should be added to the config, not even behind an "unverified" flag — the numbers are plausible enough to be mistaken for ours later.
* If tea is used as a reference at all, use it only as a *shape* reference (which statics exist, how the child list is dereferenced, how the name string is read), never as a source of values.

---

## 8. Facts vs inference, and how to re-verify

**Read directly from the files (facts):** every value in §3, §5; the absence of any version string in both tea trees; the access paths quoted in §4; our build string and the dump's `GameLoaded 1464` / `JobId 264` / `PlaceId 0` / `TaskScheduler MaxFPS 4096` / `Instance{NameContainer 104, ChildrenStart 112, ClassBase 440}` / `VisualEngine{Pointer 144733464, Dimensions 2832, ViewMatrix 432, FakeDataModel 2800}`.

**Inference (label it as such):** that tea v4 is "mostly the `9ac859…` build with one later field mixed in", based on four exact RVA matches against the `maple` table and two contradictions. It is consistent with everything read, but neither tea file states a build, so it cannot be proven from the files alone. The "v4 is newer than v3" ordering is inference from the field layout, not a stated date.

**Shortest way to settle tea v4's build, if it ever matters:** take its `print`/`task_defer` RVAs and resolve them on the client builds you have installers for (`C:\Users\janos\AppData\Local\Bloxstrap\Versions\version-*\RobloxPlayerBeta.exe`); the build where `0x43c38d0` disassembles to a plausible `task.defer` wrapper *and* `0x8f59810` holds a pointer to an object whose `+0x1F8` is a valid DataModel is tea v4's build. Until then it stays unlabelled.

**What must be checked in the game before anything here is trusted for our build:** nothing in this document needs in-game verification — it is a comparison, not a port. If a future step decides to use `DataModelScriptContext`, verify it as `DataModel + 0x440` on `version-a6be0dc9d0dd480e` and confirm the result is the instance whose class name is `ScriptContext`, rather than trusting either tea or the dump's bare number.
