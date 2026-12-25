# Design: a vertical picture that costs almost nothing

Assumption: a PC without a usable graphics card. The picture is made in RAM, by the processor, from frames
that OBS has already made. A graphics card, if there is one, is a bonus.

## The budget

This is the reason why the plugin exists. A change that breaks one of these lines is a bug. The composing figure is a
target that is **not met yet**: 3.6 to 5.0 ms per picture were measured on an i3-6100T (2 cores) with its two cores shared
with x264 and OBS.

| State | Allowed cost |
|---|---|
| Loaded, nothing sent, settings closed | no encoder, no canvas, no thread of ours, no timer, nothing per frame |
| Vertical live (default, composed) | one callback on OBS's video thread that only copies a frame (target 0.2 to 0.3 ms; measured 0.26 to 0.42 with a main output of 1280 x 720), one thread of ours that scales and writes the picture (target about 2 ms at 1080 x 1920, measured 3.6 to 5.0), one encoder |
| Vertical live, scenes ending in `[V]` (setting, off by default) | the sources of that scene are drawn once more every frame, and OBS reads the canvas and its main picture back every frame (the main one is read back anyway while OBS's own stream uses x264). Not measured with a graphics card |
| Each further destination | network and its send buffer only. Never another encoder |
| Destinations of the normal picture | network only: they share the encoders of OBS's own stream |
| Side panel hidden or never opened | a widget in memory; no timer, nothing per frame |
| Side panel visible | one read of the state a second, with no libobs call |

Rules that follow from it:

- **One encoder for all vertical destinations**, whatever their number. Pictures are reused from OBS's memory.
- **Order of encoders** (composed path): Quick Sync (the video encoder built into the processor), AMD AMF, then x264.
  If one cannot be made or started, the next one is tried before the stream goes live and the settings window
  says which one runs. Never a change while live, with one exception: a hardware encoder that fails twice under the
  vertical outputs (see the control thread) ends the session, which is made again at once with x264. NVENC is **not** used for pictures in memory: its
  `obs_nvenc_h264_soft` encoder reads a texture mix that does not exist for an own video and crashes OBS. NVENC
  is used on the canvas path only, with the texture encoder. This is pinned in a unit test.
- **Low delay at the same cost**: x264 gets `bf=0` explicitly (the preset allows B-frames and OBS only turns them off
  when asked) and `tune=zerolatency` (no frame threads holding pictures back, no look-ahead; with 2 or more threads it also
  turns on sliced threads, which cost a little quality; with the default of 1 thread there are none). Callback to
  packet, an earlier measure with 2 threads (the main output and OBS's stream were not written down): median 9.9 ms,
  worst 50.4 ms, against 75.3 and 142.0 ms without the tune, at no more processor time. With 1 thread next to OBS's own
  stream (README, "Cost"): 720 x 1280 median 15 to 22 ms, worst 76 to 85 ms, the same as with 2 threads (12 to 15 ms). The outputs add no buffering of their own. OBS's own stream is never made
  worse for a few milliseconds.
- **Cheap settings**: CBR, a key frame every 2 s, no B-frames, x264 `superfast` with **1 thread** (see the next point),
  Quick Sync target usage 7 and latency `ultra-low` (`low` would mean 4 pictures in flight and a look-ahead of 30),
  NVENC preset P2 without look-ahead, AMF preset speed.
- **The x264 encode runs below normal priority, and only with one thread.** With `tune=zerolatency` x264 encodes every
  slice on a pool of worker threads that it starts itself; those run at normal priority, and the lowered thread of our
  own video only hands out the slices and waits. With `threads=1` there is no pool and the whole encode runs on that
  lowered thread. Measured on a 2-core PC with software drawing, next to OBS's own stream (README, "Cost"): 1 thread
  holds 28 to 30 of 30 pictures per second at 720 x 1280 with the same delay and processor as 2 threads, and does not hurt
  the main output more; **1080 x 1920 does not hold with 1 or with 2 threads there** (half-rate mode every time, delay 4 to
  8 s), so use 720 x 1280 on such a PC. Not measured: 1080p60 as the main output (that PC cannot draw it), a graphics
  card, 4 or more cores, Windows. More threads (an advanced setting) run at normal priority and compete with OBS on equal terms.
  Not with Quick Sync: its plugin has one lock for all encoders, and a thread that is pushed aside while it holds the
  lock would stall OBS's own stream.
- **Known and accepted: the lowered video thread holds a lock that OBS's audio thread can wait for.** That thread hands
  each finished packet to the outputs while it holds their interleaving lock, and the AAC encoder (OBS's own, shared)
  takes the same lock on OBS's audio thread. If the lowered thread is pushed aside inside that short section on a full
  processor, OBS's audio thread waits for it. The section is one packet copy and sort, not a network send, and sound is
  counted in samples (a late audio thread loses nothing, the main stream only gets a short delay and a catch-up). The
  alternative, a normal-priority thread, means constant competition for processor time, which hurts more. If a
  measurement ever shows the wait, the vertical sound gets its own audio_t fed by a copying raw audio callback.
- **The composing thread is lowered only while it scales and writes a picture**, never while it waits for or holds the
  lock that the callback on OBS's video thread takes.
- **1080 x 1920 at 30 frames per second** by default, 720 x 1280 for a weaker PC or when Instagram refuses the
  picture. The 1080p program takes only 608 of the 1920 lines, so the stills and the scaling are what the size costs.

## The picture (composed path, the default)

The whole horizontal program sits in the vertical picture, in the middle by default (1080 x 608 at y = 656 of 1920).
The space above and below is filled with still pictures: one full-size still, or one above and one below, black
where there is none. Settings: zoom (100 % = the whole program; more cuts the sides and the picture gets taller, up
to the full height, scaled up and softer), the part of the program that stays (only above 100 %) and the position.

```
OBS main output (1920 x 1080 at 60)
  -> raw video callback, divisor 2 (30 pictures per second)   [OBS's video thread: copies the frame]
  -> 3 pre-allocated buffers: one being composed, one waiting (a newer picture replaces it), one being filled
  -> compose thread: scale the program (swscale, bicubic), put it on the stills, write into our own video_t
  -> one encoder (x264 / Quick Sync / AMF) -> one rtmp_output per destination
```

- Raw frames come at OBS's output size and format. If the format is not NV12 or I420, OBS is asked to convert to NV12.
- The callback never waits for the composing itself; the one lock it takes (`buf_mx`) is held for a few instructions by
  the composing thread, which is at normal priority while it holds it. At most one picture waits for the compose thread: if the thread is late, a newer
  picture replaces the waiting one (the lowest delay) and the replaced one is **paid back as a repeat of the newer
  one** (the count goes to `video_output_lock_frame`), because the encoder counts pictures and not time stamps: a
  plain drop would shift the picture 33 ms ahead of the sound for good. The compose thread is woken at once; there is
  no timer. Our own `video_t` holds 2 pictures (the one handed on and the one being composed); with 1 the video
  output could not take pictures while it passed one on.
- The callback returns at once when the encoder is not running (all destinations failed or reconnecting).
- The stills are read on a thread of their own and swapped in when ready. A file that cannot be read gives black and a
  clear text in the settings window. Files are opened with the plugin's own C runtime on Windows (a `FILE` from obs.dll
  must not cross into the mingw runtime).

### What it costs when OBS's own stream uses a texture encoder

OBS reads the main picture back to RAM only when something wants raw frames (`raw_active`, libobs/obs-video.c). With
x264 on OBS's own stream that is already the case. With a texture encoder (NVENC, Quick Sync, AMF) OBS does not read
back at all, and our raw callback switches it on: the converted frame is staged on the graphics card and copied to RAM
every frame at the main rate (about 3.1 MB per frame at 1080p NV12, 187 MB/s at 60 frames per second), and the graphics
thread does a texture copy for the encoder. The divisor only drops frames after that. On an integrated graphics chip
this is a memory copy; on a card it crosses the PCI bus. Not measured here (no graphics card). If it matters, the
`[V]` canvas path costs the same readback at its own size plus a second drawing.

## The canvas path (scenes ending in `[V]`, a setting, off by default)

When "Use scenes ending in [V]" is on and the program scene `Interview` has a scene `Interview [V]`, that scene is
drawn on a private canvas of the vertical size with a matrix that puts the 9:16 strip of the normal canvas on the
whole vertical picture, so it is arranged in OBS's normal editor. The encoder is a texture encoder on that canvas.
OBS draws every canvas on every frame at the main rate and reads it back every frame; the divisor only drops frames
afterwards. So the cost is a second full drawing and 187 MB/s of readback at 1080 x 1920. On a PC that is too slow for it, the picture falls further and
further behind (every picture is encoded, none is left out; the half rate exists only on the composed path): with software drawing on 2 shared
processors only 4.6 s of video had gone out 15 s after the start. As long as the canvas exists, OBS's main video is
held as well (see "Stopping"): with a texture encoder, or no stream, on OBS's side that is a second readback, of the main picture, as on the composed path.
Not measured with a graphics card. The stills are not drawn on
this path (scenes without a `[V]` scene show the program with black above and below). Known limit of the first
version: the `[V]` scene is held active with `obs_source_inc_active` on the scene itself, which keeps its sources on
while the stream runs.

## Destinations

Up to 8. Each has a type, a name, a server, a key, on or off and which picture it takes:

- **YouTube**: the server is fixed (`rtmps://a.rtmps.youtube.com:443/live2`, the one in OBS's own list); only the key.
  The vertical stream has to be set to "Encoder" with its second key in the Live Control Room before the start.
- **Instagram**: server and key from Live Producer, pasted as shown (with or without port and path). The key is new
  for each live. End the live in Live Producer first, then stop the destination.
- **Other**: server and key.
- **Vertical**: `rtmp_output` with the plugin's one video encoder. **Normal**: `rtmp_output` with the video and
  audio encoders of OBS's own stream (only when that stream is H.264 and AAC with one picture; the stream delay is
  copied). It starts after OBS's stream has started and ends with it.
- Server and key are trimmed. A server with `@` (anywhere) or `#`, or one that contains the key, is refused (OBS writes the
  server address to its log), and so is a key that is a whole address (`://`). For Instagram, whose address is known,
  a `?` or anything behind `/rtmp/` is refused as well. A bad destination is marked and skipped; the others start.
- **A key is never used twice.** A destination whose key (trimmed, without anything after a `?`) is the key of OBS's own
  stream, or that of a destination before it on the same server, is marked "Failed" with a text that names the reason
  (never the key). OBS's key is read at the start (from the stream's output while it runs, else from the frontend's
  service, once) and again when OBS's stream starts: a destination that already sends into it is stopped.
- Sound: the AAC encoder of OBS's stream when it runs, else one of our own for track 1.

### While live

A control thread of ours (one per session, named `ntj-vert-ctl`) does what must not happen in a signal:

- starts a destination again when its first connect failed or the line broke for good. One that has **never** been
  live is tried after 5, 10, 20, then every 30 s, at most 8 times (2 times for Instagram). One that **was live** in this
  session with this key lost its line: it is tried every 15 to 30 s for as long as the session runs (OBS's own stream
  keeps trying as well, and does not tell us when it is back). "Refused. Copy a new key from Live Producer" is shown
  for Instagram only when the server answers with a refusal (`INVALID_STREAM`; for a destination that was live only
  after 3 such answers **in a row**: any other answer or a live picture starts that count again), never for a plain network failure;
- starts an output again that stopped without being asked. An encoder error makes libobs stop every output of that
  encoder (with `ENCODE_ERROR`, or a plain success). libobs makes the encoder afresh at the next start, so the
  destinations are started again after 1 s. One error is one episode, however late the single destinations report it: a
  new episode counts only when the destination that reports it was itself started again after the last one. When it happens a second time, or the restart itself fails, and the
  encoder is a hardware one chosen by "Automatic", the session is ended and made again at once with x264, and the
  hardware encoder is skipped by "Automatic" until OBS is closed;
- shows "Live" only after the first frame has gone out, and restarts a destination that is connected but sends
  nothing (its encoder stopped, or no frame within 12 s, 15 s for a normal destination: a 2 s key frame interval plus room for a slow PC). A destination that joins
  late waits for the next key frame (up to 2 s): that is "Connecting", not an error;
- applies changes made in the window while live: a destination that is ticked, corrected or unticked is started,
  restarted or stopped alone (after 2 s without typing, or at once on "Start"); the others and the encoder go on;
- watches OBS's own stream (once per second). The upload: when its dropped frames rise for 5 s in a row, or, with OBS's
  dynamic bit rate (which drops no frames), its sent bytes fall under 70 % of their peak for 10 s, the last
  destination is **paused**, and it starts again after OBS's stream has been steady for 60 s (twice at most, then it
  stays stopped with a text). Nothing is counted while OBS's own output or one of ours is reconnecting or waiting for
  its next try: that is a broken line, not competition for the upload. For one of ours this holds for 3 minutes without a
  line (added up; the time in which OBS's own stream has no line either does not count). After that the destination is
  taken as gone for good (its live was ended, its server is down) and is ignored here until it has been live for a minute in a
  row, because it is retried without limit and would otherwise switch this protection off for the rest of the session. Only a destination that is live is paused (a
  waiting one frees no upload), and one that the operator has unticked is never brought back. With OBS's dynamic bit
  rate the peak is capped at 115 % of the bit rates of OBS's encoders, so that the burst after a stall of the line
  does not become the reference of a healthy stream. The PC: when OBS's main video output skips pictures (its encoders are
  too slow) well above what it did before, or the vertical picture itself falls behind, for 10 s, the vertical picture
  goes to half its rate, 15 pictures per second instead of 30 (every second picture is left out and paid back as a repeat, which halves the composing
  and encoding work; after 2 calm minutes it goes back to the full rate, at most twice per session, then it stays at
  half until Stop and Start, and the window says so); if OBS's own encoders still skip 10 s later, all vertical destinations are
  stopped (stopping only one of several saves no encoding time), and one that the upload guard had paused does not come back;
- holds the sleep inhibitor (OBS only does it for its own outputs; Windows ties it to the calling thread);
- ends the session when no vertical destination is connecting, live or waiting to retry.

### Stopping

- Each output is stopped on a thread of its own, so a destination that hangs in its connect does not hold up the
  others. This also holds for a whole stop that is asked for while only the normal destinations are being stopped (OBS's
  stream has ended, "start and stop with OBS" is off): the state is "Stopping" at once, the control thread does nothing any more
  (it would start the destinations of a new profile), and the vertical outputs begin to stop at that moment. The thread that
  waits for the normal ones takes the rest down afterwards. For an output that is still connecting, reconnect is switched off, the
  attempt ends, and only then the output is **force-stopped** (`obs_output_stop` does nothing before the output is active) and released.
- **No stop, new start or release of an output while its connect thread runs.** The thread on which OBS connects detaches itself at
  its end, and every stop and release during the connect joins it (`plugins/obs-outputs/rtmp-stream.c`, the same in OBS 32.1 and 33.0.3; its
  sending thread does the same when a line breaks). A join of a thread that detaches itself is not allowed. With glibc on Linux the
  join then reads the freed memory of that thread: OBS crashed there when several destinations stopped inside their
  connect, and now and then with one. The threads library in OBS for Windows keeps that memory, so no crash is expected
  there (read from its source, not tried). `ConnectWatch` in `session.cpp` therefore remembers when an attempt can be running (from the start
  of the output, or from the end of the pause that the signal `reconnect` names) and which thread gave the signal that ended it,
  and a stop waits until that thread has ended. It takes no longer than the join did. An attempt that never says how it ended is waited
  for at most 3 minutes. Not covered: libobs itself stops all outputs of an encoder that fails, also one that is connecting at that moment.
- Order: outputs, then wait until the encoder is idle, then the raw callback, the compose thread, the encoder, the
  video, the canvas. All before the EXIT event returns (libobs frees video and sound before modules unload).
- OBS's stream ends without a "stopping" event when its server is lost, so both `STREAMING_STOPPING` and
  `STREAMING_STOPPED` end the normal destinations (and the vertical ones when "start and stop with OBS" is on). The
  encoder references of OBS's stream are released then, so that OBS can rebuild its encoders.
- `PROFILE_CHANGING`: the raw callback is removed at once (OBS resets its video right after the event and refuses
  while a raw callback is attached), also when a stop is already under way, and the outputs are force-stopped, because
  frames no longer come. The composed vertical picture has a video of its own, so nothing waits for its destinations. What
  takes frames from OBS's video is waited for: the outputs of the **normal** picture, and with the `[V]` canvas the whole
  session. The OBS window waits **5 s at most**. Most stops take less than a second; only a server that does not answer
  takes longer. Then OBS's video is held (next point), OBS keeps the size of the profile before, the window says so, and
  when the stop has ended the plugin asks OBS to apply the video settings of the profile (`obs_frontend_reset_video`).
- **A new profile comes without `PROFILE_CHANGING`** (OBS 33): the list of profiles changes, OBS tries to reset its video, and only
  then `PROFILE_CHANGED` comes. While the session uses that video, libobs refuses the reset. A `PROFILE_CHANGED` that was not
  announced, for a profile without a settings file of the plugin, therefore ends the session, without a wait, and OBS is asked to
  apply its video settings when the stop has ended (not if its reset did work: the signal `video_reset` tells that). A profile
  that was renamed or duplicated has our file, OBS does not reset its video for it, and the session goes on:
  the canvas of a `[V]` scene gets the drawing source of the new settings.
- **OBS's main video is held while an output that takes frames from OBS could still start.** libobs does not see an output that is
  still connecting (its encoder is idle), so `obs_reset_video` would free the video under it, and the connect attempt reads that
  video when it succeeds late: a crash. An empty raw callback on the main video makes libobs refuse the reset, whoever asks
  for it (a change of the profile, OBS's settings window). It copies nothing, but with a texture encoder OBS reads its picture back
  during that time. How long it is attached:
  - outputs of the **normal** picture: from the start of the stop until the last such output is gone (before that OBS's own
    stream keeps the video in use);
  - the canvas of the **`[V]` scenes**: from before the canvas is made until its outputs, its encoder and the canvas itself are
    gone. A reset of the main video also closes the video of every canvas, and the signal for it comes only afterwards. A
    destination can connect at any moment of the session (the first connect, a lost line, an encoder that failed), so there is no
    time in between at which letting go would be safe. OBS's window therefore keeps the video settings locked for that whole time, up to
    about a minute after Stop when a server does not answer.
- **No new output of the normal picture is made while the old ones are being stopped** and the vertical picture goes on: it would get the
  encoders of a stream that has ended and go on sending after it. A destination that is ticked or corrected then says "Waits for
  OBS's stream" and starts with the next one.
- `STREAMING_STARTED` during a running stop does not wait: it is noted and done when the stop has ended.
- **Known limit:** an output that is inside a connect attempt cannot be interrupted (the stop waits for its end:
  up to 25 s for the connect and 30 s for each answer of the server). The session is torn down only after that, so a new
  start is refused ("Still stopping"). **At exit the OBS window waits for all of it, and that wait has no upper limit of
  ours**: libobs frees the video and unloads the module right after, and it has no call that ends a connect attempt. On a
  change of the profile it waits 5 s at most (see above), and when a new profile is made it does not wait. When OBS's stream ends during such a connect and the connect
  succeeds after that, libobs (32 and 33) can keep about 200 bytes for ever (its list of paired encoders); harmless.
- **OBS loses a packet when a line breaks.** When a server goes away while bytes of it are still waiting to be read, the RTMP output of OBS
  (`send_packet` in `rtmp-stream.c`, the same in OBS 32.1 and 33.0.3) gives up without releasing the packet that it was about to
  send: the memory of one picture or piece of sound per broken line, until OBS closes. It happens now and then, to every RTMP output of OBS,
  and a plugin cannot release it. The headless test counts exactly these packets, so it still finds every other allocation that was not freed.

## Settings

OBS plugins that draw their own windows need Qt built with Microsoft's compiler. The plugin DLL needs none: the Tools menu
entries come from OBS's C interface, and `obs_frontend_open_source_properties` shows the properties of a private
source as the settings window. That source draws nothing (its update runs on the thread of the window, not on the
graphics thread; a second private source draws the canvas path). So the window has **no live preview**.

- Order: destinations, stills, size and frame rate, zoom and position, then encoder and `[V]` scenes.
- Stored in the folder of the OBS profile as `ntj-vertical.json`, next to OBS's own `service.json`, which holds
  OBS's stream key in the same way. Never in a scene collection, which people pass on. Keys never go to the log.
- **A write that fails never touches the good file or its `.bak`.** The plugin writes `ntj-vertical.json.tmp` itself, looks at
  the results of the write, the flush and the close, and only then replaces the settings (the ones before become the `.bak`).
  `obs_data_save_json_safe` is not used: it does not look at the flush and the close, and on a full disk a file of less than
  about 4 KB fails only there, so an empty file would replace the settings. A failed save is logged and shown in the status
  line, and is tried again at the next change, before OBS copies the folder of a profile (rename, duplicate), when the profile has changed and when OBS
  closes, always to the file of the profile it belongs to. When the last two fail as well, the values are lost; the log says so. The state belongs to one profile: a window that still holds the settings of
  another profile saves to its own file and does not change it. OBS can change a text in an open window only through a button, so
  the line is up to date when the window opens and after "Refresh the state", "Start" or "Stop".
- **The settings are read on one thread only.** OBS's window writes the settings object (it frees and moves items while
  a key is typed) with no lock. The plugin builds a `Config` from it in the update of the settings source (the thread
  that changes a value) and keeps that copy under a small lock; every other thread (control, restart, teardown) reads
  the copy and never the object. The source and the drawing source are private helpers (`OBS_SOURCE_CAP_DISABLED`: not
  in OBS's Add Source list), and only the one that `picture_get` makes is the plugin's.
- When the OBS profile changes, the settings of the new profile go into a new source. A window that is still open keeps
  the old source, which only ever saves to its own profile's file and tells the session nothing.
- Size, frame rate, bit rate and encoder are read once, at the start. A change while live is shown in the window
  ("Not applied yet ... Press Stop, then Start. This interrupts all vertical destinations"); nothing restarts by itself.
- A still is checked (header only, at most 512 KB) when it is chosen and when the window opens, so a missing or refused
  file shows before the start; each still has a "Remove" button, because OBS's path field cannot be emptied. The
  button "Start (or apply changes while live)" reads a still again that was saved over under the same name.
- Known OBS behaviour: values apply while typing but Cancel puts the old ones back; OK adds an entry to OBS's undo list
  (Ctrl+Z in OBS restores old values and the scene that was on at that moment). The window says so.
- The NTJ Doctor (`src/doctor/`, a copy of the one in ntj-obs-mcam) only reads the session: `session_doctor_view()` takes
  its small locks normally and `g_ctl` with try_lock only, so a start or a stop in progress never makes the window wait.
  It costs nothing while its window is closed.

## The side panel

- A second DLL, `<plugin>-panel.dll`, built with MSVC against the Qt that OBS is built with. The plugin (mingw-w64)
  loads it from its own folder and speaks to it through plain C: fixed-size structs, a version number, three exports
  (`src/dock/ntj_panel_api.h`). No C++ type, no exception and no memory to be freed crosses that line. Without the DLL, or
  with one that does not fit, the plugin works as before and says so in the log.
- The dock is added with `obs_frontend_add_dock_by_id` (the id never changes, OBS stores the place under it) and removed
  first of all when OBS exits. The panel DLL is never unloaded.
- The panel asks, the plugin never pushes. Reading takes only small locks with try_lock and never `g_ctl`, so a start or
  a stop in progress cannot make the window wait; a read that fails is simply tried again.
- Start, Stop and Settings are the calls of the Tools menu and the settings window.
- Texts are cut to the fixed fields, and keys, addresses and paths are taken out before they reach the panel.
- `src/dock/` is shared with ntj-obs-capture.
- The label for the codec is `obs_encoder_get_codec` of the encoder that the output of the destination has, asked once when the output is made, and given to the panel only while the destination is live. H.265 is green, H.264 blue, everything else grey, and the name is always written.
- New fields go to the end of `ntj_panel_state`. The panel says how much room it has and the plugin how much it filled, so a panel and a plugin of different age still work together (`hand_over` in `src/dock/panel_text.cpp`).

## Not in the first version

HDR, HEVC and AV1 destinations, a recording of the vertical picture, chat, sign-in to platforms, stills on the canvas
path, a sum of the upload in the window, a message box when a start through "follow OBS" fails in part (the state is
in the window and the log), a message that the upload is too small other than stopping the last destination.
