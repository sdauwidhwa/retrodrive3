#pragma once
#include <string>
#include <vector>

// A row of the debug panel: a label, values in fixed-width columns, then a note running on. A
// header row titles a section and its columns.
struct debug_table_row {
    std::string              label;
    std::vector<std::string> values;
    std::string              note;
    bool                     wz_header{};
};
