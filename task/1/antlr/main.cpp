#include "SYsULexer.h" // 确保这里的头文件名与您生成的词法分析器匹配
// #include "SYsUToken.h"
#include <fstream>
#include <iostream>
#include <unordered_map>

// 映射定义，将ANTLR的tokenTypeName映射到clang的格式
std::unordered_map<std::string, std::string> tokenTypeMapping = {
  { "Int", "int" },
  { "Identifier", "identifier" },
  { "LeftParen", "l_paren" },
  { "RightParen", "r_paren" },
  { "RightBrace", "r_brace" },
  { "LeftBrace", "l_brace" },
  { "LeftBracket", "l_square" },
  { "RightBracket", "r_square" },
  { "Constant", "numeric_constant" },
  { "Return", "return" },
  { "Semi", "semi" },
  { "EOF", "eof" },
  { "Equal", "equal" },
  { "Plus", "plus" },
  { "Comma", "comma" },

  // 在这里继续添加其他映射
  { "Minus", "minus" },
  { "Star", "star" },
  { "Slash", "slash" },
  { "Percent", "percent" },
  { "If", "if" },
  { "Else", "else" },
  { "Break", "break" },
  { "Continue", "continue" },
  { "While", "while" },
  { "For", "for" },
  { "Void", "void" },
  { "Const", "const" },
  { "Greater", "greater"},
  { "EqualEqual", "equalequal"},
  { "Less", "less"},
  { "PipePipe", "pipepipe"},
  { "AmpAmp", "ampamp"},
  { "LessEqual", "lessequal"},
  { "GreaterEqual", "greaterequal"},
  { "Exclaim", "exclaim"},
  { "ExclaimEqual", "exclaimequal"}
};

int previousLastCharIdx = 0;
int previousLine = -1;
int idx = 0;

void
print_token(const antlr4::Token* token,
            const antlr4::CommonTokenStream& tokens,
            std::ofstream& outFile,
            const antlr4::Lexer& lexer)
{
  auto& vocabulary = lexer.getVocabulary();

  auto tokenTypeName =
    std::string(vocabulary.getSymbolicName(token->getType()));

  if (tokenTypeName.empty())
    tokenTypeName = "<UNKNOWN>"; // 处理可能的空字符串情况

  if (tokenTypeMapping.find(tokenTypeName) != tokenTypeMapping.end()) {
    tokenTypeName = tokenTypeMapping[tokenTypeName];
  }

  const SYsULexer& sysuLexer = dynamic_cast<const SYsULexer&>(lexer);
  // 更新当前所处文件
  int fileLine = token->getLine();
  if(idx < sysuLexer.preprocessingLines.size() - 1 && fileLine > sysuLexer.preprocessingLines[idx+1]){
    idx++;
  }
  // 根据源码开始行和预处理行数，推断当前源码行
  int line = fileLine - sysuLexer.preprocessingLines[idx] + sysuLexer.startLines[idx] - 1;
  int col = token->getCharPositionInLine() + 1;
  std::string filename = sysuLexer.filenames[idx];
  bool startOfLine = false;
  bool leadingSpace = false;
  // LeadingSpace和StartOfLine都通过简单的自动机判断
  if(line != previousLine){
    startOfLine = true;
    previousLastCharIdx = 0;
  }
  if(col != previousLastCharIdx + 1)
    leadingSpace = true;
  previousLine = line;
  previousLastCharIdx = token->getText().size() + col - 1;

  std::string locInfo = " Loc=<" + filename + ":" 
                  + std::to_string(line) + ":" + 
                  std::to_string(col) + ">";

  if (token->getText() != "<EOF>")
    outFile << tokenTypeName << " '" << token->getText() << "'";
  else
    outFile << tokenTypeName << " '"
            << "'";
  if(tokenTypeName == "eof")startOfLine = false;

  if (startOfLine)
    outFile << "\t [StartOfLine]";
  if (leadingSpace)
    outFile << " [LeadingSpace]";
  outFile << locInfo << std::endl;
}

int
main(int argc, char* argv[])
{
  if (argc != 3) {
    std::cout << "Usage: " << argv[0] << " <input> <output>\n";
    return -1;
  }

  std::ifstream inFile(argv[1]);
  if (!inFile) {
    std::cout << "Error: unable to open input file: " << argv[1] << '\n';
    return -2;
  }

  std::ofstream outFile(argv[2]);
  if (!outFile) {
    std::cout << "Error: unable to open output file: " << argv[2] << '\n';
    return -3;
  }

  std::cout << "程序 '" << argv[0] << std::endl;
  std::cout << "输入 '" << argv[1] << std::endl;
  std::cout << "输出 '" << argv[2] << std::endl;

  antlr4::ANTLRInputStream input(inFile);
  SYsULexer lexer(&input);

  antlr4::CommonTokenStream tokens(&lexer);
  tokens.fill();

  for (auto&& token : tokens.getTokens()) {
    print_token(token, tokens, outFile, lexer);
  }
}
