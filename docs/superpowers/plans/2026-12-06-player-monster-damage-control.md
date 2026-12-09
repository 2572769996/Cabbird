# 玩家与怪物伤害控制实施计划

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans. Steps use checkbox syntax for tracking.

**Goal:** 在 Cabbird DamageReplay 中为自己和两名队友分别设置玩家输出伤害执行次数，并可按受击对象选择是否重放怪物伤害；0 次抑制、1 次原样执行、N 次重放。

**Architecture:** 继续使用 DamageReplay 已有的 OnExecuteDamageElement 原生事件重放路径。通过当前玩家 roster、伤害来源/接收者 ID 和 JP dump 提供的实体类型识别目标；任何元数据、生命周期或联机所有权信息未通过校验时，原事件只执行一次。配置区分“没有自定义次数”和明确的 0。

**Tech Stack:** C++20、Cabbird SDK/IL2CPP 元数据服务、CMake、PowerShell、JSON Profile 与本地化。

**Spec:** docs/superpowers/specs/2026-12-06-player-monster-damage-control.md

## Global Constraints

- 只对完整识别且通过生命周期校验的伤害事件应用 0/N；未知或失配一律执行原事件一次。
- 使用现有游戏原生元素复制、执行和远端转发流程；不直接写 OutputDamageData。
- Entity.data 和 BaseData.entityType 需由运行时元数据验证，并与 JP Profile 中从 AZ Pro dump 核实的值一致。
- 保留旧配置行为，旧字段缺失时沿用已有默认；明确保存的 0 必须保留为 0。
- 所有 fixture/test/build helper 留在 Cabbird .temp，不提交；保留未跟踪 damage_replay_runtime_contract.obj。
- 保留 Kibo 当前热键修复和 stash。游戏内验证通过前不推送、不触发 Release。

## Review Focus

- 玩家次数为 0 与未配置值不可混淆；旧配置不能意外屏蔽或放大伤害。
- 队友重连或换位后，设置必须继续绑定 playerId，不能错套到另一人。
- 只识别 JP dump 确认的 Monster、KiBoBoss、KiBoMonster；其他来源按原逻辑放行。
- 远端队友的怪物伤害只有在目标身份、元素生命周期和原生转发条件都通过校验时才可重放。
- 重放会重复整次原生事件的副作用；UI/说明不能把它描述成公式数值乘法。

---

### Task 1: Pin zero, migration, and recipient routing semantics

**Files:**
- Modify test: .temp/damage_replay_zero_contract.cpp
- Modify test build file: .temp/CMakeLists.txt
- Test production helper: plugins/DamageReplay/player_selection.hpp

**Interfaces:**
- PlayerSelection keeps id, enabled, and replay_count, then adds has_replay_count and monster_target_enabled.
- ResolvePlayerReplaySettings(selections, id, default_enabled, default_count) uses replay_count when has_replay_count is true, including 0; otherwise it uses default_count.
- Add RecipientSlot { Unknown, Self, Peer0, Peer1 } and ResolveRecipientSlot(receiver_entity, controlled_entity, roster).
- Add IsMonsterEntityType(entity_type) for the three verified JP enum values.

- [x] Add contract cases for explicit 0, missing-count fallback, 1/N values, independent peer settings, local/peer/unknown target mapping, and Monster/KiBoBoss/KiBoMonster recognition.
- [x] Configure and run the standalone contract before production changes:
  cmake -S .temp -B .temp/damage-replay-contract-build -G "Visual Studio 17 2022" -A x64
  cmake --build .temp/damage-replay-contract-build --config RelWithDebInfo
  .temp/damage-replay-contract-build/RelWithDebInfo/damage_replay_zero_contract.exe
  Expected: the current implementation fails the explicit-zero case.
- [x] Implement the selection and routing helpers in player_selection.hpp.
- [x] Re-run the same executable and confirm every case passes.

### Task 2: Add validated JP monster source and recipient routing

**Files:**
- Modify: plugins/DamageReplay/plugin.cpp
- Modify: plugins/DamageReplay/profile/jp/compatibility.profile.json
- Test: .temp/damage_replay_zero_contract.cpp

**Interfaces:**
- Extend native metadata resolution with EntityHandle.get_entity(): EntityHandle -> Entity.
- Resolve and validate Entity.data: BaseData and BaseData.<entityType>k__BackingField: EEntityType through the existing metadata service.
- Require the resolved field offsets to match the JP Profile values for Entity.data (0x18) and BaseData.entityType (0x140); JP enum values are KiBoBoss=2, Monster=14, KiBoMonster=18.
- Classify damage as local-player outgoing, teammate outgoing, monster incoming, or unmanaged before changing replay behavior. Do not treat every non-owned source as a teammate.
- Resolve monster recipients by matching the receiver entity ID against the local controlled entity or one of the two current roster controlled_entity IDs.
- Revalidate roster generation, entity identity, element unique ID/version/pool slot, and remote ownership before each repeated execution.

- [ ] Add tests for recipient mapping and unsupported entity types before changing plugin routing.
- [ ] Run the contract and confirm the new classification cases fail before implementation.
- [ ] Add JP Profile expectations and runtime metadata resolution for source entity type.
- [ ] Route verified monster hits through the existing native replay path and keep original-once behavior for any unsupported case.
- [ ] For explicit count 0, skip the original only after source type, target, settings, and lifetime have all been verified.
- [ ] Re-run all contract cases and the Profile validator.

### Task 3: Persist and expose per-player and monster settings

**Files:**
- Modify: plugins/DamageReplay/plugin.cpp
- Modify: plugins/DamageReplay/player_selection.hpp
- Modify: plugins/DamageReplay/manifest.json
- Modify: plugins/DamageReplay/locales/zh-CN.json
- Modify: docs/user-guide/built-in-plugins.md

**Interfaces:**
- Persist the self count, each peer's explicit outgoing count, one monster replay count, self monster-target toggle, and each peer's monster-target toggle.
- Missing monster settings default to count 1 with all monster recipient toggles off.
- Settings schema allows 0 for explicit self/peer/monster counts; legacy global replayCount keeps its existing positive range/default behavior.
- UI labels state that counts repeat the full damage event; each person row shows outgoing settings and whether monster hits apply to that recipient.

- [ ] Add schema and migration assertions for old settings, explicit zero, and monster defaults before changing persistence/UI code.
- [ ] Confirm the migration assertions fail against the old parser.
- [ ] Implement settings save/restore, controls, Chinese text, manifest version bump, and the user-guide explanation.
- [ ] Run migration/settings checks and inspect serialized JSON to confirm self and peer identities remain distinct.

### Task 4: Verify local builds and prepare the JP gameplay test

**Files:**
- Cabbird: changed DamageReplay sources and JP Profile
- Kibo: existing src/render.cpp change

- [ ] Run all Cabbird contract checks from .temp.
- [ ] Run pwsh -NoProfile -File tools/check_plugin_profiles.ps1 -Plugin DamageReplay.
- [ ] Run pwsh -NoProfile -File tools/check_plugin_i18n.ps1 -Plugin DamageReplay.
- [ ] Run build.cmd for the standard Cabbird build and GameRuntime install.
- [ ] Run Kibo cmake --preset windows-vs2022 and cmake --build --preset windows-relwithdebinfo.
- [ ] Run git diff --check in both repositories; inspect changed-file lists and confirm the stash and untracked object remain untouched.
- [ ] Hand over the local build for JP gameplay verification: self/peer outgoing counts 0/1/N, monster count 0/1/N, each recipient toggle, roster changes, and observed server results.
- [ ] After the user confirms gameplay behavior, commit and push the reviewed changes together and trigger the Release build. Do not publish before confirmation.
