#include "EmitIR.hpp"
#include <llvm/Transforms/Utils/ModuleUtils.h>

#define self (*this)

using namespace asg;

EmitIR::EmitIR(Obj::Mgr& mgr, llvm::LLVMContext& ctx, llvm::StringRef mid)
  : mMgr(mgr)
  , mMod(mid, ctx)
  , mCtx(ctx)
  , mIntTy(llvm::Type::getInt32Ty(ctx))
  , mCurIrb(std::make_unique<llvm::IRBuilder<>>(ctx))
  , mCtorTy(llvm::FunctionType::get(llvm::Type::getVoidTy(ctx), false))
  , mCurFunc(nullptr)
{
}

llvm::Module&
EmitIR::operator()(asg::TranslationUnit* tu)
{
  for (auto&& i : tu->decls)
    self(i);
  return mMod;
}

//==============================================================================
// 类型
//==============================================================================

llvm::Type*
EmitIR::operator()(const Type* type)
{
  if (type->texp == nullptr) {
    switch (type->spec) {
      case Type::Spec::kInt: {
        return llvm::Type::getInt32Ty(mCtx);
      }
      case Type::Spec::kVoid: {
        return llvm::Type::getVoidTy(mCtx);
      }
      default:
        ABORT();
    }
  }

  Type subt;
  subt.spec = type->spec;
  subt.qual = type->qual;
  subt.texp = type->texp->sub;

  // 数组类型声明处理
  if (auto p = type->texp->dcst<ArrayType>()) {
    // 递归处理多维数组
    llvm::Type* subType = self(&subt);

    ASSERT(p->len != ArrayType::kUnLen);
    llvm::ArrayType* arrayType = llvm::ArrayType::get(subType, p->len);
    return arrayType;
  }

  // 长度未知的数组作函数参数时退化为指针类型
  if (auto p = type->texp->dcst<PointerType>()) {
    return llvm::PointerType::get(self(&subt), 0);
  }

  if (auto p = type->texp->dcst<FunctionType>()) {
    std::vector<llvm::Type*> pty;
    // 处理函数参数类型
    for (auto&& paramTy : p->params)
      pty.push_back(self(paramTy));
    return llvm::FunctionType::get(self(&subt), std::move(pty), false);
  }

  ABORT();
}

//==============================================================================
// 表达式
//==============================================================================

llvm::Value*
EmitIR::operator()(Expr* obj)
{
  if (auto p = obj->dcst<IntegerLiteral>())
    return self(p);

  if (auto p = obj->dcst<DeclRefExpr>())
    return self(p);

  if (auto p = obj->dcst<ImplicitCastExpr>())
    return self(p);

  if (auto p = obj->dcst<BinaryExpr>())
    return self(p);

  if (auto p = obj->dcst<UnaryExpr>())
    return self(p);

  if (auto p = obj->dcst<ParenExpr>())
    return self(p);

  if (auto p = obj->dcst<InitListExpr>())
    ABORT();

  if (auto p = obj->dcst<TypeExpr>())
    ABORT();

  if (auto p = obj->dcst<StringLiteral>()) {
    std::string val = p->val;
    ABORT();
  }

  if (auto p = obj->dcst<CallExpr>()) {
    return self(p);
  }

  if (auto p = obj->dcst<ImplicitInitExpr>())
    ABORT();

  if (obj == nullptr)
    ABORT();

  ABORT();
}

llvm::Constant*
EmitIR::operator()(IntegerLiteral* obj)
{
  return llvm::ConstantInt::get(self(obj->type), obj->val);
}

llvm::Value*
EmitIR::operator()(asg::BinaryExpr* obj)
{
  llvm::Value *lftVal, *rhtVal;

  lftVal = self(obj->lft);

  auto& irb = *mCurIrb;
  rhtVal = self(obj->rht);

  auto lftConstantInt = llvm::dyn_cast<llvm::ConstantInt>(lftVal);
  auto rhtConstantInt = llvm::dyn_cast<llvm::ConstantInt>(rhtVal);

  switch (obj->op) {
    case BinaryExpr::kAdd: {
      if (lftConstantInt && rhtConstantInt) {
        return llvm::ConstantInt::get(lftConstantInt->getType(),
                                      lftConstantInt->getValue() +
                                        rhtConstantInt->getValue());
      }
      return irb.CreateAdd(lftVal, rhtVal);
    }

    case BinaryExpr::kAssign:
      return irb.CreateStore(rhtVal, lftVal);

    case BinaryExpr::kSub: {
      if (lftConstantInt && rhtConstantInt) {
        return llvm::ConstantInt::get(lftConstantInt->getType(),
                                      lftConstantInt->getValue() -
                                        rhtConstantInt->getValue());
      }
      return irb.CreateSub(lftVal, rhtVal);
    }

    case BinaryExpr::kMul:
      return irb.CreateMul(lftVal, rhtVal);

    case BinaryExpr::kDiv:
      return irb.CreateSDiv(lftVal, rhtVal);

    case BinaryExpr::kMod:
      return irb.CreateSRem(lftVal, rhtVal);

    case BinaryExpr::kGt:
      return irb.CreateICmpSGT(lftVal, rhtVal);

    case BinaryExpr::kLt:
      return irb.CreateICmpSLT(lftVal, rhtVal);

    case BinaryExpr::kGe:
      return irb.CreateICmpSGE(lftVal, rhtVal);

    case BinaryExpr::kLe:
      return irb.CreateICmpSLE(lftVal, rhtVal);

    case BinaryExpr::kEq:
      return irb.CreateICmpEQ(lftVal, rhtVal);

    case BinaryExpr::kNe:
      return irb.CreateICmpNE(lftVal, rhtVal);

    case BinaryExpr::kAnd:
      return irb.CreateAnd(lftVal, rhtVal);

    case BinaryExpr::kOr:
      return irb.CreateOr(lftVal, rhtVal);

    case BinaryExpr::kIndex: {
      return mCurIrb->CreateInBoundsGEP(self(obj->type), lftVal, rhtVal);
    }

    default:
      ABORT();
  }
}

llvm::Value*
EmitIR::operator()(asg::ImplicitCastExpr* obj)
{
  auto sub = self(obj->sub);

  auto& irb = *mCurIrb;
  switch (obj->kind) {
    case ImplicitCastExpr::kLValueToRValue: {
      auto ty = self(obj->sub->type);
      auto loadVal = irb.CreateLoad(ty, sub);
      return loadVal;
    }

    // 数组取值
    case ImplicitCastExpr::kArrayToPointerDecay: {
      // auto arrType = llvm::dyn_cast<llvm::ArrayType>(self(obj->sub->type));
      // ASSERT(arrType);
      // llvm::Type* eleType = arrType->getElementType();
      // std::vector<llvm::Value*> idxList = { irb.getInt64(0), irb.getInt64(0)
      // }; return irb.CreateInBoundsGEP(arrType, sub, idxList);
      return sub;
    }

    // 函数指针
    case ImplicitCastExpr::kFunctionToPointerDecay: {
      return sub;
    }

    default:
      ABORT();
  }
}

llvm::Value*
EmitIR::operator()(asg::DeclRefExpr* obj)
{
  // 在LLVM IR层面，左值体现为返回指向值的指针
  // 在ImplicitCastExpr::kLValueToRValue中发射load指令从而变成右值
  // 在定义时创建的llvm::Value*放在any域
  return reinterpret_cast<llvm::Value*>(obj->decl->any);
}

llvm::Value*
EmitIR::operator()(asg::UnaryExpr* obj)
{
  auto sub = self(obj->sub);
  auto subConstant = llvm::dyn_cast<llvm::ConstantInt> (sub);
  switch (obj->op) {
    case UnaryExpr::Op::kNeg: {
      if(subConstant){
        return llvm::ConstantInt::get(subConstant->getType(), -subConstant->getValue());
      }
      auto negInst = mCurIrb->CreateNeg(sub);
      obj->any = negInst;
      return negInst;
    }
    case UnaryExpr::Op::kPos: {
      obj->any = sub;
      return sub;
    }
    case UnaryExpr::Op::kNot: {
      // 对于 ! 运算符，如果是i32则需要与0进行比较后再进行xor运算
      if (!sub->getType()->isIntegerTy(1))
        sub =
          mCurIrb->CreateICmpNE(sub, llvm::ConstantInt::get(sub->getType(), 0));
      return mCurIrb->CreateXor(sub, llvm::ConstantInt::get(sub->getType(), 1));
    }
    default:
      ABORT();
  }
  ABORT();
  return nullptr;
}

llvm::Value*
EmitIR::operator()(asg::ParenExpr* obj)
{
  ASSERT(obj->sub);
  return self(obj->sub);
}

std::vector<llvm::Value*>
EmitIR::operator()(asg::InitListExpr* obj)
{
  std::vector<llvm::Value*> ret;
  for (auto&& init : obj->list) {
    // 展平初始化Value
    if (auto initList = init->dcst<InitListExpr>()) {
      for (auto&& val : self(initList))
        ret.push_back(val);
    }
    // 0填充
    else if (init->dcst<ImplicitInitExpr>()) {
      return ret;
    } else {
      ret.push_back(self(init));
    }
  }
  return ret;
}

llvm::Value*
EmitIR::operator()(asg::CallExpr* obj)
{
  std::vector<llvm::Value*> args;
  for (auto&& expr : obj->args)
    args.push_back(self(expr));
  auto callee = llvm::cast<llvm::Function>(self(obj->head));
  ASSERT(callee);
  return mCurIrb->CreateCall(callee, args);
}

//==============================================================================
// 语句
//==============================================================================

void
EmitIR::operator()(Stmt* obj)
{
  if (auto p = obj->dcst<CompoundStmt>())
    return self(p);

  if (auto p = obj->dcst<ReturnStmt>())
    return self(p);

  if (auto p = obj->dcst<DeclStmt>())
    return self(p);

  if (auto p = obj->dcst<ExprStmt>())
    return self(p);

  if (auto p = obj->dcst<IfStmt>())
    return self(p);

  if (auto p = obj->dcst<WhileStmt>())
    return self(p);

  if (auto p = obj->dcst<BreakStmt>())
    return self(p);

  if (auto p = obj->dcst<ContinueStmt>())
    return self(p);

  if (auto p = obj->dcst<NullStmt>())
    return self(p);

  ABORT();
}

void
EmitIR::operator()(asg::DeclStmt* obj)
{
  for (auto&& decl : obj->decls) {
    self(decl);
  }
}

void
EmitIR::operator()(asg::ExprStmt* obj)
{
  ASSERT(obj->expr);
  self(obj->expr);
}

void
EmitIR::operator()(CompoundStmt* obj)
{
  // TODO: 可以在此添加对符号重名的处理
  for (auto&& stmt : obj->subs)
    self(stmt);
}

void
EmitIR::operator()(ReturnStmt* obj)
{
  auto& irb = *mCurIrb;

  llvm::Value* retVal;
  if (!obj->expr)
    retVal = nullptr;
  else
    retVal = self(obj->expr);

  mCurIrb->CreateRet(retVal);

  auto exitBb = llvm::BasicBlock::Create(mCtx, "return_exit", mCurFunc);
  mCurIrb->SetInsertPoint(exitBb);
}

void
EmitIR::operator()(asg::IfStmt* obj)
{
  // 创建相关基本块
  // 在Create时不指定Parent和InsertBefore参数，基本块就暂时不会被插入
  llvm::BasicBlock* thenBB = llvm::BasicBlock::Create(mCtx);
  llvm::BasicBlock* mergeBB = llvm::BasicBlock::Create(mCtx);
  llvm::BasicBlock* elseBB = nullptr;

  // 使用短路求值
  // auto cond = self(obj->cond);
  // if (obj->else_) {
  //   elseBB = llvm::BasicBlock::Create(mCtx);
  //   mCurIrb->CreateCondBr(cond, thenBB, elseBB);
  // } else {
  //   mCurIrb->CreateCondBr(cond, thenBB, mergeBB);
  // }
  if (obj->else_)
    elseBB = llvm::BasicBlock::Create(mCtx);

  emitCond(obj->cond, thenBB, obj->else_ ? elseBB : mergeBB);

  // 翻译then基本块
  mCurFunc->insert(mCurFunc->end(), thenBB);
  mCurIrb->SetInsertPoint(thenBB);
  self(obj->then);
  // 如果没有return或者其他跳转，则将其连接指mergeBB
  if (!mCurIrb->GetInsertBlock()->getTerminator())
    mCurIrb->CreateBr(mergeBB);

  // 翻译else基本块
  if (obj->else_) {
    mCurFunc->insert(mCurFunc->end(), elseBB);
    mCurIrb->SetInsertPoint(elseBB);
    self(obj->else_);
    if (!mCurIrb->GetInsertBlock()->getTerminator())
      mCurIrb->CreateBr(mergeBB);
  }

  mCurFunc->insert(mCurFunc->end(), mergeBB);
  mCurIrb->SetInsertPoint(mergeBB);
}

void
EmitIR::operator()(asg::WhileStmt* obj)
{
  llvm::BasicBlock* condBB = llvm::BasicBlock::Create(mCtx, "", mCurFunc);
  llvm::BasicBlock* bodyBB = llvm::BasicBlock::Create(mCtx);
  llvm::BasicBlock* endBB = llvm::BasicBlock::Create(mCtx);

  // 维护当前while结构
  mBreakTargets.push(endBB);
  mContinueTargets.push(condBB);

  // 当前块先跳转到条件块
  mCurIrb->CreateBr(condBB);

  mCurIrb->SetInsertPoint(condBB);

  // auto cond = self(obj->cond);
  // mCurIrb->CreateCondBr(cond, bodyBB, endBB);
  // 使用短路求值
  emitCond(obj->cond, bodyBB, endBB);

  // 翻译body
  mCurFunc->insert(mCurFunc->end(), bodyBB);
  mCurIrb->SetInsertPoint(bodyBB);
  self(obj->body);
  if (!mCurIrb->GetInsertBlock()->getTerminator())
    // 注意是跳回条件块，而不是endBB
    mCurIrb->CreateBr(condBB);

  // 插入end
  mCurFunc->insert(mCurFunc->end(), endBB);
  mCurIrb->SetInsertPoint(endBB);

  // 当前while结构翻译完毕
  if (mBreakTargets.empty() || mContinueTargets.empty())
    ABORT();
  mBreakTargets.pop();
  mContinueTargets.pop();
}

void
EmitIR::operator()(asg::BreakStmt* obj)
{
  ASSERT(!mBreakTargets.empty());
  mCurIrb->CreateBr(mBreakTargets.top());
}

void
EmitIR::operator()(asg::ContinueStmt* obj)
{
  ASSERT(!mContinueTargets.empty());
  mCurIrb->CreateBr(mContinueTargets.top());
}

void
EmitIR::emitCond(asg::Expr* expr,
                 llvm::BasicBlock* trueBB,
                 llvm::BasicBlock* falseBB)
{
  llvm::Value* cond = nullptr;
  // 如果是二元表达式&&或||则用短路求值，否则调用self(BinaryExpr*)重载进行计算
  if (auto binaryExpr = expr->dcst<BinaryExpr>()) {
    switch (binaryExpr->op) {
      case BinaryExpr::Op::kAnd: {
        // 左边表达式为true则跳转到right hand size basic block
        auto rhsBB = llvm::BasicBlock::Create(mCtx, "land.rhs", mCurFunc);
        emitCond(binaryExpr->lft, rhsBB, falseBB);
        // 继续解析右边表达式
        mCurIrb->SetInsertPoint(rhsBB);
        emitCond(binaryExpr->rht, trueBB, falseBB);
        return;
      }
      case BinaryExpr::Op::kOr: {
        // 左边表达式为false则跳转到lor.rhs
        auto rhsBB = llvm::BasicBlock::Create(mCtx, "lor.rhs", mCurFunc);
        emitCond(binaryExpr->lft, trueBB, rhsBB);
        mCurIrb->SetInsertPoint(rhsBB);
        emitCond(binaryExpr->rht, trueBB, falseBB);
        return;
      }
      default: {
        // 如果是其他二元表达式则调用原始API进行解析
        cond = self(binaryExpr);
        break;
      }
    }
  } else
    cond = self(expr);

  // 判断比对结果是否是i1类型，如果不是则用ICmpNE进行转换
  ASSERT(cond);
  if (!cond->getType()->isIntegerTy(1)) {
    cond =
      mCurIrb->CreateICmpNE(cond, llvm::ConstantInt::get(cond->getType(), 0));
  }
  mCurIrb->CreateCondBr(cond, trueBB, falseBB);
}

void
EmitIR::operator()(asg::NullStmt* obj)
{
  return;
}

//==============================================================================
// 声明
//==============================================================================

void
EmitIR::operator()(asg::Decl* obj)
{
  if (auto p = obj->dcst<asg::VarDecl>())
    return self(p);

  if (auto p = obj->dcst<asg::FunctionDecl>())
    return self(p);

  ABORT();
}

void
EmitIR::operator()(asg::VarDecl* obj)
{
  // 解析类型
  llvm::Type* ty;

  // 创建全局变量
  if (this->mCurFunc == nullptr) {
    ty = self(obj->type);
    bool isConst = obj->type->qual.const_;
    if (obj->init == nullptr) {
      // 设置0初始化函数
      llvm::Constant* init = nullptr;
      if (auto arrTy = llvm::dyn_cast<llvm::ArrayType>(ty)) {
        init = llvm::ConstantAggregateZero::get(arrTy);
      } else {
        init = llvm::ConstantInt::get(ty, 0);
      }

      llvm::GlobalVariable* gloVar =
        new llvm::GlobalVariable(this->mMod,
                                 ty,
                                 isConst,
                                 llvm::GlobalVariable::ExternalLinkage,
                                 init,
                                 obj->name);
      // 将创建的全局变量绑定到其源节点上
      obj->any = gloVar;
    } 
    else if (auto p = obj->init->dcst<IntegerLiteral>()) {
      llvm::GlobalVariable* gloVar =
        new llvm::GlobalVariable(this->mMod,
                                 ty,
                                 isConst,
                                 llvm::GlobalVariable::ExternalLinkage,
                                 llvm::ConstantInt::get(ty, p->val),
                                 obj->name);
      // 将创建的全局变量绑定到其源节点上
      obj->any = gloVar;
    } else if (auto p = obj->init->dcst<InitListExpr>()) {
      auto arrTy = llvm::dyn_cast<llvm::ArrayType>(ty);
      ASSERT(arrTy);
      std::vector<llvm::Value*> initValues = self(p);
      // 隐式初始化用0初始化
      if (initValues.empty()) {
        // 设置0初始化函数
        llvm::Constant* init = llvm::ConstantAggregateZero::get(arrTy);

        llvm::GlobalVariable* gloVar =
          new llvm::GlobalVariable(this->mMod,
                                   ty,
                                   isConst,
                                   llvm::GlobalVariable::ExternalLinkage,
                                   init,
                                   obj->name);
        // 将创建的全局变量绑定到其源节点上
        obj->any = gloVar;
      }
      // 常量初始化
      else {
        // 判断是否全部是常量
        bool allConstant = true;
        std::vector<llvm::Constant*> constantValues;
        for (auto&& initValue : initValues) {
          if (auto constantValue = llvm::dyn_cast<llvm::Constant>(initValue))
            constantValues.push_back(constantValue);
          else {
            allConstant = false;
            break;
          }
        }
        ASSERT(allConstant);
        llvm::Constant* ArrInit =
          llvm::ConstantArray::get(arrTy, constantValues);
        auto gloVar =
          new llvm::GlobalVariable(mMod,
                                   ty,
                                   isConst,
                                   llvm::GlobalValue::ExternalLinkage,
                                   ArrInit,
                                   obj->name);
        obj->any = gloVar;
      }
    } 
    // 常数运算
    else{
      auto initValue = self(obj->init);
      auto initConstant = llvm::dyn_cast<llvm::Constant>(initValue);
      ASSERT(initConstant);
      auto gloVar =
          new llvm::GlobalVariable(mMod,
                                   ty,
                                   isConst,
                                   llvm::GlobalValue::ExternalLinkage,
                                   initConstant,
                                   obj->name);
        obj->any = gloVar;
    }
  }
  // 创建局部变量
  else {
    // 解析类型
    ty = self(obj->type);
    llvm::AllocaInst* allocaInst =
      mCurIrb->CreateAlloca(ty, nullptr, obj->name);
    ASSERT(allocaInst);
    obj->any = allocaInst;

    if (obj->init == nullptr)
      return;

    // 数组初始化（语法分析的时候初始化列表是展平的）
    if (obj->init->dcst<InitListExpr>()) {
      trans_init(allocaInst, obj->init, ty);
    }
    // 普通变量初始化
    else {
      llvm::StoreInst* storeInst =
        mCurIrb->CreateStore(self(obj->init), allocaInst);
    }
  }
}

bool
EmitIR::is_all_constant(asg::InitListExpr* initListExpr)
{
  for (auto&& expr : initListExpr->list) {
    if (auto p = expr->dcst<InitListExpr>()) {
      if (!is_all_constant(p))
        return false;
    } else if (expr->dcst<IntegerLiteral>() == nullptr)
      return false;
  }
  return true;
}

// Note: 目前该函数仅用于处理局部数组变量的初始化
void
EmitIR::trans_init(llvm::Value* val, asg::Expr* obj, llvm::Type* ty)
{
  auto& irb = *mCurIrb;

  // 处理数组初始化，且数组元素存在表达式运算，即不全为IntegerLiteral
  auto initListExpr = obj->dcst<InitListExpr>();
  ASSERT(initListExpr);
  auto arrayType = llvm::dyn_cast<llvm::ArrayType>(ty);
  ASSERT(arrayType);

  // 数组类型解析
  int rowNum = arrayType->getNumElements(), colNum = -1;
  // eleType表示第一维度的元素类型，subEleType表示第二维度的元素类型
  llvm::Type *eleType = arrayType->getElementType(), *subEleType = nullptr;
  if (auto subArrayType =
        llvm::dyn_cast<llvm::ArrayType>(arrayType->getElementType())) {
    colNum = subArrayType->getNumElements();
    subEleType = subArrayType->getElementType();
    // 暂时最多支持二维数组
    if (llvm::dyn_cast<llvm::ArrayType>(subEleType))
      ABORT();
  }

  // 全部使用load、store的方式进行数组初始化
  std::vector<llvm::Value*> initValues = self(initListExpr);
  int arraySize = colNum == -1 ? rowNum : colNum * rowNum;
  if (initValues.size() < arraySize) {
    uint64_t size = mMod.getDataLayout().getTypeAllocSize(arrayType);
    mCurIrb->CreateMemSet(
      val, mCurIrb->getInt8(0), size, llvm::Align(16), false);
    return;
  }

  // 如果元素个数不匹配则不进行初始化
  if (colNum == -1)
    ASSERT(rowNum == initValues.size());
  else
    ASSERT(rowNum * colNum == initValues.size());

  // 用getelementptr / store / load逐个赋值
  llvm::Value* zero = llvm::ConstantInt::get(llvm::Type::getInt64Ty(mCtx), 0);
  for (uint64_t rowIdx = 0; rowIdx < rowNum; rowIdx++) {
    llvm::Value* eleAddr = mCurIrb->CreateInBoundsGEP(
      arrayType,
      val,
      { zero, llvm::ConstantInt::get(llvm::Type::getInt64Ty(mCtx), rowIdx) });
    // 二维数组继续取值
    if (colNum != -1) {
      for (uint64_t colIdx = 0; colIdx < colNum; colIdx++) {
        eleAddr = mCurIrb->CreateInBoundsGEP(
          eleType,
          eleAddr,
          { zero,
            llvm::ConstantInt::get(llvm::Type::getInt64Ty(mCtx), colIdx) });
        // 创建store语句进行赋值
        mCurIrb->CreateStore(initValues[rowIdx * colNum + colIdx], eleAddr);
      }
    }
    // 一维数组直接赋值
    else {
      mCurIrb->CreateStore(initValues[rowIdx], eleAddr);
    }
  }
}

void
EmitIR::operator()(asg::FunctionDecl* obj)
{
  // 保存旧插入点
  auto oldIP = mCurIrb->saveIP();

  // 创建函数
  auto fty = llvm::dyn_cast<llvm::FunctionType>(self(obj->type));
  auto func = llvm::Function::Create(
    fty, llvm::GlobalVariable::ExternalLinkage, obj->name, mMod);

  obj->any = func;

  if (obj->body == nullptr)
    return;
  auto entryBb = llvm::BasicBlock::Create(mCtx, "entry", func);
  mCurIrb->SetInsertPoint(entryBb);
  auto& entryIrb = *mCurIrb;

  // 处理函数参数
  // 给 LLVM Function 参数命名
  auto argIt = func->arg_begin();
  for (size_t i = 0; i < obj->params.size(); ++i, ++argIt) {
    argIt->setName(obj->params[i]->name);

    llvm::Argument* arg = &*argIt;

    llvm::Type* paramTy = arg->getType();
    llvm::AllocaInst* slot =
      entryIrb.CreateAlloca(paramTy, nullptr, obj->params[i]->name + ".addr");
    entryIrb.CreateStore(arg, slot);

    // obj->params实际上是std::vector<asg::VarDecl*>
    obj->params[i]->any = slot;
  }

  // 翻译函数体
  auto mCurFuncBak = mCurFunc;
  mCurFunc = func;

  self(obj->body);

  // 如果仍位于插入块中，且插入块无terminator时补充结尾
  if (llvm::BasicBlock* bb = mCurIrb->GetInsertBlock()) {
    if (!bb->getTerminator()) {
      if (fty->getReturnType()->isVoidTy())
        mCurIrb->CreateRetVoid();
      else
        mCurIrb->CreateUnreachable();
    }
  }

  // 恢复插入点
  // 注意函数体顺序和插入点顺序是不一样的，插入点是针对basicblock而言，而函数在Create的时候顺序已经在Module中确定了
  mCurFunc = mCurFuncBak;
  mCurIrb->restoreIP(oldIP);
}
