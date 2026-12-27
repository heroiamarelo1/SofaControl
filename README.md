# SofaControl 🎮

**Turn your Windows PC into a couch-friendly gaming setup — using just your Xbox controller.**

Want to launch Steam and non-Steam games, browse Windows, type, switch apps or control your media from the sofa? SofaControl brings a TV-friendly launcher, mouse and keyboard controls and gaming mode together in one free, open-source app.

[**Download SofaControl for Windows**](https://github.com/heroiamarelo1/SofaControl/releases/latest/download/SofaControl-Setup.exe) · [Release notes](https://github.com/heroiamarelo1/SofaControl/releases/latest) · [Report a bug or suggest a feature](https://github.com/heroiamarelo1/SofaControl/issues)

![SofaControl TV launcher](docs/images/launcher.jpg)

## Get started

1. Download and run `SofaControl-Setup.exe` (Windows x64; the installer requires administrator access and bundles the optional controller drivers).
2. Connect an Xbox controller and start SofaControl from the Start menu or desktop.
3. Switch between mouse and game mode with **LT + RT + B + Y**. Enable the optional TV launcher in Settings and hold **LB** for one second to open it.

**What makes it useful:** control the whole desktop, launch games from different stores, use an on-screen keyboard, adjust media volume and return to the launcher when a game closes — no need to reach for your mouse for every little task.

---

### 📺 New in 3.0: TV launcher

A full-screen home screen for the TV, driven entirely by the controller. It's **optional**: tick **"Enable TV launcher"** in the settings window, then **hold LB for 1 second** to open or close it.

* **Your games and apps, automatically** – every shortcut on your desktop shows up in the **New** section, whatever store it came from. Uninstallers and readmes are left out.
* **Organize it your way** – create sections and folders, pick a tile size (1×1, 2×1, 1×2, 2×2) and move tiles anywhere on the grid. Press **START** on a tile for its options.
* **Real cover art** – Steam games get their official art. Everything else gets covers from [SteamGridDB](https://www.steamgriddb.com) once you add a free API key (button in the settings window). The selected game's artwork fills the background.
* **Game mode switches by itself** – opening a game turns on game mode first. When the game closes, you're back in mouse mode, in the launcher.
* **Back to the launcher** – close an app you opened from the launcher and the launcher comes back.
* **Uninstall with the controller** – runs the game's own uninstaller silently when it can, asks Steam for Steam games, or moves the folder to the Recycle Bin. Nothing is ever deleted permanently.
* **Websites as tiles** – *START › Section › Add website*. The tile shows the site's own icon and opens in your browser.
* **Console-style sounds** and quick animations. Sounds can be turned off from the START menu.

### 📱 Phone remote

**Quick access:** in mouse mode, hold **VIEW** to open the command list. The QR code is at the top. If the phone remote is off, keep VIEW held and press **Y** to enable it.

Use your phone as a keyboard and touchpad for the PC. There's no app to install: it's a web page that SofaControl serves on your home network.

1. Tick **"Phone remote (type and mouse from a phone)"** in the settings window.
2. Scan the QR code with your phone's camera. To show it again later: **"Phone remote: show QR code"** in the settings window, **"Phone remote (QR code)"** in the tray icon's right-click menu, or *START › Section* in the TV launcher.

<img src="docs/images/phone_remote.png" alt="SofaControl phone remote: Text and Mouse tabs" width="520">

* **Text** – type on your phone's keyboard, or tap its 🎤 to dictate, then press **Send**. The text is typed into whatever text box is active on the PC, accents included. Tick **+ Enter** to press Enter after sending. Quick keys: Enter, Backspace, Tab and the arrows. Send stays visible while the phone keyboard is open.
* **Mouse** – one finger moves the cursor, tap to click. Two fingers scroll, two-finger tap to right-click. The **Left / Middle / Right** buttons can be held down to drag, and there's a speed slider.
* **Private** – it only works on your home network, and only from a phone that scanned the QR code (it carries a random pairing key). The firewall rule SofaControl adds is for private networks only, and it's removed when you turn the option off or uninstall.

### 🕹️ Features

* **Two modes** – **LT + RT + B + Y** switches between **mouse mode** (the controller is your mouse and keyboard) and **game mode** (games read the controller).
* **Virtual mouse** – left stick moves the cursor; hold **RT** for precision. **A** / **B** = left / right click, **R3** (right stick click) = middle click, right stick = scroll, **LB / RB** = back / forward.
* **On-screen keyboard** – **X** opens it. It has letters, symbols (**?123**) and accented letters (**áç**), and types correctly on any keyboard layout.
* **Search** – **Y** searches files and folders, so you don't need the Windows menu, which sadly sees the controller as a controller anyway.
* **Media** – hold **RB**: D-pad for volume, A play/pause, B mute, X/Y previous/next.
* **Alt + Tab** – hold **LT** for 1 s.
* **Desktop** – hold **LB** for 1 s (or the TV launcher, when it's on).
* **System combos** (any mode):
    * **LT + RT + START** (hold 2 s) – close the app or game in front.
    * **LT + RT + VIEW** (hold 2 s) – run the power action (sleep or shut down).
* **Wake support** – optionally wake the PC from sleep with the controller.
* **Phone remote** – type, dictate and use a touchpad from your phone (see above).
* **Tray app** – runs in the system tray; click the icon to open the settings.

### 🎮 Controls

In mouse mode, hold **VIEW** to see this guide on screen (in game mode the button stays with the game):

![SofaControl controller guide](assets/command_list.png)

## Wake Support

The wake option depends on the PC firmware, USB/controller hardware, Windows
power plan, and the sleep state being used. SofaControl enables matching
wake-capable controller devices and disables USB selective suspend for the
current power plan, but it cannot force wake support on a PC that does not
expose it. Full power-off wake also depends on motherboard support.

<details>
<summary>More details</summary>

## Build From Source

Requires Visual Studio with **Desktop development with C++** and CMake.

```powershell
.\build.ps1
```

Output: `build\Release\SofaControl.exe`.

## Build The Installer

Requires [Inno Setup 6](https://jrsoftware.org/isinfo.php).

```powershell
.\installer\build_installer.ps1
```

This builds the app, downloads the drivers into `installer\redist\` if needed,
and compiles **`installer\Output\SofaControl-Setup.exe`**.

## Controller Guide Image

`assets/command_list.png` is generated from `assets/command_list.html`. Edit
the HTML, then render it at 1920×1122 (for example with Microsoft Edge in
headless mode) and save it over the PNG.

## TV Launcher Data

The launcher keeps its layout in `%APPDATA%\SofaControl\launcher.json` and
caches cover art in `%APPDATA%\SofaControl\artwork`. See
[docs/LAUNCHER_PLAN.md](docs/LAUNCHER_PLAN.md) for how it works.

## Architecture

```text
Physical Xbox controller -> SofaControl -> virtual mouse / keyboard
                              optional -> HidHide pre-arm hiding
                              optional -> ViGEmBus virtual Xbox 360
                              optional -> TV launcher (full-screen home screen)
                              optional -> phone remote (web page on the home network)
```

## License

SofaControl was created by **HeroiAmarelo** and is released under the **MIT
License**. The bundled **ViGEmBus**, **HidHide**, and **ViGEmClient** components
are BSD-3-Clause, copyright Nefarius Software Solutions e.U.

</details>
