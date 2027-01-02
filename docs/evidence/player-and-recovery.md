# Windows player, replay recovery and frame budget

2 January 2027 UTC • main through #238

## Where the correction time went

Hero rechecked the pinned span236 diagnostic from six checkpoints, two correction directions and five repetitions. The 60 changed corrections covered 420 simulated steps. Restore averaged 1.7569 ms and simulation averaged 49.1951 ms. The combined range was 42.0968 to 62.3323 ms. Capture and checking brought the average to 75.2047 ms. The diagnostic includes instrumentation and does not qualify as a release run.

| Work | Mean ms per correction | Share of simulation |
| --- | ---: | ---: |
| Guest slot 8 | 18.9551 | 38.53% |
| Guest slot 25 | 17.7779 | 36.14% |
| Guest slot 18 | 9.1677 | 18.64% |
| Other work | 3.2944 | 6.70% |

With the measured mean restore, the 12 ms limit leaves less than 10.2431 ms for all seven steps, or 1.4633 ms per step if evenly split. The mean simulation needs more than a 4.80× speedup at that restore cost. At a nominal 3.6 GHz that is about 5.27 million serial cycles per step versus 25.30 million today. These are frame-time equivalents, not measured clock counters. Even eliminating slot 8 entirely would leave about 32 ms. Each step depends on the preceding corrected state.

The [two-compiler word translation probe](https://github.com/seiiimy/smash4-legacy/actions/runs/53227959344) matched 102 valid and 78 rejected cases in each configuration. On two earlier profiles, only 4.37% and 4.16% of samples were in the three related functions combined. Even removing all that sample time would save under 5% on those profiles. The experimental path stays out of main. Require paired measurements on the same real inputs, frame hashes and per-correction times before adopting any change.

## Real renderer results

[Seimy’s four runs](https://github.com/seiiimy/smash4-legacy/pull/235) at af76e95 had matching final logged hashes. Combat improved from 50.43 to 56.00 FPS, results slowed from 32.76 to 29.01, and rematch missed 11,495 deadlines versus 10,630 out of 11,722. Results averaged 24.129 ms of game and driver work alone on the candidate. Removing every host draw would still miss 16.667 ms. Keep this draft separate. Trace the wait preceding the absent requests and compare baseline attachments around 9095 on each screen. No steady 60 or 120 Hz acceptance.

## Reproducible checks on synthetic data

* [#231 Windows](https://github.com/seiiimy/smash4-legacy/actions/runs/53226865550) passed 122 Python tests, a memory-only audio program, the player and headless builds, managed file verification and 60 startup ticks plus seven restored ticks. Check the [launcher instructions](../../launcher/README.md) for a separate Vanilla build. Device drift, actual profile transitions and the live match are open.
* [Peace’s #230](https://github.com/seiiimy/smash4-legacy/actions/runs/53225928976) separated intact old lists from damaged or mixed files. #233 preserved all 16 stock Little Mac slots. The seven export and installation suites passed 82 tests, including 586 synthetic roster entries and 2,344 component roles. In-game pairing and final content review remain open.
* [#232 and #234](https://github.com/seiiimy/smash4-legacy/actions/runs/53227348395) passed 21 presentation programs, 3,317 host checks, and the stage worker accepted five controls and rejected 36 malformed inputs. Six reference and 14 dump cases passed. Rebuild the worker and Python harness together before a private stage comparison. No legal or alternate stage approval.
* [#236 Windows and Linux](https://github.com/seiiimy/smash4-legacy/actions/runs/53227513278) checked 11 stepped guest ticks against straight execution and passed 20 presentation programs. The opt-in diagnostic rejects Vanilla. Fighter ownership does not identify Training. The normal player rejects the switch.
* [#238](https://github.com/seiiimy/smash4-legacy/actions/runs/53227701229) retained the latest failed automatic write on switching to manual. All four games were saved in order. The sanitized replay suite passed 5,529 checks. Test a disconnect during a retry next.

## Route review

For #237, six new and 13 adjacent tests passed. Hero checked the recorded actor selectors against archived metadata for 21 captures with 6,027 corrected rows. Two previously ambiguous Fox down-special routes selected repeated motion rows with body script entries. Of the 60 investigated gaps, six more showed motion only and 52 lacked a selection in this review, including ten ground actions outside this probe. A script entry does not establish script execution, reflector behavior or full fighter parity.

All existing pass requirements, ownership and release approvals remain in force.
