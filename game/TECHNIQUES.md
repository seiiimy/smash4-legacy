# Movement interactions

The helpers issue actions and movement deltas for a fighter. They do not
read devices or identify a fighter's motion from memory. Keep one copy per
fighter in simulation state, checkpoint it for rollback and reset it on a
new stock or controller change. `Controls::reset` clears the two turn
helpers. The caller owns the separate `Dacus` and `AirDodgeSlide` values.

## Dash dance, pivot and reverse aerial rush

Feed `DashTurn::update` the fighter's turn eligibility, an opposite flick
edge, neutral return, an eligible jump press and the current pivot window.
A new opposite flick supersedes any pending follow-up. When permitted, it
turns immediately. A simultaneous jump instead requests a reverse jump.

The proposed playtest window allows exactly one follow-up tick. Both the
initiating tick and the next tick must permit a pivot. A jump on that
next tick takes precedence over a neutral return. A neutral return alone
requests a pivot slide. The pending turn expires after that tick even if
the fighter remains eligible and neither input arrives. The fighter must
preserve momentum and apply the selected action. The final timing and
feel still need a playtest.

## B-reverse and wavebounce

Call `SpecialTurn::sample` once per simulation tick with calibrated left and
right states. Use `Outside` to track ordinary input, `Before` for the move's
lead-in window, `Start` on the special's first tick and `After` on eligible
follow-up ticks. The facing passed at Start must be the facing before the
turn. Use the fighter's reversible-move flag. Only a new directional edge
can reverse horizontal speed, and it can do so only once per start.

| Initial facing | Lead-in flick | After-start flick | Result |
| --- | --- | --- | --- |
| Right | None | Left | B-reverse, face left |
| Right | Left | Right | Wavebounce, face right |
| Left | None | Right | B-reverse, face right |
| Left | Right | Left | Wavebounce, face left |

The second wavebounce flick is back relative to the turned facing. A held
direction at startup does not count as a new flick. Conflicting left and
right input cancels the pending gesture. Move exit closes the window.
Callers already supplying calibrated edges can use the lower-level
`start` and `finish` pair instead. Use one interface per gesture.

## Dash attack cancel into up smash

Feed `Dacus::update` every tick, including ordinary movement. Supply an
unbuffered up-smash request and zero-based dash-attack age. A fresh request
can cancel a grounded dash attack at age 0 or 1 when the move permits it
and no competing action has won the tick. A rejected held request cannot
become eligible a frame later. A successful request is spent until dash
attack ends. Carry the current horizontal speed into up smash. This is the
initial two-tick design from plan section 9.

## Air-dodge landings

Use the imported `Rules` and an eligible airborne action with a fresh L/R
press. Pass the already filtered stick to `AirDodgeSlide::begin`. Both
absolute axis values below 0.25 give a stationary dodge. Otherwise the
stick angle sets velocity at the imported speed. For an exact cardinal
direction the unused axis stays at positive zero, including through decay
and landing. This keeps signed zero on a local stick and a zero from a
network sample equivalent. Diagonal inputs use the angle calculation
even for a small nonzero axis. Normal physics calls
`decay` once per simulation tick. For a script overriding that branch,
pass the resulting velocity to `replace_velocity` instead.

The stage resolver must accept a solid floor or platform landing before
calling `contact` with LandFloor or LandPlatform. Height, direction, a wall
or a rejected platform crossing cannot authorize a landing. Special landing
preserves horizontal self velocity and uses the imported lag. An immediate
jump takeoff slide is labeled Wavedash. A later airborne slide is labeled
Waveland. These are reporting labels for the same special landing. End
the helper with `interrupt` when the fighter leaves air dodge by any other
route, including a transition to special fall.

Reference checks used [doldecomp/melee 80d9ed0](https://github.com/doldecomp/melee/tree/80d9ed0001f2223d4f6efd61be093d1d489cd5fd/src/melee/ft).
The dodge angle, branch, decay and landing callback are in
`kinds/ftCommon/ftCo_EscapeAir.c`. In `ft_081B.c`, `ft_80082C74` delegates
to `ft_80081D0C`, which uses the map collision result and checks for a
rejected contact. `ftCo_LandingFallSpecial_Enter` in `ftCo_Landing.c` enters
special landing. The ordinary motion branch of `ftCommon_8007D6A4` in
`ftcommon.c` transfers horizontal self velocity to ground velocity.
The NTSC 1.02 common fields at 0x32C, 0x330, 0x338, 0x33C and 0x344
confirmed the thresholds, speed, decay and landing lag locally.

## Verification

From the repository root, compile `tests/game/techniques.cpp` with C++20,
`-Iruntime/ppc` and floating point contraction disabled. The isolated tests
use synthetic controller states and contact events. They verify action
ordering, expired windows, duplicate suppression and replay of saved states.
They do not establish live controller timing, the fighter's actual
cancel windows, terrain collision geometry, friction after contact or exact
cross-platform trigonometric results. Verify those with the movement traces
on the target build before counting the techniques as playable.

## Repeated dash and pivot-grab windows

The fighter resolver owns the legal windows. Enable `can_extend_dash` only
when a reverse flick can still start another dash. After that window the
ordinary turn passes back to the fighter. For a foxtrot, `can_redash` must
remain true from neutral through a fresh forward flick. Holding forward
or dipping only into a tilt does not arm a second dash.

For the grounded path supply a restored Dash snapshot throughout the
window, including the neutral tick. Pass the fighter's actual tilt age,
floor multiplier, speed and facing. A fresh forward flick of at least
0.8 with tilt age below two can reenter Dash before the Run check.
Apply the returned Dash transition even if the previous action was also
Dash. Restart its animation and consume the tilt timer. Apply the entry
impulse and acceleration exactly once. The accompanying Foxtrot turn
labels that same transition. Without a ground snapshot the adapter only
reports the turn and cannot arm a subsequent grounded transition.

The opt-in parameter import alone does not provide a live Dash callback.
The synthetic ground test uses ticks 13 through 15 as supplied windows,
without assigning those windows to every fighter.

Set each player's `grab_buttons` to their mapped grab mask. A fresh grab
during `can_pivot_grab` can join a legal reversal or its follow-up. The
adapter remembers the intended facing even after the caller updates the
fighter's facing. A jump wins over a pivot grab. A successful grab consumes
the live edge and cancels the pending slide. Closing the window, hitlag,
stock loss or controller replacement clears the armed grab. All three new
gates default off. Vanilla bypasses the adapter.

The adapter and host peer tests exercise scripted eligibility, both directions
and restoration. The real fighter callback must still provide the windows
and apply the requested action, velocity and animation.
