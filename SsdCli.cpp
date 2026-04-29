#include "SsdCli.h"

#include "SsdEmulator.h"
#include "SsdUtil.h"

#include <cstdlib>
#include <array>
#include <iomanip>
#include <iostream>
#include <random>
#include <sstream>
#include <stdexcept>

namespace ssdemul
{
namespace
{
constexpr std::size_t kNvmePageSize = 4 * 1024;
constexpr std::size_t kSectorsPerNvmePage = kNvmePageSize / kLbaSize;
constexpr std::uint64_t kPresetMaxRangeLbas = 0x1000;
constexpr std::uint64_t kPresetChunkLbas = 0x100;

struct TransferSlice
{
    std::string label;
    std::uint64_t pageIndex = 0;
    std::size_t sectorOffset = 0;
    std::uint64_t startLba = 0;
    std::uint64_t lbaCount = 0;
    std::uint64_t commandSectorOffset = 0;
};

[[nodiscard]] std::uint32_t BuildSectorBitmap(std::size_t sectorOffset, std::size_t sectorCount)
{
    std::uint32_t bitmap = 0;
    for (std::size_t i = 0; i < sectorCount; ++i)
    {
        bitmap |= (1U << (sectorOffset + i));
    }
    return bitmap;
}

[[nodiscard]] std::string FormatSectorBitmap(std::uint32_t bitmap)
{
    std::string text;
    text.reserve(kSectorsPerNvmePage);
    for (std::size_t sector = kSectorsPerNvmePage; sector > 0; --sector)
    {
        text.push_back((bitmap & (1U << (sector - 1))) != 0 ? '1' : '0');
    }
    return text;
}

[[nodiscard]] std::vector<TransferSlice> BuildDmaSlices(std::uint64_t slba, std::uint64_t lbaCount)
{
    std::vector<TransferSlice> slices;
    std::uint64_t currentLba = slba;
    std::uint64_t remainingLbas = lbaCount;
    std::uint64_t commandSectorOffset = 0;
    std::size_t dmaIndex = 0;

    while (remainingLbas > 0)
    {
        const auto pageIndex = currentLba / kSectorsPerNvmePage;
        const auto sectorOffset = static_cast<std::size_t>(currentLba % kSectorsPerNvmePage);
        const auto availableInPage = static_cast<std::uint64_t>(kSectorsPerNvmePage - sectorOffset);
        const auto sliceLbaCount = std::min(remainingLbas, availableInPage);

        slices.push_back(TransferSlice{
            "DMA" + std::to_string(dmaIndex++),
            pageIndex,
            sectorOffset,
            currentLba,
            sliceLbaCount,
            commandSectorOffset});

        currentLba += sliceLbaCount;
        remainingLbas -= sliceLbaCount;
        commandSectorOffset += sliceLbaCount;
    }

    return slices;
}

[[nodiscard]] std::vector<TransferSlice> BuildPrpSlices(std::uint64_t slba, std::uint64_t lbaCount)
{
    std::vector<TransferSlice> slices;
    std::uint64_t remainingLbas = lbaCount;
    std::uint64_t currentLba = slba;
    std::uint64_t commandSectorOffset = 0;
    std::size_t hostPageIndex = 0;

    while (remainingLbas > 0)
    {
        const auto sliceLbaCount = std::min<std::uint64_t>(remainingLbas, kSectorsPerNvmePage);
        std::string label;
        if (hostPageIndex == 0)
        {
            label = "PRP1";
        }
        else if (hostPageIndex == 1)
        {
            label = "PRP2";
        }
        else
        {
            label = "PRPList[" + std::to_string(hostPageIndex - 2) + "]";
        }

        slices.push_back(TransferSlice{
            std::move(label),
            hostPageIndex,
            0,
            currentLba,
            sliceLbaCount,
            commandSectorOffset});

        currentLba += sliceLbaCount;
        remainingLbas -= sliceLbaCount;
        commandSectorOffset += sliceLbaCount;
        ++hostPageIndex;
    }

    return slices;
}

void PrintTransferSlices(const std::vector<TransferSlice>& slices, const char* groupName, std::ostream& out)
{
    out << "  " << groupName << '\n';
    for (const auto& slice : slices)
    {
        const auto bitmap = BuildSectorBitmap(slice.sectorOffset, static_cast<std::size_t>(slice.lbaCount));
        out << "    " << std::left << std::setw(10) << slice.label << std::right
            << " page=" << slice.pageIndex
            << " sectors=" << slice.lbaCount
            << " page_sector_offset=" << slice.sectorOffset
            << " bitmap(msb->lsb)=" << FormatSectorBitmap(bitmap)
            << " mask=0x" << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << bitmap
            << std::dec << std::nouppercase << std::setfill(' ')
            << " lba_range=" << slice.startLba << '-' << (slice.startLba + slice.lbaCount - 1)
            << " cmd_sector_range=" << slice.commandSectorOffset << '-'
            << (slice.commandSectorOffset + slice.lbaCount - 1) << '\n';
    }
}

void PrintNvmeTransferMap(std::uint64_t slba, std::uint64_t lbaCount, std::ostream& out)
{
    const auto byteCount = lbaCount * kLbaSize;
    out << "NVMe transfer map: slba=" << slba
        << " lba_count=" << lbaCount
        << " bytes=" << byteCount
        << " nvme_page=" << kNvmePageSize
        << "B\n";
    out << "  PRP assumption: PRP1 starts at a 4 KiB host-page boundary.\n";

    PrintTransferSlices(BuildDmaSlices(slba, lbaCount), "DMA", out);
    PrintTransferSlices(BuildPrpSlices(slba, lbaCount), "PRP", out);
}

void TracePresetWrite(SsdEmulator& emulator,
                      std::uint64_t slba,
                      std::uint64_t lbaCount,
                      const std::string& patternToken,
                      std::ostream& out)
{
    out << "  preset write: slba=" << slba << " lba_count=" << lbaCount << " pattern=" << patternToken << '\n';
    PrintNvmeTransferMap(slba, lbaCount, out);
    emulator.Write(slba, lbaCount, patternToken);
}

[[nodiscard]] std::vector<std::vector<std::uint8_t>> TracePresetRead(SsdEmulator& emulator,
                                                                     std::uint64_t slba,
                                                                     std::uint64_t lbaCount,
                                                                     std::ostream& out)
{
    out << "  preset read: slba=" << slba << " lba_count=" << lbaCount << '\n';
    PrintNvmeTransferMap(slba, lbaCount, out);
    return emulator.Read(slba, lbaCount);
}

void TracePresetTrim(SsdEmulator& emulator, std::uint64_t slba, std::uint64_t lbaCount, std::ostream& out)
{
    out << "  preset unmap: slba=" << slba << " lba_count=" << lbaCount << '\n';
    PrintNvmeTransferMap(slba, lbaCount, out);
    emulator.Trim(slba, lbaCount);
}

[[nodiscard]] std::uint64_t DeterminePresetRangeLbas(const SsdEmulator& emulator)
{
    return std::min<std::uint64_t>(kPresetMaxRangeLbas, emulator.GetConfig().namespaceLbaCount());
}

[[nodiscard]] std::uint8_t PatternByteForChunk(std::uint64_t chunkIndex)
{
    return static_cast<std::uint8_t>((chunkIndex * 37 + 0x11) % 256);
}

[[nodiscard]] std::string PatternTokenForByte(std::uint8_t value)
{
    std::ostringstream out;
    out << "0x" << std::hex << std::uppercase << std::setw(2) << std::setfill('0') << static_cast<unsigned>(value);
    return out.str();
}

void ValidatePayload(const std::vector<std::vector<std::uint8_t>>& payload,
                     std::uint64_t slba,
                     const std::vector<std::uint8_t>& expectedBytes,
                     const char* operationName)
{
    for (std::size_t lbaOffset = 0; lbaOffset < payload.size(); ++lbaOffset)
    {
        const auto absoluteLba = slba + lbaOffset;
        const auto expectedByte = expectedBytes[absoluteLba];
        const auto& lba = payload[lbaOffset];
        const auto mismatch = std::find_if(lba.begin(), lba.end(), [expectedByte](std::uint8_t value) {
            return value != expectedByte;
        });
        if (mismatch != lba.end())
        {
            throw std::runtime_error(
                std::string(operationName) + " verification failed at LBA " + std::to_string(absoluteLba));
        }
    }
}

void PrepareSequentialDataset(SsdEmulator& emulator,
                              std::uint64_t rangeLbas,
                              std::vector<std::uint8_t>& expectedBytes,
                              std::ostream& out)
{
    expectedBytes.assign(static_cast<std::size_t>(rangeLbas), 0);
    std::uint64_t writeCommands = 0;
    for (std::uint64_t slba = 0; slba < rangeLbas; slba += kPresetChunkLbas)
    {
        const auto lbaCount = std::min<std::uint64_t>(kPresetChunkLbas, rangeLbas - slba);
        const auto chunkIndex = slba / kPresetChunkLbas;
        const auto patternByte = PatternByteForChunk(chunkIndex);
        TracePresetWrite(emulator, slba, lbaCount, PatternTokenForByte(patternByte), out);
        std::fill_n(expectedBytes.begin() + static_cast<std::ptrdiff_t>(slba),
                    static_cast<std::ptrdiff_t>(lbaCount),
                    patternByte);
        ++writeCommands;
    }

    out << "  setup: sequentially wrote LBAs 0x0000-0x" << std::hex << std::uppercase << (rangeLbas - 1)
        << std::dec << std::nouppercase << " using " << writeCommands << " commands\n";
}

void VerifyRangeBySequentialRead(SsdEmulator& emulator,
                                 std::uint64_t rangeLbas,
                                 const std::vector<std::uint8_t>& expectedBytes,
                                 std::ostream& out)
{
    std::uint64_t readCommands = 0;
    for (std::uint64_t slba = 0; slba < rangeLbas; slba += kPresetChunkLbas)
    {
        const auto lbaCount = std::min<std::uint64_t>(kPresetChunkLbas, rangeLbas - slba);
        const auto payload = TracePresetRead(emulator, slba, lbaCount, out);
        ValidatePayload(payload, slba, expectedBytes, "sequential read");
        ++readCommands;
    }

    out << "  verification: sequentially read back LBAs 0x0000-0x" << std::hex << std::uppercase << (rangeLbas - 1)
        << std::dec << std::nouppercase << " using " << readCommands << " commands\n";
}

void RunPresetSequentialWrite(SsdEmulator& emulator, std::ostream& out)
{
    const auto rangeLbas = DeterminePresetRangeLbas(emulator);
    std::vector<std::uint8_t> expectedBytes;
    PrepareSequentialDataset(emulator, rangeLbas, expectedBytes, out);
    out << "  result: sequential write preset completed over " << rangeLbas << " LBAs\n";
}

void RunPresetSequentialRead(SsdEmulator& emulator, std::ostream& out)
{
    const auto rangeLbas = DeterminePresetRangeLbas(emulator);
    std::vector<std::uint8_t> expectedBytes;
    PrepareSequentialDataset(emulator, rangeLbas, expectedBytes, out);
    VerifyRangeBySequentialRead(emulator, rangeLbas, expectedBytes, out);
    out << "  result: sequential read preset passed\n";
}

void RunPresetRandomWrite(SsdEmulator& emulator, std::ostream& out)
{
    const auto rangeLbas = DeterminePresetRangeLbas(emulator);
    std::vector<std::uint8_t> expectedBytes;
    PrepareSequentialDataset(emulator, rangeLbas, expectedBytes, out);

    constexpr std::uint32_t seed = 0xC0DE;
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> lbaCountDist(1, 96);
    std::uniform_int_distribution<int> patternDist(0, 255);

    constexpr std::size_t operationCount = 32;
    for (std::size_t opIndex = 0; opIndex < operationCount; ++opIndex)
    {
        const auto requestedLbaCount = static_cast<std::uint64_t>(lbaCountDist(rng));
        const auto lbaCount = std::min<std::uint64_t>(requestedLbaCount, rangeLbas);
        std::uniform_int_distribution<std::uint64_t> slbaDist(0, rangeLbas - lbaCount);
        const auto slba = slbaDist(rng);
        const auto patternByte = static_cast<std::uint8_t>(patternDist(rng));
        TracePresetWrite(emulator, slba, lbaCount, PatternTokenForByte(patternByte), out);
        std::fill_n(expectedBytes.begin() + static_cast<std::ptrdiff_t>(slba),
                    static_cast<std::ptrdiff_t>(lbaCount),
                    patternByte);
    }

    out << "  workload: random write seed=0x" << std::hex << std::uppercase << seed << std::dec << std::nouppercase
        << " operations=" << operationCount << '\n';
    VerifyRangeBySequentialRead(emulator, rangeLbas, expectedBytes, out);
    out << "  result: random write preset passed\n";
}

void RunPresetRandomRead(SsdEmulator& emulator, std::ostream& out)
{
    const auto rangeLbas = DeterminePresetRangeLbas(emulator);
    std::vector<std::uint8_t> expectedBytes;
    PrepareSequentialDataset(emulator, rangeLbas, expectedBytes, out);

    constexpr std::uint32_t seed = 0xBEEF;
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> lbaCountDist(1, 96);
    constexpr std::size_t operationCount = 24;
    for (std::size_t opIndex = 0; opIndex < operationCount; ++opIndex)
    {
        const auto requestedLbaCount = static_cast<std::uint64_t>(lbaCountDist(rng));
        const auto lbaCount = std::min<std::uint64_t>(requestedLbaCount, rangeLbas);
        std::uniform_int_distribution<std::uint64_t> slbaDist(0, rangeLbas - lbaCount);
        const auto slba = slbaDist(rng);
        const auto payload = TracePresetRead(emulator, slba, lbaCount, out);
        ValidatePayload(payload, slba, expectedBytes, "random read");
    }

    out << "  workload: random read seed=0x" << std::hex << std::uppercase << seed << std::dec << std::nouppercase
        << " operations=" << operationCount << '\n';
    out << "  result: random read preset passed\n";
}

void RunPresetRandomUnmap(SsdEmulator& emulator, std::ostream& out)
{
    const auto rangeLbas = DeterminePresetRangeLbas(emulator);
    std::vector<std::uint8_t> expectedBytes;
    PrepareSequentialDataset(emulator, rangeLbas, expectedBytes, out);

    constexpr std::uint32_t seed = 0xFACE;
    std::mt19937 rng(seed);
    std::uniform_int_distribution<int> lbaCountDist(1, 96);
    constexpr std::size_t operationCount = 24;
    for (std::size_t opIndex = 0; opIndex < operationCount; ++opIndex)
    {
        const auto requestedLbaCount = static_cast<std::uint64_t>(lbaCountDist(rng));
        const auto lbaCount = std::min<std::uint64_t>(requestedLbaCount, rangeLbas);
        std::uniform_int_distribution<std::uint64_t> slbaDist(0, rangeLbas - lbaCount);
        const auto slba = slbaDist(rng);
        TracePresetTrim(emulator, slba, lbaCount, out);
        std::fill_n(expectedBytes.begin() + static_cast<std::ptrdiff_t>(slba),
                    static_cast<std::ptrdiff_t>(lbaCount),
                    static_cast<std::uint8_t>(0));
    }

    out << "  workload: random unmap seed=0x" << std::hex << std::uppercase << seed << std::dec << std::nouppercase
        << " operations=" << operationCount << '\n';
    VerifyRangeBySequentialRead(emulator, rangeLbas, expectedBytes, out);
    out << "  result: random unmap preset passed\n";
}

void RunPresetByIndex(SsdEmulator& emulator, std::size_t presetIndex, std::ostream& out)
{
    out << "Running preset " << presetIndex << '\n';
    switch (presetIndex)
    {
    case 1:
        out << "  name: sequential write\n";
        RunPresetSequentialWrite(emulator, out);
        return;
    case 2:
        out << "  name: sequential read\n";
        RunPresetSequentialRead(emulator, out);
        return;
    case 3:
        out << "  name: random write\n";
        RunPresetRandomWrite(emulator, out);
        return;
    case 4:
        out << "  name: random read\n";
        RunPresetRandomRead(emulator, out);
        return;
    case 5:
        out << "  name: random unmap\n";
        RunPresetRandomUnmap(emulator, out);
        return;
    default:
        throw std::runtime_error("preset index must be between 1 and 5");
    }
}
} // namespace

void PrintHelp(std::ostream& out)
{
    out << "Usage:\n";
    out << "  SsdEmul.exe [--mapping-kib 4|8|16] [--nand tlc|qlc]\n";
    out << "              [--channels N] [--luns N] [--blocks N] [--pages N]\n";
    out << "              [--overprovision N]\n\n";
    out << "Interactive commands:\n";
    out << "  identify\n";
    out << "  stats\n";
    out << "  write <slba> <lba_count> <pattern>\n";
    out << "  read <slba> <lba_count>\n";
    out << "  deallocate <slba> <lba_count>\n";
    out << "  trim <slba> <lba_count>\n";
    out << "  flush\n";
    out << "  mapping [start_lpn] [count]\n";
    out << "  phys <page_index>\n";
    out << "  preset <1..5>\n";
    out << "  1 | 2 | 3 | 4 | 5\n";
    out << "  help\n";
    out << "  exit\n\n";
    out << "Preset tests:\n";
    out << "  1  sequential write\n";
    out << "  2  sequential read\n";
    out << "  3  random write\n";
    out << "  4  random read\n";
    out << "  5  random unmap\n\n";
    out << "Notes:\n";
    out << "  - LBA size is fixed at 512 bytes.\n";
    out << "  - The page-mapping granularity is configurable to 4 KiB, 8 KiB, or 16 KiB.\n";
    out << "    The default mapping size is 16 KiB.\n";
    out << "  - NAND physical pages are fixed at 16 KiB. 4 KiB and 8 KiB mappings are packed\n";
    out << "    into a physical page and sealed on flush or when the page becomes full.\n";
    out << "  - Pattern accepts a single-byte hex fill like 0xAA or any ASCII token repeated.\n\n";
    out << "  - Each data command prints a transfer map with 4 KiB DMA and PRP sector bitmaps.\n\n";
    out << "Example:\n";
    out << "  identify\n";
    out << "  1\n";
    out << "  write 0 32 0xAB\n";
    out << "  read 0 32\n";
    out << "  trim 16 16\n";
    out << "  flush\n";
    out << "  stats\n";
}

DeviceConfig ParseArguments(int argc, char* argv[])
{
    DeviceConfig config;
    for (int i = 1; i < argc; ++i)
    {
        const std::string arg = ToLower(argv[i]);
        auto requireValue = [&](const char* optionName) -> std::string {
            if (i + 1 >= argc)
            {
                throw std::runtime_error(std::string("missing value for ") + optionName);
            }
            return argv[++i];
        };

        if (arg == "--help" || arg == "-h")
        {
            PrintHelp(std::cout);
            std::exit(0);
        }
        if (arg == "--mapping-kib")
        {
            config.mappingPageSize =
                static_cast<std::size_t>(ParseUnsigned(requireValue("--mapping-kib"), "--mapping-kib")) * 1024;
            continue;
        }
        if (arg == "--nand")
        {
            const std::string value = ToLower(requireValue("--nand"));
            if (value == "tlc")
            {
                config.nandType = NandType::Tlc;
            }
            else if (value == "qlc")
            {
                config.nandType = NandType::Qlc;
            }
            else
            {
                throw std::runtime_error("nand type must be tlc or qlc");
            }
            continue;
        }
        if (arg == "--channels")
        {
            config.channels = static_cast<std::size_t>(ParseUnsigned(requireValue("--channels"), "--channels"));
            continue;
        }
        if (arg == "--luns")
        {
            config.lunsPerChannel = static_cast<std::size_t>(ParseUnsigned(requireValue("--luns"), "--luns"));
            continue;
        }
        if (arg == "--blocks")
        {
            config.blocksPerLun = static_cast<std::size_t>(ParseUnsigned(requireValue("--blocks"), "--blocks"));
            continue;
        }
        if (arg == "--pages")
        {
            config.pagesPerBlock = static_cast<std::size_t>(ParseUnsigned(requireValue("--pages"), "--pages"));
            continue;
        }
        if (arg == "--overprovision")
        {
            config.overprovisionPercent =
                static_cast<std::size_t>(ParseUnsigned(requireValue("--overprovision"), "--overprovision"));
            continue;
        }

        throw std::runtime_error("unknown argument: " + std::string(argv[i]));
    }

    return config;
}

void PrintReadResults(std::uint64_t slba, const std::vector<std::vector<std::uint8_t>>& lbas, std::ostream& out)
{
    out << std::hex << std::setfill('0');
    for (std::size_t i = 0; i < lbas.size(); ++i)
    {
        const auto& lba = lbas[i];
        out << "LBA " << std::dec << (slba + i) << " checksum=0x" << std::hex << std::setw(16) << Fnv1a64(lba)
            << " preview=" << HexPreview(lba, 16) << '\n';
    }
    out << std::dec;
}

void RunCommand(SsdEmulator& emulator, const std::vector<std::string>& tokens, std::ostream& out)
{
    if (tokens.empty())
    {
        return;
    }

    const std::string command = ToLower(tokens[0]);
    if (tokens.size() == 1 && command.size() == 1 && command[0] >= '1' && command[0] <= '5')
    {
        RunPresetByIndex(emulator, static_cast<std::size_t>(command[0] - '0'), out);
        return;
    }

    if (command == "help")
    {
        PrintHelp(out);
        return;
    }

    if (command == "identify")
    {
        emulator.PrintIdentify(out);
        return;
    }

    if (command == "stats")
    {
        emulator.PrintStats(out);
        return;
    }

    if (command == "preset")
    {
        if (tokens.size() != 2)
        {
            throw std::runtime_error("preset expects: preset <1..5>");
        }

        const auto presetIndex = static_cast<std::size_t>(ParseUnsigned(tokens[1], "preset_index"));
        RunPresetByIndex(emulator, presetIndex, out);
        return;
    }

    if (command == "flush")
    {
        emulator.Flush();
        out << "flush completed\n";
        return;
    }

    if (command == "write")
    {
        if (tokens.size() != 4)
        {
            throw std::runtime_error("write expects: write <slba> <lba_count> <pattern>");
        }

        const auto slba = ParseUnsigned(tokens[1], "slba");
        const auto lbaCount = ParseUnsigned(tokens[2], "lba_count");
        PrintNvmeTransferMap(slba, lbaCount, out);
        emulator.Write(slba, lbaCount, tokens[3]);
        out << "write completed: slba=" << slba << " lba_count=" << lbaCount << " pattern=" << tokens[3] << '\n';
        return;
    }

    if (command == "read")
    {
        if (tokens.size() != 3)
        {
            throw std::runtime_error("read expects: read <slba> <lba_count>");
        }

        const auto slba = ParseUnsigned(tokens[1], "slba");
        const auto lbaCount = ParseUnsigned(tokens[2], "lba_count");
        PrintNvmeTransferMap(slba, lbaCount, out);
        const auto payload = emulator.Read(slba, lbaCount);
        PrintReadResults(slba, payload, out);
        return;
    }

    if (command == "deallocate" || command == "trim")
    {
        if (tokens.size() != 3)
        {
            throw std::runtime_error("trim expects: trim <slba> <lba_count>");
        }

        const auto slba = ParseUnsigned(tokens[1], "slba");
        const auto lbaCount = ParseUnsigned(tokens[2], "lba_count");
        PrintNvmeTransferMap(slba, lbaCount, out);
        emulator.Trim(slba, lbaCount);
        out << "trim completed: slba=" << slba << " lba_count=" << lbaCount << '\n';
        return;
    }

    if (command == "mapping")
    {
        std::size_t start = 0;
        std::size_t count = 16;
        if (tokens.size() >= 2)
        {
            start = static_cast<std::size_t>(ParseUnsigned(tokens[1], "start_lpn"));
        }
        if (tokens.size() >= 3)
        {
            count = static_cast<std::size_t>(ParseUnsigned(tokens[2], "count"));
        }
        if (tokens.size() > 3)
        {
            throw std::runtime_error("mapping expects: mapping [start_lpn] [count]");
        }

        emulator.DumpMapping(start, count, out);
        return;
    }

    if (command == "phys")
    {
        if (tokens.size() != 2)
        {
            throw std::runtime_error("phys expects: phys <page_index>");
        }

        emulator.DumpPhysicalPage(static_cast<std::size_t>(ParseUnsigned(tokens[1], "page_index")), out);
        return;
    }

    if (command == "exit" || command == "quit")
    {
        std::exit(0);
    }

    throw std::runtime_error("unknown command: " + tokens[0]);
}

void RunCommandLoop(SsdEmulator& emulator, bool interactive, std::istream& in, std::ostream& out, std::ostream& err)
{
    if (interactive)
    {
        out << "NVMe SSD emulator ready. Type 'help' for commands.\n";
    }

    std::string line;
    while (true)
    {
        if (interactive)
        {
            out << "> " << std::flush;
        }

        if (!std::getline(in, line))
        {
            break;
        }

        const auto tokens = Tokenize(line);
        if (tokens.empty())
        {
            continue;
        }

        try
        {
            RunCommand(emulator, tokens, out);
        }
        catch (const std::exception& ex)
        {
            err << "error: " << ex.what() << '\n';
        }
    }
}
} // namespace ssdemul
