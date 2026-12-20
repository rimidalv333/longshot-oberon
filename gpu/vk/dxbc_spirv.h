// (2026-12-20, LSG6) Direct3D 11 compute shaders (shader model 5.0 bytecode in a DXBC container) as SPIR-V, for Lossless
// Scaling's shaders in the player's own Lossless.dll: version 3.3 of Lossless Scaling (LSFG 4) carries its shaders as Direct3D
// bytecode only, where 3.1 carried SPIR-V beside it. Written for this renderer: the instructions, operands and declarations
// those shaders use (compute only; no loops, structured buffers or doubles), each checked; anything else is refused with why.
//
// Minimum precision (min16float) is kept as real 16-bit floats, as the DLL's own half float SPIR-V does: an operation is made
// at 16 bits where all its non-literal float inputs are 16-bit, and a 16-bit result is rounded to 16 bits before it is kept.
// Registers hold 32-bit words; the driver's compiler folds the conversions between the two away (f2f16(f2f32(x)) is x).
//
// Bindings, all in set 0: constant buffer n at n, sampler n at 100 + n, texture n at 200 + n, UAV n at 300 + n. A
// constant buffer is a block of uvec4; a texture's sampled type is float, an UAV is written as float without a format.
// GPL-3.0-or-later.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace dxbc_spirv {

struct Options {
    bool half = true;   // false: min16float made at 32 bits
};

struct Info {
    uint32_t local[3] = {1, 1, 1};   // the thread group's size
    uint32_t instructions = 0;       // translated (not counting declarations)
    bool uses_half = false;
    std::vector<uint32_t> constants, samplers, textures, uavs;   // (the registers declared, in order)
};

/// The SPIR-V of a compute shader; false: refused, `why` says what was not understood
bool translate(const uint8_t* data, size_t size, std::vector<uint32_t>& spirv, std::string& why, const Options& options = {},
               Info* info = nullptr);

} // namespace dxbc_spirv
