#include "LoopUnroll.hpp"

#include <llvm/Analysis/LoopInfo.h>
#include <llvm/Analysis/ScalarEvolution.h>
#include <llvm/Analysis/ScalarEvolutionExpressions.h>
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

namespace LUOpt {
class LUOpt
{
private:
  Function* mFunc;
  FunctionAnalysisManager* mFam;

  bool isLoopLegal(Loop* loop, uint64_t BTC)
  {
    SmallVector<BasicBlock*, 8> BBContainer;
    // Loop can't contain break instruction.
    loop->getExitingBlocks(BBContainer);
    if (BBContainer.size() != 1)
      return false;
    BBContainer.clear();

    // Loop can't have multiple exited block.
    loop->getExitBlocks(BBContainer);
    if (BBContainer.size() != 1)
      return false;
    BBContainer.clear();

    // Loop can't contain sub-loop.
    if (!loop->getSubLoops().empty())
      return false;

    // Loop's backedge taken count should be proper.
    if (BTC >= 1000)
      return false;

    // Loop can't contain any branch structure (except header)
    for (BasicBlock* BB : loop->getBlocks()) {
      for (auto it = BB->begin(); it != BB->end(); it++) {
        Instruction* inst = &*it;
        if (isa<ICmpInst>(inst) && BB != loop->getHeader())
          return false;
      }
    }

    // TODO: We currently don't handle call instruction.
    for (BasicBlock* BB : loop->getBlocks()) {
      for (auto it = BB->begin(); it != BB->end(); it++) {
        Instruction* inst = &*it;
        if (isa<CallInst>(inst))
          return false;
      }
    }

    return true;
  }

  /// @brief Try to unroll the input loop with specific backedge taken count
  /// @param loop the loop to be unrolled
  /// @param BTC backedge taken count / trip count of the input loop
  void runOnLoop(Loop* loop, uint64_t BTC)
  {
    if (BTC == 0)
      return;

    if (!isLoopLegal(loop, BTC))
      return;

    // 
    BasicBlock* loopHeader = loop->getHeader();
    BasicBlock* loopLatch = loop->getLoopLatch();
    BasicBlock* loopExit = loop->getExitBlock();
    if (!loopHeader || !loopLatch || !loopExit)
      return;

    // extract incoming values from latch block
    std::unordered_set<Value*> phiSet;
    // the isLoopLegal function has guaranteed that PHI nodes only be contained
    // in the header block for current loop
    for (auto instIt = loopHeader->begin(); instIt != loopHeader->end();
         instIt++) {
      Instruction* inst = &*instIt;
      if (auto* phiNode = dyn_cast<PHINode>(inst)) {
        for (size_t i = 0; i < phiNode->getNumIncomingValues(); i++) {
          auto* fromValue = phiNode->getIncomingValue(i);
          auto* fromBlock = phiNode->getIncomingBlock(i);
          if (fromBlock == loopLatch)
            phiSet.insert(fromValue);
        }
      }
      // suppose all PHI nodes lie contigously at the head of header block
      else
        break;
    }

    bool phiLoopFlag = false;
    for (auto instIt = loopHeader->begin(); instIt != loopHeader->end();
         instIt++) {
      Instruction* inst = &*instIt;
      if (auto* phiNode = dyn_cast<PHINode>(inst)) {
        if(phiSet.find(phiNode) != phiSet.end()){
          phiLoopFlag = true;
          break;
        }
      }
      // suppose all PHI nodes lie contigously at the head of header block
      else
        break;
    }

    if(phiLoopFlag){
      return;
    }

    // record the incoming value from latch block of the original PHINode:
    //    |-----                a <- a0
    //  a <- phi(a0, a1)        header
    //  header |                  |  
    //    |    |  -->           a1 <- ..
    //  a0 <- ...               latch
    //  latch  |                  |
    //    |    |                a2 <- a1
    //  exit ---                header'
    //                            |
    //                          exit
    std::unordered_map<Value*, Value*> currentIncomingValue;
    
    // record the phi nodes in header block
    std::vector<PHINode*> phiNodesInHeader;
    // obtain the initial phi mapping
    for(auto instIt = loopHeader->begin();instIt!=loopHeader->end();instIt++){
      Instruction* inst = &*instIt;
      if(auto phiNode = dyn_cast<PHINode>(inst)){
        phiNodesInHeader.push_back(phiNode);

        for(size_t i = 0;i<phiNode->getNumIncomingValues();i++){
          auto* valFrom = phiNode->getIncomingValue(i);
          auto* blockFrom = phiNode->getIncomingBlock(i);
          if(!blockFrom)continue;
          if(blockFrom == loopLatch)
            currentIncomingValue[phiNode] = valFrom;
        }
      }
      else break;
    }

    for(auto instIt = loopLatch->begin();instIt!=loopLatch->end();instIt++){
      if(auto binOp = dyn_cast<BinaryOperator>(&*instIt)){
        if(currentIncomingValue.find(binOp) == currentIncomingValue.end())
          currentIncomingValue[binOp] = binOp;
        if(!isa<Constant>(binOp->getOperand(1)) && currentIncomingValue.find(binOp->getOperand(1)) == currentIncomingValue.end())
          currentIncomingValue[binOp->getOperand(1)] = binOp->getOperand(1);
        if(!isa<Constant>(binOp->getOperand(2)) && currentIncomingValue.find(binOp->getOperand(2)) == currentIncomingValue.end())
          currentIncomingValue[binOp->getOperand(2)] = binOp->getOperand(2);
      }

      else if(auto gepInst = dyn_cast<GetElementPtrInst>(&*instIt)){
        if(currentIncomingValue.find(gepInst) == currentIncomingValue.end())
          currentIncomingValue[gepInst] = gepInst;
        if(currentIncomingValue.find(gepInst->getPointerOperand()) == currentIncomingValue.end())
          currentIncomingValue[gepInst->getPointerOperand()] = gepInst->getPointerOperand();
        for(unsigned int idx = 1;idx<=gepInst->getNumIndices();idx++){
          if(currentIncomingValue.find(gepInst->getOperand(idx)) == currentIncomingValue.end())
            currentIncomingValue[gepInst->getOperand(idx)] = gepInst->getOperand(idx);
        }
      }

      else if(auto storeInst = dyn_cast<StoreInst>(&*instIt)){
        if(currentIncomingValue.find(storeInst) == currentIncomingValue.end())
          currentIncomingValue[storeInst] = storeInst;
        if(currentIncomingValue.find(storeInst->getValueOperand()) == currentIncomingValue.end())
          currentIncomingValue[storeInst->getValueOperand()] = storeInst->getValueOperand();
        if(currentIncomingValue.find(storeInst->getPointerOperand()) == currentIncomingValue.end())
          currentIncomingValue[storeInst->getPointerOperand()] = storeInst->getPointerOperand();
      }

      else if(auto loadInst = dyn_cast<LoadInst>(&*instIt)){
        if(currentIncomingValue.find(loadInst) == currentIncomingValue.end())
          currentIncomingValue[loadInst] = loadInst;
        if(currentIncomingValue.find(loadInst->getPointerOperand()) == currentIncomingValue.end())
          currentIncomingValue[loadInst->getPointerOperand()] = loadInst->getPointerOperand();
      }

      else {
        abort();
      }
    }
  
    // 
    
  }

public:
  LUOpt(Function* func, FunctionAnalysisManager* fam)
    : mFunc(func)
    , mFam(fam)
  {
  }

  size_t run()
  {
    // obtain loop info
    LoopInfo& loopInfo = mFam->getResult<LoopAnalysis>(*mFunc);
    // obtain scalar evoluation analysis for deriving trip count of loops
    ScalarEvolution& SE = mFam->getResult<ScalarEvolutionAnalysis>(*mFunc);

    size_t unrollCnt = 0;
    std::queue<Loop*> workQ;
    // Obtain all outer-most loop.
    // Note that iterate LoopInfo will return all outer-most loops.
    for (Loop* loop : loopInfo) {
      workQ.push(loop);
    }

    // Unroll a loop from the most outer to the most inner sub-loop
    while (!workQ.empty()) {
      Loop* curLoop = workQ.front();
      workQ.pop();

      const SCEV* backedgeTakenCount = SE.getBackedgeTakenCount(curLoop);

      // the backedge taken count can be derived
      if (!isa<SCEVCouldNotCompute>(backedgeTakenCount)) {
        auto* takenCount = dyn_cast<SCEVConstant>(backedgeTakenCount);
        uint64_t BTC = takenCount->getAPInt().getZExtValue();
        runOnLoop(curLoop, BTC);
      }

      for (Loop* subLoop : curLoop->getSubLoops()) {
        workQ.push(subLoop);
      }
    }

    return unrollCnt;
  }
};
} // namespace
PreservedAnalyses
LoopUnroll::run(Module& mod, ModuleAnalysisManager& mam)
{
  (void)mam;
  FunctionAnalysisManager fam;
  PassBuilder pb;
  pb.registerFunctionAnalyses(fam);

  bool Changed = false;
  for (Function& F : mod) {
    if (F.isDeclaration())
      continue;
  }

  if (!Changed)
    return PreservedAnalyses::all();

  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
