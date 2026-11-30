// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cstdint>
#include <cstdio>
#include "shader_recompiler/buffer_sharp_policy.h"
struct FakeSharp { std::uint32_t stride, num_records; };
static_assert([]{
    FakeSharp b{64,128};
    Shader::BufferSharpPolicy::ClearStrideAndShiftRecords(b,3);
    return b.stride==0 && b.num_records==1024;
}());
static_assert([]{
    FakeSharp b{128,0x40000000u};
    Shader::BufferSharpPolicy::ClearStrideAndShiftRecords(b,3);
    return b.stride==0 && b.num_records==0;
}());
static_assert([]{
    FakeSharp b{7,1};
    Shader::BufferSharpPolicy::ClearStrideAndShiftRecords(b,33);
    return b.stride==0 && b.num_records==2;
}());
int main(){
    FakeSharp b{100,256};
    Shader::BufferSharpPolicy::ClearStrideAndShiftRecords(b,2);
    assert(b.stride==0 && b.num_records==1024);
    std::puts("PASS: shadPS4 #5352 The Order GCN stride/records post-op semantics");
}
