# PS5 port tooling: the build image, the probe title and the Kirby build

Two titles come out of this folder: **the probe** (below), which checked the console for what the port needs, and
**Kirby Air Riders** itself (next section), built from your own release install. `docs/PS5-PORT.md` has the plan
and where it stands.

## Kirby Air Riders (stage 1: the game runs off-screen)

What you need: this repository checked out, the build image and stack from the probe's steps below (`all` once),
and your Kirby Air Riders release install (the folder with `kar-launcher.exe`, after **Build** has finished; its
`build\lift` is the game code lifted from your dump).

1. In this folder, add your install folder to `.env` (beside `LOG_HOST`):

   ```powershell
   Add-Content .env "KAR_INSTALL=C:\path\to\kar-ns2-recomp-0.1.5-windows-x64"
   ```

2. Build:

   ```powershell
   docker compose build
   docker compose run --rm kar-ps5 kar
   ```

   The first run compiles the runtime and about 1,850 files of game code: tens of minutes. Later runs only
   recompile what changed. The title folder is `out\PPSA97292` (without the RomFS).

3. With ps5upload, copy `out\PPSA97292` to `/data/homebrew/PPSA97292`, and once, the `romfs` folder of your install
   to `/data/homebrew/PPSA97292/romfs`.

4. Start `python log_server.py`, then **KAR Recomp** from the home screen. The game's log arrives on your PC (and is
   kept in `logs\`); it is also written to `/data/homebrew/PPSA97292/work/logs` on the console.

Stage 1 has no picture: the game runs with the runtime's own renderer, off-screen, until its first problem. The
log says how far it got.

## The probe

Before porting the Kirby Air Riders recomp (kar-ns2-recomp) to the PS5, this checks the
two things the port depends on, on your own console:

1. **The toolchain.** A PS5 homebrew title built with RADV (Mesa's Vulkan driver for the
   PS5) starts on your console and draws. The probe title is PS5_VulkanTemplate's 3D
   starter, a lit lantern you can turn with the left stick.
2. **What the recomp's runtime needs.** Before drawing, the probe tests the memory layout
   the lifted game code assumes (fixed addresses, a heap of several GiB, memory seen at
   two addresses), catching write faults, 64 threads, file read speed and clocks. It sends
   one PASS/FAIL line per check to your PC.

No game files are involved in this step.

## What's here

| | |
|---|---|
| `docker/Dockerfile`, `compose.yaml` | the build image (Arch Linux, the host the PS5 Vulkan stack is developed on) |
| `scripts/` | clone and build the stack, make the title, add the probe, build it |
| `probe/` | the probe: `recomp_probe.cpp` (the checks), `log_sink.cpp` (log to your PC) |
| `log_server.py` | receives the log on your PC (the probe's and the game's) |
| `scripts/build-kar.sh`, `link-kar.sh`, `lift_ninja.py`, `title_files.py` | the Kirby build (`kar`) |
| `scripts/symbolize.sh` | names the host frames of a crash report (`eboot.bin+0x...`) from the last kar build |
| `title/` | the Kirby title's start (`kar_main.cpp`) and `launch.env` |

## 1. Build (on your Docker PC)

From this folder (`tools\ps5` in the repository), in PowerShell (or a shell on Linux):

```powershell
mkdir out
Set-Content .env "LOG_HOST=192.168.1.50"   # this PC's LAN address; compose reads .env every run
docker compose build
docker compose run --rm kar-ps5 all
```

The first `all` clones PS5_VulkanTemplate, PS5_Vulkan, PS5_Mesa and PS5_PayloadSDK and
builds RADV. **Expect an hour or more and 20–30 GB of disk.** Everything is kept in the
`kar-ps5-work` Docker volume, so later builds take a minute or two:

```powershell
docker compose run --rm kar-ps5 build
```

The finished title folder is `out\PPSA97291\`. If you didn't set `LOG_HOST`, put a file
named `log-host.txt` in that folder that holds your PC's address (for example
`192.168.1.50` or `192.168.1.50:9944`).

## 2. Start the log receiver (on your PC)

```powershell
python log_server.py
```

Allow it through the Windows firewall on your local network when asked. Each run is saved in
`logs\probe-<time>.txt`.

## 3. Copy the title to the PS5

1. Jailbreak as usual: WebKit autoloader with kstuff-ng, ShadowMountPlus, nanoDNS, elfldr
   and ps5upload.
2. With **ps5upload**, upload the whole `out\PPSA97291` folder to
   `/data/homebrew/PPSA97291` on the console.
3. Optional: to measure file reads, use ps5upload to put one large file (a few hundred MB,
   such as one of the game's RomFS files) in that folder, named `probe-data.bin`.

ShadowMountPlus mounts titles in `/data/homebrew`, so **KAR Recomp Probe** shows up on
the home screen.

## 4. Run it

Start **KAR Recomp Probe**. The log receiver prints the checks as they run, ending with
`DONE n passed, m failed`. Then the lantern scene should appear on the TV. Press OPTIONS
to quit.

Send back the `logs\probe-*.txt` file and tell me whether the lantern drew.

### If something goes wrong

- **No lines on the PC:** check `log-host.txt` and the firewall. The probe also writes
  every line to klog, so loading klogsrv (port 3232) and reading klog shows them.
- **The title closes during a check:** the last line in the log names the check that was
  running (the risky ones say `starting` first). That's a useful result too, so send it.
- **A step of the build fails:** send the last 50 lines of its output.

## What the results decide

| check | if it fails |
|---|---|
| `reserve` | the lifted code can't run at its own addresses; addresses need relocating at lift time (a big change in the recompiler) |
| `direct`, `heap` | the game's heap has to come from somewhere else, or be smaller |
| `alias`, `shm` | the runtime's alias region needs a different mechanism |
| `fault` | GPU write tracking needs a different method than page protection |
| `file` | tells us whether to stream RomFS straight from the title folder |
