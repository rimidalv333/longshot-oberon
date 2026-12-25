// (2026-12-22, TURBO7 / HE1) RX_VK_HANDLE_EVAL (on with RX_VK_TURBO=1; =0 off): what a texture's handle program answers (shader_info.h, EvaluateHandleProgram)
// without the 1.25 KB which that clears at each call, more than the rest of it takes: some 3 of them a draw, 0.4 ms of a frame of 2,200 draws
// (turbo6.log's samples). The same operations on the same words in the same order (_tools/tests/handle_eval_test.cpp, against the original).
#pragma once
#include <cstddef>
#include <cstdint>

#include "shader_recompiler/shader_info.h"

namespace handle_eval {

/// EvaluateHandleProgram(code, read_cbuf, read_storage, element).value_or(0)
template <class ReadCbuf, class ReadStorage>
inline uint32_t run(const uint32_t* pc, size_t words, ReadCbuf&& read_cbuf, ReadStorage&& read_storage, uint32_t element) {
    using Op = Shader::HandleOp;
    constexpr size_t kStack = 64, kSlots = 256;
    uint32_t stack[kStack + 1], slots[kSlots];
    uint64_t kept[kSlots / 64]{};   // (the slots that hold a value: any other is 0)
    uint32_t* top = stack;          // (the top value; stack[0], 0, is what an empty stack gives)
    stack[0] = 0;
    const uint32_t* const end = pc + words;
    const auto operand = [&]() -> uint32_t { return pc < end ? *pc++ : 0u; };
    const auto pop = [&]() -> uint32_t {
        const uint32_t v = *top;
        top -= top != stack;
        return v;
    };
    const auto push = [&](uint32_t v) {
        if (top != stack + kStack) [[likely]] *++top = v;
    };
    while (pc < end) {
        const Op op = static_cast<Op>(*pc++);
        switch (op) {
        case Op::Immediate: push(operand()); continue;
        case Op::Cbuf: {
            const uint32_t index = operand();
            push(read_cbuf(index, operand()));
            continue;
        }
        case Op::CbufDynamic: {
            const uint32_t index = operand();
            push(read_cbuf(index, pop()));
            continue;
        }
        case Op::Storage: {
            const uint32_t binding = operand();
            push(read_storage(binding, pop()));
            continue;
        }
        case Op::Neg: push(0u - pop()); continue;
        case Op::Not: push(~pop()); continue;
        case Op::LNot: push(pop() == 0 ? 1u : 0u); continue;
        case Op::Tee: {
            const uint32_t slot = operand();
            if (slot < kSlots && top != stack) slots[slot] = *top, kept[slot / 64] |= 1ull << (slot % 64);
            continue;
        }
        case Op::Load: {
            const uint32_t slot = operand();
            push(slot < kSlots && (kept[slot / 64] >> (slot % 64) & 1) ? slots[slot] : 0u);
            continue;
        }
        case Op::Index: push(element); continue;
        case Op::Select: {
            const uint32_t no = pop(), yes = pop(), condition = pop();
            push(condition != 0 ? yes : no);
            continue;
        }
        default: break;
        }
        const uint32_t b = pop(), a = pop();
        const int32_t sa = static_cast<int32_t>(a), sb = static_cast<int32_t>(b);
        uint32_t r;
        switch (op) {
        case Op::Add: r = a + b; break;
        case Op::Sub: r = a - b; break;
        case Op::Mul: r = a * b; break;
        case Op::And: r = a & b; break;
        case Op::Or: r = a | b; break;
        case Op::Xor: r = a ^ b; break;
        case Op::Shl: r = b >= 32 ? 0u : a << b; break;
        case Op::Shr: r = b >= 32 ? 0u : a >> b; break;
        case Op::Sar: r = static_cast<uint32_t>(sa >> (b >= 32 ? 31 : b)); break;
        case Op::UMin: r = a < b ? a : b; break;
        case Op::UMax: r = a > b ? a : b; break;
        case Op::SMin: r = static_cast<uint32_t>(sa < sb ? sa : sb); break;
        case Op::SMax: r = static_cast<uint32_t>(sa > sb ? sa : sb); break;
        case Op::SLt: r = sa < sb; break;
        case Op::SLe: r = sa <= sb; break;
        case Op::SGt: r = sa > sb; break;
        case Op::SGe: r = sa >= sb; break;
        case Op::ULt: r = a < b; break;
        case Op::ULe: r = a <= b; break;
        case Op::UGt: r = a > b; break;
        case Op::UGe: r = a >= b; break;
        case Op::Eq: r = a == b; break;
        case Op::Ne: r = a != b; break;
        case Op::LAnd: r = a != 0 && b != 0; break;
        case Op::LOr: r = a != 0 || b != 0; break;
        case Op::LXor: r = (a != 0) != (b != 0); break;
        default: return 0;   // (malformed)
        }
        push(r);
    }
    return top == stack + 1 ? *top : 0u;
}

}   // namespace handle_eval
