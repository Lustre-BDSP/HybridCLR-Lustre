// Part of Lustre's changes to HybridCLR. Licensed under the MIT license in the repository root.

#include "CopyRemover.h"

#include <cstdlib>

#include "../interpreter/Instruction.h"

using namespace hybridclr::interpreter;

namespace hybridclr
{
namespace transform
{

enum LaneOperandKind : uint8_t
{
    LaneUnknown,
    LaneValue,  // reads slots, writes one
    LaneStore,  // reads slots, writes memory
    LaneBranch, // reads slots, may leave the block
};

struct LaneOperands
{
    uint8_t reads[3];
    uint8_t write;
    uint8_t kind;
};

static const LaneOperands* GetOperandTable()
{
    static LaneOperands s_table[1024];
    static bool s_ready = [] {
#define X(op, r0, r1, r2, w, kind) s_table[(int)HiOpcodeEnum::op] = {{r0, r1, r2}, w, kind};
#include "../interpreter/Interpreter_Operands.inc"
#undef X
        return true;
    }();
    (void)s_ready;
    return s_table;
}

// A copy that has not been made (yet): slot `to` is to hold what `from` holds.
struct PendingCopy
{
    uint16_t to;
    uint16_t from;
    IRCommon* ir;
};

static uint16_t& Slot(IRCommon* ir, uint8_t offset)
{
    return *(uint16_t*)((uint8_t*)&ir->type + offset);
}

class BlockCopyRemover
{
  public:
    BlockCopyRemover(IRBasicBlock* block, bool addressTaken) : _block(block), _addressTaken(addressTaken), _table(GetOperandTable())
    {
    }

    void Run()
    {
        std::vector<IRCommon*>& insts = _block->insts;
        const std::vector<std::pair<uint32_t, int32_t>>& limits = _block->stackLimits;
        _out.reserve(insts.size());
        size_t limitIdx = 0;
        for (uint32_t i = 0; i < (uint32_t)insts.size(); i++)
        {
            // stack slots given back before this instruction hold nothing anymore
            for (; limitIdx < limits.size() && limits[limitIdx].first <= i; limitIdx++)
            {
                DropDead(limits[limitIdx].second);
            }
            // the first limit after this instruction: whether what it reads is given back with it
            int32_t limitAfter = limitIdx < limits.size() && limits[limitIdx].first == i + 1 ? limits[limitIdx].second : INT32_MAX;
            Add(insts[i], limitAfter);
        }
        for (; limitIdx < limits.size(); limitIdx++)
        {
            DropDead(limits[limitIdx].second);
        }
        MakeAll();
        insts.swap(_out);
        _block->stackLimits.clear();
    }

  private:
    void Add(IRCommon* ir, int32_t limitAfter)
    {
        const LaneOperands& ops = _table[(int)ir->type];
        if (ir->type == HiOpcodeEnum::LdlocVarVar)
        {
            AddCopy(ir, limitAfter);
            return;
        }
        if (ops.kind == LaneUnknown)
        {
            MakeAll();
            _out.push_back(ir);
            return;
        }
        for (uint8_t offset : ops.reads)
        {
            if (offset)
            {
                uint16_t& slot = Slot(ir, offset);
                slot = Resolve(slot);
            }
        }
        // a branch: what is left on the stack goes into the next block; a store: it may change a variable whose address was taken
        if (ops.kind == LaneBranch || (ops.kind == LaneStore && _addressTaken))
        {
            DropDead(limitAfter);
            MakeAll();
        }
        if (ops.write)
        {
            BeforeWrite(Slot(ir, ops.write));
        }
        _out.push_back(ir);
    }

    void AddCopy(IRCommon* ir, int32_t limitAfter)
    {
        IRLdlocVarVar* copy = (IRLdlocVarVar*)ir;
        uint16_t to = copy->dst;
        uint16_t from = copy->src;
        if (to == from)
        {
            return;
        }
        uint16_t real = Resolve(from);
        if (limitAfter == (int32_t)to + 1 && (int32_t)from < limitAfter)
        {
            // a variable (or a stack slot that stays) loaded onto the top of the stack: made only when something needs it there
            BeforeWrite(to);
            _pending.push_back({to, real, ir});
            return;
        }
        // a store into a variable is never put off: an exception handler may read the variable
        if ((int32_t)from >= limitAfter && real == from && !_out.empty())
        {
            IRCommon* last = _out.back();
            const LaneOperands& ops = _table[(int)last->type];
            if (ops.kind == LaneValue && last->type != HiOpcodeEnum::LdlocVarVar && Slot(last, ops.write) == from && !Reads(from))
            {
                // copies still to be made from the old value of the variable come before the instruction that now writes it
                _out.pop_back();
                BeforeWrite(to);
                Slot(last, ops.write) = to;
                _out.push_back(last);
                return;
            }
        }
        if (real == to)
        {
            return; // (the variable holds it already)
        }
        BeforeWrite(to);
        copy->src = real;
        _out.push_back(ir);
    }

    // `slot` gets a new value: copies of its old one have to be made first, and a copy meant for it is not needed
    void BeforeWrite(uint16_t slot)
    {
        for (size_t i = 0; i < _pending.size();)
        {
            if (_pending[i].from == slot && _pending[i].to != slot)
            {
                Make(_pending[i]);
                _pending.erase(_pending.begin() + i);
            }
            else if (_pending[i].to == slot)
            {
                _pending.erase(_pending.begin() + i);
            }
            else
            {
                i++;
            }
        }
    }

    bool Reads(uint16_t slot) const
    {
        for (const PendingCopy& p : _pending)
        {
            if (p.from == slot)
            {
                return true;
            }
        }
        return false;
    }

    uint16_t Resolve(uint16_t slot) const
    {
        for (const PendingCopy& p : _pending)
        {
            if (p.to == slot)
            {
                return p.from;
            }
        }
        return slot;
    }

    void Make(const PendingCopy& p)
    {
        IRLdlocVarVar* copy = (IRLdlocVarVar*)p.ir;
        copy->dst = p.to;
        copy->src = p.from;
        _out.push_back(p.ir);
    }

    void MakeAll()
    {
        // (in order: no copy's source is another pending copy's target, see BeforeWrite and Resolve)
        for (const PendingCopy& p : _pending)
        {
            Make(p);
        }
        _pending.clear();
    }

    void DropDead(int32_t limit)
    {
        if (limit == INT32_MAX)
        {
            return;
        }
        for (size_t i = 0; i < _pending.size();)
        {
            if ((int32_t)_pending[i].to >= limit)
            {
                _pending.erase(_pending.begin() + i);
            }
            else
            {
                i++;
            }
        }
    }

    IRBasicBlock* _block;
    bool _addressTaken;
    const LaneOperands* _table;
    std::vector<IRCommon*> _out;
    std::vector<PendingCopy> _pending;
};

void RemoveCopies(std::vector<IRBasicBlock*>& blocks)
{
    static const bool s_off = std::getenv("HYBRIDCLR_KEEP_COPIES") != nullptr; // (to tell a fault of this pass from others)
    if (s_off)
    {
        return;
    }
    bool addressTaken = false;
    for (IRBasicBlock* block : blocks)
    {
        for (IRCommon* ir : block->insts)
        {
            addressTaken |= ir->type == HiOpcodeEnum::LdlocVarAddress;
        }
    }
    for (IRBasicBlock* block : blocks)
    {
        BlockCopyRemover(block, addressTaken).Run();
    }
}
} // namespace transform
} // namespace hybridclr
