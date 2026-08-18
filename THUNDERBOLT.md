# Thunderbolt NVMe enclosure - native PCIe tunneling: SOLVED

**Update 2026-08-18: fixed.** Native PCIe tunneling now works reliably.
Root cause was `pcie_ports=native` (OS controls PCIe port services
instead of firmware) combined with cold-booting *without* the enclosure
plugged in, then hotplugging it in after the OS is up. See "BREAKTHROUGH"
section below for the full recipe and evidence. The rest of this document
below is kept as-is as a record of the (extensive) dead ends first - it's
still useful background on what *doesn't* matter (ASPM, power management,
vfio-pci itself was never the problem, etc).

**If you're reading this fresh**, skip straight to "BREAKTHROUGH:
pcie_ports=native + pci=noaer + post-boot hotplug" below and use that
recipe. Everything under "What we tried" / "Root cause assessment" /
"JMicron USB fallback" is superseded, kept only for history.

---

Original notes from an extended troubleshooting session trying to get an
ORICO 80Gbps M.2 NVMe enclosure working via native Thunderbolt/USB4 PCIe
tunneling, for real hardware-backed SPDK storage testing.

**Working alternative used during troubleshooting:** the enclosure falls
back to a JMicron USB-to-NVMe bridge chip (plain USB mass storage, not
native PCIe) at least some of the time. Use `bdev_aio` pointed at the
resulting `/dev/sdX` device instead of `bdev_nvme` - real
physical-drive-backed storage, just not via kernel-bypass PCIe. See
"JMicron USB fallback" below. No longer needed now that native tunneling
works, but left in case of regressions.

## BREAKTHROUGH: pcie_ports=native + pci=noaer + post-boot hotplug

### The recipe

1. Boot GRUB kernel params include `pcie_ports=native pci=noaer` (on top
   of the pre-existing `intel_iommu=on iommu=pt
   nvme_core.default_ps_max_latency_us=0 pcie_aspm=off pcie_port_pm=off`
   from earlier troubleshooting). Full line that worked:
   ```
   BOOT_IMAGE=/vmlinuz-6.8.0-136-generic root=/dev/mapper/ubuntu--vg-ubuntu--lv ro
   intel_iommu=on iommu=pt nvme_core.default_ps_max_latency_us=0 pcie_aspm=off
   pcie_port_pm=off pcie_ports=native pci=noaer
   ```
   Set via `/etc/default/grub` `GRUB_CMDLINE_LINUX_DEFAULT`, then
   `sudo update-grub`.
2. **Enclosure must be unplugged during boot.** Cold-boot (or hard reset)
   with the Thunderbolt cable disconnected.
3. Once the OS is fully up, plug the enclosure in. It enumerates cleanly
   via **native PCIe hotplug** (`pciehp`), not through the Thunderbolt
   security/bolt layer.

### How this was found

`pcie_ports=native` alone (added first) initially looked like it made
things *worse* - the switch chip (`03:00.0`) started showing a real
`rev 85` (versus the garbage `rev ff` from all earlier attempts) but the
downstream port and NVMe endpoint (`04:00.0`/`05:00.0`) vanished from
`lspci` entirely. `dmesg` explained why: real, previously-hidden DPC
(Downstream Port Containment) events were firing -
`pcieport 0000:00:07.0: DPC: containment event, status:0x1f01: unmasked
uncorrectable error detected` (repeated ~15x) - because `pcie_ports=native`
also handed AER control to the OS (previously retained by firmware per
ACPI `_OSC`), and DPC auto-isolates a link on uncorrectable error.

Adding `pci=noaer` on top (to stop DPC from reacting) did **not** by
itself bring the topology back on the next reboot - still nothing past
`02:00.0` in `lspci`, `boltctl` still showed only the unrelated DM9002QN
peripheral. This looked like a dead end.

The actual fix was incidental: a hard reset was needed (unrelated reason),
and the enclosure was unplugged during that boot and only plugged back in
afterward - rather than being connected across the reboot as in every
previous test. With `pcie_ports=native pci=noaer` already active, that
post-boot hotplug enumerated the full chain cleanly:
```
00:07.0 PCI bridge: Intel Alder Lake-P Thunderbolt 4 Root Port #0 (rev 02)
02:00.0 Non-Volatile memory controller: Samsung a80c   <- boot disk
03:00.0 PCI bridge: Intel 5786 (rev 85)                <- TB switch upstream
04:00.0 PCI bridge: Intel 5786 (rev 85)                <- TB switch downstream
05:00.0 Non-Volatile memory controller: Samsung a80c   <- enclosure drive
```
`lsblk` showed `nvme1n1` with serial `S73VNU0X312990M` - the exact
enclosure drive documented below - with its real GPT partitions (16M +
931.5G) visible. A 200MiB `dd` read (`sudo dd if=/dev/nvme1n1 of=/dev/null
bs=1M count=200`) completed cleanly with no errors, and `sudo dmesg -T`
showed a fully clean hotplug sequence with zero AER/DPC/error lines -
just standard `pciehp` slot-enable and `nvme nvme1: pci function
0000:05:00.0` messages.

Note `boltctl list` still does **not** show the enclosure even in the
working state - only the unrelated DM9002QN peripheral. That's expected:
with `pcie_ports=native`, the kernel's native `pciehp` hotplug driver
handles the port, not `thunderbolt.ko`'s bolt/security-domain tunnel
manager, so the enclosure never enters bolt's device list at all. Don't
use `boltctl` to check enclosure status anymore - use `lspci`/`lsblk`.

### Working theory for *why* pre-plugged failed

The BIOS `poweron timeout` setting (shortened to 500ms earlier in
troubleshooting just to get anything to enumerate at POST at all) is
likely too narrow a window for the Thunderbolt switch to fully link-train
during firmware POST. If the enclosure is physically connected at cold
boot, the firmware's own PCIe scan may race that training window and
leave the switch in a half-initialized state (matching the `rev ff`
symptom seen throughout this doc) that persists into the OS. Booting with
it unplugged skips firmware PCIe enumeration of it entirely; the
post-boot hotplug then goes through the OS's own `pciehp` state machine
end to end with no BIOS race involved. Not confirmed by direct testing
(e.g. never tried "plug in before boot with `pcie_ports=native pci=noaer`
already active" as a controlled comparison) but consistent with all
observed evidence.

### Confirmed: SPDK userspace I/O works too

Re-tested `spdk_nvme_identify` against `0000:05:00.0` after binding it to
`vfio-pci` (unbind from `nvme` first - it was actively claimed after the
kernel-driver read test above - then `modprobe vfio_pci`, `new_id`, and an
explicit `echo 0000:05:00.0 | sudo tee /sys/bus/pci/drivers/vfio-pci/bind`
since `new_id` alone doesn't rebind an already-unbound device). Returned
full identify output instantly - no hang, unlike every prior attempt in
this doc. Confirmed: `Serial Number: S73VNU0X312990M`, `Model Number:
Samsung SSD 990 PRO 1TB`, `Subsystem NQN:
nqn.1994-11.com.samsung:nvme:990PRO:M.2:S73VNU0X312990M`. Native PCIe
tunneling is fully working for both the kernel driver and SPDK's
userspace driver now. Real NVMe hardware is available for SPDK app
testing going forward - no need for the JMicron/`bdev_aio` fallback
unless this regresses.

## Hardware involved

- **Enclosure**: ORICO 80Gbps M.2 NVMe SSD Enclosure, PCIe 5.0 -
  USB4v2/Thunderbolt 5 class silicon (80Gbps implies this generation;
  TB3/TB4/USB4v1 top out at 40Gbps).
- **Drive inside**: Samsung SSD 990 PRO 1TB, serial `S73VNU0X312990M`.
- **Enclosure's PCIe switch chip**: `8086:5786` (Intel vendor ID),
  enumerates as a PCIe Switch Upstream Port + multiple Downstream Ports.
- **Enclosure's retimer**: `8087:15ee`.
- **NVMe controller** (behind the switch): `144d:a80c` (Samsung).
- **JMicron USB fallback bridge**: `152d:0580` (JMicron Technology Corp.),
  shows up in `lsusb` only when the enclosure falls back to USB mode.
- **Test host #1**: UP Xtreme i12 board (192.168.0.127), Alder Lake-P,
  Intel Thunderbolt 4 host controller (40Gbps cap - can't exceed this
  regardless of the enclosure's 80Gbps rating). BIOS `UXRPAM12`
  (04/12/2024) at last check; `UXRPAM19` exists (see "BIOS update"
  below).
- **Test host #2**: local Dell laptop, also Alder Lake-P / Thunderbolt 4.
- **Test host #3**: a Windows machine (unspecified) - **worked
  correctly**. Drive was blank/unformatted; formatted successfully under
  Windows. This is the key evidence the hardware itself is not at fault.

## The actual symptom

PCIe topology enumerates correctly - switch upstream/downstream ports and
the NVMe endpoint all show up, with a BAR assigned:
```
pci 0000:03:00.0: [8086:5786] type 01 class 0x060400 PCIe Switch Upstream Port
pci 0000:04:00.0: [8086:5786] type 01 class 0x060400 PCIe Switch Downstream Port
pci 0000:05:00.0: [144d:a80c] type 00 class 0x010802 PCIe Endpoint
pci 0000:05:00.0: BAR 0 [mem 0x82000000-0x82003fff 64bit]
```
But `lspci` shows the endpoint's config space as garbage:
```
05:00.0 Non-Volatile memory controller: Samsung Electronics Co Ltd Device a80c (rev ff) (prog-if ff)
	!!! Unknown header type 7f
```
The kernel `nvme` driver binds and creates `/dev/nvmeN`, but ~31.7 seconds
later:
```
nvme nvme1: Try "nvme_core.default_ps_max_latency_us=0 pcie_aspm=off pcie_port_pm=off" and report a bug
nvme 0000:05:00.0: Unable to change power state from D3cold to D0, device inaccessible
```
The resulting block device shows 0-byte size. Sometimes the kernel's
partition-table scan still manages to read real, valid partition data
directly off the drive (seen once, after the drive had been formatted
under Windows - GPT layout 16M + rest, the classic Windows MSR + data
partition split) even though the top-level capacity query fails - some
low-level I/O clearly still gets through even in the "broken" state.

## What we tried (all on the UP Xtreme i12 unless noted)

| Attempt | Result |
|---|---|
| Kernel 5.15 -> 6.8 (`linux-generic-hwe-22.04`) | **Fixed** a distinct, earlier failure: 5.15's Thunderbolt driver didn't recognize the `8086:5786` switch chip at all (`unsupported switch device id`) and tore the tunnel down. 6.8 recognizes it correctly. Real, confirmed progress - but the D3cold issue (a separate, later failure) remained. |
| `pcie_aspm=off pcie_port_pm=off nvme_core.default_ps_max_latency_us=0` (the kernel's own suggested boot params) | No effect. Confirmed active via `/proc/cmdline` and `dmesg` ("PCIe ASPM is disabled"), identical failure still occurred. |
| `d3cold_allowed=0` on the PCI chain (`00:07.0`/`03:00.0`/`04:00.0`/`05:00.0`) | Inconclusive - kept getting wiped out by `remove`+`rescan` (which recreates the device objects with default sysfs values). Never got a clean test with it properly held across a fresh probe. |
| `thunderbolt.host_reset=0` (module reload: `modprobe -r thunderbolt && modprobe thunderbolt host_reset=0`) | Inconclusive - session moved on before confirming the result; a later BIOS-test reboot wiped the runtime module reload anyway. |
| BIOS "OS native resource balance" (relates to ACPI `_OSC` PCIeHotplug negotiation - board reported `platform does not support [PCIeHotplug SHPCHotplug PME AER]` before this) enabled, power-on timeout tried at 500/2000/500 | No effect on the core D3cold failure. `_OSC` line disappeared from `dmesg` after enabling it (possibly full control now granted silently) but didn't change the outcome. |
| Physical unplug/replug | Refreshes the Thunderbolt *link* layer only (`retimer disconnected`/`new device found` messages) - does **not** cascade to rebuild the PCIe portion (`03:00.0`/`04:00.0`/`05:00.0` stay in their stale state). |
| Manual `remove` + `rescan` of the PCI chain after a replug | No effect - same failure on the fresh probe. |
| AAEON BIOS update `UXRPAM12` -> `UXRPAM19` | **Not applied.** Read the full changelog (`History.txt` in the update package) covering every version in between - nothing about Thunderbolt/USB4/NVMe/power anywhere. Also this specific update reflashes the Intel Management Engine firmware (`/ME` flag in the AFU flash command), a materially higher-risk procedure than a normal BIOS flash, requiring a precise "enable ME FW Image Re-Flash setting -> reboot -> EFI shell -> run go.nsh in that same session" sequence. Decided not worth the risk for a changelog with no relevant fixes. |
| Binding to `vfio-pci` instead of the kernel `nvme` driver | First several attempts failed with `driver_override=vfio-pci` + `drivers_probe` - **turned out to be because the `vfio_pci` kernel module wasn't loaded at all**, not a deeper issue. Once `sudo modprobe vfio_pci` was run and `echo "144d a80c" | sudo tee /sys/bus/pci/drivers/vfio-pci/new_id` was used instead, it **bound successfully** (`Kernel driver in use: vfio-pci`, real `/dev/vfio/21` node created). `new_id` also has the practical advantage of surviving device `remove`/`rescan` cycles, unlike `driver_override` which resets each time. |
| `spdk_nvme_identify -r "trtype:PCIe traddr:0000:05:00.0"` against the `vfio-pci`-bound device | **Hung indefinitely**, 98.9% CPU, zero output, in both a heavily-used container and a completely fresh one (SPDK freshly rebuilt) with hugepages properly allocated. Killed after ~3+ minutes. `lspci` still showed `rev ff` even while `vfio-pci` had the device bound - this is the key data point that this isn't a `vfio-pci`-specific bug (see "Root cause assessment"). |
| Same enclosure on a second Linux machine (Dell laptop, kernel 5.15) | Intermittent. First attempt: fell back to JMicron USB mode successfully (see below). Later attempts: nothing detected at all (no PCIe entry, no USB fallback, no `boltctl` entry) - possibly a marginal cable/port issue, since the exact same hardware gave different results across attempts with nothing else changed. |
| Same drive/enclosure on a Windows machine | **Worked correctly.** Proves the hardware itself isn't at fault. |

## Root cause assessment

**Most likely: a Linux kernel `thunderbolt.ko` tunnel-management issue for
this specific USB4v2/Thunderbolt 5 generation controller/retimer
(`8086:5786` switch + `8087:15ee` retimer), not a bug in any specific
downstream driver.**

Reasoning: two independent, differently-implemented NVMe drivers - the
Linux kernel's `nvme.ko` and SPDK's own userspace driver over `vfio-pci` -
both hit conceptually the same wall (device claims to exist, but never
properly responds to the controller-enable/power-up handshake). `vfio-pci`
itself bound successfully (it only needs to read BAR sizes etc., which
apparently worked well enough), but `lspci` still showed corrupted config
space (`rev ff`) the whole time it was bound, and real protocol I/O
through it hung exactly like the kernel driver's D3cold failure. That
points at the PCIe tunnel itself - the layer *underneath* both drivers -
not reliably delivering config-space/MMIO access, rather than a bug in
either specific driver. Windows working fine with the same hardware
supports this: it very likely has a more mature tunnel-management
implementation for this newer silicon than Linux's `thunderbolt.ko`
currently does. Note also the host's own Thunderbolt controller is
Thunderbolt 4 (40Gbps) while the enclosure is USB4v2/TB5-class (80Gbps) -
a generation mismatch that backward-compatibility negotiation should in
principle handle gracefully, but may be relevant to what's going wrong.

Explicitly ruled out: generic PCIe ASPM (disabled, no effect), PCIe port
power management (disabled, no effect), NVMe APST latency (disabled, no
effect), a `vfio-pci`-specific driver bug (ruled out by the reasoning
above), a hardware fault (ruled out by the Windows test), BIOS PCIe
hotplug resource delegation (enabled, no effect).

## JMicron USB fallback (the working path for now)

The enclosure can present itself via a JMicron `152d:0580` USB-to-NVMe
bridge chip instead of native PCIe tunneling - plain USB mass storage
(UAS), shows up as a normal `/dev/sdX` block device. This is old, mature,
well-supported hardware/driver territory, unlike the native path above.

Observed to be **inconsistent** - worked on the first attempt on the Dell
laptop, didn't on later attempts with nothing else changed. Try a few
times / reseat the cable if it doesn't show up immediately; there's no
known trigger for why it works some times and not others.

For SPDK: this device isn't visible as a PCIe NVMe controller at all in
this mode (the bridge chip translates everything to generic SCSI), so
`bdev_nvme` won't see it. Use `bdev_aio` instead, pointed at the real
device path:
```
bdev_aio_create /dev/sdX aio0 512
```
Same mechanism as the file-backed testing described in this project's
main README - just point it at the real block device instead of a
regular file.

## Useful commands for next time

Identify the enclosure's PCI address vs. any boot disk **before touching
anything** - always confirm by PCI ancestry, not by `nvmeN` device number,
which is not stable across boots when multiple NVMe controllers are
present:
```
readlink -f /sys/block/<device>/device/device
findmnt / -o SOURCE      # confirms which one is actually the boot disk
```

The `vfio-pci` bind sequence that actually worked (module must be loaded
first - check with `lsmod | grep vfio_pci`):
```
sudo modprobe vfio_pci
echo "144d a80c" | sudo tee /sys/bus/pci/drivers/vfio-pci/new_id
```

Check for a kernel newer than the 6.8 HWE package already tried:
```
apt-cache policy linux-generic-hwe-22.04
```
or check Ubuntu's mainline kernel builds (kernel.ubuntu.com/mainline) for
something past 6.8 - lower risk than a full distro upgrade, and a full
`do-release-upgrade` to 24.04 likely wouldn't even yield a newer kernel
than what HWE already provides (22.04's HWE tracks 24.04's GA kernel).

AAEON UP Xtreme i12 BIOS advanced-menu password: `upassw0rd` (documented
default for AAEON/UP boards). RTC battery pull resets BIOS to defaults
(including clearing any custom password) if ever needed.

Persist hugepages across reboots (this kept getting lost across the many
reboots this session - the `/etc/sysctl.d/99-hugepages.conf` file was
never actually created despite being planned early on; do this properly
next time):
```
echo "vm.nr_hugepages=1024" | sudo tee /etc/sysctl.d/99-hugepages.conf
sudo sysctl -p /etc/sysctl.d/99-hugepages.conf
```

## What to try next time (in ~6 months, or whenever)

1. Check for a kernel newer than 6.8 first (mainline build or updated
   HWE package) - re-run the exact same test sequence and see if the
   D3cold failure is now also fixed, the same way the switch-recognition
   issue was fixed between 5.15 and 6.8.
2. If still broken, try enabling verbose Thunderbolt subsystem debug
   logging (`dyndbg` for the `thunderbolt` module) for more specific
   diagnostics than a plain `dmesg` gives.
3. Try the other Thunderbolt root port on the UP Xtreme i12
   (`00:07.1`, only `00:07.0` was used this session).
4. Try a different Thunderbolt/USB4 cable, ideally a known-good
   short/high-spec one - the Dell laptop's inconsistent results hint at
   possible marginal-cable sensitivity, worth ruling out properly.
5. Check whether AAEON has released a newer BIOS by then with an
   actual Thunderbolt/USB4-related changelog entry (not just another ME
   firmware bump with unrelated fixes like `UXRPAM19` was).
