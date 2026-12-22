# Camera, controls and remembered choices

What F1 > Controls, Camera and Game change, where each lives, and what they leave alone. Every default is the original
game's behaviour except the last section's, which only fills in menus.

## Settings (settings.toml)

| Key | Default | F1 | Source |
|---|---|---|---|
| `camera_distance`, `camera_distance_2` | 100 (50 to 200) | Camera | `src/game/camera_view.cpp` |
| `camera_height`, `camera_height_2` | 100 (50 to 150) | Camera | `src/game/camera_view.cpp` |
| `camera_shake` | 100 (0, 25, 50, 75, 100) | Camera | `src/game/camera_view.cpp` |
| `fov_percent` | 100 | Camera (was Game) | `src/game/widescreen.cpp` |
| `left_stick_deadzone`, `right_stick_deadzone` | 30 (0 to 40) | Controls | `src/game/stick_response.cpp` |
| `stick_sensitivity_x`, `stick_sensitivity_y` | 100 (25 to 300) | Controls | `src/game/stick_response.cpp` |
| `stick_invert_y` | 0 the profile's, 1 off, 2 on | Controls | `src/game/invert_y.cpp` |
| `stick_response` | 0 original curve, 1 linear | Controls | `src/game/stick_response.cpp` |
| `mouse_sensitivity`, `mouse_sensitivity_y` | 100 | Controls | `src/common/mouse_aim.cpp` |
| `button_prompts` | 0 automatic, 1 keyboard and mouse, 2 controller | Controls | `src/common/keyboard_pad.cpp` |
| `controller_icons` | 0 automatic, 1 original Xbox, 2 Xbox, 3 PlayStation, 4 Nintendo, 5 Steam Deck | Controls | `src/common/keyboard_pad.cpp` |
| `remember_mech`, `remember_hosting` | true | Game | `src/game/remember.cpp` |
| `[bindings] restart_mission` | none | Controls | `src/common/keyboard_pad.cpp` |

A settings file from an earlier version keeps working: `mouse_sensitivity_y` starts at the old `mouse_sensitivity`, and
values out of range are brought into it (`ControlsLoaded`, `src/common/controls_page.cpp`).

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
