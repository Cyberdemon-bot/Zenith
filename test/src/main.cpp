#include "Tester.h"
#include "Diff.h"

#include <charconv>
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char* argv[])
{
    Options opt;
    if (std::getenv("NO_COLOR")) Diff::s_Color = false;

    for (int i = 1; i < argc; ++i)
    {
        std::string arg = argv[i];
        if (arg == "-u" || arg == "--update") opt.update = true;
        else if (arg == "-d" || arg == "--dump") opt.dump = true;
        else if (arg == "--no-color") Diff::s_Color = false;
        else if (arg == "-h" || arg == "--help") { Tester::PrintUsage(); return 0; }
        else if ((arg == "-f" || arg == "--filter") && i + 1 < argc) opt.filter = argv[++i];
        else if ((arg == "-t" || arg == "--timeout") && i + 1 < argc)
        {
            std::string_view val = argv[++i];
            uint32_t ms = 0;
            auto [ptr, ec] = std::from_chars(val.data(), val.data() + val.size(), ms);
            if (ec != std::errc{} || ptr != val.data() + val.size())
            {
                std::cerr << "Invalid timeout value: " << val << "\n";
                Tester::PrintUsage();
                return 2;
            }
            opt.timeoutMs = ms;
        }
        else if (!arg.empty() && arg[0] == '-')
        {
            std::cerr << "Unknown or incomplete option: " << arg << "\n";
            Tester::PrintUsage();
            return 2;
        }
        else opt.dir = arg;
    }

    return Tester::Run(opt);
}
