# Redmi Note 8 Pro (begonia, MT6785): Linux 5.10 bring-up

**Status: experimental work in progress. Not usable as a daily kernel. Boots only as far as Android's init.**

Base: Google `android13-5.10-lts` at 5.10.276, plus bring-up changes for the MediaTek MT6785 (Helio G90T).
Goal: boot Android on a 5.10 kernel. This is a learning project, and help is very welcome.

## What works (verified from boot logs on a real device)

- The bootloader (LK) loads the kernel and it reaches userspace.
- Android's first-stage init runs.
- UFS storage works: the stock `ufs-mediatek` driver, plus a boot-time device-tree fixup that removes clock and regulator properties no driver here can provide.
- Partitions are enumerated, `/metadata` (ext4) mounts, the system partitions mount, and second-stage init and `apexd-bootstrap` run.

## What does not work, or is untested

- No display, USB, touch, audio, GPU, modem, Wi-Fi or charging drivers (nothing ported yet).
- Android does not reach the UI.
- The newest config (filesystem security labels, binder, cgroups, seccomp, namespaces) has been built but **not tested on hardware yet**.

## Known issues / help wanted

1. **Device tree.** The kernel appears to use the bootloader's device tree (vendor 4.14 style, e.g. `mediatek,ufshci`), not the DTB appended to the kernel image. A runtime fixup in `arch/arm64/kernel/setup.c` works around it. A proper DT is needed.
2. **UFS PHY and clocks** rely on the state the bootloader leaves behind. `mediatek,ufs_mphy` has no matching driver (`phy-mtk-ufs` matches `mediatek,mt8183-ufsphy`).
3. **Vendor drivers to port from the 4.14 tree:** clocks (MT6785), pinctrl, PMIC/regulators, then display, USB, input, etc.
4. **Debug code** is mixed into the tree (see below) and must be removed or moved behind a Kconfig option before anything is upstreamed.
5. The test config is a tiny config plus options added one at a time. A cleaner base config (for example derived from the Android common `gki_defconfig`) is an open question.

## Debug facilities (bring-up only, remove for production)

There is no UART, so progress is read through RAM that survives a warm reset. The bootloader reserves a ramoops region and passes it on the kernel command line (`ramoops.mem_address=0x4d010000`, size `0xe0000`).

- `arch/arm64/kernel/head.S`: writes a marker and boot-register snapshot into that region before the MMU is on.
- `arch/arm64/kernel/setup.c`: a tiny console keeps the last 4000 bytes of kernel log, copies them into the region on panic and every 2 s, dumps UFS device and driver state, and removes UFS clock and regulator properties at boot.
- `init/main.c`, `kernel/panic.c`: progress markers and a hook into the panic path.
- `kernel/printk/printk.c`: `/dev/kmsg` rate limit disabled (otherwise init's messages are dropped).
- `drivers/base/dd.c`: `#define DEBUG` (very noisy).
- `drivers/scsi/ufs/ufs-mediatek.c`: also matches the vendor compatible `mediatek,ufshci`, plus debug prints.

After a crash, boot recovery (hold **Vol+**; **Vol-** is fastboot) and read `/sys/fs/pstore/console-ramoops`.
Use only warm resets: a power-off or fastboot route loses the RAM contents.

## Build (Arch Linux, Neutron Clang)

    export PATH=/path/to/neutron-clang/bin:$PATH
    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 HOSTCC=clang CROSS_COMPILE=aarch64-linux-gnu- begonia_defconfig
    make -j4 O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 HOSTCC=clang CROSS_COMPILE=aarch64-linux-gnu- Image.gz

Package with AnyKernel3 (only the kernel is replaced inside your existing boot image).
The boot image header must keep its original kernel address (`0x40080000`).

## Testing: at your own risk

- **Back up your boot partition and your data first.** This kernel mounts real partitions read-write.
- It has only been tried on a NothingOS port with an unlocked bootloader and a custom recovery.

## Reporting problems

- **Never post logs that contain device identifiers.** The kernel command line includes `androidboot.serialno`, `androidboot.chipid` and `androidboot.cpuid`. Remove those, plus IMEI, MAC addresses and account data.

## Credits and license

GPL-2.0, like the Linux kernel. Based on Google's Android Common Kernel, the Nova Kernels MT6785 tree (4.14), and MediaTek and Xiaomi vendor sources. No proprietary blobs are included.
