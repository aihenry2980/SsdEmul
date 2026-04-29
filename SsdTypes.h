#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>

namespace ssdemul
{
inline constexpr std::uint64_t KiB = 1024ULL;
inline constexpr std::uint64_t MiB = 1024ULL * KiB;
inline constexpr std::uint64_t GiB = 1024ULL * MiB;

inline constexpr std::size_t kLbaSize = 512;
inline constexpr std::size_t kPhysicalPageSize = 16 * 1024;
inline constexpr std::size_t kMaxSlotsPerPhysicalPage = kPhysicalPageSize / kLbaSize;
inline constexpr std::size_t kInvalidIndex = std::numeric_limits<std::size_t>::max();

enum class NandType
{
    Tlc,
    Qlc,
};

enum class PageState
{
    Free,
    Open,
    Closed,
};

struct DeviceConfig
{
    std::size_t mappingPageSize = 16 * 1024;
    NandType nandType = NandType::Tlc;
    std::size_t channels = 2;
    std::size_t lunsPerChannel = 2;
    std::size_t blocksPerLun = 32;
    std::size_t pagesPerBlock = 128;
    std::size_t overprovisionPercent = 7;

    [[nodiscard]] std::size_t slotCountPerPhysicalPage() const
    {
        return kPhysicalPageSize / mappingPageSize;
    }

    [[nodiscard]] std::size_t totalBlocks() const
    {
        return channels * lunsPerChannel * blocksPerLun;
    }

    [[nodiscard]] std::size_t totalPhysicalPages() const
    {
        return totalBlocks() * pagesPerBlock;
    }

    [[nodiscard]] std::uint64_t totalPhysicalBytes() const
    {
        return static_cast<std::uint64_t>(totalPhysicalPages()) * kPhysicalPageSize;
    }

    [[nodiscard]] std::uint64_t namespaceBytes() const
    {
        const std::uint64_t rawBytes =
            totalPhysicalBytes() * static_cast<std::uint64_t>(100 - overprovisionPercent) / 100ULL;
        const std::uint64_t align = static_cast<std::uint64_t>(mappingPageSize);
        return rawBytes - (rawBytes % align);
    }

    [[nodiscard]] std::uint64_t namespaceLbaCount() const
    {
        return namespaceBytes() / kLbaSize;
    }

    [[nodiscard]] std::size_t logicalPageCount() const
    {
        return static_cast<std::size_t>(namespaceBytes() / mappingPageSize);
    }

    [[nodiscard]] std::size_t nominalMaxPeCycles() const
    {
        return nandType == NandType::Tlc ? 3000 : 1000;
    }

    [[nodiscard]] std::string nandTypeName() const
    {
        return nandType == NandType::Tlc ? "TLC" : "QLC";
    }
};

struct MappingEntry
{
    bool mapped = false;
    std::size_t pageIndex = 0;
    std::size_t slot = 0;
};

struct PhysicalPage
{
    PageState state = PageState::Free;
    std::size_t writtenSlots = 0;
    std::array<std::int64_t, kMaxSlotsPerPhysicalPage> owners{};
    std::array<bool, kMaxSlotsPerPhysicalPage> valid{};
    std::unique_ptr<std::uint8_t[]> data;

    PhysicalPage()
    {
        owners.fill(-1);
        valid.fill(false);
    }

    PhysicalPage(PhysicalPage&&) noexcept = default;
    PhysicalPage& operator=(PhysicalPage&&) noexcept = default;

    PhysicalPage(const PhysicalPage&) = delete;
    PhysicalPage& operator=(const PhysicalPage&) = delete;
};

struct BlockStats
{
    std::size_t eraseCount = 0;
};

struct DeviceStats
{
    std::uint64_t hostReadCommands = 0;
    std::uint64_t hostWriteCommands = 0;
    std::uint64_t hostTrimCommands = 0;
    std::uint64_t hostFlushCommands = 0;

    std::uint64_t hostBytesRead = 0;
    std::uint64_t hostBytesWritten = 0;
    std::uint64_t hostBytesTrimmed = 0;

    std::uint64_t nandPageReads = 0;
    std::uint64_t nandPagePrograms = 0;
    std::uint64_t nandBlockErases = 0;
    std::uint64_t gcRuns = 0;
    std::uint64_t gcMovedPages = 0;
};

struct BlockCandidate
{
    bool valid = false;
    std::size_t blockIndex = 0;
    std::size_t writtenPages = 0;
    std::size_t writtenSlots = 0;
    std::size_t validSlots = 0;
};
} // namespace ssdemul
