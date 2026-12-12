# Imported iOS 18 board tree (FoXLinne/UniXNU_marble)

This branch starts from a filtered **source snapshot** of
<https://github.com/FoXLinne/UniXNU_marble>, branch `port/ios18.7.11-marble`,
commit `8385ca0b45245effe3ae8ceac7182dc5e3898daf` (2026-12-12). It targets iPhone
iOS 18.7.11 / 22H384 on POCO F5 / Redmi Note 12 Turbo (`marble`, SM7475).

The full upstream commit history and authorship remain at that repository.
It was not copied: the branch history also carries other devices' commits,
device serial numbers and flash logs. Original files keep their SPDX headers
and the upstream `LICENSE` (BSD-2-Clause-Patent, "UniXNU contributors").
Third-party trees inside it keep their own notices.

## What was left out, and why

| Path | Reason | How a build obtains it |
| --- | --- | --- |
| `firmware/source/Binaries/` and any `*.efi` | Qualcomm proprietary UEFI driver binaries; no redistribution licence for this repository | Fetch from the upstream commit above (or the pinned Mu-Silicium source) on the build host; never commit or publish them |
| `firmware/source/Resources/DTBs/`, `**/FdtBlob/` | OEM device-tree blobs for many devices | Same as above, only if the firmware build needs them |
| `firmware/inputs/marble_live.dts`, `.dtb` | Raw live dump of another person's phone | Use this repository's sanitized `dts/` or your own private capture |
| `records/` | Upstream device logs and evidence, including a device serial | Read upstream; record our own results separately |
| `ios17/source/docs/`, `ios18/source/docs/` | Vendored UniXNU documentation site containing other devices' records | Read upstream UniXNU |
| `ios1[78]/sources/metal2vulkan/crates/metal2vulkan-validation/corpus/` | About 1.6 GiB of validation observations, not a build input | Fetch upstream if those validators are run |

## Edits made during import

`scripts/install_ios18_ufs.py`, `scripts/install_persistent.py` and
`scripts/prepare_storage.py` defaulted `--serial` to the upstream author's
device. They now require an explicit `--serial`. No other file was changed.

## Status of this import

Nothing in this branch has been built or booted by this repository yet. The
upstream results apply to the upstream author's device and builds. Use
temporary `fastboot boot` only. `install_persistent.py partition` shrinks
Android userdata and creates a `unixnu` partition, which is a partition write
that needs separate, explicit authorization. System images, Data seeds,
firmware and boot images are private inputs and outputs; never commit or
publish them.

## Board firmware pins for this repository's device

`scripts/build_ios18_gpu.py` and `scripts/build_root_block.py` pin
`a730_zap.mbn`. Upstream pinned `f03e732d...` for its own phone. This
repository's POCO F5 (`marble_eea`, vendor build `OS3.0.4.0.VMREUXM`, system
`OS4.0.0.13.XPCEUXM`) ships `/vendor/firmware/a730_zap.mbn` with SHA-256
`d9fd607ddbdd2236bca802b05c2093290e1f4f8aadc1aeea7ab456baa9248f50` (12088
bytes). It is byte-identical to the image joined from that device's
`a730_zap.mdt` and `a730_zap.b00`-`b02` segments, so the pin now names it.
The zap image is checked by the secure world on load; use the copy from the
phone being booted. `a730_sqe.fw` (`e67d1829...`) and `gmu_gen70000.bin`
(`b2d3f0e2...`, also in linux-firmware commit
`42e9d5a5994cf8178558cc2f8d9733e0dedddc0c`) matched upstream unchanged.
The firmware files themselves are private inputs and are not in this repository.
