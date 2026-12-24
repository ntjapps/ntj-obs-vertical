# Design: a vertical canvas that costs almost nothing

## The budget

This is the reason why the plugin exists. A change that breaks one of these lines is a bug.

| State | Allowed cost |
|---|---|
| Loaded, nothing sent, settings closed | no canvas, no encoder, no thread, no timer, nothing per frame |
| Vertical live, cut from the program | one extra draw of a picture that is already on the GPU, one colour conversion, one hardware encoder session |
| Vertical live, scene of its own | the sources of that scene are drawn once more, the rest as above |
| Each further destination | network and its send buffer only. Never another encoder |
| Further destinations of the normal picture | network only: they share the encoders of OBS's own stream |

Rules that follow from it:

- **Frames never go to main memory.** Only encoders that take GPU textures (`OBS_ENCODER_CAP_PASS_TEXTURE`) are chosen automatically: NVENC, AMF, Quick Sync. A software encoder is used only when the operator picks it, and the settings say what it costs.
- **Cheap encoder settings.** OBS's own NVENC defaults are preset P5, two passes at a quarter of the size, look-ahead and adaptive quantization. The last three use the 3D or compute part of the GPU. Here: preset P3, one pass, no look-ahead, no adaptive quantization. NVIDIA's own figures for H.264 1080p per encoder chip are about 900 frames per second with P1 and 270 to 320 with P5.
- **Half the pixels by default.** 720 x 1280 at 30 frames per second. The strip that is cut from a 1080p program is 608 pixels wide, so 1080 x 1920 adds load and no detail. It can be chosen for scenes of their own.
- **The canvas exists only while it is needed.** OBS renders every canvas that has video on every frame, also when nobody takes the picture. So the plugin creates the canvas at the start of a stream and removes it at the end.
- **No second preview.** The settings window shows the vertical picture while it is open. There is no dock that draws all the time.

## The picture

A private source `ntj_vertical_picture` draws the vertical picture. The canvas has it on channel 0, and the settings window shows its properties and its picture.

1. **Cut from the program** (default). Draws a 9:16 part of the texture that OBS has already rendered for its main canvas in this frame. The operator sets the horizontal position and the zoom. Transitions and overlays come along without extra work.
2. **A scene of its own.** When the program scene is called `Interview` and there is a scene `Interview [V]`, that scene is drawn instead, with a matrix that puts the 9:16 strip in the middle of the normal canvas on the whole vertical picture. So it is arranged in OBS's normal editor, and its sources are drawn at the full vertical resolution. Without such a scene the plugin falls back to the cut.

The main canvas must be in SDR for now.

## Destinations

Up to 8. Each has a name, a server, a key, on or off, and which picture it takes:

- **Vertical**: `rtmp_output` with the plugin's one video encoder.
- **Normal**: `rtmp_output` with the video and audio encoders of OBS's own stream output. It starts after OBS's stream has started and stops with it.

Sound: the AAC encoder of OBS's stream when it runs, else one of our own for track 1.

A destination that fails or reconnects does not disturb the others. Dynamic bitrate is off, because the encoder is shared.

## Settings

OBS plugins that draw their own windows need Qt built with Microsoft's compiler. This one needs none: the Tools menu entries come from OBS's C interface, and `obs_frontend_open_source_properties` shows the properties of the private source as the settings window.

- Tools menu: "NTJ Vertical settings", "NTJ Vertical start / stop". A hotkey for start and stop.
- "Start and stop with OBS's stream" (on).
- The state of each destination is in the settings window.
- Stored in the folder of the OBS profile, next to OBS's own `service.json`, which holds OBS's stream key in the same way. Keys are never written to the log, and never into a scene collection, which people pass on.

## Not in the first version

HDR, HEVC and AV1 destinations, a recording of the vertical picture, chat, sign-in to platforms.
