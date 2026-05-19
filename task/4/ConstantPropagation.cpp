#include "ConstantPropagation.hpp"

#include <vector>

#include <llvm/Analysis/ConstantFolding.h>
#include <llvm/IR/Constants.h>
#include <llvm/IR/IRBuilder.h>
#include <llvm/IR/InstrTypes.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/PatternMatch.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Casting.h>
#include <llvm/Transforms/Utils/BasicBlockUtils.h>

using namespace llvm;

/// Try to fold one instruction into a Constant.
/// If folding succeeds, return the folded constant; otherwise return nullptr.
///
/// This helper only performs "safe local folding":
/// - all operands are already constants
/// - LLVM can compute the result immediately
static Constant*
tryFoldInstruction(Instruction* I, const DataLayout& DL)
{
  // Terminators / memory side-effect instructions should not be folded here.
  if (I->isTerminator() || I->mayHaveSideEffects())
    return nullptr;

  // PHI is not handled by ConstantFoldInstruction in the way we want here.
  // We keep PHI out of this simple propagation pass.
  if (isa<PHINode>(I))
    return nullptr;

  // Only try folding if every operand is already a Constant.
  if (isa<BinaryOperator>(I)) {
    for (Value* Op : I->operands()) {
      if (!isa<Constant>(Op))
        return nullptr;
    }
  }

  // propagate

  // LLVM utility: try to evaluate this instruction as a constant expression.
  return ConstantFoldInstruction(I, DL);
}

/// If a conditional branch uses a constant i1 condition,
/// rewrite it into an unconditional branch.
///
/// Return true if the CFG is changed.
static bool
simplifyBranchOnConstant(BranchInst* BI)
{
  if (!BI->isConditional())
    return false;

  auto* Cond = dyn_cast<ConstantInt>(BI->getCondition());
  if (!Cond)
    return false;

  // getZExtValue() returns 0 or 1 for i1 constants.
  BasicBlock* TakenBB = BI->getSuccessor(Cond->isZero() ? 1 : 0);
  BasicBlock* DeadBB = BI->getSuccessor(Cond->isZero() ? 0 : 1);

  // Update PHI nodes in the non-taken successor:
  // after removing the edge, PHIs there should no longer reference this block.
  DeadBB->removePredecessor(BI->getParent());

  // Replace the old conditional branch with an unconditional one.
  BranchInst::Create(TakenBB, BI);
  BI->eraseFromParent();
  return true;
}

llvm::PreservedAnalyses
ConstantPropagation::run(llvm::Module& mod, llvm::ModuleAnalysisManager& mam)
{
  bool Changed = false;
  int removedInst = 0;
  const DataLayout& DL = mod.getDataLayout();

  // We iterate to a fixed point:
  // folding one instruction may expose new constants for later instructions.
  bool LocalChanged = true;
  while (LocalChanged) {
    LocalChanged = false;

    for (Function& F : mod) {
      if (F.isDeclaration())
        continue;

      for (BasicBlock& BB : F) {
        // We use manual iterator increment because an instruction may be
        // erased.
        for (auto It = BB.begin(), E = BB.end(); It != E;) {
          Instruction* I = &*It++;
          // spread constant to load or store instruction
          if (auto loadInst = dyn_cast<LoadInst>(I)) {
            // only handle global constant
            auto GV = dyn_cast<GlobalVariable>(loadInst->getPointerOperand());
            if (!GV)
              continue;

            // check if it has been intialized
            if (!(GV->hasInitializer() &&
                  isa<ConstantInt>(GV->getInitializer()))) {
              mOut << "global variable " << GV->getName()
                   << " not have a integer constant initializer\n";
              continue;
            }

            // check if the global constant has been modified
            bool isModified = false;
            for (llvm::User* user : GV->users()) {
              if (auto* SI = llvm::dyn_cast<StoreInst>(user)) {
                mOut <<"global variable "<<GV->getName() <<" will be modified!\n";
                isModified = true;
                break;
              }
            }
            if (isModified)
              continue;

            // replace all use of this load instruction to the constant value
            I->replaceAllUsesWith(GV->getInitializer());
            I->eraseFromParent();
            removedInst++;

            Changed = true;
            LocalChanged = true;
            continue;
          }

          if (auto binOp = dyn_cast<BinaryOperator>(I)) {
            // check if all operands are constant
            bool allConstant = true;
            for (Value* Op : binOp->operands()) {
              if (!isa<Constant>(Op)) {
                allConstant = false;
                break;
              }
            }
            if (!allConstant)
              continue;

            if (Constant* Folded = ConstantFoldInstruction(I, DL)) {
              // replace every use of instruction I with the folded constant.
              I->replaceAllUsesWith(Folded);
              I->eraseFromParent();
              removedInst++;

              Changed = true;
              LocalChanged = true;
              continue;
            }
          }

          // Simplify branches whose condition is already a constant.
          if (auto* BI = dyn_cast<BranchInst>(I)) {
            if (simplifyBranchOnConstant(BI)) {
              Changed = true;
              LocalChanged = true;
              continue;
            }
          }
        }
      }
    }
  }

  mOut << "ConstantPropagate running...\nTo eliminate " << removedInst
       << " instructions\n";

  if (!Changed)
    return PreservedAnalyses::all();

  // We changed the IR, and branch simplification may also change CFG.
  // Returning none() is the safest option for a teaching/lab implementation.
  return PreservedAnalyses::none();
}
