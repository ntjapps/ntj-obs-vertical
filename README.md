# ntj-obs-vertical

An OBS Studio plugin that makes a vertical picture (9:16) from the normal program and streams it to several
destinations (RTMP and RTMPS) at once. It is made to use as little of the PC as possible; what was measured is under "Cost".
The plugin is public and free software (GPL-2.0-or-later, see "Licence"). It is for OBS Studio 33 or later on Windows (64 bit).

**State: first version, built and tested on Linux in a real libobs (against the OBS 32.1 headers of the Ubuntu package),
and built for Windows against the OBS 33.0.3 headers. Not yet tried on Windows or with a graphics card.**
The design and the budget are in `docs/design.md`.

## Download

- **Finished release**: the [Releases](../../releases) page of this repository. It has the Windows installer
  `ntj-obs-vertical-<version>-windows-x64-installer.exe`, a zip for a portable OBS, and a SHA-256 file to check the
  download against. If the page is empty, there is no finished release yet.
- **Draft release**: when a maintainer starts the build on a version tag, the same three files first go into a draft. Only
  maintainers of this repository can see a draft, until one of them publishes it.
- **Test build**: the [Actions](../../actions) page, workflow "release", an entry with a green tick, "Artifacts" at the
  bottom. The file is named `ntj-obs-vertical-<version>-<commit>`. You must be signed in to GitHub. GitHub keeps it for
  **1 day** only; after that a maintainer has to start the build again.

The version number can be the same for several builds. To tell them apart, compare the SHA-256 of the files.

Install:

1. Close OBS.
2. Run the installer. It stops when OBS is older than version 33. Windows can warn about an unknown publisher, because
   the installer is not signed: choose "More info", then "Run anyway".
3. Start OBS and open Tools, **NTJ Vertical settings**.

Run a newer installer to update. To remove the plugin, open the installed apps in the Windows settings and choose "NTJ
Vertical for OBS Studio". For a portable OBS, unpack the zip and copy the folder `ntj-obs-vertical` into the folder
`plugins` of that OBS. The installer was only tried in Wine, not on Windows.

## What it does

- The **whole horizontal program** sits in the middle of the vertical picture (1080 x 608 in the middle of
  1080 x 1920). Still pictures fill the space above and below: one full-size still, or one above and one below. Black
  where there is none.
- **Zoom** (100 % = the whole program; more cuts the sides and the picture grows taller, up to the full height, scaled
  up and therefore softer), the part of the program that stays, and the vertical position.
- **One encoder** for all vertical destinations. The picture is made in RAM by the processor from the frames OBS
  already has; no graphics card is needed. Quick Sync, AMD AMF and x264 are tried in that order (see "Hardware
  encoders").
- Up to 8 destinations. Each takes the vertical picture or the normal one (the normal destinations copy OBS's own
  stream and use its encoders; they cost only upload, and OBS's stream must be H.264 with AAC sound).
- Nothing runs while nothing is sent.

## Use

Tools menu: **NTJ Vertical settings** and **NTJ Vertical start / stop** (also a hotkey). By default it starts and stops
with OBS's own stream. In the settings window:

1. **Destinations.** Tick a destination, choose its type and enter the key.
   - **YouTube**: only the key; the server is filled in. In YouTube's Live Control Room set the vertical stream to
     "Encoder" with its own (second) key **before** you start. It cannot be added later.
   - **Instagram**: server and key from Live Producer, pasted as shown. The key is **new for each live**: copy it from
     Live Producer before you start; you can enter it while the YouTube destination is already live. To end: end the
     live in Live Producer first, then stop (untick) the destination here, otherwise the last picture stays frozen.
     If Instagram refuses the picture, choose 720x1280.
   - **Other**: server and key.
2. **Stills**, **size and frame rate**, **zoom and position**.
3. Close the window with **OK** (Cancel puts the old values back). Do not press Ctrl+Z in OBS after changing these
   settings while live: OBS's undo brings back the old values and the scene that was on.

While live, a destination that is ticked, corrected or unticked is started, restarted or stopped alone after 2 s
without typing (or at once with "Start"); the others and the encoder are not touched. A bad destination (empty key,
wrong server) is marked and skipped; the others start. A key that is the key of OBS's own stream, or of another
destination, is refused. A destination whose first connect fails is tried again a few times; a refused key is not. A
destination that was live and lost its line is tried every 15 to 30 s for as long as the session runs. The state of each
destination is in the window.

The size, frame rate, bit rate and encoder are read when the vertical picture starts. If you change them while live the
window says so; to apply them press Stop, then Start (this interrupts all vertical destinations). A still that you save over
under the same name is read again when you press "Start (or apply changes while live)".

Sizes and rates: 1080x1920 at 30 fps and 6000 kbps by default; 720x1280 at 3500 kbps for a weaker PC or Instagram
(its official size is 720x1280, 2,250 to 6,000 kbps, 30 fps; whether it takes 1080x1920 and 48 kHz sound has to be
tried). Key frames every 2 s, AAC 128 kbps. Platform rules change: checked 2026-12-24, subject to change. TikTok and
Instagram give a stream key only to some accounts.

The server address is written to OBS's log by OBS itself, so never put the key into the server field (the plugin
refuses a server with a user name part (`@`) or `#`, or one that contains the key; a `?` part of an "Other" server is
logged as you typed it). Keys are stored as readable text in the folder of the OBS profile (`ntj-vertical.json` and its
`.bak`), never in a scene collection, and never in the plugin's log lines or messages. Uninstalling does not remove
these two files. OBS also logs what a server answers: look for a key in the OBS log before you give it to someone.

## Hardware encoders

Order for pictures from RAM: **Intel Quick Sync, AMD AMF, x264**. NVENC is **not** used for them: the OBS encoder
that would take them (`obs_nvenc_h264_soft`) crashes OBS when the video is not one of OBS's own, so a chosen NVENC
gives a clear message. If an encoder cannot be made or started the next is tried before going live, and the window
says which one runs. The encoder is never changed while live, except in this one case: if the encoder fails while live, the destinations are started
again; if it fails twice and was chosen by "Automatic", the vertical picture is made again with x264 and "Automatic" leaves that hardware encoder alone until OBS
is closed. Settings are chosen for a low cost: Quick Sync target usage 7 and latency ultra-low, AMF preset speed, CBR, no B-frames.

**The hardware encoders are not tested** (the test PC has no graphics chip that OBS can use; only the order and the
fallback are tested with a fake registry and a stub encoder). x264 `superfast` is the tested path. It runs
below normal priority **with one thread (the default)**: x264's own worker threads would run at normal priority, so only
one thread is really lowered. Measured (see "Cost"): one thread loses no more pictures, costs no more processor time and hurts
OBS's own stream no more than two threads. **On a PC with 2 cores and no usable graphics card 1080x1920 does not fit next to OBS's own
stream with any number of threads; choose 720x1280 there.** Quick Sync does not run below normal priority, because its OBS plugin has one lock for all encoders.
The upload and the PC are watched while live: when OBS's own stream drops frames, the last destination is paused and comes back
after a minute of steady sending (twice at most); when OBS's own encoders skip pictures, the vertical picture goes to half its rate
(15 pictures per second instead of 30) and, if that is not enough, stops, together with the vertical destinations that were paused.
The half-rate mode goes back to the full rate after 2 calm minutes, at most twice per session; the window says when it will not.
A destination that lost its line holds the upload protection back for 3 minutes at most.

## Scenes ending in `[V]` (setting "Use scenes ending in [V]", off by default)

A scene `Interview [V]` is drawn on its own canvas as the vertical picture of the program scene `Interview`, with a
matrix that puts the 9:16 strip of the normal canvas on the whole vertical picture. It costs a second full drawing
and a full readback every frame (the frame rate divisor cannot reduce that). No stills on this path (scenes without a
`[V]` scene show the program with black above and below). Known limit: the scene stays active while the stream runs.
NVENC (texture encoder) is available only here. The header of the file says 60 fps for a canvas at 30: the pictures
that arrive are 30 per second.

## Cost

Figures are from an i3-6100T (2 cores, 4 threads) **without a graphics card**, OpenGL in software (llvmpipe),
on Linux in a Docker container that may use 2 processor threads. That PC
cannot draw 1920 x 1080 at 60 frames per second in software, so the total CPU of a run says little; the lines marked
"plugin" are the plugin's own and are what counts.

| Part | Cost (plugin's own) |
|---|---|
| Idle, loaded | 0 (no thread, no timer) |
| Callback on OBS's video thread, per picture | 0.26 to 0.42 ms (main output 1280 x 720; not yet measured on a quiet PC at 1920 x 1080) |
| Composing at 1080 x 1920, our own thread, per picture | 3.6 to 5.0 ms (the two cores are shared with x264 and OBS) |
| Composing at 720 x 1280 | 1.5 to 2.0 ms (an earlier, quieter measure) |
| Scaler (measured by the composer test, per picture): POINT 1.40 ms, FAST_BILINEAR 1.53 ms, BICUBIC 2.88 ms | BICUBIC is used (the program is the picture) |

Delay of the plugin's own part, from the raw callback to the packet of the encoder, **earlier measure** (1080 x 1920 at 30,
x264 `superfast`, 2 threads, one destination, about 270 packets, on a PC that other jobs were also using; the main
output and whether OBS's own stream ran next to it were not written down, so these figures are only good for the
comparison with and without `zerolatency`; for the delay next to OBS's own stream see the table of the thread count below):

| Setting | Median | Worst |
|---|---|---|
| x264 `tune=zerolatency` (used) | 9.9 ms | 50.4 ms |
| the same, 720 x 1280 at 30, quiet PC (functional test, no stream of OBS next to it) | 6.1 ms | 15.4 ms |
| x264 without it (frame threads hold pictures back) | 75.3 ms | 142.0 ms |

`zerolatency` used no more processor time in the same runs (1.42 against 1.47 cores for the whole process, OBS
included). With 2 or more threads it also turns on sliced threads, which cost a little quality at the same bit rate; with 1 thread (the default) there are none. The picture is still CBR.
At most one picture waits for the composing thread and a newer one replaces it (the replaced picture is paid back as
a repeat, so the sound stays in step). The own video queue holds 2 pictures: with 1 the video output could not take
26 pictures in 11 s, with 2 none. The delay up to the platform (network, platform buffering) is not the plugin's.

### x264 with 1 and with 2 threads (measured 2026-12-24)

Question: which thread count is the default (1 or 2)? Measured with the headless test in cost mode
(`NTJ_CPU_ROWS=threads NTJ_CPU_REPEAT=3 NTJ_CPU_MAIN=960x540x30 ./build.sh cost`): real moving pictures (a test camera with
detail and a frame number), x264 `superfast` `zerolatency`, CBR, one destination on this machine, **next to OBS's own stream**
(x264 `veryfast`, 6000 kbps, the main output). Each row ran 15 s after 3 s of settling; 3 rounds, the order turned round on every
round. Pictures: packets of the encoder per second against 30 (15 in half-rate mode); delay: from the raw callback to the packet;
"main late": pictures of the main output that the renderer was late for, out of 240 in 8 s (0 without the vertical picture, so
this is what the vertical picture does to the main stream); processor: cores used by the encode (x264's threads) and in all.

**Conditions, and what is not valid.** The PC is an i3-6100T (2 cores, 4 threads) in a container capped at 2 processors, **without a
graphics card**: OBS draws in software (llvmpipe) and that alone takes 0.7 to 0.9 core here. Other jobs ran on the machine (3 to 20
load average, other tests); the machine's busy cores minus this process were measured in every row and are in the table.
**The main output was 960 x 540 at 30, not 1920 x 1080 at 60**: this PC cannot draw 1080p60 (nor 1080p30, 720p60 or 720p30) in
software. With a 1080p60 program and no vertical picture at all, 399 of 480 pictures of the main output were already late and
OBS's own stream skipped 18; every row with the vertical picture on top (3 rounds, 12 runs) stayed in that state (main output
late 410 to 510 of 480, 100 to 335 skipped, the vertical delay 75 ms to 1.3 s, no picture reached a receiver) and says nothing
about the thread count: **the 1080p60 figures are not valid** and are not in the table. A real PC with a graphics chip does the
drawing there and has more processor for the encode; **so the figures below are for a PC that is worse off than the owner's, with
a main stream that is lighter**. Not measured at all: a real graphics card, Windows, Quick Sync, 4 or more cores.

Least disturbed of the 3 rounds of each row (other load = busy cores of the machine that are not this process):

| Vertical picture, x264 | Pictures per second | Delay median / worst | Main output late (of 240) | Encode (cores), all (cores) | Other load |
|---|---|---|---|---|---|
| (nothing; OBS's stream alone, 960 x 540 at 30) | | | 0 | 0.00, 1.63 | 0.19 |
| 720 x 1280, 1 thread | 28.1 | 15.3 / 75.8 ms | 45 | 0.31, 1.96 | 0.44 |
| 720 x 1280, 2 threads | 30.1 | 12.4 / 48.3 ms | 37 | 0.32, 1.97 | 0.20 |
| 1080 x 1920, 1 thread | 14.0 (half-rate mode on) | 5179 / 7594 ms | 185 | 0.55, 1.99 | 0.38 |
| 1080 x 1920, 2 threads | 13.6 (half-rate mode on) | 4502 / 7902 ms | 205 | 0.58, 1.99 | 0.40 |

All rounds, for the spread: 720 x 1280 with 1 thread 28.1 to 29.8 pictures per second, delay median 15 to 22 ms, worst 76 to
85 ms, main output late 41 to 65; with 2 threads 28.3 to 30.1, median 12 to 15 ms, worst 48 to 373 ms, late 37 to 70. 1080 x 1920 with
1 thread 13.1 to 14.9 pictures per second, main output late 185 to 192; with 2 threads 12.2 to 19.8, late 195 to 205. (Round 1 of 720 x 1280 with 1 thread
had 1.21 cores of other work, so it is not valid, and round 3 of it has no reading of the other load, so the row above is its round 2.
All other rounds had 0.2 to 0.6 cores of other work.) The processor of the encode with 2 threads is
the sum of the encode thread and x264's workers, which carry the name of the thread that opened the encoder.

What it says:

- **720 x 1280: 1 and 2 threads are the same** within the spread of the rounds: pictures per second (28 to 30 of 30; the
  missing ones are pictures that the composing thread replaced under a full processor and paid back as repeats), the delay
  (median 12 to 22 ms), the processor of the encode (0.31 against 0.32 core) and the damage to the main output (a PC with 2
  cores and software drawing is full either way).
- **1080 x 1920 does not fit** on this PC next to OBS's own stream, with 1 or 2 threads: the half-rate mode starts every time,
  the delay is 4 to 8 seconds, and 80 % of the main output's pictures are late (it had none late before). With 1 thread the
  main output is a little better off (185 to 192 late against 195 to 205) and the encode takes less (0.5 against 0.6 to 0.8
  core), because the lowered thread gives way; that is what it is for.
- **The default stays at 1 thread.** It loses no more pictures, costs the same, does not hurt the main stream more, and it is the
  only setting where the whole encode really runs below normal priority. 2 threads are not better anywhere here. A PC with more
  processors and a graphics chip may want 2 or more (advanced setting) at 1080 x 1920; that is not measured. On a PC like this one,
  the size is what to lower: 720 x 1280.

The last quiet run before this one (1280 x 720 main, 1080 x 1920 vertical alone, no stream of OBS, 2 threads) sent 29.9
pictures per second at 1.4 to 1.5 cores in total; that is another condition (nothing else running) and is not comparable.
Still open: the table of total CPU with the `[V]` canvas, a second and a third destination, and x264 with 3 and 4 threads
(the rows exist in `./build.sh cost` and need a PC that can draw the main output).

## NTJ Doctor

The plugin gives the NTJ Doctor (Tools, "NTJ Doctor"; one entry for all NTJ plugins, see `docs/doctor.md`) its section: what the vertical picture and its one shared encoder cost this PC, and what the destinations send. The section has the work per second of making the picture (composed in memory, or the canvas of the `[V]` scenes at OBS's own rate), one encode workload for the shared encoder whatever the number of destinations (size, rate, bit rate, and the encoder that would really be used: the first of the order Quick Sync, NVENC (only for `[V]` scenes), AMF, x264 that this OBS has and that has not failed twice, or the one running now; x264 with the plugin's preset as the way out in Automatic, "none" when an encoder was chosen by hand), the upload of each destination and in all (vertical destinations send the vertical picture with its audio, normal ones a copy of OBS's own stream; failed, stopped and incomplete destinations are left out), what is live now, and warnings in plain words (half-rate mode, composing that takes too long, pictures replaced, a destination that is not sending, an encoder that is not in this OBS or cannot be used). It gives names of destinations only, never a key or an address. The doctor costs nothing while its window is closed: no thread, no timer, no callback. The section is built by a function without libobs (`src/doctor_section.cpp`, unit tested in `tests/doctor_unit_tests.cpp`); `src/doctor_provider.cpp` reads OBS and the settings for it, and `session_doctor_view()` in `session.cpp` tells it what the running session does. The doctor itself (`src/doctor/`) is a copy of the one in ntj-obs-mcam. It was not seen in OBS on Windows.

## Limits and what is not tested

- Not tried on Windows with OBS 33, with a graphics card, with a real YouTube or Instagram server, or with any
  hardware encoder. Windows: the DLL builds against the OBS 33.0.3 headers, its imports are checked, the installer is
  tested under Wine, and the DLL is loaded under Wine next to OBS's own DLLs when Wine can run them. The Linux tests run
  against the OBS 32.1 headers and library of the Ubuntu package, not against 33.
- **Closing OBS, or starting again, can take up to about a minute when a destination's server does not answer**: an output
  that is inside a connect attempt cannot be interrupted. OBS's window waits while it closes; "Start" says "Still stopping".
- Left out on purpose (it would make the plugin much bigger): stills on the `[V]` canvas, a sum of the upload in the
  window (a destination is paused when OBS's own stream drops frames for 5 s in a row; see above), a message
  box when a start through "follow OBS" fails in part (see the state in the window and the log), a preview in the
  settings window (the settings source draws nothing so that it never runs on the graphics thread).
- With only normal destinations left alive, a vertical session that lost all its vertical destinations ends; the normal
  ones then end too.
- Twitch's vertical picture needs its own "Dual Format"; TikTok, Facebook and Twitch are not tried.

## Build

```bash
./build.sh            # Linux tests, Windows DLL, installer, Wine test
./build.sh linux      # tests only
./build.sh windows    # the Windows DLL and installer only
./build.sh cost       # the table of processor cost; needs a PC that can draw 1920 x 1080 at 60 fps in software,
                      # so it is not part of the normal build
```

Everything runs in memory-capped Docker containers. Results are in `dist/` (git-ignored).

GitHub can build it too: Actions, "release", "Run workflow" (command line: `gh workflow run release.yml --ref <branch or
tag>`). The workflow is started by hand only. It runs the Linux tests and the Windows build and keeps the files for 1 day
(see "Download"). Started on a tag `vX.Y.Z` that equals the version in `CMakeLists.txt`, it also makes a draft release.

## Licence

GPL-2.0-or-later. The full text of version 2 is in [LICENSE](LICENSE). You may use, change and share the plugin under version 2 of the licence, or (at your option) any later version. It comes without any warranty.

The plugin links against libobs, which is GPL-2.0-or-later, so the plugin has the same licence. The Windows installer names the licence in its file information, and the installer and the zip put `LICENSE` and `THIRD_PARTY_NOTICES.md` next to the plugin.

## Third-party notices

What the plugin and its installer contain from others, and under which licences: [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This plugin is not made, approved or supported by the OBS Project, YouTube, Instagram or any other platform or company named here. Their names belong to their owners.
