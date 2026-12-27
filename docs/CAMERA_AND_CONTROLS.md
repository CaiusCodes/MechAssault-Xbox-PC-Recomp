# Camera, controls and remembered choices

What F1 > Controller, Keyboard and Camera & HUD change, where each lives, and what they leave alone. Every default is the original
game's behaviour except the last section's, which only fills in menus.

## Settings (settings.toml)

| Key | Default | F1 | Source |
|---|---|---|---|
| `camera_distance`, `camera_distance_2` | 100 (50 to 200) | Camera & HUD | `src/game/camera_view.cpp` |
| `camera_height`, `camera_height_2` | 100 (50 to 150) | Camera & HUD | `src/game/camera_view.cpp` |
| `camera_shake` | 100 (0, 25, 50, 75, 100) | Camera & HUD | `src/game/camera_view.cpp` |
| `fov_percent` | 100 | Camera & HUD (was Game, then Camera) | `src/game/widescreen.cpp` |
| `view`, `view_2` | 0 original, 1 first person, 2 over the shoulder | Camera & HUD | `src/game/first_person.cpp` |
| `shoulder_left`, `shoulder_left_2` | 0 right, 1 left | Camera & HUD (in View) | `src/game/camera_view.cpp` |
| `shoulder_distance`, `shoulder_distance_2` | 100 (50 to 200) | Camera & HUD (Camera distance in a shoulder view) | `src/game/camera_view.cpp` |
| `first_person_sway` | 50 (0 to 100) | Camera & HUD | `src/game/first_person.cpp` |
| `left_stick_deadzone`, `right_stick_deadzone` | 30 (0 to 40) | Controller | `src/game/stick_response.cpp` |
| `stick_sensitivity_x`, `stick_sensitivity_y` | 100 (25 to 300) | Controller | `src/game/stick_response.cpp` |
| `stick_invert_y` | 0 the profile's, 1 off, 2 on | Controller | `src/game/invert_y.cpp` |
| `stick_response` | 0 original curve, 1 linear | Controller | `src/game/stick_response.cpp` |
| `mouse_sensitivity`, `mouse_sensitivity_y` | 100 | Keyboard | `src/common/mouse_aim.cpp` |
| `button_prompts` | 0 automatic, 1 keyboard and mouse, 2 controller | Controller | `src/common/keyboard_pad.cpp` |
| `controller_icons` | 0 automatic, 1 original Xbox, 2 Xbox, 3 PlayStation, 4 Nintendo, 5 Steam Deck | Controller | `src/common/keyboard_pad.cpp` |
| `remember_mech`, `remember_hosting` | true | none (settings file only) | `src/game/remember.cpp` |
| `[bindings] restart_mission` | none | Keyboard | `src/common/keyboard_pad.cpp` |
| `[bindings] switch_view` | V | Keyboard | `src/common/keyboard_pad.cpp` |
| `[bindings] switch_shoulder` | C | Keyboard | `src/common/keyboard_pad.cpp` |

A settings file from an earlier version keeps working: `mouse_sensitivity_y` starts at the old `mouse_sensitivity` and
`shoulder_distance` at the old `camera_distance`, which each did for both, and values out of range are brought into it
(`ControlsLoaded`, `src/common/controls_page.cpp`). v0.8.4's `first_person` and `shoulder_view`, which turned the views
on, are no longer read: `view` says it all.

## Camera

The third-person camera is one class, `MACameraThird`. The settings scale its distance and the height of the point it
looks at for the length of its own update and put the numbers back after it, so its collision with terrain and
buildings, its easing and its height above the ground all work on the new place. Cutscenes, scripted cameras and menu
previews are other classes and never change. Each split-screen player has a camera, and settings of their own.

- Near a wall or a slope a long distance is cut short, as the original's is: 200% shows its full length in the open.
- Some gates do not stop the camera. The game draws them see-through when they come between it and the 'Mech, at the
  original distance too (back into a Colosseum gate); from further out it happens sooner.
- The shake setting scales one effect, the "Camera Shake" of explosions, heavy footfalls, landings and collapsing
  buildings. It is the only shake there is: the view's sway as a 'Mech walks is the 'Mech's own movement, so there is no
  separate movement setting. Rumble stays.

## Views

F1 > Camera & HUD > View picks where a player looks from: the original view (the default), over the right or left shoulder,
or first person. V, or D-pad up on a controller (which the game's play does not use), goes through them in that
order at any time. Each split-screen player has their own, and the choice is kept.
Cutscenes keep their cameras, and message boxes and the pause menu ignore the switch. A view is one player's picture
only: nothing is sent to the other players of a LAN game, who can use any of them.

Shots go where the crosshair is in every view. The game casts the crosshair's ray from the camera and its weapons fire
at what it meets, whichever camera that is.

### Over the shoulder

The original camera, closer and to one side, so the 'Mech stands beside the crosshair instead of under it. C, or D-pad
left and right (not used in play either), picks the shoulder.

- `MACameraThird` has a sideways setting of its own that the game leaves at 0, and its wall and ground checks follow it.
  The view uses that, so buildings, walls and hills are treated as in the original view: some turn see-through when
  they come between, the rest stop the camera.
- The place comes from the size the game keeps for each 'Mech: half its width and 1.3 m to the side, 88% of its height
  up, 14 m and 55% of its height behind. So the crosshair is clear of an Elemental and of a Catapult's launchers alike.
- Going from one view or shoulder to the other takes 0.3 s.
- Camera distance is this view's own (`shoulder_distance`); the camera height setting works on it too.

### First person

The view from the 'Mech's cockpit window. A 'Mech going down is seen from outside.

- The eye is the cockpit glass of the 'Mech's own model, which all twenty have, so each sees from its true height (the
  Elemental has none: the top of its torso). It turns with the torso and moves with the walk; `first_person_sway` is
  how much of that shows. The horizon stays level. It goes at most 3.3 m ahead of the 'Mech's middle, because a 'Mech
  stops 4.7 m or more from a wall.
- The crosshair's ray starts at the eye, so a target right in front counts.
- The player's own 'Mech is left out of their own first-person picture, with the shadow and every other view keeping it.
  There is no cockpit around the picture.
- The camera distance and height settings are for the other views.

## Sticks

The game's own dead zone is a cross: each axis by itself, 30% of the travel. At 30 its code runs untouched. Any other
value is a round zone with the rest of the travel spread over the full range, so a full stick is always full.
Sensitivity scales how fast the right stick turns and tilts, not the menus.

## Button icons

The game has one texture for each button. With "Original Xbox" they are left alone; otherwise Kenney's Input Prompts
(CC0, `res/prompts/kenney`) are drawn in their place. Automatic goes by the device used last: a stick has to pass half
its travel and the mouse needs a button or the wheel, so drift or a nudge changes nothing. Tutorial messages that name a
button in words come from the game's text and stay as they are.

## Restart mission

The game's pause menu already has Restart Mission, with its own question, and starts the mission again with the same
'Mech, without the briefing. The shortcut presses Start and walks to that question; the player answers it. It does
nothing in multiplayer, menus or cutscenes.

## Remembered choices

`resources/settings/remembered.toml`: for each profile the last 'Mech and skin (the second split-screen player apart),
and for Local and LAN the last hosted game type and each type's map and limits. They are written when the player changes
them or hosts, never when joining. Each is put back through the menus' own functions, only when the game offers it
there: a map whose pack is gone leaves the game's first one, a 'Mech the host or the disc does not allow leaves the
game's own. In team games the skin is the team, so it is neither kept nor restored. New Game has no friendly fire or
respawn choices to keep.

Rev 1 and the original 2002 release both have all of this; the 2002 release's hooks are in `config/2002/mechassault.toml`.
