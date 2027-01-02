# Player and simulation measurements

These checks distinguish full-title observations from synthetic exercises. No new release check is satisfied by the synthetic timing figures.

## Opening picture

[Player and output checks](https://github.com/seiiimy/smash4-legacy/actions/runs/53232756084) on Windows and Linux exercised screen replacement across consecutive guest swaps. Each OS passed 2,534 CPU checks. Linux also passed 7,737 checks on software Vulkan. Screen replacement and refusal were tested without opening a physical display.

[The conversion test](https://github.com/seiiimy/smash4-legacy/actions/runs/53232659049) compared 18,662,400 output pixels per run. The Clang x86-64-v3 median fell from 2.496 to 0.678 ms on Linux. The same operation fell from 17.336 to 1.156 ms on the Windows player runner. These operations still implement the provisional nearest sampling and limited-range color transform. Real opening playback, color and audio synchronization need a fresh check.

[The staging test](https://github.com/seiiimy/smash4-legacy/actions/runs/53233639484) compared 10,282 upload cases on each OS, including misaligned destinations. The 1920×1088 four-byte case at offset 16 reads and writes 25,067,520 bytes. Median CPU times fell from 5.0050 to 0.8276 ms on Windows and from 3.3954 to 0.4653 ms on Linux. That corresponds to approximately 30 and 54 GB/s of payload. These measurements exclude GPU execution and display waits.

## Combined simulation

[The combined build](https://github.com/seiiimy/smash4-legacy/actions/runs/53233090947) kept stock, trial and rebuilt stock in the same folder for an isolation test. Each Windows executable passed 60 synthetic startup ticks followed by seven restored ticks. All 54 straight rows matched across builds. The three sets of 48 depth-seven corrections had zero differences and median restore plus seven times of 0.1940, 0.1932 and 0.1935 ms respectively. This small guest showed essentially unchanged timing. It does not represent the cost of combat.

Each trial enables word reversal, a combined single rounding path, short leaf calls, register countdowns, packed transfers and uncontended mutex writes. Checks included 3,024 complete register comparisons and 2,550 scheduler poll snapshots. [Single rounding](https://github.com/seiiimy/smash4-legacy/actions/runs/53231706025) covered 827,000 triples per configuration for both signs. The trial is excluded from normal builds and direct title peers.

Full acceptance still requires a reviewed, playable route on the real title with at least 10,000 depth-seven corrections, zero mismatches, and every restore plus seven strictly below 12 ms.

## Motion and landing

[The fighter reader](https://github.com/seiiimy/smash4-legacy/actions/runs/53234316802) resolves and rechecks both owners. Both systems passed 352 synthetic jump combinations, 56 missing reads and eight comparator tests. Windows linked the roster, landing and dash programs. The motion reader samples a completed tick. It cannot supply a pre-acceleration callback.

The corrected Python calculation was rerun against the existing private stock and auto landing observations with matching source, executable, input, move reference and output receipts. All 3,410 ungated velocity readings retained their previous sign classification. Both seats retained the earlier contact results on all five aerials, covering 10 windows and 140 corrected steps. This reanalysis establishes consistency of existing evidence. A new match on the merged driver is pending.

[The saved settings comparison](https://github.com/seiiimy/smash4-legacy/actions/runs/53234602676) tested two tag orders, resetting the settings and rejecting incompatible or malformed input. The standalone manual timing exercise covered four modes, nine edge pairs per mode, 24 orderings, 17 invalid contacts and 10 scoped aerials. Both required private input units matched the adapter pins and transformed in memory. No title was linked in that check. The launcher’s test substitutes a process recorder. It does not establish that the complete title used the settings in a match.
