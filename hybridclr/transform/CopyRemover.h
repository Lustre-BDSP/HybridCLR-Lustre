// Part of Lustre's changes to HybridCLR. Licensed under the MIT license in the repository root.

#pragma once

#include "TransformContext.h"

namespace hybridclr
{
namespace transform
{
// IL works on a stack, so the transformer copies every local variable to a stack slot before its use and every result from one after it.
// Within a basic block this lets instructions read the variable itself, and write their result straight into it, and drops the copy.
void RemoveCopies(std::vector<IRBasicBlock*>& blocks);
} // namespace transform
} // namespace hybridclr
