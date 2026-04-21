#include "SsdCli.h"
#include "SsdEmulator.h"

#include <exception>
#include <iostream>

#include <io.h>

int main(int argc, char* argv[])
{
    try
    {
        const ssdemul::DeviceConfig config = ssdemul::ParseArguments(argc, argv);
        ssdemul::SsdEmulator emulator(config);

        const bool interactive = _isatty(_fileno(stdin)) != 0;
        ssdemul::RunCommandLoop(emulator, interactive, std::cin, std::cout, std::cerr);

        emulator.Flush();
        return 0;
    }
    catch (const std::exception& ex)
    {
        std::cerr << "fatal: " << ex.what() << '\n';
        return 1;
    }
}
