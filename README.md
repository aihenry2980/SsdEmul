# SSD Emulator

This project is a small NVMe-style SSD emulator implemented as a C++ console application.

## Features

- Accepts host I/O commands through stdin.
- Uses a page-mapped FTL.
- Supports logical mapping granularity of `4 KiB`, `8 KiB`, or `16 KiB`.
- Uses a fixed NAND physical page size of `16 KiB`.
- Packs smaller logical pages into a single physical NAND page.
- Supports configurable NAND media type: `TLC` or `QLC`.
- Supports configurable NAND geometry:
  - channels
  - LUNs per channel
  - blocks per LUN
  - pages per block
- Models out-of-place updates, invalidation, flush, trim, and garbage collection.

## Build

The Visual Studio project is configured for the `v143` toolset.

Example build command:

```powershell
& 'C:\Program Files\Microsoft Visual Studio\2022\Community\MSBuild\Current\Bin\MSBuild.exe' `
  SsdEmul.vcxproj /p:Configuration=Debug /p:Platform=x64
```

## Run

```powershell
.\x64\Debug\SsdEmul.exe --mapping-kib 8 --nand qlc --channels 1 --luns 1 --blocks 4 --pages 8
```

## Runtime commands

```text
identify
stats
write <slba> <lba_count> <pattern>
read <slba> <lba_count>
deallocate <slba> <lba_count>
trim <slba> <lba_count>
flush
mapping [start_lpn] [count]
phys <page_index>
preset <1..5>
1 | 2 | 3 | 4 | 5
help
exit
```

## Notes

- LBA size is fixed at `512` bytes.
- The default FTL mapping size is `16 KiB`.
- `write` accepts a repeated ASCII token or a single-byte hex fill such as `0xAA`.
- `read` prints one line per LBA with a checksum and a short hex preview.
- Host writes smaller than the mapping granularity are handled as read-modify-write updates at the mapped page size.
- `flush` seals partially filled physical pages.
- Typing `1` through `5` in the REPL runs a built-in preset workload.

## Example session

```text
identify
write 0 32 0x11
write 16 16 0x22
read 0 32
trim 0 16
flush
stats
```

## Test

A deterministic garbage-collection smoke test is available at `tests/Run-GcSmokeTest.ps1`.
A deterministic sequential-write/random-read preset is available at `tests/Run-SequentialRandomReadPreset.ps1`.

Example:

```powershell
.\tests\Run-GcSmokeTest.ps1
.\tests\Run-SequentialRandomReadPreset.ps1
```

The script builds the project, runs a tiny-device workload that creates invalid pages and allocation pressure, and then verifies:

- garbage collection ran at least once
- valid pages were moved during GC
- at least one NAND block was erased
- live data remained readable after relocation

The sequential/random preset writes LBA `0` through `0x0FFF` sequentially, then performs seeded random reads that explicitly cover:

- less than `4 KiB`
- `4 KiB` through `8 KiB`
- more than `8 KiB`
