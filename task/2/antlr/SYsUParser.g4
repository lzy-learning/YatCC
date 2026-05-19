parser grammar SYsUParser;

options {
  tokenVocab=SYsULexer;
}

functionDefinition
    :   declarationSpecifiers declarator compoundStatement
    ;

primaryExpression
    :   Identifier
    |   Constant
    |   LeftParen expression RightParen
    ;

postfixExpression
    :   primaryExpression
    |   postfixExpression LeftBracket expression RightBracket
    |   postfixExpression LeftParen argumentExpressionList? RightParen
    ;

argumentExpressionList
    :   assignmentExpression (Comma assignmentExpression)*
    ;

unaryExpression
    :   postfixExpression
    |   Plus unaryExpression
    |   Minus unaryExpression
    |   Exclaim unaryExpression
    ;

multiplicativeExpression
    :   unaryExpression
    |   multiplicativeExpression Star unaryExpression
    |   multiplicativeExpression Slash unaryExpression
    |   multiplicativeExpression Percent unaryExpression
    ;

additiveExpression
    :   multiplicativeExpression
    |   additiveExpression Plus multiplicativeExpression
    |   additiveExpression Minus multiplicativeExpression
    ;

relationalExpression
    :   additiveExpression
    |   relationalExpression Less additiveExpression
    |   relationalExpression Greater additiveExpression
    |   relationalExpression LessEqual additiveExpression
    |   relationalExpression GreaterEqual additiveExpression
    ;

equalityExpression
    :   relationalExpression
    |   equalityExpression EqualEqual relationalExpression
    |   equalityExpression ExclaimEqual relationalExpression
    ;

logicalAndExpression
    :   equalityExpression
    |   logicalAndExpression AmpAmp equalityExpression
    ;

logicalOrExpression
    :   logicalAndExpression
    |   logicalOrExpression PipePipe logicalAndExpression
    ;

assignmentExpression
    :   logicalOrExpression
    |   unaryExpression Equal assignmentExpression
    ;

expression
    :   assignmentExpression (Comma assignmentExpression)*
    ;


declaration
    :   declarationSpecifiers initDeclaratorList? Semi
    ;

declarationSpecifiers
    :   declarationSpecifier+
    ;

declarationSpecifier
    :   typeSpecifier | typeQualifier
    ;

typeQualifier
    :   Const;

initDeclaratorList
    :   initDeclarator (Comma initDeclarator)*
    ;

initDeclarator
    :   declarator (Equal initializer)?
    ;


typeSpecifier
    :   Int
    |   Void
    ;


declarator
    :   directDeclarator
    ;

directDeclarator
    :   Identifier
    |   directDeclarator LeftBracket assignmentExpression? RightBracket
    |   directDeclarator LeftParen parameterList? RightParen
    ;

parameterList
    :   parameterDeclaration (Comma parameterDeclaration)*
    ;

// 函数声明时可以不指定参数名称，但测试用例中没有，所以暂时不处理
parameterDeclaration
    :   declarationSpecifiers initDeclarator
    ;

identifierList
    :   Identifier (Comma Identifier)*
    ;

initializer
    :   assignmentExpression
    // 数组初始化
    |   LeftBrace initializerList? Comma? RightBrace
    ;

initializerList
    // :   designation? initializer (Comma designation? initializer)*
    :   initializer (Comma initializer)*
    ;

statement
    :   compoundStatement
    |   expressionStatement
    |   jumpStatement
    |   selectionStatement
    |   iterationStatement
    ;

compoundStatement
    :   LeftBrace blockItemList? RightBrace
    ;

blockItemList
    :   blockItem+
    ;

blockItem
    :   statement
    |   declaration
    ;

expressionStatement
    :   expression? Semi
    ;


jumpStatement
    :   (Return expression?) Semi
    |   Break Semi
    |   Continue Semi
    ;

selectionStatement
    :   If LeftParen expression RightParen statement (Else If LeftParen expression RightParen statement)* (Else statement)?
    ;

iterationStatement
    :   While LeftParen expression RightParen statement
    ;

compilationUnit
    :   translationUnit? EOF
    ;

translationUnit
    :   externalDeclaration+
    ;

externalDeclaration
    :   functionDefinition
    |   declaration
    ;

