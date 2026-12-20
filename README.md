<p align="center"><img src="docs/logo.png" width="160" alt="WallpaperCuttlefish"></p>

# WallpaperCuttlefish

*[Leer en español](README.es.md)*

Videos and GIFs as the wallpaper of Windows 11, for people who do not want to notice that they are there.

<p align="center"><img src="docs/demo.gif" width="800" alt="Choosing one video and then another in the settings window while they play on the desktop behind it"></p>

It is a small native program (C++ and Win32, no dependencies) built around one rule: **what you cannot see does not
work**. As soon as your windows cover the wallpaper of a monitor, its video stops. When no video is in view, the program
that plays them closes: the graphics card has nothing to do and the memory is free again.

| Videos in view | Private memory | CPU, of the whole processor | Graphics card |
|---|---|---|---|
| None: covered, locked, screen off | 1 MB | 0 % | idle |
| One, 2560x1440 at 60 fps | 39 MB | 0.18 % | +1 W |
| Two, 2560x1440 and 1920x1080 at 60 fps | 56 MB | 0.35 % | +4 to 7 W |
| Two, at 30 fps | 55 MB | 0.2 % | +1 W |

<sub>Windows 11 25H2, Intel Core i5-12600KF and GeForce RTX 4070 Ti. Showing the picture also costs Windows itself (the
`dwm.exe` process) 0.2 to 0.3 % of the processor. The memory is the private working set; up to 180 MB are committed.</sub>

## Requirements

- Windows 11 24H2 or later, 64-bit (x64).
- **It has only been tested on 25H2 (build 26200)**, with an NVIDIA card. It should work on the others, but nobody has
  checked.

## Download

Get it from [Releases](https://github.com/SalvaCB-git/WallpaperCuttlefish/releases):

- **`WallpaperCuttlefish-x.y.z-setup.exe`**: installer. It does not ask for administrator rights, starts with Windows, and
  is removed from *Settings > Apps > Installed apps*.
- **`WallpaperCuttlefish-x.y.z-portable.zip`**: extract it anywhere and run `WallpaperCuttlefish.exe`. It starts with
  Windows only if you tick the box in its settings.

The files have no digital signature, so Windows SmartScreen will show *"Windows protected your PC"* the first time.
If you trust this project, choose *More info > Run anyway*. Otherwise, you can [build it yourself](#building).

Close Wallpaper Engine, Lively or any similar program first: they all want the same place, behind the icons.

## Use

Open WallpaperCuttlefish, or click its icon in the notification area. Choose a monitor, press **Add** and pick a video or a
GIF. Each monitor has its own wallpaper, or keeps the one from Windows.

You can pick several files at once. They are added one after the other: the first one goes to the desktop and the rest wait in
the library.

Adding a video makes a light copy of it, with no sound, at the size of your monitor and in the format that the graphics card
plays with the least effort. That is why it uses so little, also with a 4K video. One minute of 1440p at 60 fps usually
takes up to 170 MB; very busy videos, like a sky full of moving stars, may take twice that or more. Your original file is not touched, and you may move it or delete it afterwards.

| Setting | What it does |
|---|---|
| Fit | Fills the monitor, cutting the edges, or shows the whole video with black bands |
| Pause | Keeps the picture still until you resume |
| Freeze when less than this is in view | With only a strip of the wallpaper in view, the video stops. 10 % unless you change it |
| Freeze while any of these is open | For the programs that need the whole computer: while one of them runs, everything stops. The list has what is open, what is installed and the games that Windows has seen |
| Start with Windows | Opens with your session |
| Show the icon | The notification area icon. If you hide it, open WallpaperCuttlefish again to see the settings |

Everything applies at once. With the battery saver on, videos always stay still. The window and the menu are in English or
Spanish, following the Windows display language.

## What it does to your computer

It loads nothing into other programs and changes no Windows setting. It only places a window behind the desktop icons; when
it closes, or if it fails, that window goes away and your wallpaper is there, as it was.

It never connects to the Internet and records nothing. Its settings live in `HKCU\Software\WallpaperCuttlefish` and the light
copies in `%LOCALAPPDATA%\WallpaperCuttlefish`.

## Uninstalling

Use *Settings > Apps > Installed apps*. It asks whether to delete the light copies too. With the portable version, untick
*Start with Windows*, choose *Exit* in the menu of the icon and delete its folder and the two places above.

## Known limits

- No sound, and no interactive or web wallpapers: only videos and GIFs.
- HDR videos lose their HDR look.
- A video recorded with the phone held upright may appear lying on its side.
- Windows brings no decoder for HEVC, the format of many phones. To add one of those videos, get *HEVC Video Extensions*
  from the Microsoft Store.
- If another program moves a window in the background, the app notices at the next thing you do, not at once.
- The layout of the desktop is not documented by Microsoft, so a Windows update may change it. The worst that should happen
  is that you see your usual wallpaper until there is a new version.

## Building

With MinGW-w64 from [MSYS2](https://www.msys2.org/) (`pacman -S mingw-w64-x86_64-gcc`):

```bat
build.bat
```

`build.bat package` also makes the ZIP and, with [Inno Setup 6](https://jrsoftware.org/isinfo.php), the installer.
Pushing a `v1.2.3` tag makes GitHub Actions build both and publish a release; the tag must match `src/version.h`.

| File | Contents |
|---|---|
| `src/main.cpp` | The resident: decides what is in view, shows the still picture, starts and ends the player |
| `src/player.cpp` | The player: one thread per video. It only exists while something is in view |
| `src/settings.cpp` | The settings window and the library, a separate program so that it uses no memory once closed |
| `src/import.cpp` | Makes the light copy of a video or a GIF |
| `src/common.h` | Names, settings and the contract between the three programs |
| `installer/setup.iss` | Installer |
| `test/` | Tests of the importer, of the settings window and of the whole app on the real desktop; the commands are in their first lines |

To see what it is doing, run `WallpaperCuttlefish.exe --debug > log.txt`. `--exit` closes it.

### Rules the code must keep

- Nothing is injected into Explorer, and nothing polls: the resident only wakes up on events.
- The windows behind the icons share their input queue with Explorer. The threads that own them must always answer
  messages, or the desktop freezes.
- The last picture is painted on the resident's window before the player stops, so there is never a flash.

## License

[MIT](LICENSE)

The demo shows scenes of [Big Buck Bunny](https://peach.blender.org/), © Blender Foundation,
[CC BY 3.0](https://creativecommons.org/licenses/by/3.0/).
