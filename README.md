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
help
exit
```

## Notes

- LBA size is fixed at `4096` bytes.
- `write` accepts a repeated ASCII token or a single-byte hex fill such as `0xAA`.
- `read` prints one line per LBA with a checksum and a short hex preview.
- With `8 KiB` or `16 KiB` mapping, host `4 KiB` writes are handled as read-modify-write updates at the mapped page size.
- `flush` seals partially filled physical pages.

## Example session

```text
identify
write 0 2 0x11
write 1 1 0x22
read 0 2
trim 0 1
flush
stats
```
