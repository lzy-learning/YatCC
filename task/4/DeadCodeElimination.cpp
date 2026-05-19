#include "DeadCodeElimination.hpp"

#include <vector>

#include <llvm/IR/GlobalVariable.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/Operator.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Casting.h>

using namespace llvm;

/// Return the underlying global variable if V is ultimately a GlobalVariable.
/// This strips simple pointer casts such as bitcast / addrspacecast.
///
/// Example:
///   store i32 %x, ptr bitcast (ptr @g to ptr)
/// should still be recognized as a store to @g.
static GlobalVariable*
getUnderlyingGlobal(Value* V)
{
  Value* Base = V->stripPointerCasts();
  return dyn_cast<GlobalVariable>(Base);
}

/// Decide whether an instruction is removable by local DCE.
///
/// "Removable" here means:
/// - no side effects
/// - result is unused
///
/// We additionally special-case stores to dead globals.
bool
DeadCodeElimination::isRemovableInstruction(Instruction* I)
{
  // Terminators control the CFG and must stay.
  if (I->isTerminator())
    return false;

  // PHI / arithmetic / cast instructions etc. can be removed if unused
  // and side-effect free.
  if (!I->mayHaveSideEffects())
    return I->use_empty();

  // Special case: dead store to a dead global.
  if (auto* SI = dyn_cast<StoreInst>(I)) {
    // Volatile / atomic stores are observable side effects.
    if (SI->isVolatile())
      return false;
#if LLVM_VERSION_MAJOR >= 13
    if (SI->isAtomic())
      return false;
#endif

    // Check whether the stored global variable is used
    // GlobalVariable* GV = dyn_cast<GlobalVariable>(SI->getPointerOperand());
    GlobalVariable* GV = getUnderlyingGlobal(SI->getPointerOperand());
    if (GV){
      mOut<<"Checking GV "<<GV->getName()<<"\n";
      for(User* user : GV->users()){
        if(user == SI)continue;
        // if put the global variable into an array, skip it
        if(auto storeInstUser = dyn_cast<StoreInst>(user)){
          if(isa<GetElementPtrInst>(storeInstUser->getPointerOperand()))return false;
        }else{
          return false;
        }
      }
      return true;
    }
    
    // Storing to other address should be preserved
    return false;
  }

  // Calls are conservatively kept. Even if the return value is unused,
  // the callee may print, write memory, throw, etc.
  if (isa<CallBase>(I))
    return false;

  // Loads are conservatively kept here.
  // In a more aggressive pass you could delete non-volatile unused loads.
  // if (isa<LoadInst>(I))
  //   return false;

  return I->getNumUses() == 0;
}

llvm::PreservedAnalyses
DeadCodeElimination::run(llvm::Module& mod, llvm::ModuleAnalysisManager& mam)
{
  bool Changed = false;
  bool LocalChanged = false;
  int removedInst = 0;

  // Iterate to a fixed point:
  // removing one dead instruction may make its operands dead as well.
  do {
    LocalChanged = false;
    for (Function& F : mod) {
      if (F.isDeclaration())
        continue;

      for (BasicBlock& BB : F) {
        for (auto It = BB.begin(), E = BB.end(); It != E;) {
          Instruction* I = &*It++;

          if (!isRemovableInstruction(I))
            continue;

          // eraseFromParent removes the instruction from its basic block.
          // We incremented the iterator before erasing, so this is safe.
          I->eraseFromParent();
          removedInst++;
          Changed = true;
          LocalChanged = true;
        }
      }
    }

    // Optional cleanup for globals:
    // if a local-linkage global has become completely unused, erase it too.
    for (auto GI = mod.global_begin(), GE = mod.global_end(); GI != GE;) {
      GlobalVariable* GV = &*GI++;
      if (GV->hasExternalLinkage())
        continue;
      if (GV->isDeclaration())
        continue;

      if (GV->use_empty()) {
        GV->eraseFromParent();
        Changed = true;
        LocalChanged = true;
      }
    }
  } while (LocalChanged);

   mOut << "DeadCodeElimination running...\nTo eliminate " << removedInst
       << " instructions\n";
  if (!Changed)
    return PreservedAnalyses::all();

  // DCE invalidates most analyses. Returning none() is the safest choice.
  return PreservedAnalyses::none();
}
