#include "SsdEmulator.h"

#include "SsdUtil.h"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <ostream>
#include <stdexcept>

namespace ssdemul
{
namespace
{
struct GcFlagReset
{
    bool& flag;

    ~GcFlagReset()
    {
        flag = false;
    }
};
} // namespace

SsdEmulator::SsdEmulator(DeviceConfig config)
    : config_(std::move(config)),
      mapping_(config_.logicalPageCount()),
      pages_(config_.totalPhysicalPages()),
      blocks_(config_.totalBlocks()),
      freePageCount_(config_.totalPhysicalPages()),
      gcLowWatermarkPages_(std::max<std::size_t>(config_.pagesPerBlock, 8))
{
    ValidateConfig();
}

void SsdEmulator::PrintIdentify(std::ostream& out) const
{
    out << "NVMe SSD Emulator\n";
    out << "  namespace lba size      : " << kLbaSize << " B\n";
    out << "  mapping page size       : " << config_.mappingPageSize << " B\n";
    out << "  nand physical page size : " << kPhysicalPageSize << " B\n";
    out << "  slots per nand page     : " << config_.slotCountPerPhysicalPage() << '\n';
    out << "  nand type               : " << config_.nandTypeName() << '\n';
    out << "  nominal PE cycles       : " << config_.nominalMaxPeCycles() << '\n';
    out << "  channels                : " << config_.channels << '\n';
    out << "  luns per channel        : " << config_.lunsPerChannel << '\n';
    out << "  blocks per lun          : " << config_.blocksPerLun << '\n';
    out << "  pages per block         : " << config_.pagesPerBlock << '\n';
    out << "  total physical pages    : " << config_.totalPhysicalPages() << '\n';
    out << "  total physical bytes    : " << FormatBytes(config_.totalPhysicalBytes()) << '\n';
    out << "  overprovision           : " << config_.overprovisionPercent << "%\n";
    out << "  namespace bytes         : " << FormatBytes(config_.namespaceBytes()) << '\n';
    out << "  namespace LBAs          : " << config_.namespaceLbaCount() << '\n';
    out << "  logical mapping pages   : " << config_.logicalPageCount() << '\n';
    out << "  free physical pages     : " << freePageCount_ << '\n';
    out << "  open physical page      : ";
    if (openPageIndex_ == kInvalidIndex)
    {
        out << "none\n";
    }
    else
    {
        out << openPageIndex_ << '\n';
    }
}

void SsdEmulator::PrintStats(std::ostream& out) const
{
    const double writeAmplification =
        stats_.hostBytesWritten == 0
            ? 0.0
            : static_cast<double>(stats_.nandPagePrograms * kPhysicalPageSize) /
                  static_cast<double>(stats_.hostBytesWritten);

    out << "FTL / NAND stats\n";
    out << "  host write commands : " << stats_.hostWriteCommands << '\n';
    out << "  host read commands  : " << stats_.hostReadCommands << '\n';
    out << "  host trim commands  : " << stats_.hostTrimCommands << '\n';
    out << "  host flush commands : " << stats_.hostFlushCommands << '\n';
    out << "  host bytes written  : " << FormatBytes(stats_.hostBytesWritten) << '\n';
    out << "  host bytes read     : " << FormatBytes(stats_.hostBytesRead) << '\n';
    out << "  host bytes trimmed  : " << FormatBytes(stats_.hostBytesTrimmed) << '\n';
    out << "  nand page reads     : " << stats_.nandPageReads << '\n';
    out << "  nand page programs  : " << stats_.nandPagePrograms << '\n';
    out << "  nand block erases   : " << stats_.nandBlockErases << '\n';
    out << "  gc runs             : " << stats_.gcRuns << '\n';
    out << "  gc moved pages      : " << stats_.gcMovedPages << '\n';
    out << "  write amplification : " << std::fixed << std::setprecision(3) << writeAmplification << '\n';
    out << "  free physical pages : " << freePageCount_ << '\n';
    out << "  mapped logical pages: " << CountMappedPages() << '\n';
    out << "  highest erase count : " << HighestEraseCount() << '\n';
}

void SsdEmulator::Flush()
{
    SealOpenPage();
    ++stats_.hostFlushCommands;
}

void SsdEmulator::Write(std::uint64_t slba, std::uint64_t lbaCount, const std::string& patternToken)
{
    const std::uint64_t byteCount = CheckedTransferBytes(slba, lbaCount);
    const auto payload = BuildPatternPayload(static_cast<std::size_t>(byteCount), patternToken);

    std::unordered_set<std::size_t> rmwReads;
    const std::uint64_t startByte = slba * kLbaSize;
    const std::uint64_t endByte = startByte + byteCount;

    std::size_t payloadOffset = 0;
    for (std::uint64_t lpn = startByte / config_.mappingPageSize;
         lpn < static_cast<std::uint64_t>(mapping_.size()) &&
         (lpn * static_cast<std::uint64_t>(config_.mappingPageSize)) < endByte;
         ++lpn)
    {
        const std::uint64_t pageStart = lpn * static_cast<std::uint64_t>(config_.mappingPageSize);
        const std::uint64_t pageEnd = pageStart + config_.mappingPageSize;
        const std::uint64_t writeStart = std::max(startByte, pageStart);
        const std::uint64_t writeEnd = std::min(endByte, pageEnd);
        const std::size_t segmentOffset = static_cast<std::size_t>(writeStart - pageStart);
        const std::size_t segmentBytes = static_cast<std::size_t>(writeEnd - writeStart);

        std::vector<std::uint8_t> logicalPage(config_.mappingPageSize, 0);
        const bool fullPageOverwrite = segmentOffset == 0 && segmentBytes == config_.mappingPageSize;
        if (!fullPageOverwrite)
        {
            ReadLogicalPage(static_cast<std::size_t>(lpn), logicalPage, &rmwReads);
        }

        std::copy_n(payload.begin() + static_cast<std::ptrdiff_t>(payloadOffset),
                    static_cast<std::ptrdiff_t>(segmentBytes),
                    logicalPage.begin() + static_cast<std::ptrdiff_t>(segmentOffset));
        payloadOffset += segmentBytes;
        ProgramLogicalPage(static_cast<std::size_t>(lpn), logicalPage, false);
    }

    stats_.hostWriteCommands += 1;
    stats_.hostBytesWritten += byteCount;
    stats_.nandPageReads += rmwReads.size();
}

std::vector<std::vector<std::uint8_t>> SsdEmulator::Read(std::uint64_t slba, std::uint64_t lbaCount)
{
    const std::uint64_t byteCount = CheckedTransferBytes(slba, lbaCount);
    std::vector<std::uint8_t> payload(static_cast<std::size_t>(byteCount), 0);

    std::unordered_set<std::size_t> nandReads;
    const std::uint64_t startByte = slba * kLbaSize;
    const std::uint64_t endByte = startByte + byteCount;

    std::size_t payloadOffset = 0;
    for (std::uint64_t lpn = startByte / config_.mappingPageSize;
         lpn < static_cast<std::uint64_t>(mapping_.size()) &&
         (lpn * static_cast<std::uint64_t>(config_.mappingPageSize)) < endByte;
         ++lpn)
    {
        const std::uint64_t pageStart = lpn * static_cast<std::uint64_t>(config_.mappingPageSize);
        const std::uint64_t pageEnd = pageStart + config_.mappingPageSize;
        const std::uint64_t readStart = std::max(startByte, pageStart);
        const std::uint64_t readEnd = std::min(endByte, pageEnd);
        const std::size_t segmentOffset = static_cast<std::size_t>(readStart - pageStart);
        const std::size_t segmentBytes = static_cast<std::size_t>(readEnd - readStart);

        std::vector<std::uint8_t> logicalPage(config_.mappingPageSize, 0);
        ReadLogicalPage(static_cast<std::size_t>(lpn), logicalPage, &nandReads);

        std::copy_n(logicalPage.begin() + static_cast<std::ptrdiff_t>(segmentOffset),
                    static_cast<std::ptrdiff_t>(segmentBytes),
                    payload.begin() + static_cast<std::ptrdiff_t>(payloadOffset));
        payloadOffset += segmentBytes;
    }

    stats_.hostReadCommands += 1;
    stats_.hostBytesRead += byteCount;
    stats_.nandPageReads += nandReads.size();

    std::vector<std::vector<std::uint8_t>> result;
    const std::size_t lbaCountAsSize = static_cast<std::size_t>(lbaCount);
    result.reserve(lbaCountAsSize);
    for (std::size_t i = 0; i < lbaCountAsSize; ++i)
    {
        const auto begin = payload.begin() + static_cast<std::ptrdiff_t>(i * kLbaSize);
        result.emplace_back(begin, begin + static_cast<std::ptrdiff_t>(kLbaSize));
    }
    return result;
}

void SsdEmulator::Trim(std::uint64_t slba, std::uint64_t lbaCount)
{
    const std::uint64_t byteCount = CheckedTransferBytes(slba, lbaCount);
    const std::uint64_t startByte = slba * kLbaSize;
    const std::uint64_t endByte = startByte + byteCount;
    std::unordered_set<std::size_t> rmwReads;

    for (std::uint64_t lpn = startByte / config_.mappingPageSize;
         lpn < static_cast<std::uint64_t>(mapping_.size()) &&
         (lpn * static_cast<std::uint64_t>(config_.mappingPageSize)) < endByte;
         ++lpn)
    {
        const std::uint64_t pageStart = lpn * static_cast<std::uint64_t>(config_.mappingPageSize);
        const std::uint64_t pageEnd = pageStart + config_.mappingPageSize;
        const std::uint64_t trimStart = std::max(startByte, pageStart);
        const std::uint64_t trimEnd = std::min(endByte, pageEnd);
        const std::size_t segmentOffset = static_cast<std::size_t>(trimStart - pageStart);
        const std::size_t segmentBytes = static_cast<std::size_t>(trimEnd - trimStart);

        const bool fullPageTrim = segmentOffset == 0 && segmentBytes == config_.mappingPageSize;
        if (fullPageTrim)
        {
            UnmapLogicalPage(static_cast<std::size_t>(lpn));
            continue;
        }

        std::vector<std::uint8_t> logicalPage(config_.mappingPageSize, 0);
        ReadLogicalPage(static_cast<std::size_t>(lpn), logicalPage, &rmwReads);
        std::fill_n(logicalPage.begin() + static_cast<std::ptrdiff_t>(segmentOffset),
                    static_cast<std::ptrdiff_t>(segmentBytes),
                    static_cast<std::uint8_t>(0));
        ProgramLogicalPage(static_cast<std::size_t>(lpn), logicalPage, false);
    }

    stats_.hostTrimCommands += 1;
    stats_.hostBytesTrimmed += byteCount;
    stats_.nandPageReads += rmwReads.size();
}

void SsdEmulator::DumpMapping(std::size_t startLpn, std::size_t count, std::ostream& out) const
{
    const std::size_t endLpn = std::min(startLpn + count, mapping_.size());
    for (std::size_t lpn = startLpn; lpn < endLpn; ++lpn)
    {
        out << "LPN " << lpn << ": ";
        const auto& entry = mapping_[lpn];
        if (!entry.mapped)
        {
            out << "unmapped\n";
            continue;
        }

        const auto [channel, lun, block, page] = DecodePhysicalPage(entry.pageIndex);
        out << "PPA page=" << entry.pageIndex << " slot=" << entry.slot << " [ch=" << channel << ", lun=" << lun
            << ", block=" << block << ", page=" << page << "]\n";
    }
}

void SsdEmulator::DumpPhysicalPage(std::size_t pageIndex, std::ostream& out) const
{
    if (pageIndex >= pages_.size())
    {
        throw std::runtime_error("physical page index out of range");
    }

    const auto& page = pages_[pageIndex];
    const auto [channel, lun, block, pageInBlock] = DecodePhysicalPage(pageIndex);
    out << "Physical page " << pageIndex << " [ch=" << channel << ", lun=" << lun << ", block=" << block
        << ", page=" << pageInBlock << "]\n";
    out << "  state        : " << PageStateName(page.state) << '\n';
    out << "  written slots: " << page.writtenSlots << " / " << config_.slotCountPerPhysicalPage() << '\n';

    for (std::size_t slot = 0; slot < config_.slotCountPerPhysicalPage(); ++slot)
    {
        out << "  slot " << slot << " : ";
        if (slot >= page.writtenSlots)
        {
            out << "empty\n";
            continue;
        }

        out << "lpn=" << page.owners[slot] << ", valid=" << (page.valid[slot] ? "yes" : "no");
        if (page.data)
        {
            std::vector<std::uint8_t> preview(config_.mappingPageSize);
            const std::size_t offset = slot * config_.mappingPageSize;
            std::memcpy(preview.data(), page.data.get() + offset, config_.mappingPageSize);
            out << ", preview=" << HexPreview(preview, 16);
        }
        out << '\n';
    }
}

void SsdEmulator::ValidateConfig() const
{
    if (config_.mappingPageSize != 4096 && config_.mappingPageSize != 8192 && config_.mappingPageSize != 16384)
    {
        throw std::runtime_error("mapping page size must be 4096, 8192, or 16384 bytes");
    }

    if (config_.channels == 0 || config_.lunsPerChannel == 0 || config_.blocksPerLun == 0 || config_.pagesPerBlock == 0)
    {
        throw std::runtime_error("nand geometry values must all be greater than zero");
    }

    if (config_.overprovisionPercent >= 100)
    {
        throw std::runtime_error("overprovision percent must be less than 100");
    }

    if (config_.logicalPageCount() == 0)
    {
        throw std::runtime_error("namespace capacity becomes zero with the current geometry");
    }
}

const char* SsdEmulator::PageStateName(PageState state)
{
    switch (state)
    {
    case PageState::Free:
        return "free";
    case PageState::Open:
        return "open";
    case PageState::Closed:
        return "closed";
    default:
        return "unknown";
    }
}

std::uint64_t SsdEmulator::CheckedTransferBytes(std::uint64_t slba, std::uint64_t lbaCount) const
{
    if (lbaCount == 0)
    {
        throw std::runtime_error("transfer length must be greater than zero");
    }

    const std::uint64_t namespaceLbas = config_.namespaceLbaCount();
    if (slba >= namespaceLbas || lbaCount > namespaceLbas - slba)
    {
        throw std::runtime_error("LBA range exceeds namespace capacity");
    }

    return lbaCount * kLbaSize;
}

std::size_t SsdEmulator::CountMappedPages() const
{
    std::size_t count = 0;
    for (const auto& entry : mapping_)
    {
        if (entry.mapped)
        {
            ++count;
        }
    }
    return count;
}

std::size_t SsdEmulator::HighestEraseCount() const
{
    std::size_t highest = 0;
    for (const auto& block : blocks_)
    {
        highest = std::max(highest, block.eraseCount);
    }
    return highest;
}

std::tuple<std::size_t, std::size_t, std::size_t, std::size_t> SsdEmulator::DecodePhysicalPage(std::size_t pageIndex) const
{
    const std::size_t globalBlock = pageIndex / config_.pagesPerBlock;
    const std::size_t pageInBlock = pageIndex % config_.pagesPerBlock;
    const std::size_t lunStride = config_.blocksPerLun;
    const std::size_t channelStride = config_.lunsPerChannel * lunStride;
    const std::size_t channel = globalBlock / channelStride;
    const std::size_t lun = (globalBlock / lunStride) % config_.lunsPerChannel;
    const std::size_t block = globalBlock % config_.blocksPerLun;
    return {channel, lun, block, pageInBlock};
}

std::size_t SsdEmulator::BlockIndexFromPage(std::size_t pageIndex) const
{
    return pageIndex / config_.pagesPerBlock;
}

void SsdEmulator::ReadLogicalPage(std::size_t lpn,
                                  std::vector<std::uint8_t>& output,
                                  std::unordered_set<std::size_t>* nandReadTracker) const
{
    std::fill(output.begin(), output.end(), static_cast<std::uint8_t>(0));
    const auto& entry = mapping_[lpn];
    if (!entry.mapped)
    {
        return;
    }

    const auto& page = pages_[entry.pageIndex];
    if (!page.data || entry.slot >= page.writtenSlots)
    {
        return;
    }

    if (page.state == PageState::Closed && nandReadTracker != nullptr)
    {
        nandReadTracker->insert(entry.pageIndex);
    }

    const std::size_t offset = entry.slot * config_.mappingPageSize;
    std::memcpy(output.data(), page.data.get() + offset, config_.mappingPageSize);
}

void SsdEmulator::UnmapLogicalPage(std::size_t lpn)
{
    auto& entry = mapping_[lpn];
    if (!entry.mapped)
    {
        return;
    }

    InvalidatePhysicalSlot(entry.pageIndex, entry.slot);
    entry = {};
}

void SsdEmulator::ProgramLogicalPage(std::size_t lpn, const std::vector<std::uint8_t>& data, bool fromGc)
{
    if (data.size() != config_.mappingPageSize)
    {
        throw std::runtime_error("logical page payload size mismatch");
    }

    const auto [pageIndex, slot] = AllocateWritableSlot();
    auto& page = pages_[pageIndex];
    const std::size_t offset = slot * config_.mappingPageSize;
    std::memcpy(page.data.get() + offset, data.data(), data.size());
    page.owners[slot] = static_cast<std::int64_t>(lpn);
    page.valid[slot] = true;

    if (mapping_[lpn].mapped)
    {
        InvalidatePhysicalSlot(mapping_[lpn].pageIndex, mapping_[lpn].slot);
    }

    mapping_[lpn] = MappingEntry{true, pageIndex, slot};

    if (fromGc)
    {
        ++stats_.gcMovedPages;
    }
}

void SsdEmulator::InvalidatePhysicalSlot(std::size_t pageIndex, std::size_t slot)
{
    auto& page = pages_[pageIndex];
    if (slot < page.valid.size())
    {
        page.valid[slot] = false;
    }
}

std::pair<std::size_t, std::size_t> SsdEmulator::AllocateWritableSlot()
{
    if (openPageIndex_ == kInvalidIndex || pages_[openPageIndex_].writtenSlots == config_.slotCountPerPhysicalPage())
    {
        SealOpenPage();
        OpenFreshPhysicalPage();
    }

    auto& page = pages_[openPageIndex_];
    const std::size_t slot = page.writtenSlots;
    ++page.writtenSlots;
    if (page.writtenSlots == config_.slotCountPerPhysicalPage())
    {
        const auto result = std::pair{openPageIndex_, slot};
        SealOpenPage();
        return result;
    }

    return {openPageIndex_, slot};
}

void SsdEmulator::OpenFreshPhysicalPage()
{
    if (freePageCount_ <= gcLowWatermarkPages_)
    {
        GarbageCollect();
    }

    const std::size_t pageCount = pages_.size();
    for (std::size_t scanned = 0; scanned < pageCount; ++scanned)
    {
        const std::size_t candidate = (allocationCursor_ + scanned) % pageCount;
        if (pages_[candidate].state == PageState::Free)
        {
            auto& page = pages_[candidate];
            page.state = PageState::Open;
            page.writtenSlots = 0;
            page.owners.fill(-1);
            page.valid.fill(false);
            page.data = std::make_unique<std::uint8_t[]>(kPhysicalPageSize);
            std::fill_n(page.data.get(), kPhysicalPageSize, static_cast<std::uint8_t>(0xFF));

            openPageIndex_ = candidate;
            allocationCursor_ = (candidate + 1) % pageCount;
            --freePageCount_;
            return;
        }
    }

    GarbageCollect();

    for (std::size_t scanned = 0; scanned < pageCount; ++scanned)
    {
        const std::size_t candidate = (allocationCursor_ + scanned) % pageCount;
        if (pages_[candidate].state == PageState::Free)
        {
            auto& page = pages_[candidate];
            page.state = PageState::Open;
            page.writtenSlots = 0;
            page.owners.fill(-1);
            page.valid.fill(false);
            page.data = std::make_unique<std::uint8_t[]>(kPhysicalPageSize);
            std::fill_n(page.data.get(), kPhysicalPageSize, static_cast<std::uint8_t>(0xFF));

            openPageIndex_ = candidate;
            allocationCursor_ = (candidate + 1) % pageCount;
            --freePageCount_;
            return;
        }
    }

    throw std::runtime_error("no free NAND pages remain; garbage collection could not free space");
}

void SsdEmulator::SealOpenPage()
{
    if (openPageIndex_ == kInvalidIndex)
    {
        return;
    }

    auto& page = pages_[openPageIndex_];
    if (page.state == PageState::Open)
    {
        page.state = PageState::Closed;
        if (page.writtenSlots > 0)
        {
            ++stats_.nandPagePrograms;
        }
    }

    openPageIndex_ = kInvalidIndex;
}

BlockCandidate SsdEmulator::EvaluateBlock(std::size_t blockIndex) const
{
    BlockCandidate candidate{};
    candidate.blockIndex = blockIndex;

    const std::size_t startPage = blockIndex * config_.pagesPerBlock;
    const std::size_t endPage = startPage + config_.pagesPerBlock;
    for (std::size_t pageIndex = startPage; pageIndex < endPage; ++pageIndex)
    {
        const auto& page = pages_[pageIndex];
        if (page.state == PageState::Free || page.state == PageState::Open)
        {
            continue;
        }

        ++candidate.writtenPages;
        candidate.writtenSlots += page.writtenSlots;
        for (std::size_t slot = 0; slot < page.writtenSlots; ++slot)
        {
            if (page.valid[slot])
            {
                ++candidate.validSlots;
            }
        }
    }

    candidate.valid = candidate.writtenPages > 0 && candidate.validSlots < candidate.writtenSlots;
    return candidate;
}

void SsdEmulator::GarbageCollect()
{
    if (gcActive_)
    {
        return;
    }

    gcActive_ = true;
    GcFlagReset guard{gcActive_};

    SealOpenPage();

    BlockCandidate best{};
    for (std::size_t blockIndex = 0; blockIndex < blocks_.size(); ++blockIndex)
    {
        const auto candidate = EvaluateBlock(blockIndex);
        if (!candidate.valid)
        {
            continue;
        }

        const std::size_t candidateInvalidSlots = candidate.writtenSlots - candidate.validSlots;
        const std::size_t bestInvalidSlots = best.writtenSlots - best.validSlots;
        if (!best.valid || candidateInvalidSlots > bestInvalidSlots ||
            (candidateInvalidSlots == bestInvalidSlots && candidate.validSlots < best.validSlots))
        {
            best = candidate;
        }
    }

    if (!best.valid)
    {
        return;
    }

    ++stats_.gcRuns;

    const std::size_t startPage = best.blockIndex * config_.pagesPerBlock;
    const std::size_t endPage = startPage + config_.pagesPerBlock;
    for (std::size_t pageIndex = startPage; pageIndex < endPage; ++pageIndex)
    {
        auto& page = pages_[pageIndex];
        if (page.state != PageState::Closed || !page.data)
        {
            continue;
        }

        for (std::size_t slot = 0; slot < page.writtenSlots; ++slot)
        {
            if (!page.valid[slot])
            {
                continue;
            }

            const auto lpn = static_cast<std::size_t>(page.owners[slot]);
            const auto& current = mapping_[lpn];
            if (!current.mapped || current.pageIndex != pageIndex || current.slot != slot)
            {
                continue;
            }

            std::vector<std::uint8_t> logicalPage(config_.mappingPageSize, 0);
            const std::size_t offset = slot * config_.mappingPageSize;
            std::memcpy(logicalPage.data(), page.data.get() + offset, config_.mappingPageSize);
            ProgramLogicalPage(lpn, logicalPage, true);
        }
    }

    EraseBlock(best.blockIndex);
}

void SsdEmulator::EraseBlock(std::size_t blockIndex)
{
    const std::size_t startPage = blockIndex * config_.pagesPerBlock;
    const std::size_t endPage = startPage + config_.pagesPerBlock;
    std::size_t reclaimedPages = 0;
    for (std::size_t pageIndex = startPage; pageIndex < endPage; ++pageIndex)
    {
        auto& page = pages_[pageIndex];
        if (page.state == PageState::Free)
        {
            continue;
        }

        if (page.state == PageState::Open)
        {
            throw std::runtime_error("internal error: attempted to erase a block with an open page");
        }

        page.state = PageState::Free;
        page.writtenSlots = 0;
        page.owners.fill(-1);
        page.valid.fill(false);
        page.data.reset();
        ++reclaimedPages;
    }

    freePageCount_ += reclaimedPages;
    ++blocks_[blockIndex].eraseCount;
    ++stats_.nandBlockErases;
}
} // namespace ssdemul
