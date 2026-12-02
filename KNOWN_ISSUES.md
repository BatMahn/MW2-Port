# Known issues

Open issues in the port. Technical details and evidence are in [ASSUMPTIONS.md](ASSUMPTIONS.md) and
[the DOS parity audit](docs/AUDIT_DOS.md).

## Open
- **Direct3D 12 on Radeon 9060**. A Windows player reported a driver reset about a second
  after loading a mission with the DOS look. Vulkan worked on the same system.
  Select Vulkan in Combat Variables to keep playing. The mission and Radeon driver version
  are still unknown.
- **DOS mission parity**. The opening captures agree in 48 of 49 scenarios. Bone Machine
  retains the requested turret and reserve guards. At the recorded frame cadence, all 48 other
  stationary captures match every random draw through two minutes or the end of the capture.
  The driven second Wolf Trial and fourth Cadet Training mission match all recorded draws and
  both debrief files. On Sable Flame the driven Timber Wolf matches the turn over the ridge,
  landing, and autopilot disengagement on target selection. Sustained autopilot reaches
  the original stopping point and matches its random draws through roughly 136 seconds.
  Later combat still diverges, and other approaches and frame schedules need coverage.
  The alternate Jill, Mary and Aquiline Fire captures also match. All ten configured
  Instant Action replays match the original's random draws through 60 seconds.
  Two paired target display captures at 640 × 480 match the original pixel for pixel.
  Two Wolf Trial Satellite View captures match about 99.98% of the original pixels.
  The paired 500 m captures on the first trial match pixel for pixel.
  [DOS parity audit](docs/AUDIT_DOS.md)
- **Titanium simulation**. The 8-bit and 16-bit editions use their original combat tables. All 54
  single-player scenes pass the objective sweep with each disc archive. Isolated firing routines
  match both DLLs. Full mission comparisons in the original Windows game and live NetMech
  sessions still need verification. Apache and Cali pass with local AI opponents using the
  configured Titanium game data.
- **Classic Mac build (ALPHA)** - new, and has had almost no testing on a real PowerPC Mac: crashes, sound / music
  (QuickTime's synthesizer is untested) and display problems are expected. docs/CARBON.md lists what still needs
  checking on real hardware.
- **3Dfx and S3 looks**. Equal-depth training flags now use the visible polygon sort order. Paired native
  captures are needed to confirm the first texture upload across different approaches.
- **Rendition look**. The GPU renderer uses an RGB565 frame when the device supports it. Antialiased lines,
  hardware dithering, and 8-bit fog precision remain open.

## Other
- **Graphics interfaces** - the game draws through SDL3's GPU API (Direct3D 12 / Vulkan on Windows, Vulkan on Linux,
  Metal on macOS). Vulkan is tested with Mesa's software driver, and Metal runs on Apple Silicon. Direct3D 12
  builds in CI and still needs controlled testing on Windows hardware. Cards without Direct3D 12 or
  Vulkan (older than the GeForce GTX 600 / Radeon HD 7700 / Intel Haswell) can't run the normal builds: they need the
  legacy build.
- **Legacy build (Windows XP, OpenGL 1.2)** - not yet tested on real Windows XP hardware or a real OpenGL 1.x driver: it is
  built and its imports checked against XP SP3, and its pictures are compared with the normal renderer's on Mesa's
  software OpenGL only. Its renderer approximates a few per-pixel details (docs/RENDERER_GL12.md): a point light's
  direction per corner and polygons cut by the near plane in the DOS look. It runs without multisampling.
- **Roland SC-55 menu music (v1.1.3)** - built and its path tested with stub ROM files only: no SC-55 firmware was
  available, so the emulated unit's actual sound, its boot time (the port waits 1 s of emulated time, then sends a GS
  reset) and its CPU use with the real firmware are untested. Report the start-up line (`menu music Roland ...`), how
  the music sounds and whether it stutters, with your CPU.
- **macOS downloads** - the app isn't notarised: run `xattr -dr com.apple.quarantine "MechWarrior 2.app"` once (README).

