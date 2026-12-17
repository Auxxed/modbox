# Modbox

![Modbox on the Omarchy desktop](docs/screenshot.png)

A mod manager for [Omarchy](https://omarchy.org). Pick a game, click once to get it ready for mods, add the mods you want and press play. Your original game files are kept, and one click brings them back.

> **Early version (0.4).** It works, but it's young. Copy your saves before you try big mods: Modbox protects the game's files, not your saved games.

## What it does

- **Sets up mods in one click.** Modbox works out which mod loader a game needs, downloads it, puts it in the right place and tells Proton to load it. If something is missing, it says what.
- **Finds your games** in Steam, Heroic, Lutris, Omakade and the Epic Games Launcher for Linux. You can add any other game folder by hand.
- **Gets mods from Thunderstore and Nexus Mods.** Search either one under **Get Mods**. Mods from Thunderstore come with everything they depend on. With a free Nexus API key, downloads from Nexus land in Modbox too. You can also drop a downloaded `.zip`, `.7z`, `.rar`, `.pak` or `.dll` onto the window.
- **Keeps mods up to date.** **Check updates** looks for newer versions of your mods, and you update them with a click. For mods from Nexus this needs your free Nexus API key, and it only offers a file that Nexus says replaces yours.
- **Shows which mods clash.** When two mods change the same file, both say so. Click it to see the files and pick the mod that wins. If a mod needs another one that is turned off, **Turn on** is right next to it.
- **Asks when a mod comes with options** or in parts, such as picture quality or patches for other mods, and remembers what you picked for the next update.
- **Keeps the original game safe.** Mods are links, not copies, and every file they replace is kept. **Play Original** takes them out again, even if Modbox was closed halfway.
- **Keeps separate packs** for one game, such as one for playing with friends and one for yourself.
- **Shares packs with friends** as r2modman and Gale codes, as a file, or directly over your home network.
- **Follows Omarchy**: your theme, window corners and language (English, Danish and Arabic).

## Which games work

| Mods made for | Games | One-click setup |
|---|---|---|
| BepInEx | Most Unity games, such as Lethal Company and Valheim | Yes |
| MelonLoader | Unity games such as Schedule I and BONELAB | Yes |
| Lovely and Steamodded | Balatro | Yes |
| UE4SS and `.pak` mods | Unreal games such as Palworld | Yes |
| `.esp`, `.esm` and loose files | Skyrim, Fallout 3, 4 and New Vegas, Oblivion, Starfield | New, see below |
| GDWeave | Webfishing | New, see below |
| SMAPI, Mod Engine, Northstar and others | Stardew Valley, Elden Ring, Titanfall 2 | Not yet |

**New, see below:** only Fallout 4 and New Vegas were tried with the real games so far, so please [report what happens](https://github.com/Auxxed/modbox/issues). In Skyrim, Fallout and Starfield, mods that need SKSE, F4SE or SFSE also need you to add that program and start the game through it. Webfishing also needs .NET 8 in its Proton folder. [How to do both](docs/TROUBLESHOOTING.md#skyrim-fallout-starfield-and-webfishing).

Online games with anti-cheat are left alone, because mods there can get your account banned. If people mod such a game offline, Modbox allows it and warns you.

Some Unity games that run as a Linux version get the Linux BepInEx. Most other mods need the Windows version, and Modbox tells you when to switch a game to Proton.

## Install

Download `modbox-mod-manager-….pkg.tar.zst` from the [latest release](https://github.com/Auxxed/modbox/releases/latest) and install it:

```bash
sudo pacman -U ./modbox-mod-manager-*.pkg.tar.zst
```

If there is no release yet, or you want the newest changes, build it yourself:

```bash
sudo pacman -S --needed base-devel cmake git qt6-base qt6-declarative qt6-svg libarchive ttf-dejavu
git clone https://github.com/Auxxed/modbox && cd modbox
./bin/test
cmake --install build --prefix ~/.local
```

## First steps

1. Open Modbox, pick the game and click **1-Click Mod Setup**.
2. Choose mods under **Get Mods**, then click **Play with Mods**.

If one more step is needed, **My Mods** says so. A game that never ran, for example, has to start once so that Proton can set it up.

Mods not loading? See [Troubleshooting](docs/TROUBLESHOOTING.md). It also covers how to undo everything and how to remove Modbox.

## Keyboard shortcuts

| Key | Action |
| --- | --- |
| `1` – `3` | My Mods, Get Mods, Share & Settings |
| `↑` / `↓` | Choose a game, or a mod when the mod list has the keys |
| `Tab` | Go to the next button, field or list |
| `Space` | Turn the marked mod on or off |
| `Delete` | Remove the marked mod |
| `Alt` + `↑` / `↓` | Move the marked mod up or down |
| `S` | Run 1-click mod setup |
| `L` | Apply mods and start the game |
| `A` | Add a game folder |
| `N` | New mod pack |
| `I` | Install a file, folder or link |
| `R` | Look for games again |
| `/` | Search your games |
| `?` | Show the shortcuts |
| `Esc` | Close a dialog or message, or leave a field or the mod list |
| `Q` | Quit |

## Bar plugin

Shows which games have mods on, and switches a game between its packs from the Omarchy bar. It comes with the app:

```bash
cp -r /usr/share/modbox-mod-manager/plugin ~/.config/omarchy/plugins/auxxed.modbox
omarchy bar put auxxed.modbox --section right
```

If you built Modbox yourself, the plugin is in `~/.local/share/modbox-mod-manager/plugin`.

## Command line

Every command works without a window, and `--json` gives output for scripts. A game can be its ID, its title, or a part of the title that fits only one game.

```bash
modbox list
modbox status --json
modbox install "PlateUp!" ~/Downloads/some-mod.zip
modbox switch "PlateUp!" Original --deploy --auto-proton
modbox deploy "Palworld" Modded --auto-proton
modbox undeploy "Palworld" --unpatch-proton
modbox snapshot export "PlateUp!" ~/Desktop/coop.modbox.zip
modbox snapshot import "PlateUp!" ~/Desktop/coop.modbox.zip --profile "Co-op"
```

## For developers

C++17 and Qt 6 (Qt Quick), one binary. `./bin/test -V` builds it and runs every test. `bin/update-games` refreshes the bundled list of Thunderstore games. `packaging/build-release <folder>` builds the package, and a `v*` tag makes GitHub build it and prepare a draft release.

Modbox is not connected to Thunderstore, Nexus Mods, or the makers of the mod loaders it installs. [MIT licence](LICENSE).
