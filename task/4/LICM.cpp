#include "LICM.hpp"

#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/ValueTracking.h>
#include <llvm/IR/BasicBlock.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/IntrinsicInst.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>

#include <numeric>
#include <queue>
#include <unordered_set>
#include <vector>

using namespace llvm;

namespace {

class FunctionLICM
{
public:
  FunctionLICM(FunctionAnalysisManager* fam, raw_ostream& Out)
    : F(nullptr)
    , fam(fam)
    , Out(Out)
  {
  }

  FunctionLICM(Function* F, FunctionAnalysisManager* fam, raw_ostream& Out)
    : F(F)
    , fam(fam)
    , Out(Out)
  {
  }

  void updateFunc(Function* F)
  {
    this->F = F;
    numHoisted = 0;
  }

  bool run()
  {
    if (!F || F->isDeclaration()) {
      Out << "Invalid function\n";
      return false;
    }

    LoopInfo& LI = fam->getResult<LoopAnalysis>(*F);
    SmallVector<Loop*, 8> postorderLoops = getLoopsInPostorder(LI);

    bool Changed = false;
    for (Loop* loop : postorderLoops) {
      int cnt = runForLoop(loop, LI);
      if (cnt > 0) {
        Changed = true;
        numHoisted += cnt;
      }
    }
    if (Changed)
      Out << "[LICM] " << F->getName() << ": hoisted " << numHoisted
          << " loop-invariant instruction(s)\n";

    return Changed;
  }

private:
  Function* F;
  FunctionAnalysisManager* fam;
  raw_ostream& Out;
  unsigned numHoisted = 0;

  // record if a function can be idempotently called
  std::unordered_map<Function*, bool> idemFunctions;

  void collectLoopsPostorder(llvm::Loop* L,
                             llvm::SmallVectorImpl<llvm::Loop*>& loops)
  {
    for (llvm::Loop* subL : L->getSubLoops())
      collectLoopsPostorder(subL, loops);
    loops.push_back(L);
  }
  // preorder traverse loops and their subloops
  SmallVector<Loop*, 8> getLoopsInPostorder(LoopInfo& loopInfo)
  {
    SmallVector<Loop*, 8> loops;
    for (Loop* loop : loopInfo)
      collectLoopsPostorder(loop, loops);
    return loops;
  }

  /// obtain basicblocks that are directly dominated by the specified basicblock
  llvm::SmallVector<llvm::BasicBlock*, 4> getDirectlyDominatedBlocks(
    llvm::BasicBlock* BB,
    llvm::DominatorTree& DT)
  {
    llvm::SmallVector<llvm::BasicBlock*, 4> Result;
    auto* Node = DT.getNode(BB);
    if (!Node)
      return Result;

    for (auto* Child : Node->children())
      Result.push_back(Child->getBlock());

    return Result;
  }

  /// determinate if a value appears in the arguments of a function call
  bool isInArgs(Value* val, CallInst* callInst)
  {
    for (size_t i = 0; i < callInst->arg_size(); i++) {
      if (callInst->getArgOperand(i) == val)
        return true;

      auto GEPInst = dyn_cast<GetElementPtrInst>(callInst->getArgOperand(i));
      while (GEPInst) {
        if (GEPInst->getPointerOperand() == val)
          return true;
        GEPInst = dyn_cast<GetElementPtrInst>(GEPInst->getPointerOperand());
      }
    }
    return false;
  }

  /// determinate whether the loaded variable '%v' in Inst '%0 = load i32, i32*
  /// %v' will be changed in loop blocks
  bool isChangedInLoop(LoadInst* loadInst, Loop* curLoop)
  {
    std::vector<BasicBlock*> loopBBs = curLoop->getBlocks();
    llvm::Value* loadDest = loadInst->getPointerOperand();
    while (dyn_cast<GetElementPtrInst>(loadDest))
      loadDest = dyn_cast<GetElementPtrInst>(loadDest)->getPointerOperand();

    for (BasicBlock* loopBB : loopBBs) {
      for (auto it = loopBB->begin(); it != loopBB->end(); it++) {
        Instruction* inst = &*it;
        // there are currently two types of instruction may change the
        // destination of load: store and call
        if (auto storeInst = dyn_cast<StoreInst>(inst)) {
          auto storeDest = storeInst->getPointerOperand();
          // store to a variable
          if (storeDest == loadDest)
            return true;
          // store to an array
          auto GEPInst = dyn_cast<GetElementPtrInst>(storeDest);
          while (GEPInst) {
            if (GEPInst->getPointerOperand() == loadDest)
              return true;
            GEPInst = dyn_cast<GetElementPtrInst>(GEPInst->getPointerOperand());
          }
        } else if (auto callInst = dyn_cast<CallInst>(inst)) {
          // if variable '%v' is passed as function call parameter, return true
          if (isInArgs(loadDest, callInst))
            return true;

          // if the destination of load instruction is a global variable,
          // determinate whether it's changed(stored) in the called function
          Function* callee = callInst->getCalledFunction();
          if (!callee || callee->isDeclaration())
            continue;

          // judge if the loaded global variable is changed in the callee
          if (loadDest && isa<GlobalVariable>(loadDest)) {
            for (auto itBB = callee->begin(); itBB != callee->end(); itBB++) {
              for (auto itInst = itBB->begin(); itInst != itBB->end();
                   itInst++) {
                Instruction* calleeInst = &*itInst;
                if (StoreInst* calleeStoreInst =
                      dyn_cast<StoreInst>(calleeInst)) {
                  if (calleeStoreInst->getPointerOperand() == loadDest)
                    return true;

                  auto calleeGEPInst = dyn_cast<GetElementPtrInst>(
                    calleeStoreInst->getPointerOperand());
                  while (calleeGEPInst) {
                    if (calleeGEPInst->getPointerOperand() == loadDest)
                      return true;
                    calleeGEPInst = dyn_cast<GetElementPtrInst>(
                      calleeGEPInst->getPointerOperand());
                  }
                } else if (CallInst* calleeCallInst =
                             dyn_cast<CallInst>(calleeInst)) {
                  if (isInArgs(loadDest, calleeCallInst))
                    return true;

                  // TODO: be conservative and abandon optimization oppotunity
                  return true;
                }
              }
            }
          }
        }
      }
    }
    return false;
  }

  /// determine whether the callee is idempotent
  /// that means if the operation is repeated once or more than once, you get
  /// the same result
  bool isCallIdempotent(CallInst* callInst)
  {
    // traverse all arguments
    for (size_t i = 0; i < callInst->arg_size(); i++) {
      Value* arg = callInst->getArgOperand(i);
      // global variable may be changed elsewhere
      if (isa<GlobalVariable>(arg))
        return false;
      // the element of an array can be modified at any time
      if (isa<GetElementPtrInst>(arg))
        return false;
    }

    Function* callee = callInst->getCalledFunction();
    if (idemFunctions.find(callee) != idemFunctions.end()) {
      return idemFunctions[callee];
    } else {
      // to avoid recursive calling, mark current function as unidempotent
      idemFunctions[callee] = false;
      if (!callee || callee->isDeclaration())
        return false;

      for (auto itBB = callee->begin(); itBB != callee->end(); ++itBB) {
        for (auto itInst = itBB->begin(); itInst != itBB->end(); ++itInst) {
          Instruction* calleeInst = &*itInst;
          // if the function contains load instruction that loads from array or
          // variable
          if (LoadInst* calleeLoadInst = dyn_cast<LoadInst>(calleeInst)) {
            // if (dyn_cast<GlobalVariable>(calleeLoadInst->getPointerOperand())
            // ||
            //     dyn_cast<GetElementPtrInst>(
            //       calleeLoadInst->getPointerOperand()))
            //   return false;
            return false;
          }
          if (StoreInst* calleeStoreInst = dyn_cast<StoreInst>(calleeInst)) {
            // if (dyn_cast<GlobalVariable>(
            //       calleeStoreInst->getPointerOperand()) ||
            //     dyn_cast<GetElementPtrInst>(
            //       calleeStoreInst->getPointerOperand()))
            // return false;
            return false;
          }
          if (GetElementPtrInst* calleeGEPInst =
                dyn_cast<GetElementPtrInst>(calleeInst)) {
            return false;
          }
          if (CallInst* calleeCallInst = dyn_cast<CallInst>(calleeInst)) {
            if (idemFunctions.find(calleeCallInst->getCalledFunction()) !=
                idemFunctions.end()) {
              if (!idemFunctions[calleeCallInst->getCalledFunction()])
                return false;
            } else {
              idemFunctions[calleeCallInst->getCalledFunction()] =
                isCallIdempotent(calleeCallInst);
              if (!idemFunctions[calleeCallInst->getCalledFunction()])
                return false;
            }
          }
        }
      }
    }
    idemFunctions[callee] = true;
    return true;
  }

  /// @brief determinate whether the execution of an instruction will incur
  /// effects besides calculating
  /// @param inst
  /// @return true if the instruction can be safely hoist
  bool mIsSafeToSpeculativelyExecute(Instruction* inst)
  {
    if (auto callInst = dyn_cast<CallInst>(inst))
      return isCallIdempotent(callInst);
    // store instruction actually can be optimized through mem2reg optimization,
    // so we ignore it here
    if (isa<AllocaInst>(inst) || isa<PHINode>(inst) || isa<ReturnInst>(inst) ||
        isa<BranchInst>(inst) || isa<StoreInst>(inst))
      return false;
    return true;
  }

  /// judge if the specified instruction is an invariant in the loop
  bool isLoopInvariant(Instruction* inst,
                       Loop* curLoop,
                       std::unordered_set<Instruction*>& instsToBeDel)
  {
    // condition 1: one of the invariant instruction classes
    bool opCond =
      isa<AllocaInst>(inst) ||
      (isa<LoadInst>(inst) &&
       !isChangedInLoop(dyn_cast<LoadInst>(inst), curLoop)) ||
      (isa<CallInst>(inst) && isCallIdempotent(dyn_cast<CallInst>(inst))) ||
      isa<GetElementPtrInst>(inst) || isa<BinaryOperator>(inst);

    // condition 2: each operand is either a constant or an instruction computed
    // outside the loop
    bool operandCond = true;
    if (isa<PHINode>(inst)) {
      operandCond = false;
    } else {
      for (size_t operandIdx = 0; operandIdx < inst->getNumOperands();
           operandIdx++) {
        Value* operand = inst->getOperand(operandIdx);
        bool isComputedOutside =
          isa<AllocaInst>(operand) ||
          (isa<Instruction>(operand) &&
           !curLoop->contains(dyn_cast<Instruction>(operand)->getParent())) ||
          (isa<Instruction>(operand) && instsToBeDel.find(dyn_cast<Instruction>(
                                          operand)) != instsToBeDel.end());
        operandCond =
          operandCond && (isa<Constant>(operand) || isComputedOutside);
      }
    }
    return opCond && operandCond;
  }

  /// @brief Determine whether the instruction can be safely hoist, i.e., the
  /// instruciton with specific type, and the associated basic block dominates
  /// all exit basic blocks of the loop
  /// @param inst
  /// @param curLoop
  /// @param DT
  /// @return
  bool isSafeToHoist(Instruction* inst, Loop* curLoop, DominatorTree& DT)
  {
    // safe type (call instructions are handled in isLoopInvariant)
    bool safeOp =
      isa<CallInst>(inst) ? true : mIsSafeToSpeculativelyExecute(inst);

    llvm::SmallVector<BasicBlock*, 8> exitBBs;
    curLoop->getExitBlocks(exitBBs);
    // Determine whether the basic block the judging instruction belongs to,
    // dominates all exit basic blocks of the loop.
    // Actually in most cases only the instructions in the header block satisfy
    // the following condition.
    bool safeDom = std::accumulate(
      exitBBs.begin(), exitBBs.end(), true, [&](bool acc, BasicBlock* exitBB) {
        return acc && DT.dominates(inst->getParent(), exitBB);
      });

    return safeOp || safeDom;
  }

  int runForLoop(Loop* curLoop, LoopInfo& LI)
  {
    int hoistCount = 0;
    BasicBlock* preheader = curLoop->getLoopPreheader();
    if (!preheader) {
      Out << "Invalid preheader!!\n";
      return 0;
    }
    std::queue<BasicBlock*> q;
    std::unordered_set<BasicBlock*> visited;

    visited.insert(preheader);

    // obtain basic blocks that are directly dominated by the preheader block
    DominatorTree& DT = fam->getResult<DominatorTreeAnalysis>(*F);

    for (BasicBlock* directDominatedBB :
         getDirectlyDominatedBlocks(preheader, DT)) {
      if (!curLoop->contains(directDominatedBB) ||
          LI.getLoopFor(directDominatedBB) != curLoop)
        continue;
      q.push(directDominatedBB);
    }

    while (!q.empty()) {
      BasicBlock* BB = q.front();
      q.pop();
      if (visited.find(BB) != visited.end())
        continue;
      visited.insert(BB);

      // add the directed dominated BBs to analyzed queue
      for (BasicBlock* directDominatedBB : getDirectlyDominatedBlocks(BB, DT)) {
        if (!curLoop->contains(directDominatedBB) ||
            LI.getLoopFor(directDominatedBB) != curLoop)
          continue;
        q.push(directDominatedBB);
      }

      // start hoisting
      std::unordered_set<Instruction*> searchDelete;
      // note that we should keep the original order of the hoisted
      // instructions, so we can't hoist the instruction in searchDelete set
      std::vector<Instruction*> hoistList;

      size_t instCnt = BB->size();
      for (auto it = BB->begin(); it != BB->end(); it++) {
        Instruction* inst = &*it;

        // determine if the instruction is loop invariant code
        bool isInvariant = isLoopInvariant(inst, curLoop, searchDelete);

        // determine if the instruction can be safely hoist
        bool isHoist = isSafeToHoist(inst, curLoop, DT);

        if (isInvariant && isHoist) {
          searchDelete.insert(inst);
          hoistList.push_back(inst);
        }
      }

      if (searchDelete.size() > 0) {
        hoistCount += searchDelete.size();
        // insert the hoisted instruction before the terminator of the loop's
        // preheader
        Instruction* insertPt = preheader->getTerminator();
        for (Instruction* hoistInst : hoistList) {
          hoistInst->moveBefore(insertPt);
        }
      }
    }
    return hoistCount;
  }
};

} // namespace

PreservedAnalyses
LICM::run(Module& mod, ModuleAnalysisManager& mam)
{
  (void)mam;
  FunctionAnalysisManager fam;
  PassBuilder pb;
  pb.registerFunctionAnalyses(fam);

  FunctionLICM licm(&fam, mOut);

  bool Changed = false;
  for (Function& F : mod) {
    if (F.isDeclaration())
      continue;

    licm.updateFunc(&F);
    Changed |= licm.run();
  }

  if (!Changed)
    return PreservedAnalyses::all();

  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
