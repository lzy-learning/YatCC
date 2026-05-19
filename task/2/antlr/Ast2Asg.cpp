#include "Ast2Asg.hpp"
#include <unordered_map>

#define self (*this)

namespace asg {

// 符号表，保存当前作用域的所有声明
struct Ast2Asg::Symtbl : public std::unordered_map<std::string, Decl*>
{
  Ast2Asg& m;
  Symtbl* mPrev;

  Symtbl(Ast2Asg& m)
    : m(m)
    , mPrev(m.mSymtbl)
  {
    m.mSymtbl = this;
  }

  ~Symtbl() { m.mSymtbl = mPrev; }

  Decl* resolve(const std::string& name);
};

Decl*
Ast2Asg::Symtbl::resolve(const std::string& name)
{
  auto iter = find(name);
  if (iter != end())
    return iter->second;
  ASSERT(mPrev != nullptr); // 标识符未定义
  return mPrev->resolve(name);
}

TranslationUnit*
Ast2Asg::operator()(ast::TranslationUnitContext* ctx)
{
  auto ret = make<asg::TranslationUnit>();
  if (ctx == nullptr)
    return ret;

  Symtbl localDecls(self);

  for (auto&& i : ctx->externalDeclaration()) {
    if (auto p = i->declaration()) {
      auto decls = self(p);
      ret->decls.insert(ret->decls.end(),
                        std::make_move_iterator(decls.begin()),
                        std::make_move_iterator(decls.end()));
    }

    else if (auto p = i->functionDefinition()) {
      auto funcDecl = self(p);
      ret->decls.push_back(funcDecl);

      // 添加到声明表
      localDecls[funcDecl->name] = funcDecl;
    }

    else
      ABORT();
  }

  return ret;
}

//==============================================================================
// 类型
//==============================================================================

Ast2Asg::SpecQual
Ast2Asg::operator()(ast::DeclarationSpecifiersContext* ctx)
{
  SpecQual ret = { Type::Spec::kINVALID, Type::Qual() };

  for (auto&& i : ctx->declarationSpecifier()) {
    if (auto p = i->typeSpecifier()) {
      if (ret.first == Type::Spec::kINVALID) {
        if (p->Int())
          ret.first = Type::Spec::kInt;
        // 处理void
        else if(p->Void())
          ret.first = Type::Spec::kVoid;
        else
          ABORT(); // 未知的类型说明符
      }

      else
        ABORT(); // 未知的类型说明符
    }
    // typeQualifier处理，比如const
    else if(auto p = i->typeQualifier()){
      if (p->Const())
        ret.second.const_ = true;
      else
        ABORT();    // 目前仅支持const
    }
    else
      ABORT();
  }

  return ret;
}

std::pair<TypeExpr*, std::string>
Ast2Asg::operator()(ast::DeclaratorContext* ctx, TypeExpr* sub)
{
  return self(ctx->directDeclarator(), sub);
}

static int
eval_arrlen(Expr* expr)
{
  if (auto p = expr->dcst<IntegerLiteral>())
    return p->val;

  if (auto p = expr->dcst<DeclRefExpr>()) {
    if (p->decl == nullptr)
      ABORT();

    auto var = p->decl->dcst<VarDecl>();
    if (!var || !var->type->qual.const_)
      ABORT(); // 数组长度必须是编译期常量

    switch (var->type->spec) {
      case Type::Spec::kChar:
      case Type::Spec::kInt:
      case Type::Spec::kLong:
      case Type::Spec::kLongLong:
        return eval_arrlen(var->init);

      default:
        ABORT(); // 长度表达式必须是数值类型
    }
  }

  if (auto p = expr->dcst<UnaryExpr>()) {
    auto sub = eval_arrlen(p->sub);

    switch (p->op) {
      case UnaryExpr::kPos:
        return sub;

      case UnaryExpr::kNeg:
        return -sub;

      default:
        ABORT();
    }
  }

  if (auto p = expr->dcst<BinaryExpr>()) {
    auto lft = eval_arrlen(p->lft);
    auto rht = eval_arrlen(p->rht);

    switch (p->op) {
      case BinaryExpr::kAdd:
        return lft + rht;

      case BinaryExpr::kSub:
        return lft - rht;

      default:
        ABORT();
    }
  }

  if (auto p = expr->dcst<InitListExpr>()) {
    if (p->list.empty())
      return 0;
    return eval_arrlen(p->list[0]);
  }

  ABORT();
}

std::pair<TypeExpr*, std::string>
Ast2Asg::operator()(ast::DirectDeclaratorContext* ctx, TypeExpr* sub)
{
  // 变量声明处理
  if (auto p = ctx->Identifier())
    return { sub, p->getText() };

  // 数组声明处理
  if (ctx->LeftBracket()) {
    auto arrayType = make<ArrayType>();
    arrayType->sub = sub;

    if (auto p = ctx->assignmentExpression())
      arrayType->len = eval_arrlen(self(p));
    else
      arrayType->len = ArrayType::kUnLen;

    return self(ctx->directDeclarator(), arrayType);
  }

  // 函数声明处理
  if (ctx->LeftParen()){
    auto funcType = make<FunctionType>();
    funcType->sub = sub;

    if(auto p = ctx->parameterList()){
      self(ctx->parameterList());
      // 添加函数参数类型数组
      for(Decl* decl : this->parsedParams){
        funcType->params.push_back(decl->type);
      }
    }

    return self(ctx->directDeclarator(), funcType);
  }
  ABORT();
}

void
Ast2Asg::operator()(ast::ParameterListContext* ctx){
  for(auto&& p : ctx->parameterDeclaration()){
    this->parsedParams.push_back(self(p));
  }
}

// 处理函数参数定义
Decl* 
Ast2Asg::operator()(ast::ParameterDeclarationContext* ctx){
  auto specs = self(ctx->declarationSpecifiers());
  Decl* decl = self(ctx->initDeclarator(), specs);
  // 函数声明时可以不指定参数名称，定义时才必须指定
  return decl;
}

//==============================================================================
// 表达式
//==============================================================================

Expr*
Ast2Asg::operator()(ast::ExpressionContext* ctx)
{
  auto list = ctx->assignmentExpression();
  Expr* ret = self(list[0]);

  for (unsigned i = 1; i < list.size(); ++i) {
    auto node = make<BinaryExpr>();
    node->op = node->kComma;
    node->lft = ret;
    node->rht = self(list[i]);
    ret = node;
  }

  return ret;
}


Expr* Ast2Asg::operator()(ast::MultiplicativeExpressionContext* ctx){
  // auto children = ctx->children;
  
  // Expr* ret = self(dynamic_cast<ast::UnaryExpressionContext*>(children[0]));
  // for(size_t i = 1;i<children.size();i++){
  //   auto node = make<BinaryExpr>();

  //   auto token = dynamic_cast<antlr4::tree::TerminalNode*>(children[i])
  //                  ->getSymbol()
  //                  ->getType();
  //   // 判断运算类型
  //   switch (token)
  //   {
  //   case ast::Star:
  //     node->op = node->kMul;
  //     break;
    
  //   case ast::Slash:
  //     node->op = node->kDiv;
  //     break;
    
  //   case ast::Percent:
  //     node->op = node->kMod;
  //     break;

  //   default:
  //     ABORT();
  //   }

  //   // 处理两个operand
  //   node->lft = ret;
  //   node->rht = self(dynamic_cast<ast::UnaryExpressionContext*>(children[++i]));
  //   ret = node;
  // }

  Expr* ret;
  if(ctx->children.size() == 1)
    ret = self(ctx->unaryExpression());
  else if(ctx->children.size() == 3){
    auto binaryExpr = make<BinaryExpr>();
    if(ctx->Star())
      binaryExpr->op = binaryExpr->kMul;
    else if(ctx->Slash())
      binaryExpr->op = binaryExpr->kDiv;
    else if(ctx->Percent())
      binaryExpr->op = binaryExpr->kMod;
    else ABORT();
    binaryExpr->lft = self(ctx->multiplicativeExpression());
    binaryExpr->rht = self(ctx->unaryExpression());
    ret = binaryExpr;
  }
  else ABORT();
  return ret;
}

Expr*
Ast2Asg::operator()(ast::AdditiveExpressionContext* ctx)
{
  // auto children = ctx->children;
  // Expr* ret = self(dynamic_cast<ast::UnaryExpressionContext*>(children[0]));
  // 乘法处理，利用文法嵌套处理乘除法和加减法的优先级
  // Expr* ret = self(dynamic_cast<ast::MultiplicativeExpressionContext*>(children[0]));

  // for (unsigned i = 1; i < children.size(); ++i) {
  //   auto node = make<BinaryExpr>();

  //   auto token = dynamic_cast<antlr4::tree::TerminalNode*>(children[i])
  //                  ->getSymbol()
  //                  ->getType();
  //   switch (token) {
  //     case ast::Plus:
  //       node->op = node->kAdd;
  //       break;

  //     case ast::Minus:
  //       node->op = node->kSub;
  //       break;

  //     default:
  //       ABORT();
  //   }

  //   node->lft = ret;
  //   // node->rht = self(dynamic_cast<ast::UnaryExpressionContext*>(children[++i]));
  //   node->rht = self(dynamic_cast<ast::MultiplicativeExpressionContext*>(children[++i]));
  //   ret = node;
  // }

  Expr* ret;
  if(ctx->children.size() == 1){
    ret = self(ctx->multiplicativeExpression());
  }else if(ctx->children.size() == 3){
    auto binaryExpr = make<BinaryExpr>();
    if(ctx->Plus())
      binaryExpr->op = binaryExpr->kAdd;
    else if(ctx->Minus())
      binaryExpr->op = binaryExpr->kSub;
    else
      ABORT();
    
    binaryExpr->lft = self(ctx->additiveExpression());
    binaryExpr->rht = self(ctx->multiplicativeExpression());
    ret = binaryExpr;
  }else
    ABORT();

  return ret;
}

Expr* 
Ast2Asg::operator()(ast::RelationalExpressionContext* ctx){
  Expr* ret;
  if(ctx->children.size() == 1)
    ret = self(ctx->additiveExpression());
  else if(ctx->children.size() == 3){
    auto binaryExpr = make<BinaryExpr>();
    if(ctx->Less())
      binaryExpr->op = binaryExpr->kLt;
    else if(ctx->Greater())
      binaryExpr->op = binaryExpr->kGt;
    else if(ctx->LessEqual())
      binaryExpr->op = binaryExpr->kLe;
    else if(ctx->GreaterEqual())
      binaryExpr->op = binaryExpr->kGe;
    else ABORT();
    binaryExpr->lft = self(ctx->relationalExpression());
    binaryExpr->rht = self(ctx->additiveExpression());
    ret = binaryExpr;
  }
  else ABORT();
  return ret;
}

Expr* 
Ast2Asg::operator()(ast::EqualityExpressionContext* ctx){
  Expr* ret;
  if(ctx->children.size() == 1)
    ret = self(ctx->relationalExpression());
  else if(ctx->children.size() == 3){
    auto binaryExpr = make<BinaryExpr>();
    if(ctx->EqualEqual())
      binaryExpr->op = binaryExpr->kEq;
    else if(ctx->ExclaimEqual())
      binaryExpr->op = binaryExpr->kNe;
    else ABORT();
    binaryExpr->lft = self(ctx->equalityExpression());
    binaryExpr->rht = self(ctx->relationalExpression());
    ret = binaryExpr;
  }
  else ABORT();
  return ret;
}

Expr* 
Ast2Asg::operator()(ast::LogicalAndExpressionContext* ctx){
  Expr* ret;
  if(ctx->children.size() == 1)
    ret = self(ctx->equalityExpression());
  else if(ctx->children.size() == 3){
    auto binaryExpr = make<BinaryExpr>();
    if(ctx->AmpAmp())
      binaryExpr->op = binaryExpr->kAnd;
    else ABORT();
    binaryExpr->lft = self(ctx->logicalAndExpression());
    binaryExpr->rht = self(ctx->equalityExpression());
    ret = binaryExpr;
  }
  else ABORT();
  return ret;
}

Expr* 
Ast2Asg::operator()(ast::LogicalOrExpressionContext* ctx){
  Expr* ret;
  if(ctx->children.size() == 1)
    ret = self(ctx->logicalAndExpression());
  else if(ctx->children.size() == 3){
    auto binaryExpr = make<BinaryExpr>();
    if(ctx->PipePipe())
      binaryExpr->op = binaryExpr->kOr;
    else ABORT();
    binaryExpr->lft = self(ctx->logicalOrExpression());
    binaryExpr->rht = self(ctx->logicalAndExpression());
    ret = binaryExpr;
  }
  else ABORT();
  return ret;
}

Expr*
Ast2Asg::operator()(ast::AssignmentExpressionContext* ctx)
{
  Expr* ret;
  if (auto p = ctx->logicalOrExpression())
    ret = self(p);
  
  else if(ctx->Equal()){
    auto binaryExpr = make<BinaryExpr>();
    binaryExpr->op = binaryExpr->kAssign;
    binaryExpr->lft = self(ctx->unaryExpression());
    binaryExpr->rht = self(ctx->assignmentExpression());
    ret = binaryExpr;
  }
  else ABORT();
  
  return ret;
}

Expr*
Ast2Asg::operator()(ast::UnaryExpressionContext* ctx)
{
  if (auto p = ctx->postfixExpression())
    return self(p);

  auto ret = make<UnaryExpr>();

  if(ctx->Plus())
    ret->op = ret->kPos;
  else if(ctx->Minus())
    ret->op = ret->kNeg;
  else if(ctx->Exclaim())
    ret->op = ret->kNot;
  else
    ABORT();

  // switch (
  //   dynamic_cast<antlr4::tree::TerminalNode*>(ctx->unaryOperator()->children[0])
  //     ->getSymbol()
  //     ->getType()) {
  //   case ast::Plus:
  //     ret->op = ret->kPos;
  //     break;

  //   case ast::Minus:
  //     ret->op = ret->kNeg;
  //     break;

  //   default:
  //     ABORT();
  // }

  ret->sub = self(ctx->unaryExpression());

  return ret;
}

Expr*
Ast2Asg::operator()(ast::PostfixExpressionContext* ctx)
{
  auto children = ctx->children;
  if(auto p = ctx->primaryExpression()){
    auto retExpr = self(p);
    // if(auto declRefExpr = dynamic_cast<DeclRefExpr*>(retExpr)){
    //   auto implicitCastExpr = make<ImplicitCastExpr>();
    //   implicitCastExpr->sub = retExpr;
    //   implicitCastExpr->kind = implicitCastExpr->kLValueToRValue;
    //   retExpr = implicitCastExpr;
    // }
    return retExpr;
  }

  if(auto p = ctx->postfixExpression()){
    auto postfixExpr = self(p);
  
    // 处理数组取值运算
    if (ctx->LeftBracket()){
      asg::BinaryExpr* binaryExpr = make<BinaryExpr>();
      binaryExpr->lft = postfixExpr;

      ASSERT(ctx->children.size() == 4);
      // clang -Xclang -ast-dump -fsyntax-only xxx.c
      // 数组取值需要左值到右值的隐式类型转换
      auto expr = dynamic_cast<ast::ExpressionContext*>(ctx->children[2]);
      ASSERT(expr != nullptr);
      binaryExpr->op = binaryExpr->kIndex;
      binaryExpr->rht = self(expr);
      return binaryExpr;
      // asg::ImplicitCastExpr* impCastExpr = make<ImplicitCastExpr>();
      // impCastExpr->kind = impCastExpr->kArrayToPointerDecay;
      // impCastExpr->sub = binaryExpr;
      // return impCastExpr;
    }

    // 处理函数调用
    if (ctx->LeftParen()){
      auto callExpr = make<CallExpr>();
      callExpr->head = postfixExpr;
      
      // auto declRefExpr = dynamic_cast<DeclRefExpr*>(postfixExpr);
      // ASSERT(declRefExpr);
      // auto funcDecl = dynamic_cast<FunctionDecl*>(declRefExpr->decl);
      // ASSERT(funcDecl);
      // ASSERT(funcDecl->name == "func");
      // ASSERT(funcDecl->params.size() == 1);

      // 处理参数调用
      if(ctx->argumentExpressionList()){
        callExpr->args = self(ctx->argumentExpressionList());
      }
        
      return callExpr;
    }
  }
  ABORT();
  return nullptr;
}

std::vector<Expr*> 
Ast2Asg::operator()(ast::ArgumentExpressionListContext* ctx){
  std::vector<Expr*> arguments;
  for(auto&& p : ctx->assignmentExpression()){
    arguments.push_back(self(p));
  }
  return arguments;
}

Expr*
Ast2Asg::operator()(ast::PrimaryExpressionContext* ctx)
{

  if (auto p = ctx->Identifier()) {
    auto name = p->getText();
    auto ret = make<DeclRefExpr>();
    ret->decl = mSymtbl->resolve(name);

    // if(name == "func"){
    //   auto a = dynamic_cast<FunctionDecl*>(ret);
    //   auto b = dynamic_cast<const FunctionType*>(a->type);
    //   int c = b->params.size();
    // }

    // 判断是函数类型还是变量类型
    // if(auto funcDecl = dynamic_cast<FunctionDecl*>(ret->decl)){
    //   auto implicitCastExpr = make<ImplicitCastExpr>();
    //   implicitCastExpr->sub = ret;
    //   implicitCastExpr->kind = implicitCastExpr->kFunctionToPointerDecay;
    //   return implicitCastExpr;
    // }
    // else if(auto varDecl = dynamic_cast<VarDecl*>(ret->decl)){
    //   auto implicitCastExpr = make<ImplicitCastExpr>();
    //   implicitCastExpr->sub = ret;
    //   implicitCastExpr->kind = implicitCastExpr->kLValueToRValue;
    //   return implicitCastExpr;
    // }else{
    //   ABORT();
    // }
    return ret;
  }

  if (auto p = ctx->Constant()) {
    auto text = p->getText();

    auto ret = make<IntegerLiteral>();

    ASSERT(!text.empty());
    if (text[0] != '0')
      ret->val = std::stoll(text);

    else if (text.size() == 1)
      ret->val = 0;

    else if (text[1] == 'x' || text[1] == 'X')
      ret->val = std::stoll(text.substr(2), nullptr, 16);

    else
      ret->val = std::stoll(text.substr(1), nullptr, 8);

    return ret;
  }

  // 处理括号表达式，LeftParen()接口用于判断这个alternative中是否有对应终结符
  if (ctx->LeftParen()){
    asg::ParenExpr* parenExpr = make<ParenExpr>();
    if(ctx->children.size() != 3)ABORT();
    auto expr = dynamic_cast<ast::ExpressionContext*>(ctx->children[1]);
    if (!expr)ABORT();
    auto subExpr = self(expr);
    parenExpr->sub = subExpr;
    parenExpr->type = subExpr->type;
    parenExpr->cate = subExpr->cate;
    return parenExpr;
  }

  ABORT();
}

Expr*
Ast2Asg::operator()(ast::InitializerContext* ctx)
{
  if (auto p = ctx->assignmentExpression())
    return self(p);

  auto ret = make<InitListExpr>();

  if (auto p = ctx->initializerList()) {
    for (auto&& i : p->initializer()) {
      // 将初始化列表展平
      auto expr = self(i);
      if (auto p = expr->dcst<InitListExpr>()) {
        for (auto&& sub : p->list)
          ret->list.push_back(sub);
      } else {
        ret->list.push_back(expr);
      }
    }
  }

  return ret;
}

//==============================================================================
// 语句
//==============================================================================

Stmt*
Ast2Asg::operator()(ast::StatementContext* ctx)
{
  if (auto p = ctx->compoundStatement())
    return self(p);

  if (auto p = ctx->expressionStatement())
    return self(p);

  if (auto p = ctx->jumpStatement())
    return self(p);
  
  if (auto p = ctx->selectionStatement())
    return self(p);

  if (auto p = ctx->iterationStatement())
    return self(p);

  ABORT();
}

CompoundStmt*
Ast2Asg::operator()(ast::CompoundStatementContext* ctx)
{
  auto ret = make<CompoundStmt>();

  if (auto p = ctx->blockItemList()) {
    Symtbl localDecls(self);

    for (auto&& i : p->blockItem()) {
      if (auto q = i->declaration()) {
        auto sub = make<DeclStmt>();
        sub->decls = self(q);
        ret->subs.push_back(sub);
      }

      else if (auto q = i->statement())
        ret->subs.push_back(self(q));

      else
        ABORT();
    }
  }

  return ret;
}

Stmt*
Ast2Asg::operator()(ast::ExpressionStatementContext* ctx)
{
  if (auto p = ctx->expression()) {
    auto ret = make<ExprStmt>();
    ret->expr = self(p);
    return ret;
  }

  return make<NullStmt>();
}

Stmt*
Ast2Asg::operator()(ast::JumpStatementContext* ctx)
{
  if (ctx->Return()) {
    auto ret = make<ReturnStmt>();
    ret->func = mCurrentFunc;
    if (auto p = ctx->expression())
      ret->expr = self(p);
    return ret;
  }

  if(ctx->Break()){
    auto ret = make<BreakStmt>();
    // TODO BreakStmt::Stmt 暂时不知道放什么
    return ret;
  }

  if(ctx->Continue()){
    // TODO ContinueStmt::Stmt 暂时不知道放什么
    auto ret = make<ContinueStmt>();
    return ret;
  }

  ABORT();
}

Stmt* 
Ast2Asg::operator()(ast::SelectionStatementContext* ctx){
  auto ifStmt = make<IfStmt>();
  auto exprs = ctx->expression();
  auto stmts = ctx->statement();
  if(exprs.empty() || stmts.empty())ABORT();
  // 处理if
  ifStmt->cond = self(exprs[0]);
  ifStmt->then = self(stmts[0]);

  // 处理多个else if
  auto curIfStmt = ifStmt;
  if(exprs.size() > stmts.size())ABORT();
  for(size_t i = 1;i<exprs.size();i++){
    auto elseIfStmt = make<IfStmt>();
    elseIfStmt->cond = self(exprs[i]);
    elseIfStmt->then = self(stmts[i]);
    curIfStmt->else_ = elseIfStmt;
    curIfStmt = elseIfStmt;
  }

  // 处理else
  if(stmts.size() > exprs.size()){
    auto elseStmt = self(stmts[stmts.size()-1]);
    curIfStmt->else_ = elseStmt;
  }

  return ifStmt;
}

Stmt* 
Ast2Asg::operator()(ast::IterationStatementContext* ctx){
  auto whileStmt = make<WhileStmt>();
  whileStmt->cond = self(ctx->expression());
  whileStmt->body = self(ctx->statement());
  return whileStmt;
}

//==============================================================================
// 声明
//==============================================================================

std::vector<Decl*>
Ast2Asg::operator()(ast::DeclarationContext* ctx)
{
  std::vector<Decl*> ret;

  auto specs = self(ctx->declarationSpecifiers());

  if (auto p = ctx->initDeclaratorList()) {
    for (auto&& j : p->initDeclarator())
      ret.push_back(self(j, specs));
  }

  // 如果 initDeclaratorList 为空则这行声明语句无意义
  return ret;
}

FunctionDecl*
Ast2Asg::operator()(ast::FunctionDefinitionContext* ctx)
{
  auto ret = make<FunctionDecl>();
  mCurrentFunc = ret;

  auto type = make<Type>();
  ret->type = type;

  auto sq = self(ctx->declarationSpecifiers());
  type->spec = sq.first, type->qual = sq.second;

  auto [texp, name] = self(ctx->declarator(), nullptr);
  auto funcType = texp->dcst<FunctionType>();
  ASSERT(funcType);
  type->texp = funcType;
  ret->name = std::move(name);

  Symtbl localDecls(self);

  // 添加函数参数
  for(auto decl : this->parsedParams){
    // 定义时的参数则加入到符号表
    localDecls[decl->name] = decl;
    // 参入加入函数定义
    ret->params.push_back(decl);
  }

  this->parsedParams.clear();

  // 函数定义在签名之后就加入符号表，以允许递归调用
  (*mSymtbl)[ret->name] = ret;

  ret->body = self(ctx->compoundStatement());
  return ret;
}

Decl*
Ast2Asg::operator()(ast::InitDeclaratorContext* ctx, SpecQual sq)
{
  auto [texp, name] = self(ctx->declarator(), nullptr);
  Decl* ret;

  if (auto funcType = texp->dcst<FunctionType>()) {
    auto fdecl = make<FunctionDecl>();
    auto type = make<Type>();
    fdecl->type = type;

    type->spec = sq.first;
    type->qual = sq.second;
    type->texp = funcType;

    fdecl->name = std::move(name);
    // for (auto p : funcType->params) {
    //   auto paramDecl = make<VarDecl>();
    //   paramDecl->type = p;
    //   fdecl->params.push_back(paramDecl);
    // }
    // 解析的逻辑移到函数中，这是为了支持声明时也可获取参数名称
    for(auto decl : this->parsedParams){
      fdecl->params.push_back(decl);
    }
    this->parsedParams.clear();

    if (ctx->initializer())
      ABORT();
    fdecl->body = nullptr;

    ret = fdecl;
  }

  else {
    auto vdecl = make<VarDecl>();
    auto type = make<Type>();
    vdecl->type = type;

    type->spec = sq.first;
    type->qual = sq.second;
    type->texp = texp;
    vdecl->name = std::move(name);

    if (auto p = ctx->initializer())
      vdecl->init = self(p);
    else
      vdecl->init = nullptr;

    ret = vdecl;
  }

  // 这个实现允许符号重复定义，新定义会取代旧定义
  (*mSymtbl)[ret->name] = ret;
  return ret;
}


} // namespace asg
