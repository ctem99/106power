# The card's ROM programs, run without the card

`atomrun` runs the programs in the video BIOS of an AMD Radeon R7 430 (Oland, PCI 1002:6611) as an ordinary program: `asic_init`,
then the tables of one mode set (1024x768 at 60 Hz, display controller 0, VGA output). Linux's interpreter of these programs and
Linux's callers of them do the work; a file of registers stands in for the card. The log names each read, write, wait and delay.

- Use: a driver's own interpreter, given the same ROM and the same answers, must write the same log; a model of the card
  must answer the registers in `registers.tsv`.
- Build: `make [O=<dir>] [LINUX=<Linux source tree>]`; `make ppc64` builds it big-endian, for ppc64 Linux or `qemu-ppc64`.
  Linux's files are taken from the source tree while building (`extract.sh`) and are not kept here.
- Run: `out/atomrun <ROM> answers.tsv <log> [<trace>]`. The ROM is AMD's and is not part of this project.

| File | What |
|---|---|
| `atomrun.c` | the registers, the log and the order of the calls; its head describes the log |
| `kernel.h`, `os.c`, `os.h` | what the code needs of Linux's kernel and of a system |
| `extract.sh` | what is taken from Linux's radeon driver |
| `answers.tsv` | what the card is made to answer where a program waits for it, with the reason |
| `registers.tsv` | the registers used, with counts; made from the log by `registers.awk` |
| `model.py` | the registers of both lists as the C tables of the model of the card in `src/p16-qemu/patches/r7430` |
| `stages.tsv` | what a driver touches from the PCI match to the ROM's start-up program: see below |

## What a driver's start touches

`stages.tsv` has a row for each configuration word, BAR, register, fixed place in the ROM and ROM table that the driver Firebrand
(github.com/jbettcher-wg/firebrand, commit 8e91246) touches when it starts such a card. Stage 1 is the PCI match and the BARs, stage 2
the ROM, its tables and its start-up program. Columns: the places in Firebrand; the page of AMD's register guide for the RV630, an
older chip, where name and address are the same there, else "not in R/docs/amd", which means in none of AMD's public documents that were
read; the places in Linux (commit ca20d5a); offset and revision in the ROM; what a model of the card must answer; who swaps the bytes.

## Limits

- One path through the programs is shown, not what a real card does. All registers start at 0, so the straps, the maker of the
  memory chips and the results of the memory's training read as 0. These registers are tested before anything has written them:
  0x0150, 0x0600, 0x0CA0, 0x0E50, 0x2A24, 0x5C38, 0x5C54, 0x5C5C, 0x60D8.
- Of a mode set, only the tables that `atombios_crtc.c` calls are run. The tables of the encoder and the output
  (`atombios_encoders.c`) and the driver's own writes (frame buffer, cursor, colour table) are not; a note in the log marks
  the place of the latter.
- The DisplayPort output takes its pixel clock another way and is not covered.
