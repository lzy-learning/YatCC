#include "asg.hpp"
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/Argument.h>
#include <llvm/IR/Value.h>
#include <llvm/ADT/Twine.h>
#include <stack>

class EmitIR
{
public:
  Obj::Mgr& mMgr;
  llvm::Module mMod;

  EmitIR(Obj::Mgr& mgr, llvm::LLVMContext& ctx, llvm::StringRef mid = "-");

  llvm::Module& operator()(asg::TranslationUnit* tu);

private:
  llvm::LLVMContext& mCtx;

  llvm::Type* mIntTy;
  llvm::FunctionType* mCtorTy;

  llvm::Function* mCurFunc;
  std::unique_ptr<llvm::IRBuilder<>> mCurIrb;

  //============================================================================
  // 类型
  //============================================================================

  llvm::Type* operator()(const asg::Type* type);

  //============================================================================
  // 表达式
  //============================================================================

  llvm::Value* operator()(asg::Expr* obj);

  llvm::Constant* operator()(asg::IntegerLiteral* obj);

  llvm::Value* operator()(asg::BinaryExpr* obj);

  llvm::Value* operator()(asg::ImplicitCastExpr* obj);

  llvm::Value* operator()(asg::DeclRefExpr* obj);

  llvm::Value* operator()(asg::UnaryExpr* obj);

  llvm::Value* operator()(asg::ParenExpr* obj);

  std::vector<llvm::Value*> operator()(asg::InitListExpr* obj);

  llvm::Value* operator()(asg::CallExpr* obj);

  //============================================================================
  // 语句
  //============================================================================

  void operator()(asg::Stmt* obj);

  void operator()(asg::CompoundStmt* obj);

  void operator()(asg::ReturnStmt* obj);

  void operator()(asg::DeclStmt* obj);

  void operator()(asg::ExprStmt* obj);

  void operator()(asg::IfStmt* obj);

  std::stack<llvm::BasicBlock*> mBreakTargets;  // 栈顶存储当前while结构的endBB
  std::stack<llvm::BasicBlock*> mContinueTargets; // 栈顶存储当前while结构的condBB
  void operator()(asg::WhileStmt* obj);

  void operator()(asg::BreakStmt* obj);

  void operator()(asg::ContinueStmt* obj);

  // 短路求值实现，将条件表达式单独拉到一个API进行emit
  void emitCond(asg::Expr* expr, llvm::BasicBlock* trueBB, llvm::BasicBlock* falseBB);

  void operator()(asg::NullStmt* obj);

  //============================================================================
  // 声明
  //============================================================================

  void operator()(asg::Decl* obj);

  void operator()(asg::FunctionDecl* obj);

  void operator()(asg::VarDecl* obj);

  //============================================================================
  // 工具API
  //============================================================================

  void trans_init(llvm::Value* val, asg::Expr* obj, llvm::Type* ty);

  bool is_all_constant(asg::InitListExpr* initListExpr);
};
