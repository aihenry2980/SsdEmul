#pragma once

#include "SsdTypes.h"

#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

namespace ssdemul
{
class SsdEmulator;

void PrintHelp(std::ostream& out);
[[nodiscard]] DeviceConfig ParseArguments(int argc, char* argv[]);
void PrintReadResults(std::uint64_t slba, const std::vector<std::vector<std::uint8_t>>& lbas, std::ostream& out);
void RunCommand(SsdEmulator& emulator, const std::vector<std::string>& tokens, std::ostream& out);
void RunCommandLoop(SsdEmulator& emulator, bool interactive, std::istream& in, std::ostream& out, std::ostream& err);
} // namespace ssdemul
