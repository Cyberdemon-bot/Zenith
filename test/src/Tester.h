#pragma once

#include "TestCase.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

class Watchdog;

namespace fs = std::filesystem;

struct Options
{
    std::string dir = "test/cases";
    std::string filter;
    uint32_t timeoutMs = 2000;
    bool update = false;
    bool dump = false;
};

enum class TestResult
{
    Pass,
    Fail,
    Updated
};

class Tester
{
public:
    static int Run(const Options& opt);
    static TestResult RunCase(const TestCase& tc, const Options& opt, size_t nameWidth = 0, Watchdog* watchdog = nullptr);
    static std::vector<TestCase> LoadCases(const fs::path& dir, const std::string& filter);
    static void PrintUsage();
};
