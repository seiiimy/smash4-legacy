# Smash 4 Legacy | Match and mod compatibility

Proposed interface for Hero and T26. Only the existing Legacy and Vanilla development paths are implemented. See the [launcher status](../launcher/README.md) and [T26 assignment](T26-HANDOFF.md).

## 4Glory rollback is required for release

The [4Glory project](https://4glory.gg/#faq) is separate from the original For Glory rules and from the 4XM mod. Hero requires a working connection even if it has a different performance envelope. On January 1, 2027 the [public feed](https://4glory.gg/v1/releases) listed 0.3.37 as current and 0.3.34 as the online minimum. The [setup guide](https://4glory.gg/setup/) requires an invited account and USA v304. Our release check accepted 0.3.37 for comparison and rejected 0.3.34, 0.3.31 and 0.3.18. [Check both release numbers](../tests/release/README.md#private-crossplay-receipts) again before testing. These checks establish version eligibility only. A paired match still requires authorized clients and compatible matchmaking and gameplay protocols.

* Keep profile, rules and connection separate. Offer the stock pairing first. Only offer mod sessions with an identical ordered package and matching profile hash on both endpoints. Never load a peer-provided plugin or silently fall back to a different profile.
* Use the supported authentication and match flow once available. Map player slots, pad units, frame epoch, rules, input delay, prediction horizon, state checks and rematches to their documented contract. Negotiate early samples only with explicit peer capability. Keep the existing native transport and its own early input policy independent.
* Run the [local preflight](../launcher/README.md). The known local v304 file matched this project's expected digest, but its whole-file CRC32 differed from the published 4Glory value. Confirm exactly what bytes the partner build checks. Do not alter the executable or waive a failed identity check.
* Run [paired evidence checks](../tests/release/README.md) on authorized independent devices. Both 4Glory backends, both roles, direct stock and matching Legacy and 4xM profiles, stock public rooms at each advertised player count, ranked and unranked tests, rematches, rollback, replay agreement and version/profile refusals are required. Use partner-approved test environments for ranked tests. Capture real traces with consent, and publish only reviewed aggregates. Keep platform pairings and the [speed comparison](PC-COMPARISON.md) separate.
* Re-check the release feed at approval. A new upstream version needs a fresh run and reviewed tracker pin. No game assets, credentials, codes, identifiers or capture files go on Relay. No claim of current interoperability.

## What a player should see

Keep the launcher on **Legacy** by default. **Vanilla** is the second choice. Keep a small **Manage mods** link for local packages. Show a third selectable profile only when a specific version has been validated. Save the last settings independently per profile.

Inside a profile the player chooses Local or Online. Online offers Direct Connect first. Reserve Quick Play for a functioning matchmaking service. On the rules screen offer Competitive, For Glory singles or Custom when supported. A direct invitation should summarize its requirements before the player accepts.

> Vanilla · For Glory singles · 2 stocks · 5 minutes · Ω stages · Direct Connect

The private singles adapter in [game/modes/singles.h](../game/modes/singles.h) takes approved stage and alternate IDs from the host. Legacy can resolve a committed menu selection with `host::menu::singles`. Vanilla calls `modes::Singles::resolve` directly. Compare the invitation with `accepts` before starting the handshake. The preset preserves the profile and binds versioned rules, two stocks, five minutes and no pause. The game still needs to enforce the preset's no-items and no-custom-moves policy and validate the actual stage list. This check does not connect to an external service.

If Legacy uses the same settings, label them **Legacy · For Glory rules**. Avoid implying a connection to Nintendo. A room using different physics must never appear as a compatible Vanilla opponent.

## What the names mean

| Name | Affects | Decision |
|---|---|---|
| Vanilla | Stock Wii U simulation | No custom fighter changes, timing features or Legacy content. Isolated profile settings. |
| Legacy | Our gameplay changes and presentation | Default. Keep Hero's movement and landing preferences independent of third-party mods. |
| For Glory | Original online matchmaking format with specific rules | Implement the rules separately from the network service. No additional game installation. |
| 4XM | A community gameplay overhaul formerly known as Melee HD | Evaluate one precise package at a time. Never infer compatibility from similar mechanics. |
| Direct Connect | How two players find one another | Reuse the native rollback transport only between compatible endpoints. |
| Pretendo | An independent replacement network for Nintendo games | Investigate separately. A server supporting original clients does not establish support for our transport. |

[Nintendo's rules](https://www.smashbros.com/wiiu-3ds/en-uk/howto/gamemode1.html) describe flat Final Destination layouts, no items and recording losses. [The format history](https://www.ssbwiki.com/For_Glory) distinguishes five-minute two-stock singles, timed doubles with team attack off and four-player free-for-all. Disable character customization in the classic preset. Implement singles first. The existing two-peer transport cannot certify doubles or four-player play. Track match records separately by rules and profile.

[The original 4XM announcement](https://www.reddit.com/r/smashbros/comments/7mcumy/melee_hd_officially_changes_names_to_4xm/) and [gameplay demonstration](https://www.youtube.com/watch?v=XLS7_F_S-f0) describe a different build of Smash 4 with wavedashing, L-canceling and changes to hitstun and attacks. The [SmashWiki mod overview](https://www.ssbwiki.com/Gameplay_modification) also documents a character-slot change. Installing stages or costumes alone cannot establish gameplay parity. The latest maintained release, precise patch set and current community online protocol have not been established.

[Nintendo discontinued Wii U online services](https://en-americas-support.nintendo.com/app/answers/detail/a_id/63227) on April 8, 2024. [Pretendo publishes Wii U Smash server code](https://github.com/PretendoNetwork/super-smash-bros-wiiu). Authentication, matchmaking and gameplay synchronization must each be tested. No assumption of a working bridge to Wii U, Cemu or 3DS.

## Compatibility test order

1. **Identify the package.** Ask T26 for the exact release name and project link. Record supported title, revision, DLC dependencies, mod loader, script and parameter overrides, stage changes, native code dependencies, author terms and supported network endpoints. Keep all private inputs local.
2. **Separate runtime requirements.** Distinguish replacements read through the content layer from changes that depend on console-specific runtime behavior. List unsupported requirements explicitly. Treat unknown inputs as incompatible. Do not run unreviewed executable patches.
3. **Match before launch.** Compare a versioned description of the simulation, content, profile, input encoding, rules, stage variant, seeds and start state. Show the first mismatch and let the player back out. Never silently switch profiles or activate files on receipt of an invite.
4. **Compare offline runs.** Use the same saved state, script and match settings. Compare every confirmed frame, including across Windows and Linux. Prove altered inputs change the actual fight. Gate cosmetics separately only after measuring their effects.
5. **Test two native clients.** Repeat identical profile pairs with 0, 40, 80 and 120 ms simulated delay, loss and reordering. Verify corrections, rematches, replay playback and disconnects. Repeat on two physical PCs. Reject mixed profiles and wrong versions before the first frame.
6. **Investigate original-client play separately.** Confirm supported private test arrangements with service maintainers, then test lobby discovery, setup, gameplay, termination and desync behavior. An original client cannot be assumed to restore seven frames on demand. Keep a distinct compatibility queue if it needs different synchronization. Never promise native rollback to unmodified clients without evidence.

### Ownership

T26 owns the compatibility matrix, negative cases and rules data. Peace owns the menu surfaces and user-facing mismatch messages. Hero owns host and wire changes. Seimy owns visual output. Each PR should distinguish inspected, simulated, on-device and two-machine results.
