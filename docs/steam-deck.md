# Steam Deck setup

The Steam Deck uses the Linux release. It runs natively, so don't set a Proton version for it.

1. Switch to **Desktop Mode**.
2. Download the [Linux release](https://github.com/CaiusCodes/MechAssault-Xbox-PC-Recomp/releases/latest/download/MechAssault-linux.tar.gz) and extract the **MechAssault** folder somewhere you can write to, for example `~/Games/MechAssault`.
3. Run `MechAssault`, select your copy of the game and click **Import**. Preparing the game takes a few minutes on the Deck and only happens once.
4. In Steam, choose **Games > Add a Non-Steam Game to My Library > Browse** and pick `MechAssault` in the folder.

MechAssault then starts from Game Mode with the Deck's controls. To open the PC settings, hold **View** and press **Menu**. **Exit Game** on the title menu, or **Exit game** at the bottom of the settings, closes MechAssault.

The first launch has to happen in Desktop Mode because setup needs a window. You can also import from a terminal with `./MechAssault --import /path/to/your/copy`.
