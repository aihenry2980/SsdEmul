#include "SsdCli.h"

#include "SsdEmulator.h"
#include "SsdUtil.h"

#include <cstdlib>
#include <iomanip>
#include <iostream>
#include <stdexcept>

namespace ssdemul
{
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
    out << "  help\n";
    out << "  exit\n\n";
    out << "Notes:\n";
    out << "  - LBA size is fixed at 4096 bytes.\n";
    out << "  - The page-mapping granularity is configurable to 4 KiB, 8 KiB, or 16 KiB.\n";
    out << "  - NAND physical pages are fixed at 16 KiB. 4 KiB and 8 KiB mappings are packed\n";
    out << "    into a physical page and sealed on flush or when the page becomes full.\n";
    out << "  - Pattern accepts a single-byte hex fill like 0xAA or any ASCII token repeated.\n\n";
    out << "Example:\n";
    out << "  identify\n";
    out << "  write 0 4 0xAB\n";
    out << "  read 0 4\n";
    out << "  trim 2 2\n";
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
