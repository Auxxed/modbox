# Troubleshooting

Buttons and tabs are in **bold**. **Advanced** means **Share & Settings > Advanced & Linux / Proton settings**.

- [My mods don't load](#my-mods-dont-load)
- [The game crashes with mods](#the-game-crashes-with-mods)
- [Changing mods while the game runs](#changing-mods-while-the-game-runs)
- [Modbox says a list is damaged](#modbox-says-a-list-is-damaged)
- [Saves](#saves)
- [Modbox can't find the Proton prefix](#modbox-cant-find-the-proton-prefix)
- [Skyrim, Fallout, Starfield and Webfishing](#skyrim-fallout-starfield-and-webfishing)
- [Stardew Valley, Baldur's Gate 3 and Cyberpunk 2077](#stardew-valley-baldurs-gate-3-and-cyberpunk-2077)
- [Setup says no](#setup-says-no)
- [My game isn't in the list](#my-game-isnt-in-the-list)
- [Play doesn't start the game](#play-doesnt-start-the-game)
- [Go back to the original game](#go-back-to-the-original-game)
- [Nexus links don't open in Modbox](#nexus-links-dont-open-in-modbox)
- [Collections from Nexus Mods](#collections-from-nexus-mods)
- [The AppImage doesn't start](#the-appimage-doesnt-start)
- [Where Modbox keeps things](#where-modbox-keeps-things)
- [Remove Modbox completely](#remove-modbox-completely)
- [Report a problem](#report-a-problem)

## My mods don't load

Work down this list and try the game after each step.

1. **Finish the setup.** If there is a card at the top of **My Mods**, do what it says. When nothing is left to do, the top of a wide window says **Setup ready ✓**.
2. **Click Play with Mods.** If the header says **Original (no mods)**, your mods are paused.
3. **Close the game and click Re-apply mods** under **Advanced**. A game update can replace the files a mod needs.
4. **Find out whether the mod loader starts.** In **Share & Settings**, click **Show what the mod loader said**. It shows the end of the log, where the mistakes usually are. You can also find the file yourself with **Open game folder**:

   | Loader | Log |
   |---|---|
   | BepInEx | `BepInEx/LogOutput.log` |
   | MelonLoader | `MelonLoader/Latest.log` |
   | UE4SS | `UE4SS.log`, next to the game's `.exe` or in a `ue4ss` folder there |
   | Hell2Modding | `Ship/ReturnOfModding/LogOutput.log` |
   | xNVSE | `nvse.log` |

   - **No log, or an old one:** the loader isn't starting. Go to [the next section](#modbox-cant-find-the-proton-prefix).
   - **A fresh log:** the loader works and a mod is the problem. The log usually names it.
5. **Click Check updates** in **My Mods**, then turn mods off one at a time. A mod may be too old for the game, or clash with another one. **Overlaps** names a mod that changes the same file. Only one of them wins: the one further down the list. Move a mod with its arrows.

## The game crashes with mods

When a game started with **Play with Mods** closes within a minute, a card at the top of **My Mods** says so. If a log names one of your mods, the card names it too, with **Turn off** next to it.

If no mod is named, or that wasn't it, click **Find the broken mod**:

1. Modbox turns off half of your mods. Mod loaders, and mods that the ones left on need, stay on.
2. Click **Play this test** and play until the crash would come. Close the game.
3. Say **Still broken** or **Works now**. Modbox keeps the half that the crash is in and splits it again.
4. When one mod is left, the card says **Found it**. **Turn it off** turns that mod off, and mods that only work with it, and turns everything else back on as it was. **Put everything back** ends the search without changing anything.

While the search runs it decides which mods are on, so mods can't be turned on, off or moved until it ends. Closing Modbox halfway is fine: the search goes on where it was. A mod you add meanwhile stays on. If you remove the mod it found, the search ends and the other mods go back on.

If two mods only crash together, the search ends at one of them. Turn that one off, and if the crash stays, search again.

## Changing mods while the game runs

You can turn mods on and off, add them and remove them while a game runs, but Modbox doesn't touch the game's files until you quit it. Leave Modbox open and the changes go in by themselves, a few seconds after the game closed. If you closed Modbox, they go in the next time you click **Play with Mods**.

If Modbox says that a game is running when it isn't, a part of it is still there. Steam then shows **Stop** instead of **Play**: click it. Outside Steam, close what is left of it in your system monitor.

## Modbox says a list is damaged

A power cut or a full disk can leave a file half written. Modbox keeps a second copy of each game's packs and uses that by itself. Only when both are damaged, or the list of games you added by hand is, Modbox says so and changes nothing. The message names the file. Put it back from a backup if you have one, or delete it to start over. Click **Restore clean game** first if the game still has mods in it.

## Saves

Each time you click **Play with Mods** or **Play Original**, or start a game with `modbox launch`, Modbox first copies the game's saves, if they changed since the last copy. Files that didn't change aren't copied twice. It keeps the last 25 copies, and the newest one for each mod pack. Of the copies you make yourself in the **Saves** window, it keeps the last 25 as well.

**Saves** at the bottom of **My Mods** lists the copies. **Put back** first makes a copy of the saves there are now, then puts the old ones back. If that copy can't be read or the disk is full, your saves stay as they are. Close the game first: Modbox refuses while it runs.

Modbox knows where these keep their saves:

| Games | Where |
|---|---|
| Most Unity games | `AppData/LocalLow/<maker>/<game>` in the Proton prefix, or `~/.config/unity3d` for Linux versions |
| Most Unreal games | `AppData/Local/<game>/Saved/SaveGames` |
| Skyrim, Fallout, Oblivion, Starfield | `Documents/My Games/<game>/Saves` |
| Stardew Valley | `~/.config/StardewValley/Saves`, or the Proton prefix |
| Baldur's Gate 3, Cyberpunk 2077, Hades, Hades II, Balatro | Each game's own folder in the Proton prefix |
| Elden Ring, Nightreign, Sekiro, Dark Souls III, Armored Core VI | `AppData/Roaming/<game>` |
| Any Steam game with Steam Cloud | `userdata/<you>/<game>/remote` in Steam |

For other games, the **Saves** window says it found none, and nothing is copied: copy them yourself before you try big mods.

If Steam says the cloud saves don't match after you put old saves back, choose the ones on this computer. Otherwise Steam brings the newer ones back from the cloud.

The copies are in `~/.local/share/modbox/saves/<game>`, a folder for each copy, so you can also take files from them by hand.

## Modbox can't find the Proton prefix

Windows games run through Proton, and each game gets a folder of Windows settings called a prefix. Proton ignores most mod loaders until a setting in there allows them. Modbox sets that for you, but the prefix only exists after the first start.

**My Mods** says which step is missing:

- **Start … once:** start the game, quit it, then click **Play with Mods**. Modbox finds the new prefix by itself.
- **One last step for …:** Modbox doesn't know where the prefix is, so pass the setting along when the game starts instead:
  1. Click **Copy**. The launch option looks like `WINEDLLOVERRIDES="winhttp=n,b" %command%`.
  2. **Steam:** right-click the game, then **Properties**, and paste it into **Launch Options**.
     **Other launchers:** add an environment variable to the game named `WINEDLLOVERRIDES`, with the part between the quotes as its value, such as `winhttp=n,b`.
  3. Click **Done**.

If the card is gone and the loader still doesn't start, click **Wire Proton** under **Advanced**. The launch option is there too, under **Copy launch option**.

Take it out again when you stop using mods. Modbox doesn't change your launch options, so it can't remove this for you.

## Skyrim, Fallout, Starfield and Webfishing

Support for these games is new. It was tried with the real Fallout 4 and Fallout: New Vegas, but not yet with the others.

**Skyrim, Fallout, Oblivion and Starfield** keep their own list of mods that are turned on. Modbox adds your mods to it and takes only those lines out again. Mods load in the order of your pack: when two of them change the same thing, the lower one wins. A plugin always loads after the ones it needs, wherever it is in the pack.

Some downloads hold several mods in folders of their own, such as `00 Core` and `01 Bigger textures`. Modbox asks which ones you want. To change your mind later, add the same file again.

Fallout 3, Fallout 4 and Starfield also ignore loose files, such as new textures, until a setting allows them. Modbox sets it in `Fallout.ini`, `Fallout4Custom.ini` or `StarfieldCustom.ini` while your mods are on. The list is in the game's Proton folder, so start the game once before you play with mods.

Most mods with code of their own need the game's script extender: xNVSE for New Vegas, F4SE for Fallout 4, SKSE for Skyrim, xOBSE for Oblivion, FOSE for Fallout 3, SFSE for Starfield. **My Mods** shows a card while it is missing:

- **New Vegas:** **Add xNVSE** gets the newest one from its GitHub page, and **Check updates** keeps it current.
- **The others:** **Get** opens the page with the version that fits the newest game. On Nexus Mods, **Mod Manager Download** sends it straight to Modbox (with your Nexus key in **Share & Settings**). Otherwise drop the downloaded file onto Modbox.

Once it is in your mods, Steam's **Play** starts the game through it: Modbox puts the extender's loader in place of the game's launcher, such as `FalloutNVLauncher.exe`, while mods are on, and **Play Original** brings the launcher back. Starfield has no launcher, so start it through `sfse_loader.exe` yourself: in Steam, open the game's **Properties** and paste this into **Launch Options**:

```
bash -c 'exec "${@/Starfield.exe/sfse_loader.exe}"' -- %command%
```

**Hades II** mods need Hell2Modding, which **1-Click Mod Setup** adds from Thunderstore, with the mods they need. Each mod goes into `Ship/ReturnOfModding/plugins` in its own folder, as Hell2Modding expects. Its menu in the game opens with the Insert key. This was set up on a copy of the real game with real mods, but not started yet.

**Webfishing** mods need GDWeave, which **1-Click Mod Setup** adds. GDWeave is no longer updated, and it needs .NET 8: install Protontricks and run `protontricks 3146520 dotnet8` once. If the game then doesn't open at all, see the tips for Proton in [GDWeave's README](https://github.com/NotNite/GDWeave#troubleshootingtips).

## Stardew Valley, Baldur's Gate 3 and Cyberpunk 2077

Support for these is new. Stardew Valley started with SMAPI and real mods loaded, on a copy of the real game. Cyberpunk 2077 was set up with real mods on a copy of the real game, but not started. Nobody has played a save with either yet. If something is off, please [report it](#report-a-problem).

**Stardew Valley** mods need SMAPI, which **1-Click Mod Setup** adds as a mod in your pack. This works with the Linux version of the game. If Steam runs the Windows version, setup tells you how to switch. If a mod needs another one that you don't have, **My Mods** names it.

**Baldur's Gate 3** keeps its own list of mods in `modsettings.lsx`. Modbox adds yours in the order of your pack, leaves the ones from the game's own mod manager alone, and takes only its own out again. Start the game once before you add mods, so that the list is there. Mods that need the Script Extender also need `DWrite.dll` from [its download page](https://github.com/Norbyte/bg3se/releases): drop the file you get there onto Modbox.

**Cyberpunk 2077** mods go where each kind belongs: `.archive` files, REDmods, scripts and Cyber Engine Tweaks. Most mods need some of RED4ext, Cyber Engine Tweaks, redscript, ArchiveXL, TweakXL and Codeware. **1-Click Mod Setup** adds all six from their makers' own GitHub pages and sets what Proton needs to load them. After the game gets a patch, click **Check updates**, since these tools often need a new version for it. If a mod needs one of them and it isn't there, Modbox says so.

Mods made for REDmod that hold only `.archive` files work without it: Modbox puts them with the others. Those with scripts, tweaks or sounds need REDmod, a free DLC of the game, and Modbox tells you when it is missing.

## Elden Ring and other FromSoftware games

Support for these is new, and no game has been started through it yet. It was tried with a stand-in for Elden Ring, the real me3 and two real mods. If something is off, please [report it](#report-a-problem).

**Elden Ring**, **Elden Ring Nightreign**, **Sekiro**, **Dark Souls III** and **Armored Core VI** start their mods through [me3](https://github.com/garyttierney/me3). **1-Click Mod Setup** gets it from its GitHub page and keeps it in Modbox's own folder.

- Nothing goes into the game's folder. **Play with Mods** writes a list of your mods for me3 and starts the game through it, offline. **Steam's Play** and **Play Original** start the game as it came, online and with its anti-cheat.
- Mods made for Mod Engine 2 work too: Modbox hands me3 their `mod` folder and leaves Mod Engine 2 itself out. DLL mods, such as Seamless Co-op or those made for Elden Mod Loader, are loaded by me3 from where Modbox keeps them.
- Steam has to be running before you click **Play with Mods**.
- Playing online with mods can get your account banned. Leave online play to **Steam's Play**.

## Setup says no

- **"… is running its Linux version"**: this game's mods only work in the Windows version. In Steam, open the game's **Properties > Compatibility**, force a Proton version, let the game update, start it once and run setup again.
- **"Steam from Flatpak can't see the mods yet"** (or Heroic): Flatpak keeps its apps away from most folders, also from the one with your mods. Allow it once in a terminal, restart Steam and press **R** in Modbox. For Heroic, use `com.heroicgameslauncher.hgl` instead.

  ```bash
  flatpak override --user --filesystem=~/.local/share/modbox com.valvesoftware.Steam
  ```
- **"… mods need …, which Modbox can't install yet"**: the game uses a mod loader that Modbox doesn't support.
- **"… is an online game with anti-cheat"**: Modbox doesn't put any mods into these, because that can get your account banned. There is no setting to turn this off.
- **"… uses anti-cheat"**: people do mod this game, but only offline. Don't go online while mods are on.
- **"… has no mod support Modbox can set up"**: Modbox doesn't know a mod site or loader for this game. You can still drop a mod file onto it.

## My game isn't in the list

Modbox looks for:

- Steam games, in every Steam library, also with Steam from Flatpak
- Epic games installed with Epic's own launcher for Linux or with Heroic, also its Flatpak version
- Lutris games, also its Flatpak version
- games in Omakade

Steam from Snap isn't supported. For anything else, click **+ Add** and pick the folder that holds the game's `.exe`.

A game that you just installed shows up after you press **R**. Games without a known mod site are further down, under their own heading: click it to open the list.

To take a game you added off the list, click **Remove game from Modbox** under **Advanced**. The game itself stays where it is.

## Play doesn't start the game

Modbox can start Steam and Lutris games. For other games it gets the mods ready and asks you to start the game from your launcher, which works just as well.

To start one of those from Modbox, enter its command under **Advanced > Custom launch command** and click **Save game settings**.

## Go back to the original game

**For one session:** click **Play Original**. Your mods are paused, not deleted. **Play with Mods** brings them back.

**For good:** click **Restore clean game** under **Advanced**. Modbox removes its files from the game folder, puts back every original file it had moved aside, and undoes its Proton setting. Your mods stay in Modbox, and **Play with Mods** puts them in the game again.

- The last choice also counts when you start the game from Steam or another launcher.
- If **Auto-configure Proton DLL overrides** is off, the Proton setting stays. Turn it on before you restore.
- Files that the game or a mod loader made while running stay in the game folder, such as logs and settings in `BepInEx`. They do nothing without the loader, and you can delete them after restoring.
- Mods can change saved games, and Modbox doesn't back those up. Copy your saves before you try big mods.

If Modbox says that it **couldn't restore** a file, close the game, check that its drive is connected and not full, and click **Restore clean game** again. Nothing is lost in the meantime: the originals stay in `backups` until they are back.

If something still looks wrong, let Steam repair the game *after* you click **Restore clean game**: **Properties > Installed Files > Verify integrity of game files**.

## Nexus links don't open in Modbox

**Mod Manager Download** on Nexus Mods needs two things:

- **A Nexus Mods API key.** Click **Get free key** in **Share & Settings**, paste the key and click **Save**.
- **Modbox as the program for these links.** If you have another mod manager, it keeps them until you choose Modbox yourself:

  ```bash
  xdg-mime default modbox.desktop x-scheme-handler/nxm
  ```

If you click a link before there is a key, Modbox waits for it and then goes on with that mod. It always asks before it adds one.

You can always use **Manual Download** on Nexus and drop the file onto Modbox.

## Collections from Nexus Mods

Paste the link of a collection under **Share & Settings > Import Nexus Mods collection**. You see what is in it before anything is added, and it gets a pack of its own.

- **With a free Nexus account**, Nexus wants a click for every file. Modbox opens the page of the first mod, you click **Slow Download**, and once that mod is in, the next page opens. A paid account needs no clicks.
- **Pause** any time. What is missing stays on a card in **My Mods**, also after a restart. **Skip this one** goes past a file you can't get.
- **Some mods are on other sites.** Modbox opens their page when you click **Continue**; download the file there and drop it onto Modbox.
- **What Modbox can't take over:** files that only the collection itself holds, the choices its author made in mods with options, and the author's load order. Modbox lists the first and asks you about the second. For the third, click **Sort order** in **My Mods** when everything is in.

## The AppImage doesn't start

- **"Permission denied"**: run `chmod +x` on the file, or allow it to run as a program in the file's properties.
- **Something about FUSE**: start it with `./Modbox-*.AppImage --appimage-extract-and-run`.
- **Something about `GLIBC`**: your Linux is older than 2022. Modbox doesn't run there.

If you move the file, start it once from its new place, so that the app menu and links from Nexus Mods find it again.

## Where Modbox keeps things

Everything is in `~/.local/share/modbox`:

| Folder or file | What it is |
|---|---|
| `staging` | Your mods. The game folder only has links to these files. |
| `backups` | Original game files that a mod replaced |
| `deployments` | What Modbox put in each game folder, so that it can take it out again |
| `state` | Your mod packs, one file for each game, and a `.copy` of it that Modbox reads when the first one is damaged |
| `downloads`, `cache` | Downloaded files and mod lists. Safe to delete while Modbox is closed. |
| `packs` | Pack files you saved to share |
| `launchers` | Small start scripts, one for each game |
| `custom-games.json` | Games you added by hand |
| `saves` | Copies of your saves, see [Saves](#saves) |
| `hunts` | Where a search for a broken mod is, while one runs |
| `settings.json` | Your settings, including your Nexus Mods API key. Don't share this file. |

In a game's prefix, Modbox changes `user.reg` and keeps a note of the old values next to it, in `modbox-overrides.json`. For Baldur's Gate 3 it adds your mods to `modsettings.lsx`, for Skyrim, Fallout, Oblivion and Starfield to `plugins.txt`, and for Fallout 3, Fallout 4 and Starfield it turns on loose files in the settings file named [above](#skyrim-fallout-starfield-and-webfishing). **Play Original** undoes all of it.

> **Don't delete `staging`, `backups` or `deployments` while a game has mods on.** The originals of replaced game files are in `backups`. Click **Restore clean game** for those games first.

## New versions of Modbox

When Modbox opens, it asks GitHub for the number of the newest version, at most once a day. If there is a newer one, a button at the bottom left opens its download page. Nothing is installed by itself. To turn this off, go to **Share & Settings > Advanced**.

## Remove Modbox completely

1. Click **Restore clean game** for every game you used mods with. In a terminal, `modbox list` shows them: every line without `deployed=none`.

   ```bash
   modbox undeploy "Valheim" --unpatch-proton
   ```

2. Remove any launch option you pasted into Steam or another launcher.
3. Remove the bar plugin, if you added it:

   ```bash
   omarchy plugin remove auxxed.modbox
   ```

4. Remove the app:

   ```bash
   sudo pacman -R modbox-mod-manager
   ```

   With the AppImage, delete that file, and `modbox.desktop` and `zz-modbox-nxm.desktop` in `~/.local/share/applications`.

5. Delete `~/.local/share/modbox` and `~/.cache/modbox`. This deletes your mods and packs.

### I deleted the Modbox folder first

The game folder still has links that lead nowhere, and it misses the original files that were in `backups`. This lists the dead links. Put in your own game folder:

```bash
find "$HOME/.local/share/Steam/steamapps/common/Valheim" -xtype l -lname '*/modbox/staging/*'
```

If the list looks right, run it again with `-delete` at the end. Then let Steam repair the game with **Verify integrity of game files**, or reinstall it in your other launcher.

## Report a problem

Open an issue at <https://github.com/Auxxed/modbox/issues> with the name of the game, where you installed it from, what you clicked, and what this prints:

```bash
modbox --version
modbox proton "Valheim"
```

Add the mod loader's log if there is one. **Copy log** leaves out the name of your home folder, but read the rest before you share it.
