# PS5 port tooling: the build image and the probe title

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
| `log_server.py` | receives the log on your PC |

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
