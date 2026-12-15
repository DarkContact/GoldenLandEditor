#pragma once
#include <string_view>
#include <string>
#include <map>
#include <set>

#include "parsers/CS_Parser.h"

class CS_Decompiler {
public:
    CS_Decompiler() = delete;

    static std::string decompile(
        const CS_Data& data,
        bool showDialogPhrases = true,
        const std::map<int, std::string>& sdbDialogStrings = {},
        const std::set<std::string>& externalVars = {"LastPhrase", "LastAnswer"}
    );

    static bool decompileToFile(
        std::string_view scrPath,
        const CS_Data& data,
        std::string* error = nullptr,
        bool showDialogPhrases = true,
        const std::map<int, std::string>& sdbDialogStrings = {},
        const std::set<std::string>& externalVars = {"LastPhrase", "LastAnswer"}
    );
};
