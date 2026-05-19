#include "InstructionCombine.hpp"

#include <functional>
#include <llvm/ADT/APInt.h>
#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/SmallPtrSet.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Module.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Support/Casting.h>
#include <llvm/Transforms/Utils/Local.h>

#include <vector>

using namespace llvm;

namespace {

/// Represents an affine / linear expression of the form:
///   sum(Terms[V] * V) + Constant
///
/// Example:
///   (a + b) - (c + 5)
/// can be flattened into:
///   1*a + 1*b + (-1)*c + (-5)
///
/// Flattened tracks instructions that were expanded into the linear form,
/// so we do not flatten the same node twice and we can estimate old cost.
struct LinearExpr
{
  /// Coefficient map: Value -> integer coefficient.
  DenseMap<Value*, APInt> Terms;

  /// Constant part of the expression.
  APInt Constant;

  /// Set of add/sub instructions already flattened into this expression.
  SmallPtrSet<Instruction*, 16> Flattened;

  /// Number of flattened add/sub instructions, used as a rough "old cost".
  unsigned NumFlattenedInsts = 0;

  explicit LinearExpr(unsigned BitWidth)
    : Constant(BitWidth, 0, true)
  {
  }

  /// Adds Coeff * V into the linear expression.
  /// If the resulting coefficient becomes zero, the term is removed.
  void addTerm(Value* V, const APInt& Coeff)
  {
    auto It = Terms.find(V);
    if (It == Terms.end()) {
      if (!Coeff.isZero())
        Terms[V] = Coeff;
      return;
    }

    It->second += Coeff;
    if (It->second.isZero())
      Terms.erase(It);
  }
};

/// Returns true iff I is an integer add/sub instruction.
static bool
isIntAddSub(const Instruction* I)
{
  return I && I->getType()->isIntegerTy() &&
         (I->getOpcode() == Instruction::Add ||
          I->getOpcode() == Instruction::Sub);
}

/// Checks whether an instruction is safe / profitable to flatten into the
/// current linear expression.
///
/// Current policy:
/// - only integer add/sub
/// - must stay inside the same basic block
/// - must have exactly one use
///
/// The one-use restriction prevents duplicating shared computation when we
/// rebuild the expression.
static bool
canFlatten(Instruction* I, BasicBlock* BB)
{
  if (!isIntAddSub(I))
    return false;
  if (I->getParent() != BB)
    return false;
  return I->hasOneUse();
}

/// Recursively collects a linearized form of V into Expr, scaled by Scale.
///
/// For example, if V is:
///   x - y
/// and Scale is +3,
/// we collect:
///   +3*x and -3*y
///
/// AllowRoot is used so that the root instruction itself may be flattened even
/// if it does not satisfy canFlatten(). For internal nodes, canFlatten() must
/// hold.
///
/// Non-flattenable values are kept as symbolic leaf terms.
static void
collectLinearExpr(Value* V,
                  const APInt& Scale,
                  BasicBlock* BB,
                  LinearExpr& Expr)
{
  // Constants are folded directly into the constant part.
  if (ConstantInt* CI = dyn_cast<ConstantInt>(V)) {
    Expr.Constant += Scale * CI->getValue().sextOrTrunc(Scale.getBitWidth());
    return;
  }

  Instruction* I = dyn_cast<Instruction>(V);

  // Stop recursion if:
  // - V is not an instruction,
  // - this instruction is not allowed to be flattened,
  // - or we have already flattened it.
  //
  // In that case, keep V as a symbolic term with the given coefficient.
  if (!I || !canFlatten(I, BB) || Expr.Flattened.contains(I)) {
    Expr.addTerm(V, Scale);
    return;
  }

  Expr.Flattened.insert(I);
  ++Expr.NumFlattenedInsts;

  if (I->getOpcode() == Instruction::Add) {
    // Scale * (A + B) = Scale*A + Scale*B
    collectLinearExpr(I->getOperand(0), Scale, BB, Expr);
    collectLinearExpr(I->getOperand(1), Scale, BB, Expr);
    return;
  }

  // Scale * (A - B) = Scale*A - Scale*B
  collectLinearExpr(I->getOperand(0), Scale, BB, Expr);
  collectLinearExpr(I->getOperand(1), -Scale, BB, Expr);
}

/// Estimates the number of instructions needed to rebuild Expr.
///
/// Heuristic model:
/// - one mul for each non-unit coefficient
/// - an add tree to combine all symbolic terms
/// - one extra add if there is a non-zero constant
///
/// This is intentionally simple; it is just used as a profitability filter.
static unsigned
estimateRebuildCost(const LinearExpr& Expr)
{
  unsigned TermInsts = 0;
  unsigned TermValues = 0;

  for (const auto& KV : Expr.Terms) {
    const APInt& Coeff = KV.second;
    if (Coeff.isZero())
      continue;
    ++TermValues;
    if (!Coeff.isOne())
      ++TermInsts; // one mul
  }

  if (TermValues == 0)
    return 0;

  unsigned Cost = TermInsts;
  Cost += TermValues - 1; // add tree over term values
  if (!Expr.Constant.isZero())
    ++Cost; // final add constant
  return Cost;
}

/// Rebuilds the linear expression in IR form.
///
/// Terms with coefficient 1 are emitted directly.
/// Terms with other coefficients become:
///   mul Term, Coeff
///
/// Then all pieces are added together, followed by the constant if needed.
static Value*
buildLinearExpr(IRBuilder<>& B, Type* Ty, const LinearExpr& Expr)
{
  SmallVector<std::pair<Value*, APInt>, 8> Terms;
  Terms.reserve(Expr.Terms.size());
  for (const auto& KV : Expr.Terms)
    if (!KV.second.isZero())
      Terms.push_back(KV);

  // Pure constant expression.
  if (Terms.empty())
    return ConstantInt::get(Ty, Expr.Constant);

  // Emit coefficient-1 terms first to avoid unnecessary multiplies early.
  auto score = [](const std::pair<Value*, APInt>& P) {
    return P.second.isOne() ? 0 : 1;
  };
  llvm::sort(Terms,
             [&](const auto& A, const auto& B) { return score(A) < score(B); });

  Value* Acc = nullptr;
  for (const auto& KV : Terms) {
    Value* Term = KV.first;
    const APInt& Coeff = KV.second;

    Value* Piece = nullptr;
    if (Coeff.isOne()) {
      Piece = Term;
    } else {
      Constant* C = ConstantInt::get(Ty, Coeff);
      Piece = B.CreateMul(Term, C, Term->getName() + ".mulc");
    }

    if (!Acc)
      Acc = Piece;
    else
      Acc = B.CreateAdd(Acc, Piece, "add.combine");
  }

  if (!Expr.Constant.isZero()) {
    Constant* C = ConstantInt::get(Ty, Expr.Constant);
    Acc = B.CreateAdd(Acc, C, "add.cst");
  }

  return Acc;
}

/// Attempts to combine an integer add/sub tree rooted at I.
///
/// Strategy:
/// 1. Flatten the tree into a linear form.
/// 2. Estimate the cost of the old tree vs. the rebuilt form.
/// 3. If the rebuilt form is cheaper, emit new IR and replace the old root.
///
/// Returns true if a rewrite was performed.
static bool
tryCombineAddSub(Instruction* I)
{
  if (!isIntAddSub(I))
    return false;

  auto* IntTy = dyn_cast<IntegerType>(I->getType());
  if (!IntTy)
    return false;

  LinearExpr Expr(IntTy->getBitWidth());
  collectLinearExpr(
    I, APInt(IntTy->getBitWidth(), 1, true), I->getParent(), Expr);

  // Nothing was actually flattened.
  if (Expr.NumFlattenedInsts == 0)
    return false;

  // Compare the old flattened tree size with the estimated rebuilt cost.
  unsigned OldCost = Expr.NumFlattenedInsts;
  unsigned NewCost = estimateRebuildCost(Expr);
  if (NewCost >= OldCost)
    return false;

  // Insert new instructions right before I.
  IRBuilder<> B(I);
  Value* NewV = buildLinearExpr(B, I->getType(), Expr);
  if (NewV == I)
    return false;

  // Redirect all uses to the rebuilt expression, then delete dead leftovers.
  I->replaceAllUsesWith(NewV);
  RecursivelyDeleteTriviallyDeadInstructions(I);
  return true;
}

/// Runs the local add/sub combiner on every instruction in the function.
///
/// We first snapshot the instructions into a worklist because the IR may be
/// modified while iterating.
static bool
runInstructionCombineOnFunction(Function& F, raw_ostream& Out)
{
  bool Changed = false;
  unsigned NumChanged = 0;

  for (BasicBlock& BB : F) {
    std::vector<Instruction*> WorkList;
    for(auto it = BB.rbegin();it!=BB.rend();it++)
      WorkList.push_back(&*it);

    for (Instruction* I : WorkList) {
      // Instruction may already have been deleted by a previous rewrite.
      if (!I->getParent())
        continue;
      if (tryCombineAddSub(I)) {
        Changed = true;
        ++NumChanged;
      }
    }
  }

  if (Changed)
    Out << "[InstructionCombine] " << F.getName() << ": rewrote " << NumChanged
        << " add/sub chain(s)\n";
  return Changed;
}

} // namespace

static bool
foldConstantOpChain(Instruction* inst)
{
  std::vector<Instruction*> instToBeErased;

  auto binOp = dyn_cast<BinaryOperator>(inst);
  if (!binOp)
    return false;

  // this optimization only handle three types of instructions
  auto isSafeBinOp = [](Instruction* inst) -> bool {
    auto binOp = dyn_cast<BinaryOperator>(inst);
    if (!binOp)
      return false;
    return binOp->getOpcode() == binOp->Add ||
           binOp->getOpcode() == binOp->Mul || binOp->getOpcode() != binOp->Sub;
  };

  if (!isSafeBinOp(inst))
    return false;

  // identify the instruction that add a constant to a variable
  auto matchConstantOp = [](Instruction* I) -> std::pair<Value*, ConstantInt*> {
    auto binOp = dyn_cast<BinaryOperator>(I);
    auto notMatchRet = std::make_pair(nullptr, nullptr);
    if (!binOp)
      return notMatchRet;

    auto val = binOp->getOperand(0);
    ConstantInt* c = dyn_cast<ConstantInt>(binOp->getOperand(1));
    if (!c) {
      c = dyn_cast<ConstantInt>(val);
      if (c)
        return std::make_pair(binOp->getOperand(1), c);
      return notMatchRet;
    }
    return std::make_pair(val, c);
  };

  auto valConstant = matchConstantOp(inst);
  if (!valConstant.first || !valConstant.second)
    return false;

  auto curBB = inst->getParent();
  auto curBase = valConstant.first;

  auto doConstantOperation =
    [](llvm::APInt& a, llvm::ConstantInt* c, BinaryOperator::BinaryOps op) {
      if (op == BinaryOperator::BinaryOps::Mul) {
        a *= c->getValue();
      } else {
        if (op == BinaryOperator::BinaryOps::Add)
          a += c->getValue();
        else
          a -= c->getValue();
      }
    };
  llvm::APInt totalConstant;
  if (binOp->getOpcode() == binOp->Mul)
    totalConstant = 1;
  else
    totalConstant = 0;

  doConstantOperation(totalConstant, valConstant.second, binOp->getOpcode());

  // recursively compress the instructions that add a constant to a variable,
  // and update curBase and totalConstant
  bool changed = false;
  while (true) {
    // check if curBase has only one use, to avoid destroying shared
    // subexpression
    if (!curBase->hasOneUse())
      break;

    auto curBaseI = dyn_cast<BinaryOperator>(curBase);
    if (!curBaseI)
      break;
    // we currently focus on the instruction combination in the same basic block
    if (curBaseI->getParent() != curBB)
      break;

    // only combine instructions with the same type (mul or add/sub)
    if ((curBaseI->getOpcode() == curBaseI->Mul &&
         binOp->getOpcode() != binOp->Mul) ||
        (binOp->getOpcode() == binOp->Mul &&
         curBaseI->getOpcode() != curBaseI->Mul))
      break;

    valConstant = matchConstantOp(curBaseI);
    if (!valConstant.first || !valConstant.second)
      break;

    doConstantOperation(totalConstant, valConstant.second, curBaseI->getOpcode());
    curBase = valConstant.first;
    instToBeErased.push_back(curBaseI);
    changed = true;
  }

  if(!changed)return false;
  
  IRBuilder<> irb(inst);
  llvm::Value* newInst = nullptr;
  switch (binOp->getOpcode()){
    case binOp->Mul:{
      newInst = irb.CreateMul(curBase, ConstantInt::get(inst->getType(), totalConstant));
      break;
    }
      
    case binOp->Add:
    case binOp->Sub:{
      newInst = irb.CreateAdd(curBase, ConstantInt::get(inst->getType(), totalConstant));
      break;
    }
    default:
      break;
  }
  if(!newInst){
    return false;
  }

  inst->replaceAllUsesWith(newInst);

  // erase the combined instructions
  instToBeErased.push_back(inst);
  for(size_t i = instToBeErased.size()-1;i>=0;i--){
    instToBeErased[i]->eraseFromParent();
  }
  return true;
}

static bool foldRepeatedAddToMul(Instruction* I){
  auto binOp = dyn_cast<BinaryOperator>(I);
  if(!binOp)return false;

  return true;
}
/// Module pass entry:
/// run the local instruction combiner on each defined function.
PreservedAnalyses
InstructionCombine::run(Module& mod, ModuleAnalysisManager& mam)
{
  (void)mam;
  bool Changed = false;
  for (Function& F : mod) {
    if (F.isDeclaration())
      continue;
    Changed |= runInstructionCombineOnFunction(F, mOut);
  }

  if (!Changed)
    return PreservedAnalyses::all();
  return PreservedAnalyses::none();
}
