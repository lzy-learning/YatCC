lexer grammar SYsULexer;

@lexer::header {
#include<string>
#include<vector>
// #include "SYsUToken.h"
}
// // 给自定义lexer加行号信息、行开始信息、文件名信息、前导空格信息
// @members {
// public:
//     std::string currentFile = "";
//     int currentSourceLine = 1;

//     bool pendingLeadingSpace = false;
//     bool pendingStartOfLine = true;

//     bool justSawLineDirective = false;

//     antlr4::Token* emit() override {
//         antlr4::Token* base = antlr4::Lexer::emit();

//         auto* t = new SYsUToken(base);

//         auto* sysuToken = dynamic_cast<SYsUToken*>(t);
//         sysuToken->logicalFile = currentFile;
//         sysuToken->logicalLine = currentSourceLine;
//         sysuToken->leadingSpace = pendingLeadingSpace;
//         sysuToken->startOfLine = pendingStartOfLine;

//         pendingLeadingSpace = false;
//         pendingStartOfLine = false;

//         delete base;
//         return t;
//     }
// }

@members {
public:
    int currentLine = 1;
    std::string currentFile = "";
    int fileStartLine = 0;
    std::vector<std::string> filenames;
    std::vector<int> startLines;
    std::vector<int> preprocessingLines;
    bool inPreprocessing = false;
    bool pendingPreprocessing = false;
}

Int : 'int';
Return : 'return';
If : 'if';
Else : 'else';
Break : 'break';
Continue : 'continue';
While : 'while';
For : 'for';
Void : 'void';
Const : 'const';


EqualEqual : '==';
LessEqual : '<=';
GreaterEqual : '>=';
ExclaimEqual : '!=';
PipePipe : '||';
AmpAmp : '&&';
Greater : '>';
Less : '<';
Exclaim : '!';

LeftParen : '(';
RightParen : ')';
LeftBracket : '[';
RightBracket : ']';
LeftBrace : '{';
RightBrace : '}';

Plus : '+';

Semi : ';';
Comma : ',';

Equal : '=';

Minus : '-';

Star : '*';

Slash : '/';

Percent : '%';

Identifier
    :   IdentifierNondigit
        (   IdentifierNondigit
        |   Digit
        )*
    ;

fragment
IdentifierNondigit
    :   Nondigit
    ;

fragment
Nondigit
    :   [a-zA-Z_]
    ;

fragment
Digit
    :   [0-9]
    ;

Constant
    :   IntegerConstant
    ;

fragment
IntegerConstant
    :   DecimalConstant
    |   OctalConstant
    |   HexadecimalConstant
    ;

fragment
DecimalConstant
    :   NonzeroDigit Digit*
    ;

fragment
OctalConstant
    :   '0' OctalDigit*
    ;

fragment
HexadecimalConstant
    :   '0x' HexadecimalDigit*
    ;

fragment
NonzeroDigit
    :   [1-9]
    ;

fragment
OctalDigit
    :   [0-7]
    ;

fragment
HexadecimalDigit
    :   [0-9a-zA-Z]
    ;


// 预处理信息处理，可以从预处理信息中获得文件名以及行号
// 预处理信息中的第一个数字即为行号
LineAfterPreprocessing
    :   '#' Whitespace* ~[\r\n]*
    {
        {
            std::string s = getText();
            std::size_t firstQuote = s.find('"');
            std::size_t secondQuote = s.find('"', firstQuote+1);
            if (firstQuote != std::string::npos && secondQuote != std::string::npos) {
                currentFile = s.substr(firstQuote + 1, secondQuote - firstQuote - 1);
            }
            
            std::size_t firstDigit = s.find_first_of("0123456789");
            if (firstDigit != std::string::npos) {
                std::size_t endDigit = s.find_first_not_of("0123456789", firstDigit);
                fileStartLine = std::stoi(s.substr(firstDigit, endDigit - firstDigit));
            }

            if(inPreprocessing){
                filenames[filenames.size()-1] = currentFile;
                startLines[startLines.size()-1] = fileStartLine;
                preprocessingLines[preprocessingLines.size()-1] = currentLine;
            }else{
                filenames.push_back(currentFile);
                startLines.push_back(fileStartLine);
                preprocessingLines.push_back(currentLine);
            }
            pendingPreprocessing = true;
        }
        
    }
        -> skip
    ;

Whitespace
    :   [ \t]+
        {
        }
        -> skip
    ;

// 换行符号，可以利用这个信息来更新行号
Newline
    :   (   '\r' '\n'?
        |   '\n'
        )
        {
            currentLine += 1;
            if(pendingPreprocessing){
                inPreprocessing = true;
                pendingPreprocessing = false;
            }else{
                inPreprocessing = false;
            }
        }
        -> skip
    ;

