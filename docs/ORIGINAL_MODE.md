# Original mode

F1 > Game > **Original mode** is one switch that puts the port's enhancements back to how MechAssault shipped on
the Xbox, and gives the player's own settings back exactly when it is turned off. Code: `src/game/original.cpp`.

## How it works

- **On:** the current value of every setting in the table below is kept in `settings.toml` under
  `[saved_before_original]`, then each is set to the Xbox's value. `original = true` is written beside it.
- **While on:** those settings are held. Their rows in the F1 menu are greyed out, and each page that has such rows
  starts with the line "Original mode is on: greyed settings are as on the Xbox". Anything else that would change
  one is put back the next frame: the Reset button in the menu's foot, the V key or D-pad up (which change the view in
  play; they do nothing while it is on), a test script, or a hand edit of `settings.toml`.
- **Off:** every kept value goes back exactly as it was, and `[saved_before_original]` is removed.
- The switch and the kept values are in `settings.toml`, so the mode lasts through a restart of the game and through
  the restart the game does when a mission ends.
- A later version that holds one more setting keeps that setting's value the first time it runs with the mode on, so
  turning it off still gives it back.
- Greyed out rather than changeable: a row that could be moved while the mode is on would either have to change the
  kept value (invisible until the mode is off) or the live one (no longer the Xbox's). Greyed rows say plainly what
  the mode does; turning it off makes them yours again.

Most settings apply at once. The intro movie (Skip intro) follows from the next start of the game.

The switch's text is in English, German and French, following F1 > Game > Language.

## What it changes

| Setting (settings.toml key) | F1 page | Original value | Why |
|---|---|---|---|
| Aspect ratio (`aspect_ratio`) | Display | 4:3 | The game draws 4:3; widescreen is the port's |
| FPS limit (`fps_cap`) | Display | 30 | The console's frame rate; the frame clock and jump jet fixes make 30 fps play as on the Xbox |
| HUD style (`hud_style`) | Display | Original | Remastered HUD is the port's |
| Texture filtering (`anisotropic_filtering`) | Graphics | Original (as the game asks) | 16x anisotropic is the port's |
| Texture detail (`texture_detail`) | Graphics | Original (no bias) | Sharper distant mips are the port's |
| Draw distance (`draw_distance`) | Graphics | 100% | Farther draw and fog are the port's |
| Terrain filtering (`smooth_terrain`) | Graphics | Original | Smooth filtering is the port's |
| Shadow edges (`soft_shadows`) | Graphics | Original (hard) | Soft edges are the port's |
| Shadow length (`shadow_reach`) | Graphics | Original | The original's shadows stop above low ground (issue #21) |
| Upscale the game's textures (`ai_textures`) | Textures | Off | AI textures are the port's |
| Texture pack (`custom_textures`) | Textures | Off | Replacement textures are the port's; the chosen pack name is kept |
| Controller icons (`controller_icons`) | Controls | Original Xbox | The game's own icons |
| Controller sensitivity (`stick_sensitivity_x`, `_y`) | Controls | 100% | The game's own speed |
| Response (`stick_response`) | Controls | Original curve | Linear is the port's |
| Stick dead zones (`left_stick_deadzone`, `right_stick_deadzone`) | Controls | 30% | The game's own |
| Field of view (`fov_percent`) | Camera | 100% | The game's own |
| Camera height and distance, both players (`camera_height`, `camera_distance`, `_2`) | Camera | 100% | The game's own |
| Camera shake (`camera_shake`) | Camera | 100% | The game's own |
| View, both players (`view`, `view_2`) | Camera | Original (behind the 'Mech) | First person and the shoulder views are the port's; the V key and D-pad up do not change it while on |
| Skip intro (`skip_intro`) | Game | Off (the intro plays) | The console plays it; from the next start |
| Any 'Mech in missions (`any_mech`) | Cheats | Off | The campaign gives each mission its own 'Mech. Rev 1 only: the 2002 release has no such option and it is left alone there |

## What it leaves alone

| Setting | Why |
|---|---|
| Window mode, monitor, resolution, refresh rate, V-Sync | How the PC shows the game, not the game |
| Render resolution, anti-aliasing, upscaling, FSR and other sharpening | Picture quality at the PC's resolution; the 640 x 480 picture on a large screen would only be blurrier, not more like the Xbox on a TV |
| Brightness | Calibration for the player's screen (100% is the original picture) |
| HUD at the edges | Only matters in widescreen, which the mode turns off |
| FPS counter, diagnostics, texture dumps | Tools |
| Language | The player's choice; the disc has all three |
| Keys and mouse (bindings, mouse look, sensitivity, invert) | A PC has no Xbox controller to fall back on |
| Controller Invert Y | A preference the game itself offers (its Controller Options) |
| Button prompts (keyboard or controller) | Keyboard players need to see their keys |
| Shoulder side and distance, first-person sway | Only used by views the mode turns off; kept as they are |
| Remember 'Mech and skin, remember hosting settings | Menu conveniences: they pick what the player picked before, nothing the game does not offer |
| Downloaded content | The Xbox's own downloadable content |
| Network settings (adapter, join address, players from the internet, Online Play) | Needed to play together |
| Unlock whole campaign and the five cheats | Cheats the player turns on on purpose; they never act in multiplayer |
| Bug fixes (frame clock, jump jet kick, torso flip, flyer wrecks, terrain patch crash, lighting, heap lock, menus and so on) | The mode is about look and feel, not bringing back bugs. The frame clock and jump jet fixes make every frame rate play as the console's 30 fps did, so at 30 fps they change nothing visible |
| A new profile's Invert Y Axis Off (src/game/invert_y.cpp) | Only a new profile's starting value, which the game's own Controller Options changes |
| Mouse in menus, the menus' stick steps | Input for a PC; the menus themselves are unchanged |
