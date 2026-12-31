# ntj-obs-vertical

A plugin for OBS Studio on Windows, Linux and macOS. It makes an upright picture (9:16, for phones) from your normal OBS picture and streams it to YouTube, Instagram and other places at the same time.

**State: version 0.1.2, an early version.** Test machines without a graphics card start the real OBS with it on Windows, Ubuntu and macOS, and it is tested in depth on Linux. It has not been used on a real streaming PC or Mac or with a graphics card, and the tests never sent anything to the real YouTube or Instagram servers. Do a test stream before you use it in a service. Details: [What was tested](#what-was-tested).

**Your stream keys are stored as readable text** in the folder of the OBS profile, and they stay there after you uninstall the plugin. Look for a key in an OBS log before you share the log. Read [Stream keys: keep them safe](#stream-keys-keep-them-safe) once.

## Contents

- For the media team: [What it does](#what-it-does) | [What you need](#what-you-need) | [Install](#install) | [First use](#first-use) | [The side panel](#the-side-panel) | [Stream keys](#stream-keys-keep-them-safe) | [While you are live](#while-you-are-live) | [All settings](#all-settings) | [Example setups](#example-setups) | [The other NTJ plugins](#together-with-the-other-ntj-plugins) | [NTJ Doctor](#ntj-doctor) | [Resource use and delay](#resource-use-and-delay) | [Problems and solutions](#problems-and-solutions) | [Known limits](#known-limits)
- For developers: [How it works](#how-it-works) | [Measurements in detail](#measurements-in-detail) | [Building and testing](#building-and-testing) | [What was tested](#what-was-tested) | [Licence](#licence)

## What it does

- **It puts your whole normal picture in the middle of an upright picture.** At 1080x1920, a normal 16:9 picture is 1080x608 in the middle.
- **It fills the space above and below with your own still pictures**: one for the whole height, or one above and one below. Without a still, the space is black.
- **You can zoom in.** The picture gets taller, its sides are cut off, and it gets softer. You choose which part stays and where the picture sits.
- **It sends to up to 8 places ("destinations") at once.** All vertical destinations share one encoder, so one more destination costs upload, not a second encoding.
- **It can also send the normal picture to more places.** Such a destination is a copy of OBS's own stream and costs only upload.
- **OBS's own stream comes first.** When the PC or the upload is too slow, the plugin makes its own work smaller. See [When the PC or the internet is too slow](#when-the-pc-or-the-internet-is-too-slow).
- **While nothing is sent, nothing of it runs.**
- **It has a side panel in OBS** that shows the state, with Start, Stop and Settings. See [The side panel](#the-side-panel).

What it does not do:

- It does not record the vertical picture.
- It does not show a preview of the vertical picture. Look at the preview on YouTube or in Instagram's Live Producer.
- It does not sign in to YouTube or Instagram, and it shows no chat. You copy the stream keys yourself.
- It does not bring cameras into OBS. OBS does that, or [ntj-obs-mcam](#together-with-the-other-ntj-plugins).
- It sends H.264 video with AAC sound only: no HEVC, no AV1, no HDR.

### Words used here

| Word | Meaning |
|---|---|
| Program | The picture that OBS sends to the stream and the recording |
| Vertical, 9:16 | An upright picture, as on a phone: 1080x1920 or 720x1280 |
| Destination | One place that the stream goes to, for example your YouTube channel |
| Server and stream key | The address of the platform, and the secret code that says that this stream is yours |
| Encoder | The part that makes the picture small enough for the internet. It runs on the processor (x264) or on a video chip (Quick Sync from Intel, AMF from AMD, NVENC from NVIDIA). |
| Bit rate, kbps | How much data the stream sends each second. 6000 kbps is 6 Mbps. |
| Still | A picture file that does not move, for example a poster |

## What you need

- **OBS Studio on one of these systems.** OBS refuses plugins that were built for a newer version than its own.

  | System | OBS Studio | Also needed |
  |---|---|---|
  | Windows, 64 bit | 33.0 or later | The right to install programs (administrator) |
  | Ubuntu 26.04, 64 bit (x86_64) | 32.1 from Ubuntu, or 33.0 from the OBS project's own `.deb` | The right to install programs (`sudo`), or use the `.tar.gz` |
  | macOS 13 or later, Apple Silicon or Intel | 33.0 or later | Nothing |

  On Linux only Ubuntu 26.04 was tried. Ubuntu 24.04 has OBS 30, which is too old. **OBS from Flathub (Flatpak) is not supported**: it brings its own system libraries and its own Qt, and nobody has tried the plugin there.
- **A stream key for each destination.** YouTube needs a second key for the vertical stream, not the one that OBS uses already. Instagram and TikTok give a stream key only to some accounts (checked on 2026-12-24; platforms change their rules).
- **Enough upload.** Add all streams together: OBS's own stream, about 6.1 Mbps for each vertical destination at 1080x1920, or about 3.6 Mbps at 720x1280 (the normal settings, with sound at 128 kbps). If OBS's own stream (H.264 with AAC) is already running when the vertical stream starts, the vertical stream takes its sound from there, so that sound bit rate counts instead. Leave room to spare.
- **Enough processor.** A graphics card is not needed. On a PC with 2 cores and no usable graphics card, 1080x1920 does not fit next to OBS's own stream; use 720x1280 there. See [Resource use and delay](#resource-use-and-delay).

## Install

### 1. Download

Open the [Releases](../../releases) page of this repository. If the page is empty, there is no finished release yet. A release has these files:

| File | For |
|---|---|
| `ntj-obs-vertical-<version>-windows-x64-installer.exe` | Windows. Most people want this one. |
| `ntj-obs-vertical-<version>-windows-x64.zip` | A portable OBS on Windows |
| `ntj-obs-vertical-<version>-linux-x86_64.deb` | Ubuntu |
| `ntj-obs-vertical-<version>-linux-x86_64.tar.gz` | Ubuntu, for one user, without `sudo` |
| `ntj-obs-vertical-<version>-macos-universal.pkg` | macOS, Apple Silicon and Intel in one file |
| `ntj-obs-vertical-<version>-SHA256SUMS.txt` | The check numbers (SHA-256) of all files above. With them you can see that a download is complete and unchanged. |

Two test builds of the same version have the same file names. The check number tells them apart.

There can also be a **test build** on the [Actions](../../actions) page: workflow "release", an entry with a green tick, "Artifacts" at the bottom, name `ntj-obs-vertical-<version>-<commit>`. You must be signed in to GitHub. GitHub deletes it after 1 day.

### 2. Install the plugin

**Windows**

1. Close OBS.
2. Run the installer. Windows asks for administrator rights. It can also warn about an unknown publisher, because the installer is not signed. Choose "More info", then "Run anyway".
3. Start OBS.

**Ubuntu**

1. Close OBS.
2. Open a terminal in the folder of the download and run `sudo apt install ./ntj-obs-vertical-<version>-linux-x86_64.deb`. Over an earlier build, add `--reinstall` ([Update](#update)).
3. Start OBS.

Without `sudo`, for your user only: unpack the `.tar.gz` into OBS's own folder for plugins instead.

```
mkdir -p ~/.config/obs-studio/plugins
tar -xzf ntj-obs-vertical-<version>-linux-x86_64.tar.gz -C ~/.config/obs-studio/plugins
```

Use one of the two ways, not both.

**macOS**

1. Quit OBS.
2. Open the `.pkg`. **macOS stops it the first time**, because this project has no paid Apple developer certificate: the plugin is not checked by Apple ("notarized"), and macOS cannot say who made it. Compare the check number first (`shasum -a 256 <file>`).
3. If you trust it, open System Settings, Privacy & Security, scroll down to the message about the file and choose "Open Anyway". macOS asks for your password.
4. Open the `.pkg` again and follow the installer. It installs for you only, not for other users of the Mac.
5. Start OBS.

OBS itself loads the plugin without another question.

### 3. Check that OBS has loaded it

The Tools menu of OBS now has **"NTJ Vertical settings"** and **"NTJ Vertical start / stop"**, and the Docks menu has **"NTJ Vertical"** ([the side panel](#the-side-panel)). In the log (Help, Log Files) there is this line:

```
[ntj-obs-vertical] version 0.1.2 loaded
```

### Update

Close OBS and install the newer file in the same way over the old one. On Ubuntu, use `sudo apt install --reinstall ./ntj-obs-vertical-<version>-linux-x86_64.deb`: without `--reinstall`, apt can keep the old files without an error when both have the same version number, such as a test build and the release. With the `.tar.gz`, delete the old folder first. Your settings and keys stay.

A server address with an `@` anywhere in it is refused now, because OBS writes the address to its log. Put that part into the key field.

### Uninstall

Close OBS first.

| System | How |
|---|---|
| Windows | Open the installed apps in the Windows settings and remove "NTJ Vertical for OBS Studio". |
| Ubuntu, `.deb` | `sudo apt remove ntj-obs-vertical` |
| Ubuntu, `.tar.gz` | Delete the folder `~/.config/obs-studio/plugins/ntj-obs-vertical`. |
| macOS | Delete `ntj-obs-vertical.plugin` in `~/Library/Application Support/obs-studio/plugins`. In the Finder: menu Go, Go to Folder. |

This removes only the plugin's own program files. **These things stay on the PC:**

| What stays | Where |
|---|---|
| **Your settings with all stream keys**, as readable text: `ntj-vertical.json` and `ntj-vertical.json.bak` | In the folder of each OBS profile in which you used the plugin, normally `%APPDATA%\obs-studio\basic\profiles\<profile>` |
| The hotkey, if you set one (no stream key is stored with it) | In the OBS scene collection |
| Files of the NTJ Doctor, if you used it: `measurements.json` and saved reports (no stream keys) | In `%APPDATA%\obs-studio\plugin_config\ntj-doctor`, also with a portable OBS |

The folder `%APPDATA%\obs-studio` is for Windows. It is `~/.config/obs-studio` on Linux and `~/Library/Application Support/obs-studio` on macOS.

To remove the keys as well, close OBS and delete `ntj-vertical.json` and `ntj-vertical.json.bak` in every profile folder. If somebody else gets the PC, also make new stream keys on the platforms.

### Portable OBS on Windows, or without the installer

1. Close OBS.
2. Unpack the zip.
3. Copy the folder `ntj-obs-vertical` into the folder `plugins` inside the portable OBS, next to its folder `bin`. Make the folder `plugins` if it is not there. For a normal OBS, copy it to `C:\ProgramData\obs-studio\plugins\`.

The result must look like this:

```
...\plugins\ntj-obs-vertical\ntj-obs-vertical.dll
...\plugins\ntj-obs-vertical\ntj-obs-vertical-panel.dll
...\plugins\ntj-obs-vertical\data\locale\en-US.ini
```

To update, replace the folder. To remove the plugin, delete the folder; the settings with the stream keys stay in this case too. A portable OBS keeps its profiles, and so the keys, in its own folder.

### Install without questions (Windows)

For somebody who looks after many PCs: `/S` after the installer's name installs without questions. To remove without questions, run `"C:\ProgramData\obs-studio\plugins\ntj-obs-vertical\uninstall.exe" /S`. Both need administrator rights. With `/S` the installer:

- installs also when it does not find OBS on the PC,
- ends with exit code 3 when OBS is older than 33.0,
- ends with exit code 2 when OBS still uses the plugin. Close OBS and run it again.

## First use

Do this some days before the service, with a private or unlisted stream.

### 1. Prepare the platform

**YouTube**

1. In YouTube's Live Control Room, set the vertical stream to **"Encoder"** and give it its own (second) key.
2. Do this **before** you start. YouTube does not let you add it later.

**Instagram**

1. Open Live Producer on Instagram and start to prepare a live. It shows a server address and a stream key.
2. The key is **new for each live**. Copy it shortly before you start.

### 2. Fill in the settings

1. In OBS, open Tools, **"NTJ Vertical settings"**.
2. Tick **"Destination 1"**. Its type is already YouTube. Paste the key into **"Stream key"**. The server is filled in by the plugin.
3. For Instagram, tick **"Destination 2"**. Paste the **server** and the **key**, each into its own field. If you have no Instagram key yet, leave this destination off.
4. Choose a still under **"Still for the whole picture (the program covers its centre)"**, or one above and one below.
5. On a weaker PC, choose the size **720 x 1280 (weaker PC)**.
6. Close the window with **OK**. **Cancel puts the old values back.**

Never put the key into the server field. OBS writes the server address to its log.

### 3. Start and stop

**With OBS's stream (the normal way).** The box "Start and stop with OBS's stream" is on at first. The vertical stream then starts a moment after OBS's own stream has started, and ends with it.

**By hand.** Use "Start (or apply changes while live)" and "Stop" in the settings window, or the buttons of [the side panel](#the-side-panel), or Tools, "NTJ Vertical start / stop", or a hotkey (OBS Settings, Hotkeys, "NTJ Vertical start / stop"; no key is set at first). The vertical stream also works when OBS itself does not stream. If the box above is on, it still ends when OBS's stream ends.

### 4. Check it

Open the settings window again and press **"Refresh the state"**. The text at the top should say something like:

```
Running: 1080x1920, 30 fps, x264 (software), picture composed from the program
```

and each destination should say **"Live"**. Then look at the preview on YouTube and in Live Producer: picture, sound, and sound in step with the picture.

### 5. End an Instagram live

1. **First** end the live in Live Producer.
2. **Then** untick the destination or stop the plugin.

The other way round, the last picture stays frozen for the viewers.

## The side panel

The plugin adds a panel to the OBS window: **NTJ Vertical**. It shows what the vertical stream does, and it has the buttons Start, Stop and Settings. The Tools menu entries work as before; you do not need the panel.

### Show it

1. In OBS, open the **Docks** menu and tick **"NTJ Vertical"**. The panel is hidden until you do this once.
2. It opens as a small window of its own. Drag it by its title bar to a side of the OBS window.
3. OBS remembers the place for the next start. If you cannot move it, untick **Lock Docks** in the Docks menu.

### What it shows

At the top, one coloured word for the whole vertical stream:

| Word | Colour | Meaning |
|---|---|---|
| "Not sending" | grey | Nothing is sent. Red: the last start failed, or every destination failed; yellow: no destination is left to send to, or the settings cannot be saved. |
| "Starting", "Stopping" | blue | Wait |
| "Connecting" | blue | Wait |
| "Waiting" | blue | Only destinations of the normal picture are waiting for OBS's own stream |
| "LIVE" | green | At least one destination gets the picture and nothing is wrong |
| "LIVE" | yellow | At least one destination gets the picture, **but something is wrong**: read the lines below |
| "Reconnecting" | yellow | A line was lost and no destination is live. It tries again. |
| "Not live" | yellow | No destination gets the picture: read the lines below |
| "State not up to date" | yellow | The panel could not read the state for some seconds, for example while OBS is busy. What is below is old. |

Under the word are the size, the frame rate and the encoder, then a box with a warning when there is one (the same texts as at the [top of the settings window](#messages-at-the-top-of-the-window)). Then each destination that is switched on: its name, one coloured word and a line under it.

Next to the name of a destination that is "Live" is a small round label with the **video format** that is sent, taken from the encoder that really runs:

| Label | Colour |
|---|---|
| "H.265" (HEVC) | green |
| "H.264" | blue |
| anything else | grey, with its name |

This plugin sends only H.264, so that is the label you see.

| Word of a destination | Colour | Meaning |
|---|---|---|
| "Ready" | grey | Switched on; nothing is sent yet |
| "Off" | grey | Not part of what runs now |
| "Waits for OBS's stream" | blue | A normal destination: start OBS's stream |
| "Connecting", "Stopping" | blue | Wait |
| "Live" | green | The picture goes out |
| "Reconnecting", "Trying again" | yellow | The line under it says why. It comes back by itself when the cause is gone. |
| "Stopped" | grey, or yellow with a reason | Stopped |
| "Failed" | red | It has given up. The line under it says why: see [Messages about a destination](#messages-about-a-destination). |

The last line is about the [stills](#messages-about-the-stills).

### The buttons

- **Start** works with **one press and sends at once** to every destination that is switched on. It works only while nothing runs.
- **Stop needs two presses.** The first press turns the button red, "Press again to stop". Press it again within 4 seconds. A double click does not stop.
- **Settings** opens the settings window.

After Start or Stop, the OBS window can wait a moment, as with the Tools menu.

### What it never shows

The panel can be on a screen that other people see. It shows **no stream key, no server address and no path of a file**: where a message has one, the panel says "(hidden)". It does show the names that you gave the destinations.

The panel reads the state once a second while you can see it. Hidden, behind another panel's tab or with OBS minimized, it reads nothing.

### When the panel is missing

The Docks menu has no "NTJ Vertical": look in the log (Help, Log Files).

| Line in the log | What to do |
|---|---|
| "side panel added to the Docks menu" | It is there. Tick it in the Docks menu; it can be a small window behind the OBS window. |
| "side panel not installed" | The file of the panel is missing: `ntj-obs-vertical-panel.dll` next to `ntj-obs-vertical.dll` on Windows. Install the plugin again, or copy the whole folder of the zip. |
| "side panel not loaded, use the Tools menu" | The file cannot be used. Install the plugin again, and check that OBS is 33.0 or later. |

Everything else works without the panel. In OBS's Safe Mode there is no panel, because OBS loads no plugins there.

## Stream keys: keep them safe

A stream key is like a password. Whoever has it can stream to your channel.

- **The plugin stores the keys as readable text.** They are in `ntj-vertical.json` and the copy `ntj-vertical.json.bak`, in the folder of the OBS profile. OBS keeps its own stream key in the same folder in the same way. Everybody who can open this folder can read the keys.
- **Do not give the profile folder to other people**, and do not put it on a shared drive.
- **They stay after you uninstall.** See [Uninstall](#uninstall) for how to delete them. After you delete a key in the window, the `.bak` file can still have it.
- **When you duplicate a profile in OBS, the copy has the keys too.** When you remove a profile in OBS, its keys go with it.
- **They are not in the scene collection.** You can pass that on. They are also not in a profile that you save with OBS's "Export", but OBS's own stream key is.
- **The plugin takes the keys out of its own log lines and messages.** But OBS writes lines too: the server address, and what a server answers. So **look for your keys in the OBS log before you share the log**: open the log file, press Ctrl+F and search for the first letters of each key. If you find one, do not share the file as it is. Do this also before you use "Upload Current Log File" in OBS.
- **When a key got out, make a new one** on the platform. Instagram makes a new one for each live anyway.

## While you are live

### What you can change

- **Destinations.** You can tick, untick or correct one while the others go on. The change is applied after 2 seconds without typing, or at once with "Start (or apply changes while live)". You can enter the Instagram key while YouTube is already live.
- **Stills, zoom and position.** They change at once. When you saved a new picture over the old file with the same name, press "Start (or apply changes while live)" and it is read again.
- **Not at once: size, frame rate, bit rate, encoder and [V] scenes.** The window says "Not applied yet: ...". To apply them, press Stop, then Start. This interrupts all vertical destinations.

A destination with the normal picture that you tick just after OBS's own stream has ended says "Waits for OBS's stream". It starts with OBS's next stream.

Do not press Ctrl+Z in OBS after you changed these settings while live. OBS then brings back the old settings and also the scene that was on at that moment.

Do not change the OBS profile while live, and do not make a new one. That stops the vertical stream. Renaming or duplicating the profile does not; with a `[V]` scene the program can show for a moment. (While OBS itself streams or records, it does not let you change the profile.)

When you change the profile right after a stream, the OBS window can wait, **5 seconds at most**. This happens only when a destination of the normal picture, or any destination with a `[V]` scene, is still trying to connect. If the server has not answered by then, OBS goes on with the new profile but keeps the old video size for the moment. When the stop has ended (up to about a minute), the plugin asks OBS to use the size of the new profile. When you make a **new** profile while live, the OBS window does not wait, and the size of the new profile comes when the stop has ended.

While the vertical stream runs, OBS locks its own video settings and says "Video output is currently active. Please turn off any outputs to change video settings." Stop the vertical stream first. When a server does not answer, OBS keeps the settings locked until the stop has really ended, up to about a minute after Stop. The plugin keeps them locked on purpose: with `[V]` scenes or destinations of the normal picture, a new video size in that moment could crash OBS.

### When a connection breaks

| What happened | What the plugin does |
|---|---|
| A destination has not been live yet and cannot connect | It tries again after 5 to 30 seconds, up to 8 times (Instagram 2 times) |
| The server refuses the key of a destination that has not been live yet | It does not try again. Correct the key. |
| A destination was live and lost its line | It tries again, at first after a few seconds, later every 15 to 30 seconds, for as long as the vertical stream runs |
| A destination was live and the server then refuses it 3 times in a row | It stops trying |
| No vertical destination sends or tries any more | The vertical stream ends after a few seconds. Correct the destination and press Start. |

When you ended a live on the platform, untick that destination. Otherwise the plugin keeps trying.

### When the PC or the internet is too slow

OBS's own stream comes first.

- **Upload too small** (OBS's own stream drops frames for about 5 seconds): the plugin pauses the last live destination. It comes back when OBS's stream has been steady for a minute; the second time it waits at least 2 minutes. This happens at most twice; after that it stays stopped.
- **PC too slow** (for about 10 seconds): the vertical picture goes to half its rate, for example 15 pictures per second instead of 30. After 2 calm minutes it goes back to the full rate, at most twice. After that it stays at half rate until you press Stop, then Start. If OBS's own encoder is still too slow at half rate, all vertical destinations are stopped, and a paused one does not come back either.
- **The video chip fails:** the destinations are started again. If it fails twice and "Automatic" is chosen, the vertical picture is started again with x264 (a short break for all vertical destinations), and the plugin leaves that encoder alone until OBS is closed.

The settings window says when one of these things has happened.

## All settings

Window "NTJ Vertical settings" (Tools menu), from top to bottom.

### Start and stop

| Setting | Default | What it does and when to change it |
|---|---|---|
| (status line) | | What happens now. Press "Refresh the state" for the newest text. |
| Start (or apply changes while live) | button | Starts. While live: applies changed destinations at once, tries failed ones again, and reads changed stills again. |
| Stop | button | Stops all destinations of the plugin. OBS's own stream goes on. |
| Refresh the state | button | Reads the status texts again. |
| Start and stop with OBS's stream | on | Turn it off when you want to start the vertical stream by hand, or when it must go on after OBS's stream ends. |

### Destination 1 to 8

| Setting | Default | What it does and when to change it |
|---|---|---|
| Destination (tick box) | off | Switches this destination on. |
| Name | empty | A name for you, shown in messages and in the NTJ Doctor. Empty gives "YouTube", "Instagram" or "Destination 3". |
| Type | 1: YouTube, 2: Instagram, 3 to 8: Other | YouTube needs only the key. Instagram and Other need server and key. |
| Picture | Vertical | "Normal (the encoders of OBS's stream)" sends a copy of OBS's own stream instead. It works only while OBS streams, and OBS's stream must be H.264 with AAC sound. |
| Server (rtmp:// or rtmps://) | empty | The address of the platform. It is hidden for YouTube. Never put a key in here. |
| Stream key | empty | The secret key of this stream. Each destination needs its own; OBS's own key is refused. |
| (state) | Off | What this destination does now. See [The state of a destination](#the-state-of-a-destination). |

### Stills

| Setting | Default | What it does and when to change it |
|---|---|---|
| Still for the whole picture | empty | One picture behind everything. The program covers its centre. |
| Still above the program, Still below the program | empty | Two separate pictures. They are not used when there is a still for the whole picture, also when that file cannot be read. |
| Remove the still ... | buttons | Takes a chosen still away again. |

Files: PNG, JPEG, BMP or WebP, at most 64 MB and 24 megapixels. A picture with another shape is cut to fit, not stretched. See-through parts become black. For the whole picture, make it as large as the size below, for example 1080x1920.

### Size, frame rate and position

| Setting | Default | What it does and when to change it |
|---|---|---|
| Size | 1080 x 1920 | Choose 720 x 1280 on a weaker PC, or when Instagram refuses the picture. |
| Frame rate | 30 | 60 is smoother and more work for the PC. The plugin takes every picture of OBS or, for example, every second one. So it never sends more than OBS makes, and an OBS at 50 gives 25 when you choose 30. |
| Bitrate in kbps | 0 | From 0 to 50000. 0 means 6000 for 1080x1920 and 3500 for 720x1280. Lower it when the upload is small. |
| Zoom % | 100 | From 100 to 320. 100 shows the whole program. More cuts its sides. A normal 16:9 program fills the full height at about 316. |
| Part of the program that stays | 50 (middle) | 0 is the left side, 100 the right side. It does something only with a zoom above 100. |
| Position of the picture, top to bottom | 50 (middle) | 0 is the top, 100 the bottom. Change it to leave more room above or below. |

Size, frame rate and bit rate are read at the start. Zoom and position work at once.

### Encoder and [V] scenes

Most people leave this part as it is.

| Setting | Default | What it does and when to change it |
|---|---|---|
| Encoder | Automatic | Automatic tries Intel Quick Sync, then AMD AMF, then x264, and the status line says which one runs. An encoder that you choose by hand is the only one that is tried. Choose "Software (x264)" when the video chip is already busy with OBS's own stream, or gives trouble. |
| x264 preset | superfast | "ultrafast" needs less processor and looks worse. "veryfast" looks better and needs more. |
| x264 threads | 1 | From 1 to 8. With 1, the encoding runs at a lower priority than OBS (not with `[V]` scenes). Try 2 or more only on a strong PC when 1080x1920 falls behind; more threads compete with OBS on equal terms. |
| Use scenes ending in [V] | off | See the next part. It costs much more. |

"NVIDIA NVENC (only with [V] scenes)" does not work with the normal way. The NVENC encoder that would fit there crashes OBS, so the plugin does not use it.

**Scenes ending in [V].** The plugin reads this setting at the start. When no scene ends in `[V]`, it works the normal way. With this setting you can design your own upright scene. For a scene `Interview`, make a second scene named `Interview [V]`. When `Interview` is the program, the vertical stream shows `Interview [V]`. Put everything into the upright strip in the middle of the normal OBS canvas; only this strip is shown. Know this first:

- There is no half rate here. When OBS's own encoder is too slow for about 10 seconds, all vertical destinations are stopped.
- "Automatic" tries Intel Quick Sync, NVIDIA NVENC, AMD AMF and x264, in this order.
- OBS draws a second picture all the time. On a PC without a graphics card, do not use it.
- There are no stills. A scene without a `[V]` scene shows the program with black above and below.
- The `[V]` scene stays active while the stream runs, so for example its videos keep playing.
- From Start until the stop has ended, OBS keeps its video settings locked and also reads its normal picture back to memory. (It reads it back anyway while its own stream uses x264.)

### Hotkey and profiles

- **Hotkey:** OBS Settings, Hotkeys, "NTJ Vertical start / stop". It is kept in the scene collection.
- **The settings belong to the OBS profile.** Another profile has its own destinations and keys.
- **The settings are saved at every change.** If that fails (for example because the disk is full), the last good settings stay in the file, and the first line of the window says so. The plugin tries again at the next change, before OBS copies a profile (rename, duplicate), when the OBS profile changes and when OBS closes. If there is still no room then, the changes since the last good save are lost.

## Example setups

### YouTube normal and YouTube vertical

- OBS itself streams the normal picture to YouTube, as before.
- Plugin: Destination 1, YouTube, with the second key. Everything else as it is.
- On a weaker PC: size 720 x 1280.

### YouTube and Instagram, both upright

- Destination 1: YouTube with its key. Destination 2: Instagram with server and key from Live Producer.
- Upload: about 12.3 Mbps for the two at 1080x1920 with 6000 kbps, or about 7.3 Mbps at 720x1280, and OBS's own stream on top.
- Instagram's official values are 720x1280, 2,250 to 6,000 kbps and 30 pictures per second (checked on 2026-12-24). Whether it takes 1080x1920 has to be tried. If it refuses the picture, choose 720 x 1280. This changes both, because they share one encoder.

### A weak PC without a graphics card

- Size 720 x 1280, 30 pictures per second, x264 with 1 thread.
- One destination first. More destinations cost only upload.
- Keep "Use scenes ending in [V]" off.

### A gaming laptop with an AMD processor and AMD graphics

**This is a suggestion for a first test. It was not measured on such a PC**, and the plugin has never run with a real AMF encoder.

| Part | Setting | Why |
|---|---|---|
| OBS's own stream | The AMD hardware encoder (AMF) for H.264, in OBS Settings, Output: "Hardware (AMD, H.264)" in Simple mode, "AMD HW H.264 (AVC)" in Advanced mode | The video chip carries the most important stream and leaves the processor free. |
| Vertical (this plugin) | Encoder "Software (x264)", 30 pictures per second, 1 thread, first 720 x 1280, then try 1080 x 1920 | "Automatic" would also take AMF. With x264 the video chip has only one job, and x264 is the way that was tested. |
| ISO recorder ([ntj-obs-capture](https://github.com/ntjapps/ntj-obs-capture)) | "Software only (x264)", first with one or two cameras | The same reason. |

With this setup OBS has to copy every picture from the graphics chip to the memory for the vertical picture. What that costs was not measured.

1. Plug in the power supply.
2. Start everything together for at least 10 minutes: stream (private), vertical, recorder, all cameras.
3. Look at the status line of the plugin, at the dropped and skipped frames in OBS (View, Stats), and at the NTJ Doctor.
4. If the window says "The PC is too slow", go back to 720 x 1280 or record fewer cameras.
5. If the processor is the limit and all else works, try "AMD AMF" for the vertical picture in another test.

## Together with the other NTJ plugins

Each plugin works alone. Install only what you need.

| Plugin | What it is for |
|---|---|
| [ntj-obs-mcam](https://github.com/ntjapps/ntj-obs-mcam) | Phones and NDI cameras into OBS, OBS out over NDI |
| **ntj-obs-vertical** (this one) | A vertical picture from the program, streamed to YouTube, Instagram and others |
| [ntj-obs-capture](https://github.com/ntjapps/ntj-obs-capture) | Records chosen cameras, sources and scenes each to a file of its own, for editing later (ISO recorder) |

- **With ntj-obs-mcam:** put the phones and NDI cameras in your normal scenes. The vertical picture is made from the program, so they are in it. The NDI output of that plugin sends the normal picture, not the vertical one.
- **With ntj-obs-capture:** it records cameras, sources and scenes, not the finished vertical picture. Both plugins need the processor, so test them together.
- **All together** the load adds up: every camera is decoded, OBS's stream and the vertical picture are encoded, and every recorded camera is encoded again. Look at the NTJ Doctor before the show. It counts all three plugins and OBS's own stream together.

## NTJ Doctor

Tools, **"NTJ Doctor"** opens a window that says in plain English what this PC and this OBS can do, and what the settings of the NTJ plugins cost. There is one entry in the menu, also when several NTJ plugins are installed. While the window is closed, the doctor runs nothing.

It starts with a verdict and one piece of advice:

| Verdict | Meaning |
|---|---|
| Fine | It fits. |
| Fine as far as it is known | It seems to fit, but something could not be counted. The window says what. |
| Tight | It may just fit, for example when the processor would be 70% busy or more. A warning of a plugin gives this verdict too. Follow the advice. |
| Too much for this PC | It does not fit, for example when the processor would be 90% busy or more, or the stream would not start. Make something smaller before the show. |

For this plugin it shows:

- the work to make the vertical picture, and the one encoder (size, rate, bit rate, and the encoder that would really be used),
- the upload of each destination and of all together (without destinations that failed, were stopped or are not complete),
- what is live now, and warnings in plain words. See [The doctor's messages](#the-doctors-messages).

The buttons:

- **"Check again"** reads everything again. Press it once more after about 10 seconds: late frames can only be judged after some time.
- **"Measure this PC"** tries the real video encoders with moving test pictures, for at most about 20 seconds. After that, rough estimates for encoders are replaced with measured numbers. It never tries NVENC, because that could crash OBS. You can cancel it. It does not start while OBS streams or records or while an NTJ plugin is working, and it stops when one of them starts. Receiving cameras does not count as working (for example a live phone of NTJ MCam), so you can measure while cameras are kept ready. The doctor then says that the figures are less sure, and stops if a camera comes or goes. For the best figures measure once without cameras. **Do not press it during a show.**
- **"Save report"** writes a text file. Choose its place in "Report file". When that is empty, the file is `ntj-doctor-report.txt` in `%APPDATA%\obs-studio\plugin_config\ntj-doctor` (a portable OBS: in `config\obs-studio\plugin_config\ntj-doctor` in its own folder). It has no keys and no addresses in it, but it shows the names of your destinations, so look through it before you send it.

Figures without a measurement are marked "a rough estimate". For developers: [docs/doctor.md](docs/doctor.md).

## Resource use and delay

<!-- MEASURED -->

The figures below come from tests during development. They are a guide, not a promise for your PC.

**The test PC:** Intel Core i3-6100T (2 cores, 4 threads), **no graphics card**, Linux, in a container that may use 2 processor threads. OBS draws its picture on the processor there, and that alone takes 0.7 to 0.9 of a core. Other jobs ran on it at the same time. Not measured: Windows, a graphics card, a hardware encoder, 4 or more cores.

### Processor

| What | Cost on the test PC |
|---|---|
| Loaded, nothing is sent | nothing runs (by design) |
| Making the picture, 720x1280 | 1.5 to 2.0 ms for each picture (an earlier, quieter measurement) |
| Making the picture, 1080x1920 | 3.6 to 5.0 ms for each picture (x264 and OBS were using the same two cores) |
| Copying a picture on OBS's own video thread | 0.26 to 0.42 ms for each picture (OBS at 1280x720) |
| Encoding 720x1280 at 30, x264 superfast, 1 thread, next to OBS's own stream (960x540 at 30) | 0.31 of a core |
| One more vertical destination | upload only, no second encoder (by design) |

### Does it fit next to OBS's own stream?

OBS streamed 960x540 at 30 pictures per second with x264 (veryfast, 6000 kbps). The test PC cannot draw more than that.

| Vertical picture | Result on the test PC |
|---|---|
| 720x1280 at 30, 1 thread | It ran with 28 to 30 pictures per second. OBS's own picture suffered a little: 41 to 65 of 240 pictures were late, against 0 without the vertical picture. |
| 1080x1920 at 30, 1 thread | **It does not fit.** It went to half its rate every time, and 185 to 192 of 240 pictures of OBS were late. |

A PC with a graphics chip and more cores has more room, but this was not measured.

### Delay

This is the plugin's own part: from OBS handing over a picture to the finished encoded picture.

| Setting | Typical (median) | Worst |
|---|---|---|
| 720x1280 at 30, 1 thread (default), next to OBS's own stream | 15 to 22 ms | 76 to 85 ms |
| 720x1280 at 30, no other stream, quiet PC, 2 threads | 6.1 ms | 15.4 ms |
| 1080x1920 at 30, next to OBS's own stream | 4 to 8 seconds: this PC is too slow for it | |

The internet and the platform come on top. That part was not measured and no plugin can change it. To see your full delay, film a running stopwatch, put a phone with the live stream next to it, and take a photo of both.

The complete tables with all conditions are in [Measurements in detail](#measurements-in-detail).

## Problems and solutions

First open Tools, "NTJ Vertical settings", press "Refresh the state", and read the line at the top and the line of the destination. For more, open OBS's log: Help, Log Files. The lines of this plugin start with `[ntj-obs-vertical]`, a few with `[ntj-vertical]`, and those of the doctor with `[ntj-doctor]`. **Look for your key in the log before you share it.**

### The state of a destination

| Message | What it means and what to do |
|---|---|
| "Off" | It is not switched on, or nothing runs. |
| "Waits for OBS's stream" | A destination with the normal picture starts when OBS's own stream runs. Start OBS's stream. You also see this when you tick it just after OBS's stream has ended. |
| "Connecting" | Wait. A destination that joins later waits up to 2 seconds more for a full picture. |
| "Live" | All is well: the picture goes out. |
| "Connection lost, trying again (try ...)" | Check the internet. It comes back by itself. |
| "Could not connect, trying again (...)" | Check the internet and the server address. The text in brackets says more; it can come from OBS, in the language of OBS. |
| "Failed: ..." | It has given up. See the next table, correct it, then press Start. |
| "Stopping" | Wait. With a server that does not answer it can take up to about a minute. |
| "Stopped" or "Stopped: ..." | It is stopped. The text says why. |

### Messages about a destination

| Message | What to do |
|---|---|
| "The stream key is empty" | Paste the key. |
| "The server is empty" | Paste the server address of the platform. |
| "The server must start with rtmp:// or rtmps://" | Copy the address again, in small letters at the start. |
| "The server address has an @ (a user name, a password or a key): put the key into the key field" | Put only the address into the server field. |
| "The server address has a # part: ...", "The server address has a ? part: ..." or "The server address has more than the server: put the key into the key field" | The same: only the address goes into the server field. |
| "The server address contains the key: put the key into the key field" | Take the key out of the server field. |
| "The server address is too long" or "The key is too long" | Something else was pasted. Copy it again. |
| "The server address has a space or a control character" or "The key has a space or a control character" | Copy it again, without text around it. |
| "This is an address: enter only the stream key" | Server and key are in the wrong fields. |
| "The server address is not valid", "The server has no host name", "The host name has a character that is not allowed", "The port is not a number" or "The port must be between 1 and 65535" | Copy the address again. |
| "This is the key of OBS's own stream. A second stream needs its own key" | Make a second key on the platform. |
| "Destination ... has the same key" | Each destination needs its own key. |
| "The server did not accept the key or the stream" | Copy the key again. Check that the live is prepared on the platform. |
| "Refused. Copy a new key from Live Producer" | Instagram's key is new for each live. If a new key is refused too, choose 720x1280. |
| "No connection. Check the internet and the server address. If the live has ended in Live Producer, copy the new server and key" | Do what it says. |
| "The server does not support this stream" or "The address is not valid" | Copy the server address again. If the message stays, ask the platform which video it accepts; the plugin sends only H.264 with AAC sound. |
| "Could not connect" or "Connection lost" | Check the internet, the server address and the firewall. |
| "OBS's stream does not use H.264 and AAC with one picture: it cannot be copied" | For a normal destination, set OBS's own stream to an H.264 encoder and AAC sound. |
| "Stop and start again to send a vertical picture" | Only normal destinations were on at the start. Press Stop, then Start. |
| "Paused: OBS's own stream was dropping frames. It starts again when OBS's stream has been steady for a minute" | The upload is too small. Lower a bit rate, or send to fewer places. |
| "OBS's own stream kept dropping frames. Stop and start again with 720x1280 or a lower bit rate" or "... Check the upload" | The same. It does not come back by itself. |
| "The PC is too slow for the vertical picture. Stop and start again with 720x1280 or a lower rate" | Do what it says, or close other programs. |
| "The output could not start" | Look into OBS's log for the reason. Restart OBS. |
| "The encoder stopped" or "The encoder keeps failing" | Choose "Software (x264)" as the encoder, then Stop and Start. |

### Messages at the top of the window

| Message | What to do |
|---|---|
| "THE SETTINGS CANNOT BE SAVED (is the disk full?). ..." | The file still has the last good settings; what you changed after that is lost when the OBS profile changes or OBS closes and there is still no room. Make room on the disk, change any setting (that saves again), then press "Refresh the state". The line is gone when the settings are saved. You see it when the window opens and after you press "Refresh the state", Start or Stop, not while you type. |
| "Stopping. OBS keeps the video size of the profile before until this has ended" | You made a new profile while the vertical stream was running or stopping. When the stop has ended, the plugin asks OBS to use the new size. |
| "Stopping. A server does not answer. OBS keeps the video size of the profile before until this has ended" | You changed the profile while a destination was still trying to connect. Wait up to about a minute; then the plugin asks OBS to use the new size. If the size is still the old one (OBS was streaming, recording or running the virtual camera), change to another profile and back, or start OBS again. |
| "Not sending. Nothing is running." | Nothing is wrong. Press Start, or start OBS's stream. |
| "No destination is switched on" | Tick a destination. |
| "Starting" or "Stopping" | Wait, then press "Refresh the state". |
| "YouTube: The stream key is empty" (a name, then a reason) | No destination could start. This is the first one that is wrong. See the table above. |
| "Running: only destinations of the normal picture" | No vertical destination is on. |
| "Not applied yet: ... Press Stop, then Start. This interrupts all vertical destinations" | Do it before the show or after it. |
| "The PC is too slow: the vertical picture was cut to half its rate (... pictures per second). ..." | Close other programs. Next time, use 720x1280. The text also says whether the full rate comes back by itself. |
| "The ... encoder failed twice and is not used until OBS is closed" | It runs with x264 now. Update the graphics driver after the show. |
| "NVIDIA NVENC works only with [V] scenes. Choose Quick Sync, AMD AMF or x264" | Choose "Automatic" or "Software (x264)". |
| "... is not available on this PC" or "The ... encoder did not start" | You chose an encoder by hand that does not work here. Choose "Automatic". |
| "Nothing is sending any more. Check the destinations below." | All vertical destinations have ended. Read their lines, correct them, press Start. |
| "Still stopping. Try again in a moment." | Wait. A server does not answer; it can take up to about a minute. |
| "HDR colour spaces are not supported" | In OBS Settings, Advanced, choose Color Space Rec. 709. |
| "OBS has no video", "The canvas has no video", "The vertical picture could not start" or "OBS could not ..." | Restart OBS and try again. The log says more. |
| "OBS has no RTMP output. Is obs-outputs loaded?" or "OBS has no AAC encoder" | A part of OBS is missing. Install OBS again. |

### Messages about the stills

The line starts with "Stills:". "Stills: nothing to report" means that all is well. "Picture" is the still for the whole picture, "Top picture" the one above, "Bottom picture" the one below.

| Message | What to do |
|---|---|
| "the file cannot be opened" or "the file is empty" | The file was moved, renamed or damaged. Choose it again. |
| "not a usable PNG, JPEG, GIF, BMP or WebP picture" or "the picture cannot be decoded" (also "... has a pixel format that is not supported", "... has an unexpected size", "it cannot be converted") | Save it again as PNG or JPEG. |
| "the file is bigger than 64 MB" or "the picture is too large (at most 24 megapixels)" | Save it smaller, for example 1080x1920. |
| "the picture is too small" | Use a larger picture. |
| "(the earlier picture stays)" | The new file could not be read, and the old picture is still shown. Save it again and press Start. |

### What you see

| What you see | What to do |
|---|---|
| The picture on Instagram is frozen after the end | End the live in Live Producer first, then stop the destination. |
| Changes in the window are gone | The window was closed with Cancel. Use OK. |
| The destinations are empty | You are in another OBS profile. Each profile has its own. |
| The vertical stream does not start with OBS's stream | Is a destination ticked? Is "Start and stop with OBS's stream" on? Read the states in the window; no message box opens. |
| The vertical stream stops when OBS's stream stops | Turn off "Start and stop with OBS's stream". |
| The vertical picture jerks | The PC or the upload is too slow. Use 720x1280 and look at the NTJ Doctor. |
| The picture is soft | A zoom above 100 makes it larger and softer. Lower the zoom. |
| Black above and below | No still is chosen, the file cannot be read, or `[V]` scenes are on. |
| OBS's video settings are locked | The vertical stream runs. Press Stop first. If you did, a server does not answer: wait up to about a minute, close OBS's settings window and open it again. |
| OBS takes long to close | A server does not answer. It ends by itself after up to about a minute. |
| OBS does not react for some seconds after a change of the profile | A server does not answer. It goes on after 5 seconds at most. |
| The video size is still that of the profile before | The same. See "Stopping. A server does not answer" above. |
| The Docks menu has no "NTJ Vertical" | See [When the panel is missing](#when-the-panel-is-missing). |

### Installing

| Message | What to do |
|---|---|
| "OBS Studio was not found on this PC. The plugin needs OBS Studio 33.0 or later. Install the plugin anyway?" | Install OBS first. For a portable OBS, press Cancel and use the zip. |
| "This PC has OBS Studio ... The plugin needs 33.0 or later. ..." | Update OBS, then run the installer again. |
| "OBS Studio is still using the plugin. Close OBS Studio, then press Retry." | Close OBS and press Retry. |

### Lines in the log

| Line | Meaning |
|---|---|
| "vertical picture 1080x1920 at 30 fps with obs_x264, composed in memory" | It has started, with this size and encoder. |
| "not started: ..." | The reason follows. It is the same text as in the window. |
| "encoder ... did not start: ..." | This encoder does not work here. "Automatic" goes on with the next one. |
| "OBS's own stream is short of upload: stopping destination ..." | A destination was paused to protect OBS's stream. |
| "the PC is too slow (...): the vertical picture now has half the pictures per second" | Half rate, see above. |
| "destination ... is connected but sends nothing after ... s (...): starting it again" | The plugin repairs it by itself. If it comes often, the PC is too slow. |
| "cannot save the settings (is the disk full?): ..." | See "THE SETTINGS CANNOT BE SAVED" above. "the settings are saved again" means that it works again. "the last changes of the settings could not be saved and are lost; ..." means that there was still no room when the profile changed or OBS closed. |
| "a server has not answered for 5 s: OBS keeps its video settings until the stop has ended" | You changed the profile while a destination was still trying to connect. "asking OBS to apply the video settings of the profile now" follows when the stop has ended. |
| "stopping: ..." | Why it stopped, for example "asked by the operator" (the button), "hotkey" (the hotkey or the Tools menu), "OBS's stream stops", "the profile changes", "a new profile was made" or "no vertical destination is sending any more". |

### The doctor's messages

| Message | What to do |
|---|---|
| "The PC is too slow for the vertical picture: every second picture is left out, ..." | Choose 720x1280 or a faster preset, or close other programs. |
| "Making the vertical picture takes ... ms of the ... ms that one picture has. The processor is the limit." | Choose 720x1280. |
| "... vertical pictures were replaced because the composing was late. The vertical stream may jerk." | If the picture jerks, choose 720x1280. |
| "... not sending: the connection failed. See the NTJ Vertical settings window for the reason." | Open that window. |
| "... switched on but not complete (server or key); ..." | Fill in server and key, or untick the destination. |
| "The encoder chosen in the settings (...) is not in this OBS, so the vertical picture will not start. Choose Automatic." | Do what it says. |
| "NVIDIA NVENC works only with [V] scenes, so the vertical picture will not start. ..." | Choose Automatic. |
| "NTJ Vertical is set to ..., which does not work on this PC, so it will not start" | You chose this encoder by hand. Choose Automatic. |
| "Automatic does not use ... again until OBS is closed: it failed twice." | Only information. It goes on with another encoder. |
| "The bit rate of OBS's own stream is not known, so the upload of the normal destinations is not counted. ..." | Only information. Add the bit rate of OBS's stream yourself. |

## Known limits

- **Closing OBS or starting again can take up to about a minute** when a destination's server does not answer. The OBS window waits while it closes. A new start says "Still stopping". The other destinations do not wait for that server: Stop ends them within seconds.
- **Changing the profile right after a stream can make the OBS window wait 5 seconds at most**, and the new video size can come up to about a minute later. See [What you can change](#what-you-can-change).
- No message box opens when a start together with OBS's stream fails in part. Look into the settings window.
- The vertical and the normal picture share the same sound. There is no own sound mix for the vertical stream. When it starts without OBS's own stream, it sends audio track 1 of OBS.
- All vertical destinations get the same size, frame rate and bit rate.
- When all vertical destinations have ended for good, the plugin stops, and its normal destinations end too.
- After a lost line, a destination can hold back the protection of the upload for up to 3 minutes, because the plugin cannot tell a broken line from a full one.
- A `?` part in the server address of an "Other" destination is allowed, and OBS writes it to its log as you typed it.
- Twitch's vertical picture needs its own "Dual Format". TikTok, Facebook and Twitch were not tried.
- With `[V]` scenes: no stills, a second full drawing all the time, and the file information of the stream says 60 pictures per second when OBS runs at 60, although 30 arrive.
- Nothing is signed with a certificate, so Windows and macOS warn about it.
- On macOS the encoder is always x264, which runs on the processor. Apple's own video encoder is not used, because nobody has tried it here.
- The side panel is made for the Qt of OBS 33. A later OBS may need a new build of the plugin for the panel; without it, everything else still works.

---

The rest of this page is for developers.

## How it works

The design, the reasons and the cost budget are in [docs/design.md](docs/design.md). In short:

```
OBS main output
  -> raw video callback with a divisor           OBS's video thread, only copies the picture
  -> 3 buffers: one composed, one waiting, one filled
  -> compose thread: scales the program (bicubic), puts it on the stills
  -> one encoder (Quick Sync, AMF or x264)
  -> one rtmp_output for each destination
```

- The picture is made in RAM from the frames that OBS has already. If OBS's stream uses a hardware encoder, OBS normally does not read its picture back to RAM; the plugin's callback switches that on, for every picture at OBS's full rate. Its cost was not measured (no graphics card).
- At most one picture waits for the compose thread. A newer one replaces it, and the replaced picture is paid back as a repeat, so the sound stays in step. The own video queue holds 2 pictures: with 1 the video output could not take 26 pictures in 11 s, with 2 none.
- **Encoder settings:** High profile, CBR, a key frame every 2 s, no B-frames. x264: `superfast`, `tune=zerolatency`, `threads=1`. Quick Sync: target usage 7, latency `ultra-low`. AMF: preset `speed`. NVENC (texture encoder, `[V]` scenes only): preset `p2`, no look-ahead.
- **Why one x264 thread:** x264's own worker threads run at normal priority. Only with one thread does the whole encode run on the lowered thread. This is for the picture made in memory; with `[V]` scenes OBS's own threads encode, and they are not lowered. With 2 or more threads `zerolatency` also turns on sliced threads, which cost a little quality; with 1 thread there are none. Quick Sync does not run below normal priority, because its OBS plugin has one lock for all encoders.
- **Why no NVENC in memory:** `obs_nvenc_h264_soft` crashes OBS when the video is not one of OBS's own mixes. A unit test pins this.
- **Sound:** the AAC encoder of OBS's own stream when that runs at the start with H.264 and AAC, else an own one with 128 kbps on track 1.
- **`[V]` scenes** are drawn on a private canvas with a matrix that puts the 9:16 strip of the normal canvas on the whole vertical picture. OBS draws and reads back a canvas on every frame; the frame rate divisor cannot reduce that. As long as the canvas exists, an empty callback on OBS's main video keeps OBS from closing the video under a destination that is still connecting, so OBS reads its main picture back too.
- **Normal destinations** use the encoders of OBS's own stream and copy its stream delay.
- **YouTube's server** is fixed: `rtmps://a.rtmps.youtube.com:443/live2`, the one in OBS's own list.
- **The settings window** is OBS's own properties window of a private source that draws nothing. So there is no live preview, and this needs no Qt.
- **The side panel** is a second DLL, `ntj-obs-vertical-panel.dll`, and the only part that uses Qt. It uses the Qt of the user's OBS and is built with Microsoft's compiler, as OBS's Qt is; the plugin itself is built with mingw-w64. The two talk through a small C interface (`src/dock/ntj_panel_api.h`). The plugin loads the panel when OBS has it beside the plugin, and works without it.
- **The doctor's section** is built without libobs in `src/doctor_section.cpp`; `src/doctor_provider.cpp` reads OBS and the settings for it. It gets names of destinations only, never a key or an address. `session_doctor_view()` in `src/session.cpp` tells it what the running session does.

### Files

```
LICENSE                 GPL version 2 (the plugin is GPL-2.0-or-later)
THIRD_PARTY_NOTICES.md
.github/workflows/release.yml  manual build of the installer
.circleci/config.yml           the second option: Windows, and the test on macOS
codemagic.yaml                 the second option: the macOS package
CMakeLists.txt
docs/design.md          design and cost budget
docs/doctor.md          contract of the doctor sections
src/plugin-main.cpp     module entry, Tools menu
src/settings.cpp        the settings and their window
src/session.cpp         what runs while the plugin sends: encoder, destinations, guards, stopping
src/logic.*             decisions, checks and texts, no libobs
src/layout.*            geometry and reading of picture headers, no libobs
src/compose.*           makes the vertical picture in memory
src/doctor_section.*    the section of this plugin for the NTJ Doctor, no libobs
src/doctor_provider.cpp reads OBS for that section
src/doctor/             the NTJ Doctor, copied unchanged into every NTJ plugin
src/dock/               the side panel: C interface, loader, panel/ (Qt, built with MSVC), tests/,
                        try/ (the trial in the real OBS on Windows); the same in ntj-obs-capture
data/locale/en-US.ini
tests/                  unit, composer and headless tests, the cost bench, a stand-in for OBS's frontend,
                        panel-try/ (the steps of the trial in the real OBS)
tools/ntj_debug_mcp.py  read-only MCP server for debugging (developers; not in the packages), with
                        tests/test_debug_mcp.py and .mcp.json
installer/windows.nsi   Windows installer (NSIS)
packaging/              packages for Linux and macOS, and their trial in the real OBS
src/platform/           threads and facts about the PC, where Windows, Linux and macOS differ
docker/                 scripts that run inside the build containers
build.sh                tests and builds, in Docker
```

## Measurements in detail

The PC is the i3-6100T described under [Resource use and delay](#resource-use-and-delay): 2 cores, 4 threads, no graphics card, OpenGL in software (llvmpipe), Linux, a Docker container that may use 2 processor threads. It cannot draw 1920x1080 at 60 frames per second in software, so the total processor use of a run says little. The plugin's own part is what counts.

### Making the picture

| Part | Cost (plugin's own) |
|---|---|
| Idle, loaded | 0 (no thread, no timer) |
| Callback on OBS's video thread, per picture | 0.26 to 0.42 ms (main output 1280x720; not yet measured on a quiet PC at 1920x1080) |
| Composing at 1080x1920, own thread, per picture | 3.6 to 5.0 ms (the two cores are shared with x264 and OBS) |
| Composing at 720x1280 | 1.5 to 2.0 ms (an earlier, quieter measurement) |
| Scaler, from the composer test, per picture | POINT 1.40 ms, FAST_BILINEAR 1.53 ms, BICUBIC 2.88 ms. BICUBIC is used, because the program is the picture. |

### Delay with and without `zerolatency` (earlier measurement)

From the raw callback to the packet of the encoder. 1080x1920 at 30, x264 `superfast`, 2 threads, one destination, about 270 packets, on a PC that other jobs were also using. The main output, and whether OBS's own stream ran next to it, were not written down, so these figures are only good for comparing the rows.

| Setting | Median | Worst |
|---|---|---|
| x264 `tune=zerolatency` (used) | 9.9 ms | 50.4 ms |
| the same, 720x1280 at 30, quiet PC (functional test, no stream of OBS next to it) | 6.1 ms | 15.4 ms |
| x264 without it (frame threads hold pictures back) | 75.3 ms | 142.0 ms |

`zerolatency` used no more processor time in the same runs (1.42 against 1.47 cores for the whole process, OBS included). The picture is still CBR.

### x264 with 1 and with 2 threads (measured 2026-12-24)

Measured with the headless test in cost mode (`NTJ_CPU_ROWS=threads NTJ_CPU_REPEAT=3 NTJ_CPU_MAIN=960x540x30 ./build.sh cost`): real moving pictures (a test camera with detail and a frame number), x264 `superfast` `zerolatency`, CBR, one destination on the same machine, **next to OBS's own stream** (x264 `veryfast`, 6000 kbps, the main output). Each row ran 15 s after 3 s of settling, in 3 rounds, with the order turned round on every round.

- Pictures: packets of the encoder per second against 30 (15 in half-rate mode).
- Delay: from the raw callback to the packet.
- Main output late: pictures of the main output that the renderer was late for, out of 240 in 8 s.
- Encode and all: processor cores used by x264's threads, and in all.
- Other load: busy cores of the machine that are not this process.

**Conditions, and what is not valid.** OBS draws in software and that alone takes 0.7 to 0.9 core. Other jobs ran on the machine (load average 3 to 20). The main output was 960x540 at 30, because this PC cannot draw 1080p60, 1080p30, 720p60 or 720p30 in software. With a 1080p60 program and no vertical picture at all, 399 of 480 pictures of the main output were already late and OBS's own stream skipped 18. Every row with the vertical picture on top (3 rounds, 12 runs) stayed in that state (main output late 410 to 510 of 480, 100 to 335 skipped, vertical delay 75 ms to 1.3 s, no picture reached a receiver). **So the 1080p60 figures are not valid** and are not in the table.

The least disturbed of the 3 rounds of each row:

| Vertical picture, x264 | Pictures per second | Delay median / worst | Main output late (of 240) | Encode (cores), all (cores) | Other load |
|---|---|---|---|---|---|
| (nothing; OBS's stream alone, 960x540 at 30) | | | 0 | 0.00, 1.63 | 0.19 |
| 720x1280, 1 thread | 28.1 | 15.3 / 75.8 ms | 45 | 0.31, 1.96 | 0.44 |
| 720x1280, 2 threads | 30.1 | 12.4 / 48.3 ms | 37 | 0.32, 1.97 | 0.20 |
| 1080x1920, 1 thread | 14.0 (half-rate mode on) | 5179 / 7594 ms | 185 | 0.55, 1.99 | 0.38 |
| 1080x1920, 2 threads | 13.6 (half-rate mode on) | 4502 / 7902 ms | 205 | 0.58, 1.99 | 0.40 |

All rounds, for the spread:

| Vertical picture, x264 | Pictures per second | Delay median | Delay worst | Main output late (of 240) |
|---|---|---|---|---|
| 720x1280, 1 thread | 28.1 to 29.8 | 15 to 22 ms | 76 to 85 ms | 41 to 65 |
| 720x1280, 2 threads | 28.3 to 30.1 | 12 to 15 ms | 48 to 373 ms | 37 to 70 |
| 1080x1920, 1 thread | 13.1 to 14.9 | | | 185 to 192 |
| 1080x1920, 2 threads | 12.2 to 19.8 | | | 195 to 205 |

Round 1 of 720x1280 with 1 thread had 1.21 cores of other work, so it is not valid, and round 3 of it has no reading of the other load, so its row above is round 2. All other rounds had 0.2 to 0.6 cores of other work. With 2 threads the processor of the encode is the sum of the encode thread and x264's workers.

What it says:

- These figures are for a weak PC with a light main stream. A PC with a graphics chip draws there and has more processor left for the encode.
- **720x1280: 1 and 2 threads are the same** within the spread: pictures per second, delay, processor and damage to the main output. The missing pictures were replaced under a full processor and paid back as repeats.
- **1080x1920 does not fit** on this PC next to OBS's own stream, with 1 or 2 threads: half-rate mode every time, a delay of 4 to 8 seconds, and about 80 % of the main output's pictures late. With 1 thread the main output is a little better off and the encode takes less (0.5 against 0.6 to 0.8 core), because the lowered thread gives way.
- **The default stays at 1 thread.** 2 threads are not better anywhere here. A PC with more cores and a graphics chip may want 2 or more at 1080x1920; that is not measured.

An earlier quiet run (main output 1280x720, 1080x1920 vertical alone, no stream of OBS, 2 threads) sent 29.9 pictures per second at 1.4 to 1.5 cores in total. That is another condition and is not comparable.

Still open: the total processor use with the `[V]` canvas, a second and a third destination, and x264 with 3 and 4 threads. The rows exist in `./build.sh cost` and need a PC that can draw the main output. Not measured at all: a real graphics card, Windows, Quick Sync, AMF, 4 or more cores.

## Building and testing

Everything runs in Docker. Nothing is installed on the host. It needs Bash, Docker, Python 3 (it packs the zip), network access and about 2.5 GB of free memory.

```
./build.sh            # Linux tests, Windows DLL, installer, Wine test
./build.sh linux      # only the Linux part
./build.sh windows    # only the Windows DLL and installer
./build.sh cost       # the table of processor cost; needs a PC that can draw 1920x1080 at 60 fps in software,
                      # so it is not part of the normal build
```

Every container is limited to 1500 MB of memory and 2 CPUs. `build.sh` refuses to start when less than 2.5 GB is free or when a `flutter-cli` container is running. For `cost`, `NTJ_CPU_ROWS=threads`, `NTJ_CPU_MAIN=<width>x<height>x<fps>` and `NTJ_CPU_REPEAT` choose the rows, the main output and the rounds.

The version number is in `CMakeLists.txt` (`project(... VERSION ...)`). The installer gets its name and version from it.

### What `build.sh linux` does

In an Ubuntu 26.04 container (OBS 32.1 packages):

1. Builds with `-Wall -Wextra -Werror`.
2. Builds the side panel with the Qt 6 of Ubuntu and tests it without a screen, with pictures in `dist/panel-pictures-linux`.
3. Runs the unit tests (address and key checks, encoder order and settings, guards, retries, texts, geometry) and those of the doctor's section.
4. Runs the composer test: the vertical picture, the stills and bad picture files.
5. Runs the headless test: the plugin in a real libobs under Xvfb, with a stand-in for OBS's frontend and RTMP receivers on the same machine. Among other things: several destinations on one encoder, one that joins late or is corrected while live, stills, zoom, half-rate mode, the guards, refused keys, normal destinations, an encoder that fails (with a stub), `[V]` scenes, changes of the profile (also while a server does not answer), a change of the video settings (the test sends OBS's signal by hand; the real OBS keeps these settings locked while the plugin sends), a new and a renamed profile while live, Stop while a normal destination of an ended stream still hangs, a normal destination that is ticked while the others are being stopped, settings that cannot be written (a full disk), the hotkey, closing OBS while live, and that no key is in the plugin's log lines. It runs again with a stand-in for the side panel: what the panel is told, that reading it never waits, the buttons, a panel that does not fit and a dock name that is taken.

### What `build.sh windows` does

1. Downloads the OBS 33.0.3 source release and Windows x64 zip and checks both against a pinned SHA-256. Import libraries are made from the DLLs in the zip.
2. Checks that `obs-frontend-api.dll` has every `obs_frontend_*` function that the plugin calls.
3. Cross-compiles the DLL with mingw-w64. The compiler's runtime is linked statically.
4. Checks that the DLL imports only `obs.dll`, `obs-frontend-api.dll` and Windows system DLLs, and that the module functions are exported. It takes the side panel from `dist/panel/` and checks what it exports and imports.
5. Builds the installer with NSIS (warnings are errors).
6. In Wine, without network: loads the DLL next to OBS's own DLLs when Wine can run them, and tries the installer (refuses an OBS that is too old, installs, updates, stops while the DLL is in use, removes only its own files).

The side panel needs Microsoft's compiler, so it is built on Windows: `pwsh src/dock/panel/build-panel.ps1` (Visual Studio 2022 with toolset 14.44, CMake; it downloads the Qt that OBS is built with and checks its SHA-256). It runs the panel's tests and writes `dist/panel/ntj-obs-vertical-panel.dll`. Without this file `./build.sh windows` stops; `NTJ_WITHOUT_PANEL=1 ./build.sh windows` makes an installer without the panel.

Result in `dist/` (not in git):

```
dist/linux/ntj-obs-vertical/bin/64bit/ntj-obs-vertical.so
dist/ntj-obs-vertical-<version>-windows-x64-installer.exe
dist/ntj-obs-vertical-windows-x64.zip
dist/windows/ntj-obs-vertical/ntj-obs-vertical.dll
dist/windows/ntj-obs-vertical/ntj-obs-vertical-panel.dll
```

### The packages for Linux and macOS

`packaging/` holds what makes and tries them. The scripts are the same in all NTJ plugins; `packaging/plugin.env` has the texts of this one.

- **Linux.** The last step of `./build.sh linux` makes the `.deb` and the `.tar.gz` (`packaging/linux/package.sh`). They are built on Ubuntu 26.04 with its OBS 32.1 and Qt 6.10, so that they load in that OBS and in OBS 33. The `.deb` puts the files where Ubuntu's OBS looks, and links to them under `/usr/local`, where the OBS project's own `.deb` looks. `./packaging/linux/try-in-obs.sh` installs both packages in a container with each of the two OBS versions and starts OBS.
- **macOS.** `./packaging/macos/build.sh` needs a Mac with Xcode's command line tools, CMake and Ninja. It builds against the headers of the OBS 33.0.3 source release, the libraries of its two macOS apps, and the Qt and obs-deps that OBS was built with, all checked against pinned SHA-256 numbers. Plugin and panel are universal and signed ad hoc, which is a signature without a name. `./packaging/macos/try-in-obs.sh` installs the `.pkg` and starts OBS; it is for a machine that is thrown away, because it writes OBS settings.

### Build on GitHub

Actions, "release", "Run workflow" (command line: `gh workflow run release.yml --ref <branch or tag>`). The workflow is manual only and has no automatic trigger. It runs the tests and builds the files for Windows, Linux and macOS. When all of them are built, it keeps them with the SHA-256 file as an artifact named `ntj-obs-vertical-<version>-<commit>`. Then it starts the real OBS 33.0.3 with these files on Windows and on macOS (Apple Silicon and Intel); on Linux that is part of the build job. Pictures of the panel and OBS's logs are in the artifacts `obs-proof-*`. GitHub deletes the artifacts after 1 day. This is the main run: the repository is public, and GitHub's own runners are free for it. CircleCI and Codemagic (below) are the second option.

Started on a tag `vX.Y.Z` that equals the version in `CMakeLists.txt`, it also creates a draft release with the same files. A draft stays invisible until a maintainer publishes it.

### CircleCI: Windows, and the test on macOS

`.circleci/config.yml` tests and builds for Windows and tests on macOS. It is manual only, because CircleCI minutes cost money: a push runs no job. To start it, open the project in the CircleCI web app, choose "Trigger Pipeline", pick the branch and set the parameter `target` to `windows`, `macos` or `all`. A tag `vX.Y.Z` that equals the version in `CMakeLists.txt` is started through the CircleCI API only.

- `windows`: the side panel on Windows, then the installer and zip on Linux (`./build.sh windows`, tried in Wine), then the zip in the real OBS on Windows (`src/dock/try/try-in-obs.ps1`).
- `macos`: a test only: `packaging/macos/build.sh` (build, unit tests, checks of the files), then the plugin in the real OBS on the same machine. The `.pkg` that this trial installs is not kept. Apple Silicon only: CircleCI has no Intel Mac, so there is no trial on one.

The Windows files with their SHA-256 file, and OBS's logs and the pictures of the panel of both systems, are artifacts of the jobs; treat them and the job logs as public. No release is made and the Linux packages are not built there. Cost in credits, estimated and not measured: `windows` about 700, `macos` about 2,500, `all` both together. The Free plan has 30,000 credits a month.

### Codemagic: the macOS package

`codemagic.yaml` builds the macOS package: `packaging/macos/build.sh` (build, unit tests, checks of the files) on an Apple Silicon Mac with Xcode 27.2. It keeps the unsigned `.pkg` and its SHA-256 file as artifacts, and for this plugin the pictures of the panel's tests. To start it, open the project in the Codemagic web app, choose "Start new build", pick the branch or tag and the workflow "macOS package". It is manual only, because build minutes cost money. It publishes nothing and uses no secrets. This `.pkg` is not tried in the real OBS: the CircleCI `macos` target tries a separate build of the same commit. It has not been run yet.

### Debugging with an MCP client

`tools/ntj_debug_mcp.py` is a read-only MCP server for a developer who looks into a problem with an assistant. It is not part of any package, needs Python 3 and nothing else, opens no port, starts no program and writes no file. It reads OBS's logs, the report saved with **Tools, NTJ Doctor, Save report** and the names of crash files; it cannot run the Doctor or ask a running OBS.

| Tool | What it returns |
|---|---|
| `obs_list_files` | logs, saved reports or crash files (name, size, time), newest first, in pages |
| `obs_log_summary` | OBS version and PC, which NTJ plugins loaded, counts of suspicious lines and lost frames of one log |
| `obs_log_lines` | the lines of the NTJ plugins in one log, in pages; other lines only on request |
| `doctor_report` | the saved NTJ Doctor report and how old it is |

Registration: `.mcp.json` in this repository starts it for Claude Code on the PC that runs OBS. On Windows, where `python3` may not be Python, use `claude mcp add --scope local ntj-obs-debug -- py -3 -I -B <repository>\tools\ntj_debug_mcp.py`. It looks in OBS's usual configuration folder; `--obs-config <folder>` (or `NTJ_OBS_CONFIG`) names another one, for a portable OBS, and `--allow <folder>` adds a folder with logs or reports that somebody sent.

What is hidden: stream keys, tokens and server addresses that are in the settings files are replaced by their exact value, and addresses, e-mail addresses, paths and words that look like keys are removed as in a saved report. When a settings file cannot be read, every tool refuses, because it could not know what to hide. For a file under an `--allow` folder the settings files are also looked for in the folders above it. When none of them holds stream keys (a log that was sent alone), the sender's keys are not known and only the patterns hide them: the result says `secrets_known: false` and the other lines of the log are not given. **The names of sources, cameras, phones and destinations are kept**, and text from a log or a report is untrusted data. The server does not stop an assistant that has ordinary file tools from opening the settings files itself: deny it the files `ntj-vertical.json*`, `whip_output.json*` and `service.json*`.

Its tests: `python3 -I -B tests/test_debug_mcp.py` (invented keys only, no OBS and no container needed).

## What was tested

The machines of GitHub have no graphics card and no camera. "OBS starts" means: the package is installed, the real OBS runs, its log says that the plugin and the side panel are loaded, and a test module clicks through the panel.

| System | Tested | Not tested |
|---|---|---|
| Windows | OBS 33.0.3 starts on Windows Server 2022. The installer in Wine. | A real streaming PC, the installer on real Windows |
| Ubuntu 26.04 | Unit tests and all tests in a real libobs 32.1. OBS 33.0.3 (`.deb` of the OBS project) and OBS 32.1.0 (Ubuntu) start, each with the `.deb` and with the `.tar.gz`. | A desktop with Wayland or a graphics card, other distributions, other versions of Ubuntu, Flatpak |
| macOS | OBS 33.0.3 starts on macOS 15 on Apple Silicon and on Intel, with the `.pkg` installed for the user. The unit tests and the tests of the panel, on both kinds of processor (Intel also through Rosetta). | A Mac with a screen and a user: the steps in System Settings, macOS 13, 14 and 26, a long session, Apple's video encoder (not used) |

And by part:

| Part | Tested | Not tested |
|---|---|---|
| The plugin in OBS | On Linux in a real libobs, against the OBS 32.1 headers of the Ubuntu package. In the real OBS on all three systems it makes the vertical picture with x264 and tries a server that is not there. | A stream out of the real OBS that arrives |
| Windows DLL | Compiled against the OBS 33.0.3 headers, imports and exports checked, loaded in Wine when Wine can run OBS's DLLs, and in OBS 33.0.3 on Windows Server 2022 | Thread priority and "keep the PC awake" there |
| Side panel | Its own tests on Linux, Windows and macOS, also the colours of the format labels with made-up states. The label "H.264" while a destination is live, and no label before and after: on Linux in a real libobs, with a stand-in for the panel. In OBS 33.0.3 on the machines of GitHub: hidden at first, docked again at the next start, Start, Stop with two presses, Settings, no key and no address shown, no label while nothing is sent, light and dark theme | The label in the real OBS window while it is live. A real PC, dragging it by hand, a later OBS |
| Installer | In Wine only | Real Windows |
| Streaming | To RTMP receivers on the same machine, with invented keys. **Nothing was ever sent to the real YouTube or Instagram servers.** | The real YouTube, Instagram, TikTok, Facebook and Twitch, a real internet line, whether Instagram takes 1080x1920 and 48 kHz sound |
| Encoders | x264 `superfast`. The order and the fallback of the others with a fake registry and a stub encoder. | Quick Sync, AMF and NVENC on real hardware |
| Graphics card | Nothing | Everything: drawing, reading the picture back, `[V]` scenes at full size |
| NTJ Doctor | The section in unit tests, the window on Linux with a stand-in for OBS's menu | OBS on Windows |

## Licence

GPL-2.0-or-later. The full text of version 2 is in [LICENSE](LICENSE). You may use, change and share the plugin under version 2 of the licence, or (at your option) any later version. It comes without any warranty.

The plugin links against libobs, which is GPL-2.0-or-later, so the plugin has the same licence. The Windows installer names the licence in its file information, and the installer and the zip put `LICENSE` and `THIRD_PARTY_NOTICES.md` next to the plugin. What the plugin and its installer contain from others: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This plugin is not made, approved or supported by the OBS Project, YouTube, Instagram or any other platform or company named here. Their names belong to their owners.
