#pragma once

#include "SsdTypes.h"

#include <cstddef>
#include <cstdint>
#include <iosfwd>
#include <string>
#include <tuple>
#include <unordered_set>
#include <utility>
#include <vector>

namespace ssdemul
{
class SsdEmulator
{
public:
    explicit SsdEmulator(DeviceConfig config);

    [[nodiscard]] const DeviceConfig& GetConfig() const
    {
        return config_;
    }

    void PrintIdentify(std::ostream& out) const;
    void PrintStats(std::ostream& out) const;

    void Flush();
    void Write(std::uint64_t slba, std::uint64_t lbaCount, const std::string& patternToken);
    std::vector<std::vector<std::uint8_t>> Read(std::uint64_t slba, std::uint64_t lbaCount);
    void Trim(std::uint64_t slba, std::uint64_t lbaCount);
    void DumpMapping(std::size_t startLpn, std::size_t count, std::ostream& out) const;
    void DumpPhysicalPage(std::size_t pageIndex, std::ostream& out) const;

private:
    void ValidateConfig() const;
    [[nodiscard]] static const char* PageStateName(PageState state);
    [[nodiscard]] std::uint64_t CheckedTransferBytes(std::uint64_t slba, std::uint64_t lbaCount) const;
    [[nodiscard]] std::size_t CountMappedPages() const;
    [[nodiscard]] std::size_t HighestEraseCount() const;
    [[nodiscard]] std::tuple<std::size_t, std::size_t, std::size_t, std::size_t> DecodePhysicalPage(
        std::size_t pageIndex) const;
    [[nodiscard]] std::size_t BlockIndexFromPage(std::size_t pageIndex) const;
    void ReadLogicalPage(std::size_t lpn,
                         std::vector<std::uint8_t>& output,
                         std::unordered_set<std::size_t>* nandReadTracker) const;
    void UnmapLogicalPage(std::size_t lpn);
    void ProgramLogicalPage(std::size_t lpn, const std::vector<std::uint8_t>& data, bool fromGc);
    void InvalidatePhysicalSlot(std::size_t pageIndex, std::size_t slot);
    [[nodiscard]] std::pair<std::size_t, std::size_t> AllocateWritableSlot();
    void OpenFreshPhysicalPage();
    void SealOpenPage();
    [[nodiscard]] BlockCandidate EvaluateBlock(std::size_t blockIndex) const;
    void GarbageCollect();
    void EraseBlock(std::size_t blockIndex);

    DeviceConfig config_;
    std::vector<MappingEntry> mapping_;
    std::vector<PhysicalPage> pages_;
    std::vector<BlockStats> blocks_;
    DeviceStats stats_{};

    std::size_t openPageIndex_ = kInvalidIndex;
    std::size_t freePageCount_ = 0;
    std::size_t allocationCursor_ = 0;
    std::size_t gcLowWatermarkPages_ = 0;
    bool gcActive_ = false;
};
} // namespace ssdemul
