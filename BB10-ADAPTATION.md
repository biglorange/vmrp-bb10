# BB10 / Q10 adaptation and font experiment archive

This repository contains the BB10/Q10 `vmrp-miyooflip` libretro core source
derived from upstream `aweigit/vmrp-miyooflip`, with BB10/QNX adaptation
changes.

## Local adaptation

- libretro frontend, QNX native ARM backend and QNX Makefiles
  (`Makefile.qnx.native`, `compat_qnx.c`) are included in the source tree.
- MRP exit handling uses the host callback (`br_exit`/`mr_exit`) and Q10
  output is letterboxed to a square frame; the formal source copy is this
  `projects/mrp` tree.
- The MRP/VMRP vs Java TTF font pipeline comparison and offline experiment
  are archived under `ra136-adapt/experiments/mrp-font/` and
  `ra136-adapt/JAVA-VS-MRP-FONT-PIPELINE.md`.
- Build outputs and local diagnostics are intentionally not committed.
