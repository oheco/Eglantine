// SPDX-FileCopyrightText: Copyright 2026 Eglantine Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

#include <spirv/unified1/spirv.hpp11>

#include "video_core/renderer_vulkan/nvn/nvn_discard_store.h"

namespace Vulkan::Nvn {
namespace {
namespace VC = VideoCommon::Nvn;
using spv::Op;

constexpr u32 Word(auto value) {
    return static_cast<u32>(value);
}

enum class Kind {
    Unknown,
    OutputType,
    InputUintType,
    Output,
    Instance,
    Base,
    Binding,
    Driver,
    ReadBuffer,
    WriteBuffer,
    UniformWord,
    SourceWord,
    DestinationWord,
    Literal,
    Affine,
    InstanceWord,
    Copy,
};

struct Fact {
    Kind kind{};
    u32 value{};

    bool Fixed() const {
        return kind == Kind::Literal || (kind == Kind::Affine && value == 0);
    }

    u32 InstanceStride() const {
        return kind == Kind::Affine ? value : 0;
    }
};

Fact Arithmetic(Op op, Fact a, Fact b) {
    if ((!a.Fixed() && a.kind != Kind::Affine) || (!b.Fixed() && b.kind != Kind::Affine)) {
        return {};
    }
    const u32 x = a.InstanceStride();
    const u32 y = b.InstanceStride();
    if (op == Op::OpIAdd) {
        return {Kind::Affine, x + y};
    }
    if (op == Op::OpISub) {
        return {Kind::Affine, x - y};
    }
    if (op == Op::OpIMul && b.kind == Kind::Literal) {
        return {Kind::Affine, x * b.value};
    }
    if (op == Op::OpShiftRightLogical && x == sizeof(u32) && b.kind == Kind::Literal &&
        b.value == 2) {
        return {Kind::InstanceWord};
    }
    return a.Fixed() && b.Fixed() ? Fact{Kind::Affine} : Fact{};
}

Fact Buffer(const VC::DescriptorLayout& layout, u32 index, spv::StorageClass storage) {
    for (const auto& binding : layout.bindings) {
        if (binding.binding != index) {
            continue;
        }
        if (storage == spv::StorageClass::Uniform &&
            binding.role == VC::DescriptorRole::DriverTable) {
            return {Kind::Driver};
        }
        if (storage == spv::StorageClass::StorageBuffer &&
            binding.kind == VC::DescriptorKind::StorageBuffer) {
            return {binding.is_written ? Kind::WriteBuffer : Kind::ReadBuffer};
        }
    }
    return {};
}

}

std::optional<DiscardStore> TranslateDiscardStore(std::span<const u32> vertex,
                                                  const VC::DescriptorLayout& descriptors) {
    if (vertex.size() < 5 || vertex.size() > 4096 || vertex[0] != spv::MagicNumber ||
        vertex[1] < 0x00010400 || vertex[1] > 0x00010600 || vertex[3] == 0 || vertex[3] > 1024 ||
        !descriptors.AllSupported() || descriptors.requires_guest_warp ||
        descriptors.uses_raw_global_memory || descriptors.uses_bindless_table ||
        descriptors.UsesPushConstants()) {
        return std::nullopt;
    }
    for (const auto& binding : descriptors.bindings) {
        if (binding.count != 1 || binding.is_atomic_target || binding.is_raw_global_table ||
            (binding.role != VC::DescriptorRole::DriverTable &&
             binding.role != VC::DescriptorRole::StorageBuffer)) {
            return std::nullopt;
        }
    }
    DiscardStore result;
    auto& code = result.fragment;
    code.reserve(vertex.size() + 9);
    code.assign(vertex.begin(), vertex.begin() + 5);
    std::vector<Fact> facts(vertex[3]);
    u32 entry = 0;
    u32 uint_type = 0;
    u32 next_label = 0;
    bool main = false;
    bool stored = false;
    bool returned = false;
    bool ended = false;
    for (size_t pos = 5; pos < vertex.size();) {
        const u32 count = vertex[pos] >> 16;
        if (!count || count > vertex.size() - pos || ended) {
            return std::nullopt;
        }
        const auto inst = vertex.subspan(pos, count);
        pos += count;
        const auto op = static_cast<Op>(inst[0] & 0xFFFFu);
        if ((next_label && op != Op::OpLabel) || (returned && op != Op::OpFunctionEnd)) {
            return std::nullopt;
        }
        const size_t start = code.size();
        code.insert(code.end(), inst.begin(), inst.end());
        const auto id = [&](size_t i) { return i < count && inst[i] > 0 && inst[i] < facts.size(); };
        switch (op) {
        case Op::OpEntryPoint:
            if (entry || count < 5 || !id(2) || inst[1] != Word(spv::ExecutionModel::Vertex) ||
                inst[3] != 0x6E69616Du || inst[4] != 0) {
                return std::nullopt;
            }
            entry = inst[2];
            code[start + 1] = Word(spv::ExecutionModel::Fragment);
            code.insert(code.end(), {(3u << 16) | Word(Op::OpExecutionMode), entry,
                                     Word(spv::ExecutionMode::OriginUpperLeft)});
            break;
        case Op::OpExecutionMode:
            if (count != 4 || inst[1] != entry ||
                inst[2] != Word(spv::ExecutionMode::SignedZeroInfNanPreserve)) {
                return std::nullopt;
            }
            break;
        case Op::OpDecorate: {
            if (count < 3 || !id(1)) {
                return std::nullopt;
            }
            auto& target = facts[inst[1]];
            const auto decoration = static_cast<spv::Decoration>(inst[2]);
            if (decoration == spv::Decoration::Block || decoration == spv::Decoration::ArrayStride ||
                (decoration == spv::Decoration::DescriptorSet && count == 4 && inst[3] == 0)) {
                break;
            }
            if (count != 4) {
                return std::nullopt;
            }
            if (decoration == spv::Decoration::Binding) {
                target = {Kind::Binding, inst[3]};
                break;
            }
            if (decoration != spv::Decoration::BuiltIn) {
                return std::nullopt;
            }
            const auto builtin = static_cast<spv::BuiltIn>(inst[3]);
            if (builtin == spv::BuiltIn::Position || builtin == spv::BuiltIn::PointSize) {
                target = {Kind::Output};
                code.resize(start);
            } else if (builtin == spv::BuiltIn::InstanceIndex ||
                       builtin == spv::BuiltIn::BaseInstance) {
                const bool base = builtin == spv::BuiltIn::BaseInstance;
                target = {base ? Kind::Base : Kind::Instance};
                code[start + 2] = Word(spv::Decoration::Location);
                code[start + 3] = base ? 1u : 0u;
                code.insert(code.end(), {(3u << 16) | Word(Op::OpDecorate), inst[1],
                                         Word(spv::Decoration::Flat)});
            } else {
                return std::nullopt;
            }
            break;
        }
        case Op::OpMemberDecorate:
            if (count != 5 || inst[2] != 0 || inst[3] != Word(spv::Decoration::Offset) ||
                inst[4] != 0) {
                return std::nullopt;
            }
            break;
        case Op::OpTypeInt:
            if (count != 4 || inst[2] != 32) {
                return std::nullopt;
            }
            if (!inst[3]) {
                uint_type = inst[1];
            }
            break;
        case Op::OpTypePointer:
            if (count != 4 || !id(1)) {
                return std::nullopt;
            }
            if (inst[2] == Word(spv::StorageClass::Output)) {
                facts[inst[1]] = {Kind::OutputType, static_cast<u32>(start + 2)};
            } else if (inst[2] == Word(spv::StorageClass::Input) && inst[3] == uint_type) {
                facts[inst[1]] = {Kind::InputUintType};
            }
            break;
        case Op::OpVariable: {
            if (count != 4 || !id(1) || !id(2)) {
                return std::nullopt;
            }
            const Fact pointer = facts[inst[1]];
            auto& variable = facts[inst[2]];
            const auto storage = static_cast<spv::StorageClass>(inst[3]);
            if (storage == spv::StorageClass::Output && variable.kind == Kind::Output &&
                pointer.kind == Kind::OutputType) {
                code[pointer.value] = Word(spv::StorageClass::Private);
                code[start + 3] = Word(spv::StorageClass::Private);
            } else if (variable.kind == Kind::Binding) {
                variable = Buffer(descriptors, variable.value, storage);
                if (variable.kind == Kind::Unknown) {
                    return std::nullopt;
                }
            } else if (storage != spv::StorageClass::Input || pointer.kind != Kind::InputUintType ||
                       (variable.kind != Kind::Instance && variable.kind != Kind::Base)) {
                return std::nullopt;
            }
            break;
        }
        case Op::OpConstant:
            if (count != 4 || !id(2)) {
                return std::nullopt;
            }
            if (inst[1] == uint_type) {
                facts[inst[2]] = {Kind::Literal, inst[3]};
            }
            break;
        case Op::OpFunction:
            if (count != 5 || main || !entry || inst[2] != entry) {
                return std::nullopt;
            }
            main = true;
            break;
        case Op::OpBranch:
            if (count != 2 || !id(1)) {
                return std::nullopt;
            }
            next_label = inst[1];
            break;
        case Op::OpLabel:
            if (count != 2 || (next_label && inst[1] != next_label)) {
                return std::nullopt;
            }
            next_label = 0;
            break;
        case Op::OpAccessChain: {
            if (count != 6 || !id(2) || !id(3) || !id(4) || !id(5) ||
                facts[inst[4]].kind != Kind::Literal || facts[inst[4]].value != 0) {
                return std::nullopt;
            }
            const Kind base = facts[inst[3]].kind;
            const Fact index = facts[inst[5]];
            if (base == Kind::Driver && index.kind == Kind::Literal) {
                facts[inst[2]] = {Kind::UniformWord};
            } else if (base == Kind::ReadBuffer && index.Fixed()) {
                facts[inst[2]] = {Kind::SourceWord};
            } else if (base == Kind::WriteBuffer &&
                       (index.Fixed() || index.kind == Kind::InstanceWord)) {
                facts[inst[2]] = {Kind::DestinationWord, index.kind == Kind::InstanceWord ? 1u : 0u};
            } else {
                return std::nullopt;
            }
            break;
        }
        case Op::OpLoad:
            if (count != 4 || !id(2) || !id(3)) {
                return std::nullopt;
            }
            if (facts[inst[3]].kind == Kind::Output) {
                break;
            }
            if (inst[1] != uint_type || stored) {
                return std::nullopt;
            }
            switch (facts[inst[3]].kind) {
            case Kind::UniformWord:
            case Kind::Base:
                facts[inst[2]] = {Kind::Affine};
                break;
            case Kind::Instance:
                facts[inst[2]] = {Kind::Affine, 1};
                break;
            case Kind::SourceWord:
                facts[inst[2]] = {Kind::Copy};
                break;
            default:
                return std::nullopt;
            }
            break;
        case Op::OpIAdd:
        case Op::OpISub:
        case Op::OpIMul:
        case Op::OpBitwiseAnd:
        case Op::OpShiftRightLogical:
            if (count != 5 || inst[1] != uint_type || !id(2) || !id(3) || !id(4)) {
                return std::nullopt;
            }
            facts[inst[2]] = Arithmetic(op, facts[inst[3]], facts[inst[4]]);
            break;
        case Op::OpStore: {
            if (count != 3 || !id(1) || !id(2)) {
                return std::nullopt;
            }
            const Fact pointer = facts[inst[1]];
            if (pointer.kind == Kind::Output) {
                break;
            }
            if (pointer.kind != Kind::DestinationWord || stored || !main) {
                return std::nullopt;
            }
            const Fact data = facts[inst[2]];
            result.per_instance = pointer.value != 0;
            if (result.per_instance ? (data.kind != Kind::Affine && data.kind != Kind::Literal)
                                    : (!data.Fixed() && data.kind != Kind::Copy)) {
                return std::nullopt;
            }
            stored = true;
            break;
        }
        case Op::OpReturn:
            if (count != 1 || !stored) {
                return std::nullopt;
            }
            code[start] = (1u << 16) | Word(Op::OpKill);
            returned = true;
            break;
        case Op::OpFunctionEnd:
            if (!returned || count != 1) {
                return std::nullopt;
            }
            ended = true;
            break;
        case Op::OpCapability:
        case Op::OpMemoryModel:
        case Op::OpExtension:
        case Op::OpName:
        case Op::OpMemberName:
        case Op::OpTypeVoid:
        case Op::OpTypeBool:
        case Op::OpTypeFloat:
        case Op::OpTypeVector:
        case Op::OpTypeArray:
        case Op::OpTypeRuntimeArray:
        case Op::OpTypeStruct:
        case Op::OpTypeFunction:
        case Op::OpConstantTrue:
        case Op::OpConstantFalse:
        case Op::OpConstantComposite:
        case Op::OpCompositeExtract:
        case Op::OpCompositeInsert:
        case Op::OpFAdd:
        case Op::OpFMul:
            break;
        default:
            return std::nullopt;
        }
    }
    if (!ended) {
        return std::nullopt;
    }
    return result;
}

}
