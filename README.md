# ntj-obs-vertical

An OBS Studio plugin that makes a vertical picture (9:16) next to the normal one and streams both to several destinations at once. It is built to cost as little as possible: free and open source (GPL-2.0-or-later, see [LICENSE](LICENSE)), OBS 33 on Windows.

**State: in development. There is no finished release yet; the working code follows here soon.** The design is in `docs/design.md`.

## What it does

- A vertical picture, either cut out of the normal program or arranged by hand in a scene of its own.
- Several destinations (RTMP and RTMPS) for the vertical picture, and more destinations for the normal one.
- One encoder for the vertical picture, whatever the number of destinations. The extra destinations of the normal picture use the encoder that OBS already runs.
- Nothing runs while nothing is sent.

## Build

```bash
./build.sh            # Linux tests, Windows DLL, installer
./build.sh linux      # tests only
```

Everything runs in memory-capped Docker containers. Results are in `dist/` (git-ignored).
