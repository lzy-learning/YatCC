#include "GVN.hpp"

#include <llvm/ADT/DenseMap.h>
#include <llvm/ADT/Hashing.h>
#include <llvm/ADT/SmallVector.h>
#include <llvm/IR/CFG.h>
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Function.h>
#include <llvm/IR/Instructions.h>
#include <llvm/IR/PassManager.h>
#include <llvm/Passes/PassBuilder.h>
#include <llvm/Support/Casting.h>

#include <algorithm>
#include <cstdint>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

using namespace llvm;

namespace {

// Canonical description of an instruction expression.
// Two instructions that produce the same ExpressionKey are considered
// equivalent for this simple GVN/CSE pass.
struct ExpressionKey
{
  unsigned Opcode = 0;              // LLVM opcode of the instruction
  Type* Ty = nullptr;               // Result type of the instruction
  unsigned Extra = 0;               // Extra discriminator (e.g. cmp predicate)
  unsigned Flags = 0;               // Semantic flags (nuw/nsw/exact/inbounds)
  SmallVector<unsigned, 4> Operands; // Value numbers of operands

  bool operator==(const ExpressionKey& Other) const
  {
    return Opcode == Other.Opcode && Ty == Other.Ty && Extra == Other.Extra &&
           Flags == Other.Flags && Operands == Other.Operands;
  }
};

// DenseMap support for ExpressionKey.
struct ExpressionKeyInfo
{
  static inline ExpressionKey getEmptyKey()
  {
    ExpressionKey K;
    K.Opcode = ~0u;
    return K;
  }

  static inline ExpressionKey getTombstoneKey()
  {
    ExpressionKey K;
    K.Opcode = ~0u - 1u;
    return K;
  }

  static unsigned getHashValue(const ExpressionKey& K)
  {
    hash_code HC = hash_combine(K.Opcode,
                                K.Ty,
                                K.Extra,
                                K.Flags,
                                K.Operands.size());
    for (unsigned Op : K.Operands)
      HC = hash_combine(HC, Op);
    return static_cast<unsigned>(HC);
  }

  static bool isEqual(const ExpressionKey& A, const ExpressionKey& B)
  {
    // DenseMap reserves special empty/tombstone keys, so compare them
    // only by the reserved opcode markers.
    if (A.Opcode == getEmptyKey().Opcode || A.Opcode == getTombstoneKey().Opcode ||
        B.Opcode == getEmptyKey().Opcode || B.Opcode == getTombstoneKey().Opcode)
      return A.Opcode == B.Opcode;
    return A == B;
  }
};

// Records the previous leader for an expression while descending the
// dominator tree, so it can be restored when leaving the subtree.
struct ScopedLeader
{
  ExpressionKey Key;
  Instruction* OldLeader = nullptr;
  bool HadOldLeader = false;
};

class FunctionGVN
{
public:
  FunctionGVN(Function& F, DominatorTree& DT, raw_ostream& Out)
    : F(F)
    , DT(DT)
    , Out(Out)
  {
  }

  bool run()
  {
    if (F.isDeclaration())
      return false;

    // Traverse blocks in dominator-tree order so that available leaders
    // always dominate the current instruction.
    if (DomTreeNode* Root = DT.getRootNode())
      processDomSubtree(Root);

    if (Changed)
      Out << "[GVN] " << F.getName() << ": eliminated " << NumEliminated
          << " redundant instruction(s)\n";
    return Changed;
  }

private:
  Function& F;
  DominatorTree& DT;
  raw_ostream& Out;
  bool Changed = false;
  unsigned NextValueNumber = 1;
  unsigned NumEliminated = 0;

  // Maps each LLVM Value to its assigned value number.
  DenseMap<Value*, unsigned> ValueNumbers;
  // Maps a canonical expression to its value number.
  DenseMap<ExpressionKey, unsigned, ExpressionKeyInfo> ExprNumbers;
  // Maps a canonical expression to the currently available dominating leader.
  DenseMap<ExpressionKey, Instruction*, ExpressionKeyInfo> AvailableExprs;

  // Return the value number for V, assigning a fresh one if needed.
  unsigned getValueNumber(Value* V)
  {
    auto It = ValueNumbers.find(V);
    if (It != ValueNumbers.end())
      return It->second;

    unsigned VN = NextValueNumber++;
    ValueNumbers[V] = VN;
    return VN;
  }

  // Only these compare predicates are treated as commutative here,
  // so operands may be canonicalized by sorting their value numbers.
  static bool isSupportedCommutativeCompare(const CmpInst* CI)
  {
    if (const auto* ICI = dyn_cast<ICmpInst>(CI))
      return ICI->getPredicate() == ICmpInst::ICMP_EQ ||
             ICI->getPredicate() == ICmpInst::ICMP_NE;
    if (const auto* FCI = dyn_cast<FCmpInst>(CI))
      return FCI->getPredicate() == FCmpInst::FCMP_OEQ ||
             FCI->getPredicate() == FCmpInst::FCMP_UEQ ||
             FCI->getPredicate() == FCmpInst::FCMP_ONE ||
             FCI->getPredicate() == FCmpInst::FCMP_UNE;
    return false;
  }

  // Restrict the pass to side-effect-free instructions with stable semantics.
  // Memory operations, calls, PHIs, terminators, etc. are excluded.
  static bool isCandidateInstruction(const Instruction* I)
  {
    if (I->getType()->isVoidTy())
      return false;
    if (isa<PHINode>(I) || I->isTerminator())
      return false;
    if (isa<LoadInst>(I) || isa<StoreInst>(I) || isa<AllocaInst>(I))
      return false;
    if (isa<CallBase>(I) || isa<InvokeInst>(I) || isa<LandingPadInst>(I))
      return false;

    return isa<BinaryOperator>(I) || isa<CmpInst>(I) || isa<CastInst>(I) ||
           isa<GetElementPtrInst>(I) || isa<SelectInst>(I);
  }

  // Return the value number for an expression, creating a new one
  // the first time this expression shape is seen.
  unsigned recordExpressionNumber(const ExpressionKey& Key)
  {
    auto It = ExprNumbers.find(Key);
    if (It != ExprNumbers.end())
      return It->second;

    unsigned VN = NextValueNumber++;
    ExprNumbers[Key] = VN;
    return VN;
  }

  // Extract semantic flags that affect equivalence.
  // Two instructions with the same opcode and operands are not equivalent
  // if flags such as nuw/nsw/exact/inbounds differ.
  unsigned getInstructionFlags(const Instruction* I) const
  {
    unsigned Flags = 0;

    if (const auto* OBO = dyn_cast<OverflowingBinaryOperator>(I)) {
      Flags |= OBO->hasNoUnsignedWrap() ? 1u << 0 : 0;
      Flags |= OBO->hasNoSignedWrap() ? 1u << 1 : 0;
    }

    if (const auto* PEI = dyn_cast<PossiblyExactOperator>(I))
      Flags |= PEI->isExact() ? 1u << 2 : 0;

    if (const auto* GEP = dyn_cast<GetElementPtrInst>(I))
      Flags |= GEP->isInBounds() ? 1u << 3 : 0;

    return Flags;
  }

  // Build a canonical expression key for a supported instruction.
  // Operands are converted to value numbers so equivalence is based on
  // computed values instead of raw SSA names.
  bool buildExpressionKey(Instruction* I, ExpressionKey& Key)
  {
    if (!isCandidateInstruction(I))
      return false;

    Key = ExpressionKey();
    Key.Opcode = I->getOpcode();
    Key.Ty = I->getType();
    Key.Flags = getInstructionFlags(I);
    Key.Extra = 0;

    if (const auto* BO = dyn_cast<BinaryOperator>(I)) {
      Key.Operands.push_back(getValueNumber(BO->getOperand(0)));
      Key.Operands.push_back(getValueNumber(BO->getOperand(1)));
      // Canonicalize commutative binary ops so a+b and b+a hash identically.
      if (BO->isCommutative() && Key.Operands[1] < Key.Operands[0])
        std::swap(Key.Operands[0], Key.Operands[1]);
      return true;
    }

    if (const auto* CI = dyn_cast<CmpInst>(I)) {
      Key.Extra = static_cast<unsigned>(CI->getPredicate());
      Key.Operands.push_back(getValueNumber(CI->getOperand(0)));
      Key.Operands.push_back(getValueNumber(CI->getOperand(1)));
      // Canonicalize only those predicates that remain equivalent after swap.
      if (isSupportedCommutativeCompare(CI) &&
          Key.Operands[1] < Key.Operands[0])
        std::swap(Key.Operands[0], Key.Operands[1]);
      return true;
    }

    if (const auto* Cast = dyn_cast<CastInst>(I)) {
      // Extra stores the specific cast opcode kind.
      Key.Extra = static_cast<unsigned>(Cast->getOpcode());
      Key.Operands.push_back(getValueNumber(Cast->getOperand(0)));
      return true;
    }

    if (auto* GEP = dyn_cast<GetElementPtrInst>(I)) {
      // Use source element type kind as an additional discriminator.
      Key.Extra = GEP->getSourceElementType() ?
                    GEP->getSourceElementType()->getTypeID() :
                    0;
      Key.Operands.push_back(getValueNumber(GEP->getPointerOperand()));
      for (Use &Index : GEP->indices())
        Key.Operands.push_back(getValueNumber(Index.get()));
      return true;
    }

    if (auto* SI = dyn_cast<SelectInst>(I)) {
      Key.Operands.push_back(getValueNumber(SI->getCondition()));
      Key.Operands.push_back(getValueNumber(SI->getTrueValue()));
      Key.Operands.push_back(getValueNumber(SI->getFalseValue()));
      return true;
    }

    return false;
  }

  // Process the dominator subtree rooted at Node.
  // AvailableExprs acts like a scoped environment: leaders introduced in this
  // subtree are visible to descendants, then rolled back on exit.
  void processDomSubtree(DomTreeNode* Node)
  {
    BasicBlock* BB = Node->getBlock();
    SmallVector<ScopedLeader, 16> LocalDefs;

    // PHI nodes define SSA values at block entry. We assign them value numbers,
    // but intentionally do not perform CSE/leader matching on PHIs here.
    for (Instruction& I : *BB) {
      if (!isa<PHINode>(I))
        break;
      getValueNumber(&I);
    }

    for (auto It = BB->begin(), End = BB->end(); It != End;) {
      Instruction* I = &*It++;
      if (isa<PHINode>(I))
        continue;

      ExpressionKey Key;
      if (!buildExpressionKey(I, Key)) {
        // Non-candidates still need value numbers if they define an SSA value,
        // because later candidate expressions may use them as operands.
        if (!I->getType()->isVoidTy())
          getValueNumber(I);
        continue;
      }

      // If a dominating equivalent expression already exists, this instruction
      // is redundant and can be replaced by the dominating leader.
      auto LeaderIt = AvailableExprs.find(Key);
      if (LeaderIt != AvailableExprs.end()) {
        Instruction* Leader = LeaderIt->second;
        if (Leader != I) {
          I->replaceAllUsesWith(Leader);
          ValueNumbers[I] = getValueNumber(Leader);
          I->eraseFromParent();
          Changed = true;
          ++NumEliminated;
          continue;
        }
      }

      // Otherwise this instruction becomes the new available leader for Key.
      ValueNumbers[I] = recordExpressionNumber(Key);
      auto Old = AvailableExprs.find(Key);
      LocalDefs.push_back({ Key,
                            Old == AvailableExprs.end() ? nullptr : Old->second,
                            Old != AvailableExprs.end() });
      AvailableExprs[Key] = I;
    }

    for (DomTreeNode* Child : Node->children())
      processDomSubtree(Child);

    // Restore the previous leader map when leaving this dominator subtree.
    for (auto It = LocalDefs.rbegin(), End = LocalDefs.rend(); It != End; ++It) {
      if (It->HadOldLeader)
        AvailableExprs[It->Key] = It->OldLeader;
      else
        AvailableExprs.erase(It->Key);
    }
  }
};

static bool runGVNOnFunction(Function& F, DominatorTree& DT, raw_ostream& Out)
{
  return FunctionGVN(F, DT, Out).run();
}

} // namespace

PreservedAnalyses GVN::run(Module& mod, ModuleAnalysisManager& mam)
{
  (void)mam;
  FunctionAnalysisManager fam;
  PassBuilder pb;
  pb.registerFunctionAnalyses(fam);

  bool Changed = false;
  for (Function& F : mod) {
    if (F.isDeclaration())
      continue;
    auto& DT = fam.getResult<DominatorTreeAnalysis>(F);
    Changed |= runGVNOnFunction(F, DT, mOut);
  }

  if (!Changed)
    return PreservedAnalyses::all();

  // We may have removed/replaced instructions, so not all analyses survive.
  // CFG itself is preserved because this pass does not change control flow.
  PreservedAnalyses PA;
  PA.preserveSet<CFGAnalyses>();
  return PA;
}
