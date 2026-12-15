#include <relinker/analysis/RelativeJumpTables.hpp>
#include <codegen/x86/X64InstructionDecoder.hpp>
#include <codegen/CodegenException.hpp>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <unordered_map>

namespace Relinker {

namespace {

constexpr VirtualAddress MaxTableGapAfterFunction = 0x10000;

struct TableLoad {
    std::size_t At;
    std::size_t Target;
};

bool IsNop(std::span<const std::uint8_t> code, std::size_t at, std::size_t length) {
    auto position = at;
    const auto end = at + length;
    while (position < end && (code[position] == 0x66 || code[position] == 0x2e || code[position] == 0x3e)) ++position;
    if (position >= end) return false;
    if (code[position] == 0x90) return position + 1 == end;
    return code[position] == 0x0f && position + 1 < end && code[position + 1] == 0x1f;
}

bool OnlyPadding(std::span<const std::uint8_t> code, std::size_t from, std::size_t to, const Codegen::X64InstructionDecoder& decoder) {
    for (auto position = from; position < to;) {
        if (code[position] == 0x00 || code[position] == 0xcc || code[position] == 0x90) {
            ++position;
            continue;
        }
        try {
            const auto length = decoder.Decode(code.data() + position, to - position);
            if (length == 0 || length > to - position || !IsNop(code, position, length)) return false;
            position += length;
        } catch (const Codegen::CodegenException&) {
            return false;
        }
    }
    return true;
}

std::size_t TableEntries(std::span<const std::uint8_t> code, std::size_t table, std::size_t end, std::size_t firstTable, const std::vector<bool>& instructionStarts) {
    std::size_t entries = 0;
    while (table + (entries + 1) * 4 <= end) {
        std::int32_t relative = 0;
        std::memcpy(&relative, code.data() + table + entries * 4, sizeof(relative));
        if (relative < 0 && static_cast<std::uint64_t>(-static_cast<std::int64_t>(relative)) > table) break;
        if (relative > 0 && static_cast<std::uint64_t>(relative) > std::numeric_limits<std::int64_t>::max() - table) break;
        const auto destination = static_cast<std::int64_t>(table) + relative;
        if (destination < 0 || destination >= static_cast<std::int64_t>(firstTable) || instructionStarts[static_cast<std::size_t>(destination)] == 0) break;
        ++entries;
    }
    return entries;
}

std::size_t TablesEnd(std::span<const std::uint8_t> code, std::size_t firstTable, const std::vector<TableLoad>& loads, const std::vector<bool>& instructionStarts) {
    auto table = firstTable;
    while (table < code.size()) {
        auto end = code.size();
        for (const auto& load : loads)
            if (load.Target > table && load.Target < end) end = load.Target;
        const auto entries = TableEntries(code, table, end, firstTable, instructionStarts);
        if (entries == 0 || (table == firstTable && entries < 2)) return table == firstTable ? 0 : table;
        table += entries * 4;
        if (std::none_of(loads.begin(), loads.end(), [&](const auto& load) { return load.Target == table; })) return table;
    }
    return table;
}

struct TrailingScanWorkspace {
    std::vector<TableLoad> Loads;
    std::vector<bool> InstructionStarts;
    std::unordered_map<std::size_t, std::size_t> FirstLoadAtTarget;
};

struct EmbeddedScanState {
    bool SawIndirectJumpInFunc = false;
    std::optional<VirtualAddress> CandidateTable;
};

bool TestBit(const std::vector<std::uint64_t>& bits, const std::size_t index) {
    return (bits[index >> 6] & (std::uint64_t{1} << (index & 63))) != 0;
}

bool SetBit(std::vector<std::uint64_t>& bits, const std::size_t index) {
    auto& word = bits[index >> 6];
    const auto bit = std::uint64_t{1} << (index & 63);
    if ((word & bit) != 0) return false;
    word |= bit;
    return true;
}

bool AnyBitInRange(const std::vector<std::uint64_t>& bits, const std::size_t begin, const std::size_t end) {
    if (begin >= end) return false;
    const auto firstWord = begin >> 6;
    const auto lastWord = (end - 1) >> 6;
    if (firstWord == lastWord) {
        const auto mask = (~std::uint64_t{0} << (begin & 63)) & (~std::uint64_t{0} >> ((64 - (end & 63)) & 63));
        return (bits[firstWord] & mask) != 0;
    }
    const auto firstMask = ~std::uint64_t{0} << (begin & 63);
    if ((bits[firstWord] & firstMask) != 0) return true;
    for (std::size_t w = firstWord + 1; w < lastWord; ++w)
        if (bits[w] != 0) return true;
    const auto lastMask = ~std::uint64_t{0} >> ((64 - (end & 63)) & 63);
    return (bits[lastWord] & lastMask) != 0;
}

std::size_t FindTrailingRelativeJumpTableWithWorkspace(
    std::span<const std::uint8_t> code,
    VirtualAddress codeAddress,
    std::size_t* tableEnd,
    std::size_t unwindEnd,
    TrailingScanWorkspace& workspace,
    EmbeddedScanState* embeddedState
) {
    if (code.size() > std::numeric_limits<VirtualAddress>::max() - codeAddress) {
        throw RelinkerException("Text section range exceeds the address space");
    }
    const Codegen::X64InstructionDecoder decoder;
    workspace.Loads.clear();
    workspace.InstructionStarts.assign(code.size() + 1, false);
    workspace.FirstLoadAtTarget.clear();
    bool flowEnded = false;
    bool sawIndirectJump = false;
    std::size_t lastIndirectJump = 0;
    if (embeddedState != nullptr) {
        embeddedState->SawIndirectJumpInFunc = false;
        embeddedState->CandidateTable.reset();
    }
    for (std::size_t position = 0; position < code.size();) {
        workspace.InstructionStarts[position] = 1;
        if (flowEnded && sawIndirectJump) {
            const auto firstLoad = workspace.FirstLoadAtTarget.find(position);
            if (firstLoad != workspace.FirstLoadAtTarget.end() && firstLoad->second < lastIndirectJump) {
                if (const auto end = TablesEnd(code, position, workspace.Loads, workspace.InstructionStarts); end != 0) {
                    const auto aligned = std::min<std::size_t>(code.size(), static_cast<std::size_t>(((codeAddress + end + 15) & ~VirtualAddress{15}) - codeAddress));
                    const auto checkedTo = std::max(aligned, std::min(code.size(), unwindEnd));
                    const bool toRangeEnd = OnlyPadding(code, end, code.size(), decoder);
                    if (toRangeEnd || OnlyPadding(code, end, checkedTo, decoder)) {
                        if (tableEnd) *tableEnd = toRangeEnd ? code.size() : checkedTo;
                        return position;
                    }
                }
            }
        }
        Codegen::DecodedInstructionInfo info;
        try {
            info = decoder.DecodeInstruction(code.data() + position, code.size() - position);
        } catch (const Codegen::CodegenException&) {
            break;
        }
        if (info.Length == 0 || info.Length > code.size() - position) break;
        const auto next = position + info.Length;
        const bool inFunc = position < unwindEnd && next <= unwindEnd;
        if (info.HasRipRelativeDisp && !info.IsTwoByteOpcode && info.OpcodeOffset < info.Length && info.Length >= 4 && code[position + info.OpcodeOffset] == 0x8d) {
            std::int32_t displacement = 0;
            std::memcpy(&displacement, code.data() + next - 4, sizeof(displacement));
            if (displacement >= 0 && static_cast<std::uint64_t>(displacement) < code.size() - next) {
                const auto target = next + static_cast<std::size_t>(displacement);
                if (displacement != 0) {
                    workspace.Loads.push_back({position, target});
                    workspace.FirstLoadAtTarget.try_emplace(target, position);
                }
                if (embeddedState != nullptr && inFunc && target >= unwindEnd) {
                    const auto candidate = codeAddress + target;
                    embeddedState->CandidateTable = embeddedState->CandidateTable ? std::min(*embeddedState->CandidateTable, candidate) : candidate;
                }
            }
        }
        if (info.FlowKind == Codegen::ControlFlowKind::IndirectJump) {
            sawIndirectJump = true;
            lastIndirectJump = position;
            if (embeddedState != nullptr && inFunc)
                embeddedState->SawIndirectJumpInFunc = true;
        }
        if (!IsNop(code, position, info.Length)) {
            const bool directJumpOrCall = (info.Length == 5 && (code[position] == 0xe8 || code[position] == 0xe9)) || (info.Length == 2 && code[position] == 0xeb);
            flowEnded = directJumpOrCall || info.FlowKind == Codegen::ControlFlowKind::Return || info.FlowKind == Codegen::ControlFlowKind::IndirectJump || info.FlowKind == Codegen::ControlFlowKind::Trap;
        }
        position = next;
    }
    return code.size();
}

bool IsInvalid64BitSingleByteOpcode(std::uint8_t opcode) {
    switch (opcode) {
    case 0x06:
    case 0x07:
    case 0x0e:
    case 0x16:
    case 0x17:
    case 0x1e:
    case 0x1f:
    case 0x27:
    case 0x2f:
    case 0x37:
    case 0x3f:
    case 0x60:
    case 0x61:
    case 0x82:
    case 0x9a:
    case 0xce:
    case 0xd4:
    case 0xd5:
    case 0xd6:
    case 0xea:
        return true;
    default:
        return false;
    }
}

bool IsForbiddenSyscallInstruction(std::span<const std::uint8_t> code, std::size_t pos, const Codegen::DecodedInstructionInfo& info) {
    const auto opPos = pos + info.OpcodeOffset;
    if (opPos + 1 >= pos + info.Length || opPos + 1 >= code.size()) return false;
    const auto b0 = code[opPos];
    const auto b1 = code[opPos + 1];
    return (b0 == 0x0f && (b1 == 0x05 || b1 == 0x34 || b1 == 0x07)) || (b0 == 0xcd && b1 == 0x80);
}

bool IsValid64BitInstruction(std::span<const std::uint8_t> code, std::size_t pos, const Codegen::DecodedInstructionInfo& info, VirtualAddress baseVAddr, VirtualAddress segmentVAddr, VirtualAddress segmentEnd) {
    if (info.Length == 0 || info.Length > code.size() - pos) return false;
    if (!info.IsTwoByteOpcode && IsInvalid64BitSingleByteOpcode(info.Opcode)) return false;
    if (info.HasBranchTarget && !info.HasRipRelativeDisp) {
        const auto next = baseVAddr + pos + info.Length;
        if (info.BranchDisp < 0 && next < static_cast<std::uint64_t>(-info.BranchDisp)) return false;
        if (info.BranchDisp > 0 && std::numeric_limits<VirtualAddress>::max() - next < static_cast<std::uint64_t>(info.BranchDisp)) return false;
        const auto target = next + static_cast<VirtualAddress>(info.BranchDisp);
        if (target < segmentVAddr || target >= segmentEnd) return false;
    }
    return true;
}

bool EndsControlFlow(const Codegen::DecodedInstructionInfo& info, bool isSyscall) {
    return info.FlowKind == Codegen::ControlFlowKind::Return
        || info.FlowKind == Codegen::ControlFlowKind::UnconditionalJump
        || info.FlowKind == Codegen::ControlFlowKind::IndirectJump
        || info.FlowKind == Codegen::ControlFlowKind::Trap || isSyscall;
}

class GapAnalysis {
    enum class Trailing { Invalid, Padding, Terminator, NonTerminator };

public:
    GapAnalysis(std::span<const std::uint8_t> code, VirtualAddress baseVAddr, VirtualAddress segmentVAddr, VirtualAddress segmentEnd, const Codegen::X64InstructionDecoder& decoder)
        : code(code), padding(code.size() + 1), trailing(code.size() + 1), syscalls(code.size() + 1) {
        padding.back() = true;
        trailing.back() = Trailing::Padding;
        for (std::size_t end = code.size(); end != 0;) {
            const auto pos = --end;
            const bool bytePadding = code[pos] == 0x00 || code[pos] == 0xcc || code[pos] == 0x90;
            if (bytePadding && padding[pos + 1]) {
                padding[pos] = true;
                trailing[pos] = Trailing::Padding;
                continue;
            }
            Codegen::DecodedInstructionInfo info;
            try {
                info = decoder.DecodeInstruction(code.data() + pos, code.size() - pos);
            } catch (const Codegen::CodegenException&) {
                continue;
            }
            if (info.Length == 0 || info.Length > code.size() - pos) continue;
            const bool nop = IsNop(code, pos, info.Length);
            if (nop && padding[pos + info.Length]) {
                padding[pos] = true;
                trailing[pos] = Trailing::Padding;
                continue;
            }
            if (!IsValid64BitInstruction(code, pos, info, baseVAddr, segmentVAddr, segmentEnd)) continue;
            const auto next = pos + info.Length;
            const bool isSyscall = IsForbiddenSyscallInstruction(code, pos, info);
            syscalls[pos] = isSyscall || syscalls[next];
            if (EndsControlFlow(info, isSyscall)) {
                trailing[pos] = isSyscall || trailing[next] == Trailing::Padding ? Trailing::Terminator : Trailing::NonTerminator;
                continue;
            }
            if (trailing[next] != Trailing::Padding) {
                trailing[pos] = trailing[next];
                continue;
            }
            trailing[pos] = nop || code[pos] == 0xcc || code[pos] == 0x00 ? Trailing::Padding : Trailing::NonTerminator;
        }
    }

    bool OnlyPadding(std::size_t from) const { return padding[from]; }

    bool DecodesAsTrailingCodeBlock(std::size_t from, bool* outHasSyscall = nullptr) const {
        if (outHasSyscall != nullptr) *outHasSyscall = false;
        if (from >= code.size() || code[from] == 0x00 || code[from] == 0xcc || code[from] == 0x90) return false;
        if (outHasSyscall != nullptr) *outHasSyscall = syscalls[from];
        return trailing[from] == Trailing::Terminator;
    }

private:
    std::span<const std::uint8_t> code;
    std::vector<bool> padding;
    std::vector<Trailing> trailing;
    std::vector<bool> syscalls;
};

std::size_t FindEmbeddedDataTableEnd(std::span<const std::uint8_t> code, VirtualAddress tableVAddr, VirtualAddress segmentVAddr, VirtualAddress segmentEnd, const Codegen::X64InstructionDecoder& decoder) {
    const GapAnalysis analysis(code, tableVAddr, segmentVAddr, segmentEnd, decoder);
    std::optional<std::size_t> firstInvalidPos;
    for (std::size_t pos = 0; pos < code.size();) {
        if (analysis.OnlyPadding(pos)) break;
        Codegen::DecodedInstructionInfo info;
        try {
            info = decoder.DecodeInstruction(code.data() + pos, code.size() - pos);
        } catch (const Codegen::CodegenException&) {
            firstInvalidPos = pos;
            break;
        }
        if (!IsValid64BitInstruction(code, pos, info, tableVAddr, segmentVAddr, segmentEnd)) {
            firstInvalidPos = pos;
            break;
        }
        if (IsForbiddenSyscallInstruction(code, pos, info) || info.FlowKind != Codegen::ControlFlowKind::Sequential) return 0;
        pos += info.Length;
    }
    if (!firstInvalidPos) return 0;
    const bool duplicatedEightByteRow = code.size() >= 16 && std::memcmp(code.data(), code.data() + 8, 8) == 0;
    if (*firstInvalidPos != 0 && (!duplicatedEightByteRow || *firstInvalidPos > 4)) return 0;

    std::optional<std::size_t> firstDecodeFailure;
    for (std::size_t pos = 0; pos < code.size();) {
        if (analysis.OnlyPadding(pos)) break;
        try {
            const auto info = decoder.DecodeInstruction(code.data() + pos, code.size() - pos);
            if (info.Length == 0 || info.Length > code.size() - pos) {
                firstDecodeFailure = pos;
                break;
            }
            if (IsForbiddenSyscallInstruction(code, pos, info)) return 0;
            pos += info.Length;
        } catch (const Codegen::CodegenException&) {
            firstDecodeFailure = pos;
            break;
        }
    }
    if (!firstDecodeFailure) return 0;

    auto tableEnd = code.size();
    for (std::size_t pos = *firstDecodeFailure + 1; pos < code.size();) {
        if (code[pos] != 0xcc && code[pos] != 0x90 && code[pos] != 0x00) {
            ++pos;
            continue;
        }
        const auto padStart = pos;
        bool hasZeroPad = false;
        while (pos < code.size() && (code[pos] == 0xcc || code[pos] == 0x90 || code[pos] == 0x00)) {
            if (code[pos] == 0x00) hasZeroPad = true;
            ++pos;
        }
        if (pos < code.size() && analysis.DecodesAsTrailingCodeBlock(pos)) {
            tableEnd = hasZeroPad ? pos : padStart;
            break;
        }
    }
    for (std::size_t pos = *firstDecodeFailure + 1; pos < tableEnd; ++pos) {
        bool hasSyscall = false;
        if (analysis.DecodesAsTrailingCodeBlock(pos, &hasSyscall) && hasSyscall)
            return pos;
    }
    return tableEnd;
}

}

std::size_t FindTrailingRelativeJumpTable(std::span<const std::uint8_t> code, VirtualAddress codeAddress, std::size_t* tableEnd, std::size_t unwindEnd) {
    TrailingScanWorkspace workspace;
    return FindTrailingRelativeJumpTableWithWorkspace(code, codeAddress, tableEnd, unwindEnd, workspace, nullptr);
}

std::vector<RelativeJumpTable> FindRelativeJumpTables(std::span<const std::uint8_t> segment, VirtualAddress segmentVAddr, const std::vector<std::pair<VirtualAddress, VirtualAddress>>& functions) {
    if (segment.size() > std::numeric_limits<VirtualAddress>::max() - segmentVAddr) {
        throw RelinkerException("Text section range exceeds the address space");
    }
    std::vector<RelativeJumpTable> tables;
    if (segment.empty()) return tables;
    const auto segmentEnd = segmentVAddr + segment.size();
    const Codegen::X64InstructionDecoder decoder;
    const std::size_t bitWords = (segment.size() + 63) / 64;
    std::vector<std::uint64_t> branchTargetBits(bitWords, 0);
    std::vector<VirtualAddress> pendingTargets;
    for (const auto& [funcBegin, funcEnd] : functions) {
        if (funcBegin < segmentVAddr || funcBegin >= segmentEnd || funcEnd <= funcBegin) continue;
        const auto inspectFuncEnd = std::min(funcEnd, segmentEnd);
        const auto funcCode = segment.subspan(funcBegin - segmentVAddr, inspectFuncEnd - funcBegin);
        for (std::size_t pos = 0; pos < funcCode.size();) {
            Codegen::DecodedInstructionInfo info;
            try {
                info = decoder.DecodeInstruction(funcCode.data() + pos, funcCode.size() - pos);
            } catch (const Codegen::CodegenException&) {
                break;
            }
            if (info.Length == 0 || info.Length > funcCode.size() - pos) break;
            if (info.HasBranchTarget && !info.HasRipRelativeDisp) {
                const auto next = funcBegin + pos + info.Length;
                if ((info.BranchDisp >= 0 || next >= static_cast<std::uint64_t>(-info.BranchDisp))
                    && (info.BranchDisp <= 0 || std::numeric_limits<VirtualAddress>::max() - next >= static_cast<std::uint64_t>(info.BranchDisp))) {
                    const auto target = next + static_cast<VirtualAddress>(info.BranchDisp);
                    if (target >= segmentVAddr && target < segmentEnd) {
                        if (SetBit(branchTargetBits, static_cast<std::size_t>(target - segmentVAddr)))
                            pendingTargets.push_back(target);
                    }
                }
            }
            pos += info.Length;
        }
    }
    auto knownFunctions = functions;
    std::erase_if(knownFunctions, [](const auto& range) { return range.first >= range.second; });
    std::sort(knownFunctions.begin(), knownFunctions.end());
    std::vector<std::pair<VirtualAddress, VirtualAddress>> mergedFunctions;
    for (const auto& range : knownFunctions) {
        if (!mergedFunctions.empty() && range.first <= mergedFunctions.back().second)
            mergedFunctions.back().second = std::max(mergedFunctions.back().second, range.second);
        else
            mergedFunctions.emplace_back(range);
    }
    std::vector<std::uint64_t> exploredGapBits(bitWords, 0);
    std::vector<std::uint64_t> decodedBits(bitWords, 0);
    std::sort(pendingTargets.begin(), pendingTargets.end());
    while (!pendingTargets.empty()) {
        const auto current = pendingTargets.back();
        pendingTargets.pop_back();
        if (current < segmentVAddr || current >= segmentEnd) continue;
        const auto currentOffset = static_cast<std::size_t>(current - segmentVAddr);
        const auto after = std::upper_bound(mergedFunctions.begin(), mergedFunctions.end(), current,
            [](VirtualAddress value, const auto& range) { return value < range.first; });
        const bool inKnownFunction = after != mergedFunctions.begin() && current < std::prev(after)->second;
        if (inKnownFunction || !SetBit(exploredGapBits, currentOffset)) continue;
        auto pos = currentOffset;
        while (pos < segment.size() && !TestBit(decodedBits, pos)) {
            SetBit(decodedBits, pos);
            Codegen::DecodedInstructionInfo info;
            try {
                info = decoder.DecodeInstruction(segment.data() + pos, segment.size() - pos);
            } catch (const Codegen::CodegenException&) {
                break;
            }
            if (info.Length == 0 || info.Length > segment.size() - pos) break;
            if (info.HasBranchTarget && !info.HasRipRelativeDisp) {
                const auto next = segmentVAddr + pos + info.Length;
                if ((info.BranchDisp >= 0 || next >= static_cast<std::uint64_t>(-info.BranchDisp))
                    && (info.BranchDisp <= 0 || std::numeric_limits<VirtualAddress>::max() - next >= static_cast<std::uint64_t>(info.BranchDisp))) {
                    const auto target = next + static_cast<VirtualAddress>(info.BranchDisp);
                    if (target >= segmentVAddr && target < segmentEnd) {
                        if (SetBit(branchTargetBits, static_cast<std::size_t>(target - segmentVAddr)))
                            pendingTargets.push_back(target);
                    }
                }
            }
            if (info.FlowKind == Codegen::ControlFlowKind::Return || info.FlowKind == Codegen::ControlFlowKind::IndirectJump || info.FlowKind == Codegen::ControlFlowKind::Trap) break;
            pos += info.Length;
        }
    }
    TrailingScanWorkspace workspace;
    for (std::size_t index = 0; index < functions.size(); ++index) {
        const auto [begin, end] = functions[index];
        if (begin < segmentVAddr || begin >= segmentEnd || end <= begin) continue;
        auto inspectEnd = std::min(end, segmentEnd);
        if (index + 1 < functions.size() && functions[index + 1].first > inspectEnd && functions[index + 1].first - inspectEnd <= MaxTableGapAfterFunction)
            inspectEnd = std::min(functions[index + 1].first, segmentEnd);
        const auto code = segment.subspan(begin - segmentVAddr, inspectEnd - begin);
        if (std::memchr(code.data(), 0x8d, code.size()) == nullptr) continue;
        std::size_t tableEnd = code.size();
        EmbeddedScanState embeddedState;
        const std::size_t funcLen = std::min(end, segmentEnd) - begin;
        if (const auto tail = FindTrailingRelativeJumpTableWithWorkspace(code, begin, &tableEnd, funcLen, workspace, inspectEnd > end ? &embeddedState : nullptr); tail != 0 && tail < code.size()) {
            tables.push_back({begin, begin + tail, begin + tableEnd});
            continue;
        }
        if (inspectEnd <= end || embeddedState.SawIndirectJumpInFunc || !embeddedState.CandidateTable) continue;
        const auto tableVAddr = *embeddedState.CandidateTable;
        const auto paddingCode = segment.subspan(end - segmentVAddr, tableVAddr - end);
        if (!OnlyPadding(paddingCode, 0, paddingCode.size(), decoder)) continue;
        if (AnyBitInRange(branchTargetBits, static_cast<std::size_t>(tableVAddr - segmentVAddr), static_cast<std::size_t>(inspectEnd - segmentVAddr))) continue;
        const auto tableCode = segment.subspan(tableVAddr - segmentVAddr, inspectEnd - tableVAddr);
        const auto tableSize = FindEmbeddedDataTableEnd(tableCode, tableVAddr, segmentVAddr, segmentEnd, decoder);
        if (tableSize == 0) continue;
        tables.push_back({begin, tableVAddr, tableVAddr + tableSize});
    }
    return tables;
}

}
