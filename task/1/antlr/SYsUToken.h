#pragma once

#include "antlr4-runtime.h"
#include <string>

class SYsUToken : public antlr4::CommonToken {
public:
    std::string logicalFile;
    int logicalLine = 1;
    bool leadingSpace = false;
    bool startOfLine = false;

    using antlr4::CommonToken::CommonToken;

    SYsUToken(antlr4::Token* oldToken)
        : antlr4::CommonToken(oldToken) {}
};
