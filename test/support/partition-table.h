#pragma once

// Reads a partition CSV and the project files around it. Tests run from the repository root.

#include <unity.h>

#include <cstdint>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace PartitionTable
{
struct Partition
{
    std::string name;
    std::string type;
    std::string subtype;
    uint32_t offset;
    uint32_t size;

    uint32_t end() const { return offset + size; }
};

inline std::string readFile(const char* path)
{
    std::ifstream file(path);
    TEST_ASSERT_TRUE_MESSAGE(file.is_open(), path);
    std::ostringstream text;
    text << file.rdbuf();
    return text.str();
}

inline std::string trim(const std::string& s)
{
    const size_t first = s.find_first_not_of(" \t\r");
    if (first == std::string::npos) return "";
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}

// Every data row; offsets and sizes must be spelled out as numbers.
inline std::vector<Partition> read(const char* path)
{
    std::istringstream lines(readFile(path));
    std::vector<Partition> table;
    for (std::string line; std::getline(lines, line);)
    {
        if (trim(line).empty() || trim(line)[0] == '#') continue;
        std::istringstream cells(line);
        std::string field[5];
        for (std::string& f : field)
        {
            std::getline(cells, f, ',');
            f = trim(f);
            TEST_ASSERT_FALSE_MESSAGE(f.empty(), line.c_str());
        }
        table.push_back({field[0], field[1], field[2],
                         static_cast<uint32_t>(std::stoul(field[3], nullptr, 0)),
                         static_cast<uint32_t>(std::stoul(field[4], nullptr, 0))});
    }
    return table;
}
}  // namespace PartitionTable
