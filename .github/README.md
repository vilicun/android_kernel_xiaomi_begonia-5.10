# Redmi Note 8 Pro (begonia, MT6785): Linux 5.10 bring-up

**Status: experimental bring-up. AOSP 16 reaches the lock screen on Linux 5.10.276 with the Xiaomi vendor.**

Base: Google `android13-5.10-lts` at 5.10.276, plus bring-up changes for the MediaTek MT6785 (Helio G90T).
Goal: boot Android on a 5.10 kernel. This is a learning project, and help is very welcome.

## Verified boot progress

### AOSP 16 vendor baseline

The tested phone uses retrofit dynamic partitions with `androidboot.super_partition=system`.
TWRP exposes logical `system` and `vendor` under `/dev/block/mapper`. The physical
partition named `system` contains the logical partition metadata.

The initial Xiaomi V12.5.15.0.RGGEUXM vendor test panicked in the Pox 4.14
Wi-Fi write path at 13.5 seconds. The caller was `wlan_assistant` and the
return address was `WIFI_write+0x6a0`. For bring-up, omit the stock
`vendor/lib/modules` directory and its init module loads, along with
`vendor/etc/init/init.wlan_drv.rc` and `vendor/etc/init/wlan_assistant.rc`.
This leaves Wi-Fi unavailable. Use modules built for the running kernel
before restoring those services.

With the revised vendor and Pox 4.14.357, Android reported
`sys.boot_completed=1` with Zygote, SurfaceFlinger, TEEI and Keymaster
running. SELinux was permissive. The same system and vendor with the FCM 6
5.10 kernel returned to TWRP twice in about a minute. Both pstore captures
matched the earlier Pox panic byte for byte, so the 5.10 failure is still
unidentified in those two captures.

### AOSP 16 APEX bootstrap on 5.10

A fresh enforcing 5.10 trace showed that `apexd` saw the generic `tmpfs`
label on `/dev/loop-control`. Removing Xiaomi's legacy
`/dev/loop-control(/.*)?` rule from the vendor file contexts alone still
left the device mislabeled. Apply [the init patch](../scripts/begonia-apex-init.patch)
from the AOSP tree root with `patch -p1 < /path/to/begonia-apex-init.patch`
before rebuilding the system image. The installed file is
`/system/etc/init/hw/init.rc`.

After init waited for the control node and restored the platform labels,
`apexd-bootstrap` exited with status 0 in 2.129 seconds. The next observed
stall was in the Microtrust switch thread on CPU 7 during stage 1.

### MT6360 and battery bring-up on 5.10

The live Begonia DT supplies a programmable I²C divider of 5. Buses 5
and 9 request 3.4 MHz. The legacy MT6785 path currently limits those
requests to 400 kHz while the high-speed sequence remains unimplemented.
The Type-C controller on bus 5 now returns chip ID `0x3493`.

The PMIC wrapper binds after its register map becomes available. The
MT6360 interrupt controller uses a separate DT node without a compatible
string. Once its IRQ domain is registered, the child drivers can probe
with the default firmware dependency checks. The battery driver defers
until the ID ADC is ready. On the test phone it read 738–739 mV and the
charger reported about 4.92 V on VBUS. The startup warning about an
unbalanced MIVR interrupt enable is gone.

### From Microtrust to the lock screen

The instrumented kernel entered the Microtrust stage 1 call
(`0xffffffffb4000007`) after `apexd-bootstrap` completed. Five seconds
later the TEE log ring still had zero size and producer counters. RCU
subsequently reported a stall in `teei_switch_thr`. A separate CPU 0
test and a test with both shared buffers below 2 GiB also stalled.

Keeping UART0 clocked during the Microtrust call resolved the stage 1 stall.
The next blockers were vendor library access from SurfaceFlinger and a
missing HIDL memory mapper. See [the vendor staging tool](../scripts/begonia-vndksp.py).
The 32-bit Zygote then aborted on a futex wait with ENOSYS. Enabling
`CONFIG_COMPAT_32BIT_TIME` restored these syscalls.

On the test handset, the owner saw the Android 16 lock screen after this
change. Recovery readback matched the locally packaged 5.10 boot image.
After the USB fixes, ADB connected automatically on the same Android 16
system and Xiaomi V12.5.15.0.RGGEUXM vendor. Live checks returned
`uname -r = 5.10.276+`, `sys.boot_completed=1` and SELinux enforcing.
Window policy showed the keyguard visible and unoccluded with the screen
on. Gatekeeper, Keystore2 and TEEI were running. The boot guard canceled
its recovery deadline at 49.44 seconds.

### Android USB

The bootloader supplies an OTG node with one USB 2.0 PHY and no speed
limit. MTU3 now defaults to high speed on this configuration. The first
gadget pullup releases the SMB1351 charger wait. The phone enumerated
with `sys.usb.state=adb` without toggling USB debugging.

The local AOSP userdebug GSI sets `persist.sys.usb.config=adb` and
`ro.adb.secure=0`. Use a trusted USB host during bring-up. This GSI
does not prompt to authorize a computer.

### MediaTek Gen4m Wi-Fi

The MT6785 connectivity stack (WMT plus the Gen4m WLAN driver with the AXI
HIF) is built in-tree from the verified MediaTek vendor sources. The
staging inputs stay reproducible through
[the Wi-Fi staging tool](../scripts/begonia-wifi.py) and its pinned patch;
the resulting driver sources are committed. The kernel uses the firmware
already present in the phone's `/vendor/firmware`; no blobs are added to
this repository.

The platform driver binds `18000000.wifi` and registers WMT callbacks
before the Wi-Fi HAL starts. In `glBusSetIrq()`, wake-on-WLAN calls
`enable_irq_wake()` on the shared `MT_SYSIRQ` interrupt, which does not
support wakeup on this platform. That error used to abort `wlanProbe()`
after `request_irq()`, leaking one `wlan%d` interrupt per attempt and
failing every Wi-Fi start. Treating the wake request as optional lets
`wlanProbe()` complete. After the fix, `wlan0`, `wlan1`, `p2p0` and `ap0`
appear and `cmd wifi start-scan` returns 2.4 GHz and 5 GHz scan results.
Association and throughput are not yet tested.

For bring-up logs, enable `CONFIG_DYNAMIC_DEBUG` and pass
`dyndbg="file *gen4m* +p"`; the driver logs through `pr_debug`.

### CSOT NT36672A touchscreen

The controller needs `novatek_nt36672a_g7_fw01.bin` at boot. The test
vendor lacks this file and the driver logged ENOENT. Embedding the
firmware from the working Pox 4.14.357 kernel restored touch input on
the test panel. The owner reported lag and app crashes on this build.

For this panel only, start with the uncompressed arm64 `Image` from
your local Pox backup. After generating the Begonia config and before
building, run the following from the kernel source root with `O=out`.

```sh
python3 scripts/begonia-touch-fw.py /path/to/Pox/Image out/begonia/touchfw
scripts/config --file out/.config --set-str EXTRA_FIRMWARE novatek_nt36672a_g7_fw01.bin --set-str EXTRA_FIRMWARE_DIR out/begonia/touchfw
make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 olddefconfig
```

The extractor checks the firmware SHA-256 and rejects unknown versions.
The binary stays local. If you already embed other firmware, add the
filename to your existing list and use the same firmware directory.

### Earlier traces

- A Stage34 trace confirms that Linux 5.10 starts, probes the UFS controller, and sees the SK hynix device. Its last recorded message is `clk: Disabling unused clocks`.
- Recovery returned the Stage34 console after newer flashes. Progress into Android init and partition mounting on those builds remains unverified.

## What does not work, or is untested

- USB host mode and sustained charging remain unverified.
- Touch responds with the CSOT firmware. Responsiveness and app stability need testing.
- Audio, GPU acceleration, and modem remain unverified on 5.10. Wi-Fi scans work; association and throughput remain untested.

## Known issues / help wanted

1. **Device tree.** The kernel appears to use the bootloader's device tree (vendor 4.14 style, e.g. `mediatek,ufshci`), not the DTB appended to the kernel image. A runtime fixup in `arch/arm64/kernel/setup.c` works around it. A proper DT is needed.
2. **UFS PHY and clocks** rely on the state the bootloader leaves behind. `mediatek,ufs_mphy` has no matching driver (`phy-mtk-ufs` matches `mediatek,mt8183-ufsphy`).
3. **Vendor drivers to port from the 4.14 tree:** pinctrl, PMIC/regulators, display, input, and other board peripherals.
4. **Debug code** is mixed into the tree (see below) and must be removed or moved behind a Kconfig option before anything is upstreamed.
5. The test config is a tiny config plus options added one at a time. A cleaner base config (for example derived from the Android common `gki_defconfig`) is an open question.

## Debug facilities (bring-up only, remove for production)

There is no UART, so progress is read through RAM that survives a warm reset. The bootloader reserves a ramoops region and passes it on the kernel command line (`ramoops.mem_address=0x4d010000`, size `0xe0000`).

- Stage40 leaves the reserved region to ramoops. The older raw markers and periodic console copies overwrote records throughout the region.
- `arch/arm64/kernel/setup.c`: the boot-time device-tree fixup preserves the UFS clock properties, removes the unusable UFS supply properties, and removes the MTU3 extcon dependency in peripheral mode.
- `kernel/printk/printk.c`: `/dev/kmsg` rate limit disabled (otherwise init's messages are dropped).
- `drivers/base/dd.c`: `#define DEBUG` (very noisy).
- `drivers/scsi/ufs/ufs-mediatek.c`: also matches the vendor compatible `mediatek,ufshci`, plus debug prints.

## Checking a boot attempt

The workspace's `cycle.sh` delegates to `scripts/begonia-cycle.sh`. This **flashes the supplied ZIP and reboots**. It expects OrangeFox, a Begonia boot image with a 2048-byte header page and an AnyKernel package containing `Image.gz-dtb`. It saves the existing pstore before installation and verifies the kernel payload by SHA-256 before rebooting.

Leave Android running if it opens. The script checks `sys.boot_completed` and compares `/proc/version` with the packaged kernel. If stuck, warm-reset into OrangeFox with Power and Vol+. A power-off or fastboot route can lose the RAM contents.

To check archived records offline without a device, run

    python3 scripts/begonia-pstore.py KERNEL.zip BEFORE_DIRECTORY AFTER_DIRECTORY

Use the attempt's `before` and `pstore` directories under `boot-attempt-logs`. The checker compares all console slots by content, including `console-ramoops-2`. Exit 3 means no changed console with a single matching build banner was found. A changed matching record identifies the build but cannot prove a particular attempt or a successful Android boot.

Different ZIPs can use the same kernel build with different appended device
trees. To also verify the complete installed payload, add
`--boot-readback BOOT_IMAGE` with a saved local boot-partition readback from
the same attempt. A matching readback proves the saved image contains those
bytes; it does not prove the bootloader used that device tree or that Android
booted.

Run the host-only regression tests with `python3 scripts/begonia-pstore-test.py`.

## Build (Arch Linux, LLVM)

    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 begonia_stage39_defconfig
    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 begonia_userdata.config
    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 begonia_bpf.config
    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 begonia_dma.config
    make -j4 O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 Image.gz

The userdata fragment adds support for the encrypted `/data` entries in `fstab.mt6785`, including AES-XTS, AES-CTS, inline encryption with a software fallback, quotas and fs-verity.
It supplies `androidboot.hardware=mt6785` so first-stage init can select that fstab even when the bootloader leaves the packaged device tree without `/firmware/android/hardware`. The kernel retains the bootloader arguments.
It also enables FUSE for emulated storage and dm-verity forward error correction for AVB partitions whose descriptors request it.
The BPF fragment enables the `bpf()` syscall, bpffs, the arm64 JIT, cgroup accounting hooks and packet filters for Android. Stage41's `bpf()` stub returns `ENOSYS`.
The DMA fragment enables a low-memory zone for coherent 32-bit DMA allocations on devices with RAM above 4 GiB. It leaves the bootloader's `swiotlb=noforce` setting intact.
All three fragments still need device testing. Skip them to reproduce the Stage39/41 configuration.

For a build with the MediaTek vendor drivers, apply the Android and vendor
fragments after the Stage39 configuration and before building the image:

    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 begonia_android.config
    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 begonia_vendor.config

The vendor fragment enables the MediaTek drivers used by Begonia. The Android
fragment enables the framework and tracing options those drivers require.

For the experimental Xiaomi stock-based vendor with kernel FCM level 6,
apply this optional fragment last, before building `Image.gz`:

    make O=out ARCH=arm64 LLVM=1 LLVM_IAS=1 begonia_fcm6.config

This targets the Android 12 kernel requirements for Linux 5.10 under AOSP 16.
It changes preemption, power management and security settings. The merged
configuration passed the host VINTF check. Device boot remains unverified.

Stage39 used Clang and LLD 23.1.5 and an external Begonia DTB appended to `Image.gz`. The commands above build the kernel payload before DTB appending and packaging. Use a Begonia kernel-only installer and preserve the existing boot ramdisk.
The boot image header must keep its original kernel address (`0x40080000`).

## Testing: at your own risk

- **Back up your boot partition and your data first.** This kernel mounts real partitions read-write.
- It has only been tried on a NothingOS port with an unlocked bootloader and a custom recovery.

## Reporting problems

- **Never post logs that contain device identifiers.** The kernel command line includes `androidboot.serialno`, `androidboot.chipid` and `androidboot.cpuid`. Remove those, plus IMEI, MAC addresses and account data.

## Credits and license

GPL-2.0, like the Linux kernel. Based on Google's Android Common Kernel, the Nova Kernels MT6785 tree (4.14), and MediaTek and Xiaomi vendor sources. No proprietary blobs are included.

## Capturing a stalled boot on MT6785

A normal reset to OrangeFox can expose the previous exception's console.
A RAM-only test with the GPU and display changes reached a diagnostic
PID 1 at 14.6 seconds. Android startup is still unverified.

For a temporary diagnostic image only, build the vendor configuration
with `BEGONIA_RAM_ONLY_DIAG=1` on the Image.gz make command. Supply a
standalone RAM-only initramfs and add `begonia_ram_only=1` to the boot
arguments. Never enable this on an Android or recovery ramdisk that
mounts writable storage. The diagnostic samples PID 1 four times,
requests recovery through the RTC and deliberately panics after about
50 seconds to trigger MediaTek's crash log capture. This can replace
previous crash records. Save them first. The final diagnostic panic is
expected. Inspect earlier messages and compare them with the previous
attempt before attributing a failure to the new build.

## Automatic recovery for Android test boots

Append `begonia_boot_timeout=180` to the test boot image command line for
the MT6785 vendor build. Without the argument the timeout is disabled.
Values from 30 through 900 seconds are accepted. Allow extra time for
the first Android boot.

After the MT6358 misc driver probes, the guard requests recovery for
the next reset if the RTC request field was free. It checks bootprof
once per second. The Begonia vendor init.mt6785.rc writes 0 to
/proc/bootprof when sys.boot_completed becomes 1. That cancels the
timer and clears the guard's RTC request. A custom Android build must
provide the same completion signal. A timeout requests a normal
recovery reboot. It does not deliberately panic or guarantee a fresh
pstore log.

This cannot catch failures before RTC probe. A hard lockup can also
stop the timer or shutdown, so keep the recovery key combination and
a verified working boot backup available.
