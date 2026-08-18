# spdk-app-example

A starting point for writing an SPDK application, developed inside a VS
Code Dev Container built on top of the `spdk-dpdk-ubuntu` image.

## Prerequisites

1. Build and tag the base image, from the sibling `spdk-dpdk-ubuntu` repo:
   ```
   cd ../spdk-dpdk-ubuntu
   docker build -f Dockerfile-single -t spdk-dpdk-ubuntu:26.05-local .
   ```
   This project's `.devcontainer/Dockerfile` builds `FROM` that tag - rebuild
   it there whenever you want to pick up base image changes, then see
   [UPDATE.md](UPDATE.md) for how to get the dev container to actually use
   the new build (reopening alone won't do it).

2. Allocate hugepages on the host (same requirement as the base image):
   ```
   echo 1024 > /sys/kernel/mm/hugepages/hugepages-2048kB/nr_hugepages
   ```

3. Install VS Code's "Dev Containers" extension (`ms-vscode-remote.remote-containers`).

## Getting started

Open this folder in VS Code, then "Dev Containers: Reopen in Container"
(the Dev Containers extension also prompts for this automatically). First
launch builds SPDK inside the container (a few minutes); subsequent
launches skip that since it's already configured.

The container is started with `--privileged` and the hugepages/`/dev`
mounts from the base image's README, so the app can actually run against
real hugepages, not just compile.

## Project layout

- `src/main.c`, `src/Makefile` - the app itself. Adapted from SPDK's own
  `examples/bdev/hello_world/hello_bdev.c`: opens a bdev (`-b <name>`,
  default `aio0`), writes "Hello World!", reads it back, prints it, exits.
  The bdev itself isn't defined in code - it comes from whatever `-c
  <config.json>` is passed at startup (built into `spdk_app_start`), so the
  same binary works against a file-backed bdev for local testing or a real
  NVMe bdev just by pointing `-c` at a different config - see "Testing
  against a file" and "Using a real NVMe drive" below.
- `.devcontainer/` - the dev container definition. `setup.sh` builds SPDK
  once, then builds `src/` via `bear -- make`, which records the exact
  compile flags into `src/compile_commands.json` so IntelliSense resolves
  SPDK/DPDK headers correctly without a hand-maintained include path list.
- `.vscode/c_cpp_properties.json` - points the C/C++ extension at that
  `compile_commands.json`.

## Building

Once "Reopen in Container" has run, VS Code's integrated terminal
(`` Ctrl+` ``) is already running *inside* the container - no `docker exec`
needed, ever, for anything in this workflow.

To build: `Ctrl+Shift+B` (Terminal > Run Build Task), or manually:
```
cd src
make
./spdk-app-example
```
The build task (`.vscode/tasks.json`) runs `bear -- make` instead of plain
`make`, so `compile_commands.json` - and IntelliSense with it - stays in
sync on every build, not just the first one from `setup.sh`.

`--target-arch`/`-Dcpu_instruction_set` isn't a concern here the way it was
for the base image: the dev container is always built and run on the same
machine (whichever box has VS Code open), so `native` is correct and is
what SPDK's `./configure` defaults to in `setup.sh`.

## Testing against a file (no NVMe needed)

No device mapping or container restart is needed for this - it's just a
regular file on the container's filesystem, and SPDK's AIO bdev module
treats any file as raw block storage. Verified working end to end (real
write + readback) with these exact steps.

1. Create a backing file. `dd` (not `truncate`) so it's fully allocated,
   not sparse - AIO bdev uses O_DIRECT, which can behave inconsistently
   against unallocated regions of a sparse file on some filesystem/kernel
   combinations:
   ```
   mkdir -p testdata
   dd if=/dev/zero of=testdata/test-disk.img bs=1M count=64
   ```
   Put it under the project folder (as above) rather than somewhere like
   `/tmp`, so it survives a container *rebuild* - a plain restart/reopen
   keeps the whole container filesystem regardless, but a rebuild starts
   fresh from the image.

2. Point a JSON config at it:
   ```
   cat > testdata/aio_bdev.json << 'EOF'
   {
     "subsystems": [
       {
         "subsystem": "bdev",
         "config": [
           {
             "method": "bdev_aio_create",
             "params": {
               "name": "aio0",
               "filename": "/workspaces/spdk-app-example/testdata/test-disk.img",
               "block_size": 512
             }
           }
         ]
       }
     ]
   }
   EOF
   ```

3. Run the app against it:
   ```
   cd src
   ./spdk-app-example -c ../testdata/aio_bdev.json -b aio0
   ```
   Expect to see `Read string from bdev : Hello World!` in the log output -
   that's a real write followed by a real read, not a stub.

You can also poke at a file-backed bdev interactively without running your
own app at all, using SPDK's own `spdk_tgt` binary plus `scripts/rpc.py`:
```
/workspace/spdk_package/bin/spdk_tgt -m 0x1 &
/workspace/spdk/scripts/rpc.py bdev_aio_create testdata/test-disk.img aio0 512
/workspace/spdk/scripts/rpc.py bdev_get_bdevs -b aio0
```

## Using a real NVMe drive

Verified working end to end against a real NVMe drive behind a
Thunderbolt/USB4 enclosure (see the sibling project's `THUNDERBOLT.md` for
the full story on getting native PCIe tunneling to work on that hardware -
not relevant here once the drive is enumerated).

**Do not use `scripts/setup.sh`/`scripts/setup.sh config` for this.** It
has a real bug: its `lspci` helper script hangs in an infinite retry loop
when invoked non-interactively (broken path resolution when calling back
into `rpc.py`), which caused a genuine host OOM in testing. It's also
overkill here - it rebinds NVMe controllers system-wide by default
(dangerous if the machine's own boot/root drive happens to be NVMe unless
carefully scoped via `PCI_ALLOWED`). Bind manually instead; it's three
sysfs writes.

1. IOMMU must be on - a host/kernel-level prerequisite, not something a
   container can enable. Add `intel_iommu=on iommu=pt` (Intel) or
   `amd_iommu=on` (AMD) to the kernel's boot parameters and reboot if not
   already enabled.

2. Identify the drive's PCI address (`lspci | grep -i nvme`), confirm it's
   not your boot disk (`readlink -f /sys/block/<dev>/device/device` vs.
   `findmnt / -o SOURCE`), then bind it to `vfio-pci` manually, scoped to
   just that address. This can be run from inside this dev container -
   it's already `--privileged` with the host's `/dev` bind-mounted (see
   `.devcontainer/devcontainer.json`), which is what a real NVMe drive
   needs too, same as the hugepages mount:
   ```
   echo 0000:XX:00.0 | sudo tee /sys/bus/pci/drivers/nvme/unbind
   sudo modprobe vfio_pci
   echo "<vendor> <device>" | sudo tee /sys/bus/pci/drivers/vfio-pci/new_id
   echo 0000:XX:00.0 | sudo tee /sys/bus/pci/drivers/vfio-pci/bind
   ```
   (`new_id` alone won't rebind an already-enumerated device - the final
   explicit `bind` is required.) Vendor/device IDs are the four hex digits
   each shown by `lspci -n -s 0000:XX:00.0`. No devcontainer changes or
   container restart needed - the resulting `/dev/vfio/*` device node
   appears under the existing `-v /dev:/dev` mount immediately, the same
   live-mount reasoning as the hugepages setup.

3. Point a JSON config at the PCI address instead of a file:
   ```
   {
     "subsystems": [
       {
         "subsystem": "bdev",
         "config": [
           {
             "method": "bdev_nvme_attach_controller",
             "params": {
               "name": "nvme0",
               "trtype": "PCIe",
               "traddr": "0000:XX:00.0"
             }
           }
         ]
       }
     ]
   }
   ```
   This produces a bdev named `nvme0n1` (controller name + namespace
   number), not `nvme0` itself - that's the name to pass to `-b`.

4. Run the app exactly as before, just against the new config and bdev
   name:
   ```
   ./spdk-app-example -c ../testdata/nvme_bdev.json -b nvme0n1
   ```
   Confirmed working (Samsung SSD 990 PRO behind a Thunderbolt enclosure,
   `traddr 0000:05:00.0`): `spdk_bdev_open_ext` attaches the controller,
   the write completes, and the readback prints `Read string from bdev :
   Hello World!` - a real round trip through vfio-pci, not a stub.
   **This overwrites LBA 0 of the real drive** (destroys any existing
   partition table there) - only run it against a drive you're OK
   wiping.

## Packaging for deployment

This setup is for development - the container has the full SPDK/DPDK
source tree and build toolchain in it, which you don't want in something
you ship. Once there's real application logic here, the next step is a
separate, slim Dockerfile that copies in `src/`, builds it against the
base image, and copies only the compiled binary (plus its runtime .so
files) into a fresh minimal image - ask for that when you're ready for it.
