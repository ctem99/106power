# Build/openbios-mini: status in this project

Written 2026-11-02, when this tree was repurposed to Mac OS X on the IBM S822 (see `the project's records`).

**What this is.** The earlier AmigaOS project's step S22: 9 patches under `CONFIG_MINIG4`. They make OpenBIOS on qemu
`mac99` present a Mac Mini G4 (`PowerMac10,2`) device tree, so that the AmigaOS loaders could run against it. It is
built from either OpenBIOS tree in the corpus (`RUN.md` §1–2).

**What it is in this project:** a template for the per-board patch structure, for phase C of
`ProjectInst/002_Phase_Plan.md`. It is not a firmware for this project, and nothing here targets POWER8 or OPAL.

| Item | State |
|---|---|
| `patches/0001`–`0005` | The Mini identity and tree: root model/compatible, the PCI presentation, `ata-6`/`kauai-ata`, nodes and aliases. A template for presenting an Apple-shaped tree. |
| `patches/0006`, `0008`, `0009` | **AmigaOS-loader-specific:** the loaders' `load-base` and heap defaults, 128 disk file handles for `slb_v2`, and a low-memory reservation for bboot. Do not carry them over unread. |
| `patches/0007` | A client-interface call trace option. Possibly useful for watching a BootX-like client [gk]. |
| `build.sh` | Builds in Docker image `aos41femac/openbios-builder:bookworm` from `docker/Dockerfile`. Neither Docker nor that image exists on this Mac (2026-11-02). It writes `work/` and `logs/`, which were moved to `To-Be-Deleted/` and are recreated on the next run. |
| `out/openbios-ppc`, `-upstream`, `-baseline`, `-s11` | 32-bit big-endian PowerPC OpenBIOS images for qemu `mac99`, built for the AmigaOS bench (`file`: ELF 32-bit MSB PowerPC). Not registered for this project's use. |
| `RUN.md` | The earlier project's run record: AmigaOS loader runs and the patch description (§2). The run logs, screenshots, scripts and evidence it cites are in `To-Be-Deleted/Build/openbios-mini/`. |
