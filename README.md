# Modbox

![Modbox running with live Omarchy theming](docs/screenshot.png)

**Catch-all, Omarchy-native mod manager** written in **C++17 / Qt 6 / QML** — built to replace sluggish Electron mod managers and unify Steam/Proton, Omakade, Heroic, Lutris, Thunderstore, Nexus Mods, and static recompilations (`gta-sa-ps2-recompiled`, `Zelda64Recomp`, etc.) in one single fast binary + Omarchy bar plugin.

> **Early version (0.2).** One-click setup covers BepInEx (Windows/Proton & native Linux Unity Mono/IL2CPP), Lovely + Steamodded (Balatro), and UE4SS / UnrealPak (Unreal). Games whose mods need MelonLoader, GDWeave, Northstar or Hell2Modding are recognised but can't be set up yet.

## What makes Modbox different

* **1-click mod setup**: Pick a game and press `S`. Modbox works out which loader it needs (from Thunderstore's dependencies, or from the game's own files: Windows/Proton or native Linux Unity, Mono or IL2CPP, 32- or 64-bit), downloads it, puts it where the game loads it, configures `run_bepinex.sh` for native Linux Unity games or wires the Proton prefix automatically. If something is missing, it says what.
* **Truly Omarchy-native**: Single C++17 / Qt Quick binary that follows your Omarchy theme (dark & light) and Hyprland window rounding live via the Hyprland event socket, follows Omarchy's configured language (English, with partial Danish and Arabic), and launches in well under half a second.
* **Universal game discovery**: Automatically detects games across **Steam** (`libraryfolders.vdf` + `appmanifest_*.acf` + `compatdata`), **Omakade** (`library.sqlite3`), **Heroic**, **Lutris**, and any **custom or static recompilation folder**. Automatically infers loader/engine (`BepInEx`, `UE4SS`, `UnrealPak`, `REDengine`, `ASI/DLL`, `Recomp`).
* **Non-destructive symlink deployment**: Mods are staged in isolation (`~/.local/share/modbox/staging/`) and deployed via priority-ordered symlinks with **Linux case-insensitive path matching**, conflict detection, automatic vanilla file backups, and one-click clean **Vanilla** restoration.
* **Zero-friction Proton wiring**: Automatically detects required DLL injectors (`winhttp`, `dwmapi`, `version`, `dinput8`, `dsound`, `bink2w64`, etc.), generates `WINEDLLOVERRIDES` and `modbox-launch.sh`, and **patches `compatdata/<appid>/pfx/user.reg` atomically, keeping a record of what was there so it can be put back**, so mods work on launch without manually editing Steam Launch Options.
* **Thunderstore + Nexus + Local / URL + 1-Click Updates**: Built-in Thunderstore v1 catalog browser with **recursive dependency resolution** and **1-click mod updates**, Nexus Mods v1 support with single-instance `nxm://` handling, native Browse file/folder pickers, smart archive wrapper unwrapping, and local `.zip` / `.7z` / `.rar` / `.pak` / `.dll` / `.asi` / folder / URL installs.
* **Structured `.cfg` / `.ini` / `.toml` config editor**: Edit BepInEx, UE4SS (`UE4SS-settings.ini`), and mod configs with live switches and fields while preserving comments via atomic `QSaveFile` saves.
* **Universal Friend Packs + r2modman/Gale Codes + LAN Wi-Fi Share**:
  * Export and import **r2modman / Gale profile codes** (`#r2modman` / Thunderstore `legacyprofile`) and `.r2z` packs, automatically downloading listed mods, applying enabled/disabled states, restoring bundled configs, and deploying.
  * Export self-contained **`.modbox.zip` bundles** that include local/recomp mods, configs, and Proton DLL overrides — not just Thunderstore packages.
  * Spin up an ephemeral **LAN Wi-Fi HTTP share** in one click so friends or your Steam Deck/HTPC can pull the exact pack directly.
* **Headless CLI + Omarchy Bar Widget (`auxxed.modbox`)**: Drive everything from scripts, `couch-command`, or the bundled Omarchy bar profile switcher plugin.

## Keyboard Shortcuts

| Key | Action |
| --- | --- |
| `1` – `3` | Switch tabs (`My Mods`, `Get Mods`, `Share & Settings`) |
| `↑` / `↓` | Select game |
| `Space` | Toggle selected mod enabled/disabled |
| `S` | Run 1-click mod setup |
| `L` | Apply mods and launch game |
| `A` | Add custom or static recompilation game folder |
| `N` | New mod pack |
| `I` | Install local archive, file, or URL |
| `R` | Rescan installed games |
| `/` | Filter games |
| `?` | Show shortcuts overlay |
| `Esc` | Close popup / clear status |
| `Q` | Quit |

## Headless CLI

Every subcommand runs cleanly without a display and supports `--json`:

```bash
modbox list --json
modbox status --json
modbox profiles "PlateUp!"
modbox switch "PlateUp!" Vanilla --deploy --auto-proton
modbox deploy "Palworld" Default --auto-proton
modbox proton "PlateUp!" --patch
modbox add-game "GTA SA Recompiled" ~/Games/gta-sa-recomp --loader Recomp
modbox install "GTA SA Recompiled" ~/Downloads/hd-hud.zip
modbox snapshot export "PlateUp!" ~/Desktop/coop-pack.modbox.zip
modbox snapshot import "PlateUp!" ~/Desktop/coop-pack.modbox.zip --profile "Co-op"
modbox launch "PlateUp!"
```

## Omarchy Bar Plugin

The companion bar widget lives in [`plugin/`](plugin/):

```bash
cp -r plugin ~/.config/omarchy/plugins/auxxed.modbox
omarchy plugin validate ~/.config/omarchy/plugins/auxxed.modbox
omarchy bar put auxxed.modbox --section right
```

## Install & Build (Linux, Windows & macOS)

Modbox runs natively on **any Linux distribution** (Arch/Omarchy, Ubuntu/Debian, Fedora, SteamOS/Steam Deck, Bazzite — including Flatpak Steam, Heroic, and Lutris), **Windows**, and **macOS**.

### Arch Linux / Omarchy
```bash
sudo pacman -S --needed base-devel cmake qt6-base qt6-declarative qt6-wayland qt6-svg libarchive sqlite
```

### Ubuntu / Debian
```bash
sudo apt install -y build-essential cmake qt6-base-dev qt6-declarative-dev qml6-module-qtquick-controls qml6-module-qtquick-layouts qml6-module-qtquick-dialogs libarchive-tools libsqlite3-dev
```

### Fedora / Bazzite
```bash
sudo dnf install -y gcc-c++ cmake qt6-qtbase-devel qt6-qtdeclarative-devel libarchive sqlite-devel
```

### Build, Test & Install
```bash
git clone https://github.com/Auxxed/modbox.git
cd modbox
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
cmake --install build --prefix ~/.local
```

Optional (Linux) — register Modbox as the default handler for Nexus Mods `nxm://` 1-click links:
```bash
xdg-mime default modbox.desktop x-scheme-handler/nxm
```

### Nexus Mods In-App Downloads
Modbox browses and searches Nexus Mods directly inside the app via the public Nexus v2 GraphQL API (no API key required to browse). Add your personal Nexus API key in **Share & Settings**:
* **Nexus Premium**: clicking **Install** downloads and installs straight inside Modbox without opening a browser.
* **Nexus Free**: Nexus requires 1 click on their download button, so Modbox opens the exact file link and receives the `nxm://` callback directly in your running window.
