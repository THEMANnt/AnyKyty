#include <codegen/x86/X64InstructionDecoder.hpp>
#include <codegen/x86/X64OpcodeConstants.hpp>
#include <codegen/CodegenException.hpp>
#include <array>
#include <cstring>

namespace Codegen {

using namespace X64OpcodeConstants;

namespace {

constexpr std::size_t kMaxInstructionLength = 15;

enum PrefixKind : std::uint8_t {
    PrefixNone = 0,
    PrefixRex = 1,
    PrefixRepneKind = 2,
    PrefixOperandSizeKind = 3,
    PrefixAddressSizeKind = 4,
    PrefixRepKind = 5,
    PrefixFsGsKind = 6,
    PrefixOtherKind = 7,
};

constexpr std::array<std::uint8_t, 256> MakePrefixTable() {
    std::array<std::uint8_t, 256> table{};
    for (std::uint16_t b = RexMin; b <= RexMax; ++b)
        table[b] = PrefixRex;
    table[PrefixRepne] = PrefixRepneKind;
    table[PrefixOperandSize] = PrefixOperandSizeKind;
    table[PrefixAddressSize] = PrefixAddressSizeKind;
    table[PrefixRep] = PrefixRepKind;
    table[PrefixSegFs] = PrefixFsGsKind;
    table[PrefixSegGs] = PrefixFsGsKind;
    table[PrefixLock] = PrefixOtherKind;
    table[PrefixSegCs] = PrefixOtherKind;
    table[PrefixSegSs] = PrefixOtherKind;
    table[PrefixSegDs] = PrefixOtherKind;
    table[PrefixSegEs] = PrefixOtherKind;
    return table;
}

enum ImmKind : std::uint8_t {
    ImmKindNone = 0,
    ImmKind8 = 1,
    ImmKind16 = 2,
    ImmKindEnter = 3,
    ImmKindOp = 4,
    ImmKindMovReg = 5,
    ImmKindMoffs = 6,
    ImmKindSse4a78 = 7,
};

constexpr std::uint8_t kAttrModRm = 0x10;
constexpr std::uint8_t kAttrRegOnlyModRm = 0x20;
constexpr std::uint8_t kAttrSse4a79 = 0x40;
constexpr std::uint8_t kAttrImmMask = 0x0F;

constexpr std::array<std::uint8_t, 256> MakeOneByteTable() {
    std::array<std::uint8_t, 256> t{};
    auto setRange = [&](std::uint8_t lo, std::uint8_t hi, std::uint8_t v) {
        for (std::uint16_t b = lo; b <= hi; ++b)
            t[b] |= v;
    };
    setRange(OneByteModRmRangeAMin, OneByteModRmRangeAMax, kAttrModRm);
    setRange(OneByteModRmRangeBMin, OneByteModRmRangeBMax, kAttrModRm);
    setRange(OneByteModRmRangeCMin, OneByteModRmRangeCMax, kAttrModRm);
    setRange(OneByteModRmRangeDMin, OneByteModRmRangeDMax, kAttrModRm);
    setRange(OneByteModRmRangeEMin, OneByteModRmRangeEMax, kAttrModRm);
    setRange(OneByteModRmRangeFMin, OneByteModRmRangeFMax, kAttrModRm);
    setRange(OneByteModRmRangeGMin, OneByteModRmRangeGMax, kAttrModRm);
    setRange(OneByteModRmRangeHMin, OneByteModRmRangeHMax, kAttrModRm);
    t[OneByteArpl] |= kAttrModRm;
    t[OneByteMovsxd] |= kAttrModRm;
    setRange(OneByteModRmRangeIMin, OneByteModRmRangeIMax, kAttrModRm);
    t[OneByteGrp2Rm8Imm8] |= kAttrModRm;
    t[OneByteGrp2RmImm8] |= kAttrModRm;
    t[OneByteMovImm8] |= kAttrModRm;
    t[OneByteMovImm32] |= kAttrModRm;
    t[OneByteImm32AluCmp] |= kAttrModRm;
    t[OneByteImm8Grp1] |= kAttrModRm;
    t[OneByteImm8AluCmp] |= kAttrModRm;
    t[OneByteImulRm32Imm32] |= kAttrModRm;
    t[OneByteImulRm32Imm8] |= kAttrModRm;
    t[OneByteShiftRm8By1] |= kAttrModRm;
    t[OneByteShiftRmBy1] |= kAttrModRm;
    t[OneByteShiftRm8ByCl] |= kAttrModRm;
    t[OneByteShiftRmByCl] |= kAttrModRm;
    t[OneByteTestGrp3Rm8] |= kAttrModRm;
    t[OneByteTestGrp3Rm] |= kAttrModRm;
    t[OneByteIncDecRm8] |= kAttrModRm;
    t[OneByteGrp5Rm] |= kAttrModRm;
    setRange(OneByteX87Min, OneByteX87Max, kAttrModRm);

    t[OneByteImm8AluOrGrp3] |= ImmKind8;
    t[OneByteImm8AluCmp] |= ImmKind8;
    t[OneByteImm8AddAl] |= ImmKind8;
    t[OneByteImm8OrAl] |= ImmKind8;
    t[OneByteImm8AdcAl] |= ImmKind8;
    t[OneByteImm8SbbAl] |= ImmKind8;
    t[OneByteImm8AndAl] |= ImmKind8;
    t[OneByteImm8SubAl] |= ImmKind8;
    t[OneByteImm8XorAl] |= ImmKind8;
    t[OneByteImm8CmpAl] |= ImmKind8;
    t[OneByteGrp2Rm8Imm8] |= ImmKind8;
    t[OneByteGrp2RmImm8] |= ImmKind8;
    setRange(OneByteMovImm8RegMin, OneByteMovImm8RegMax, ImmKind8);
    t[OneBytePushImm8] |= ImmKind8;
    t[OneByteTestAlImm8] |= ImmKind8;
    t[OneByteImm8Grp1] |= ImmKind8;
    t[OneByteImulRm32Imm8] |= ImmKind8;
    setRange(OneByteJccRel8Min, OneByteJccRel8Max, ImmKind8);
    t[OneByteJmpRel8] |= ImmKind8;
    t[OneByteJrcxz] |= ImmKind8;
    setRange(OneByteLoop, OneByteLoopMax, ImmKind8);
    setRange(OneByteInOutImm8Min, OneByteInOutImm8Max, ImmKind8);
    t[OneByteInt] |= ImmKind8;

    t[OneByteImm32AluCmp] |= ImmKindOp;
    t[OneByteMovImm32] |= ImmKindOp;
    t[OneByteImulRm32Imm32] |= ImmKindOp;
    t[OneByteImm32AddEax] |= ImmKindOp;
    t[OneByteImm32OrEax] |= ImmKindOp;
    t[OneByteImm32AdcEax] |= ImmKindOp;
    t[OneByteImm32SbbEax] |= ImmKindOp;
    t[OneByteImm32AndEax] |= ImmKindOp;
    t[OneByteImm32SubEax] |= ImmKindOp;
    t[OneByteImm32XorEax] |= ImmKindOp;
    t[OneByteImm32CmpEax] |= ImmKindOp;
    t[OneBytePushImm32] |= ImmKindOp;
    t[OneByteTestEaxImm32] |= ImmKindOp;
    t[OneByteCallRel32] |= ImmKindOp;
    t[OneByteJmpRel32] |= ImmKindOp;

    setRange(OneByteMovImm32RegMin, OneByteMovImm32RegMax, ImmKindMovReg);
    t[OneByteRetImm16] |= ImmKind16;
    t[OneByteRetFarImm16] |= ImmKind16;
    t[OneByteEnter] |= ImmKindEnter;
    setRange(OneByteMovMoffsMin, OneByteMovMoffsMax, ImmKindMoffs);
    return t;
}

constexpr std::array<std::uint8_t, 256> MakeTwoByteTable() {
    std::array<std::uint8_t, 256> t{};
    auto setRange = [&](std::uint8_t lo, std::uint8_t hi, std::uint8_t v) {
        for (std::uint16_t b = lo; b <= hi; ++b)
            t[b] |= v;
    };
    t[TwoByteExtrqInsertqImm8Imm8] = kAttrModRm | ImmKindSse4a78;
    t[TwoByteExtrqInsertqModRm] = kAttrModRm | kAttrSse4a79;
    setRange(TwoByteJccRel32Min, TwoByteJccRel32Max, ImmKindOp);
    t[TwoByteMovImm8ModRm] = kAttrModRm | ImmKind8;
    t[TwoByte3DNow] = kAttrModRm | ImmKind8;
    setRange(TwoByteShiftImm8Min, TwoByteShiftImm8Max, kAttrModRm | ImmKind8);
    t[TwoByteShldImm8] = kAttrModRm | ImmKind8;
    t[TwoByteShrdImm8] = kAttrModRm | ImmKind8;
    t[TwoByteShufpsImm8] = kAttrModRm | ImmKind8;
    t[TwoByteShufpdImm8] = kAttrModRm | ImmKind8;
    t[TwoBytePextrw] = kAttrModRm | ImmKind8;
    t[TwoBytePinsrw] = kAttrModRm | ImmKind8;

    t[TwoByteShldCl] |= kAttrModRm;
    t[TwoByteShrdCl] |= kAttrModRm;
    t[TwoBytePopcnt] |= kAttrModRm;
    t[TwoByteUd1] |= kAttrModRm;
    t[TwoByteUd0] |= kAttrModRm;
    t[TwoByteBtc] |= kAttrModRm;
    t[TwoBytePrefetchw] |= kAttrModRm;
    t[TwoByteXaddRm8] |= kAttrModRm;
    t[TwoByteMovnti] |= kAttrModRm;
    t[TwoByteGrp6] |= kAttrModRm;
    t[TwoByteLar] |= kAttrModRm;
    t[TwoByteLsl] |= kAttrModRm;
    setRange(TwoByteMovCrDrMin, TwoByteMovCrDrMax, kAttrModRm | kAttrRegOnlyModRm);
    setRange(TwoByteCmovRangeMin, TwoByteCmovRangeMax, kAttrModRm);
    setRange(TwoByteModRmRangeAMin, TwoByteModRmRangeAMax, kAttrModRm);
    t[TwoByteBts] |= kAttrModRm;
    setRange(TwoByteModRmRangeBMin, TwoByteModRmRangeBMax, kAttrModRm);
    setRange(TwoByteModRmRangeCMin, TwoByteModRmRangeCMax, kAttrModRm);
    setRange(TwoByteModRmRangeDMin, TwoByteModRmRangeDMax, kAttrModRm);
    setRange(TwoByteModRmRangeEMin, TwoByteModRmRangeEMax, kAttrModRm);
    setRange(TwoByteModRmRangeGMin, TwoByteModRmRangeGMax, kAttrModRm);
    t[TwoByteEmms] &= static_cast<std::uint8_t>(~kAttrModRm);
    setRange(TwoByteModRmRangeHMin, TwoByteModRmRangeHMax, kAttrModRm);
    setRange(TwoByteModRmRangeIMin, TwoByteModRmRangeIMax, kAttrModRm);
    setRange(TwoBytePrefetchGrpMin, TwoBytePrefetchGrpMax, kAttrModRm);
    setRange(TwoByteSetccMin, TwoByteSetccMax, kAttrModRm);
    t[TwoByteImulRmModRm] |= kAttrModRm;
    t[TwoByteGrp7] |= kAttrModRm;
    t[TwoByteGrp15] |= kAttrModRm;
    t[TwoByteXadd] |= kAttrModRm;
    t[TwoByteGrp9] |= kAttrModRm;
    t[TwoByteNopModRm] |= kAttrModRm;
    t[TwoByteEndbr] |= kAttrModRm;
    return t;
}

inline constexpr auto kPrefixTable = MakePrefixTable();
inline constexpr auto kOneByteTable = MakeOneByteTable();
inline constexpr auto kTwoByteTable = MakeTwoByteTable();

enum FastKind : std::uint8_t {
    FastNone = 0,
    FastPlain1 = 1,
    FastRet = 2,
    FastRel8 = 3,
    FastRel32 = 4,
    FastMovRegImm = 5,
    FastModRm0 = 6,
    FastModRmLea = 7,
    FastModRmImm8 = 8,
    FastModRmImm32 = 9,
};

constexpr std::array<std::uint8_t, 256> MakeFastOneByteTable() {
    std::array<std::uint8_t, 256> t{};
    for (std::uint16_t b = OneByteModRmRangeAMin; b <= OneByteModRmRangeAMax; ++b) t[b] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeBMin; b <= OneByteModRmRangeBMax; ++b) t[b] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeCMin; b <= OneByteModRmRangeCMax; ++b) t[b] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeDMin; b <= OneByteModRmRangeDMax; ++b) t[b] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeEMin; b <= OneByteModRmRangeEMax; ++b) t[b] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeFMin; b <= OneByteModRmRangeFMax; ++b) t[b] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeGMin; b <= OneByteModRmRangeGMax; ++b) t[b] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeHMin; b <= OneByteModRmRangeHMax; ++b) t[b] = FastModRm0;
    t[OneByteMovsxd] = FastModRm0;
    for (std::uint16_t b = OneByteModRmRangeIMin; b <= OneByteModRmRangeIMax; ++b) t[b] = FastModRm0;
    t[OneByteLea] = FastModRmLea;
    t[XopPrefix] = FastNone;
    t[OneByteShiftRm8By1] = FastModRm0;
    t[OneByteShiftRmBy1] = FastModRm0;
    t[OneByteShiftRm8ByCl] = FastModRm0;
    t[OneByteShiftRmByCl] = FastModRm0;
    for (std::uint16_t b = OneByteX87Min; b <= OneByteX87Max; ++b) t[b] = FastModRm0;

    t[OneByteImm8AluCmp] = FastModRmImm8;
    t[OneByteImm8Grp1] = FastModRmImm8;
    t[OneByteImulRm32Imm8] = FastModRmImm8;
    t[OneByteGrp2Rm8Imm8] = FastModRmImm8;
    t[OneByteGrp2RmImm8] = FastModRmImm8;
    t[OneByteMovImm8] = FastModRmImm8;

    t[OneByteImm32AluCmp] = FastModRmImm32;
    t[OneByteMovImm32] = FastModRmImm32;
    t[OneByteImulRm32Imm32] = FastModRmImm32;

    for (std::uint16_t b = 0x50; b <= 0x5F; ++b) t[b] = FastPlain1;
    t[0x90] = FastPlain1;
    t[0x98] = FastPlain1;
    t[0x99] = FastPlain1;
    t[0x9C] = FastPlain1;
    t[0x9D] = FastPlain1;
    t[0x9E] = FastPlain1;
    t[0x9F] = FastPlain1;
    t[0xC9] = FastPlain1;
    t[0xF8] = FastPlain1;
    t[0xF9] = FastPlain1;
    t[0xFA] = FastPlain1;
    t[0xFB] = FastPlain1;
    t[0xFC] = FastPlain1;
    t[0xFD] = FastPlain1;
    t[0xC3] = FastRet;

    for (std::uint16_t b = OneByteJccRel8Min; b <= OneByteJccRel8Max; ++b) t[b] = FastRel8;
    t[OneByteJmpRel8] = FastRel8;
    t[OneByteJrcxz] = FastRel8;
    for (std::uint16_t b = OneByteLoop; b <= OneByteLoopMax; ++b) t[b] = FastRel8;

    t[OneByteCallRel32] = FastRel32;
    t[OneByteJmpRel32] = FastRel32;

    for (std::uint16_t b = OneByteMovImm32RegMin; b <= OneByteMovImm32RegMax; ++b) t[b] = FastMovRegImm;
    return t;
}

constexpr std::array<std::uint8_t, 256> MakeModRmExtraLenTable() {
    std::array<std::uint8_t, 256> t{};
    for (std::uint16_t modrm = 0; modrm < 256; ++modrm) {
        const std::uint8_t mod = static_cast<std::uint8_t>(modrm >> 6);
        const std::uint8_t rm = static_cast<std::uint8_t>(modrm & 7);
        std::uint8_t extra = 0;
        if (mod != 3 && rm == 4) extra += 1;
        if (mod == 1) extra += 1;
        else if (mod == 2 || (mod == 0 && rm == 5)) extra += 4;
        t[modrm] = extra;
    }
    return t;
}

inline constexpr auto kFastOneByteTable = MakeFastOneByteTable();
inline constexpr auto kModRmExtraLen = MakeModRmExtraLenTable();

inline bool TryDecodeFast(const std::uint8_t* data, std::size_t available, DecodedInstructionInfo& info, std::size_t& outLen) {
    if (available < kMaxInstructionLength)
        return false;
    const std::uint8_t b0 = data[0];
    const std::size_t hasRex = (b0 >= RexMin && b0 <= RexMax) ? 1 : 0;
    const std::uint8_t op = data[hasRex];
    const std::uint8_t kind = kFastOneByteTable[op];
    if (kind == FastNone)
        return false;

    if (kind >= FastModRm0) {
        const std::size_t modrmPos = hasRex + 1;
        const std::uint8_t modrm = data[modrmPos];
        const std::size_t sibDisp32 = ((modrm & 0xC7) == 0x04 && (data[modrmPos + 1] & SibBaseMask) == SibBaseDisp32) ? Disp32Size : 0;
        const std::size_t imm = kind == FastModRmImm8 ? ImmSize8 : (kind == FastModRmImm32 ? ImmSize32 : 0);
        const std::size_t len = modrmPos + 1 + kModRmExtraLen[modrm] + sibDisp32 + imm;
        const std::uint8_t mod = static_cast<std::uint8_t>(modrm >> ModRmModShift);
        const std::uint8_t rm = static_cast<std::uint8_t>(modrm & ModRmRmMask);
        const bool ripRel = (mod == ModRmModIndirect && rm == ModRmRmRipRelative);
        info.Length = len;
        info.FlowKind = ControlFlowKind::Sequential;
        info.OpcodeOffset = hasRex;
        info.Opcode = op;
        info.RexPrefix = hasRex ? b0 : 0;
        info.HasModRm = true;
        info.ModRmByte = modrm;
        info.ModRmOffset = modrmPos;
        info.ModRmRegField = static_cast<std::uint8_t>((modrm >> ModRmRegShift) & ModRmRegMask);
        info.HasMemoryOperand = (mod != ModRmModRegister) && (kind != FastModRmLea);
        info.HasRipRelativeDisp = ripRel;
        info.RipRelativeDispOffset = ripRel ? modrmPos + 1 : 0;
        outLen = len;
        return true;
    }

    if (kind == FastPlain1) {
        const std::size_t len = hasRex + 1;
        info.Length = len;
        info.FlowKind = ControlFlowKind::Sequential;
        info.OpcodeOffset = hasRex;
        info.Opcode = op;
        info.RexPrefix = hasRex ? b0 : 0;
        outLen = len;
        return true;
    }

    if (kind == FastRel8) {
        const std::size_t len = hasRex + 2;
        info.Length = len;
        info.FlowKind = op == OneByteJmpRel8 ? ControlFlowKind::UnconditionalJump : ControlFlowKind::ConditionalBranch;
        info.OpcodeOffset = hasRex;
        info.Opcode = op;
        info.RexPrefix = hasRex ? b0 : 0;
        info.HasBranchTarget = true;
        info.BranchDisp = static_cast<std::int8_t>(data[hasRex + 1]);
        outLen = len;
        return true;
    }

    if (kind == FastRel32) {
        const std::size_t len = hasRex + 5;
        std::int32_t disp = 0;
        std::memcpy(&disp, data + hasRex + 1, 4);
        info.Length = len;
        info.FlowKind = op == OneByteCallRel32 ? ControlFlowKind::Call : ControlFlowKind::UnconditionalJump;
        info.OpcodeOffset = hasRex;
        info.Opcode = op;
        info.RexPrefix = hasRex ? b0 : 0;
        info.HasBranchTarget = true;
        info.BranchDisp = disp;
        outLen = len;
        return true;
    }

    if (kind == FastMovRegImm) {
        const std::uint8_t rex = hasRex ? b0 : 0;
        const std::size_t len = hasRex + 1 + ((rex & RexWBit) != 0 ? ImmSize64 : ImmSize32);
        info.Length = len;
        info.FlowKind = ControlFlowKind::Sequential;
        info.OpcodeOffset = hasRex;
        info.Opcode = op;
        info.RexPrefix = rex;
        outLen = len;
        return true;
    }

    const std::size_t len = hasRex + 1;
    info.Length = len;
    info.FlowKind = ControlFlowKind::Return;
    info.OpcodeOffset = hasRex;
    info.Opcode = op;
    info.RexPrefix = hasRex ? b0 : 0;
    outLen = len;
    return true;
}

inline std::size_t TryDecodeLengthFast(const std::uint8_t* data, std::size_t available) {
    if (available < kMaxInstructionLength)
        return 0;
    const std::uint8_t b0 = data[0];
    const std::size_t hasRex = (b0 >= RexMin && b0 <= RexMax) ? 1 : 0;
    const std::uint8_t op = data[hasRex];
    const std::uint8_t kind = kFastOneByteTable[op];
    if (kind == FastNone)
        return 0;
    if (kind >= FastModRm0) {
        const std::size_t modrmPos = hasRex + 1;
        const std::uint8_t modrm = data[modrmPos];
        const std::size_t sibDisp32 = ((modrm & 0xC7) == 0x04 && (data[modrmPos + 1] & SibBaseMask) == SibBaseDisp32) ? Disp32Size : 0;
        const std::size_t imm = kind == FastModRmImm8 ? ImmSize8 : (kind == FastModRmImm32 ? ImmSize32 : 0);
        return modrmPos + 1 + kModRmExtraLen[modrm] + sibDisp32 + imm;
    }
    if (kind <= FastRet) return hasRex + 1;
    if (kind == FastRel8) return hasRex + 2;
    if (kind == FastRel32) return hasRex + 5;
    const std::uint8_t rex = hasRex ? b0 : 0;
    return hasRex + 1 + ((rex & RexWBit) != 0 ? ImmSize64 : ImmSize32);
}

template<bool FillInfo>
std::size_t DecodeImpl(const std::uint8_t* data, std::size_t available, DecodedInstructionInfo& info) {
    std::size_t pos = 0;
    std::uint8_t rex = 0;
    bool operandSizeOverride = false;
    bool addressSizeOverride = false;
    bool repnePrefix = false;
    bool repPrefix = false;

    while (pos < available) {
        if (pos == kMaxInstructionLength) throw CodegenException("Instruction exceeds 15 bytes");
        const std::uint8_t b = data[pos];
        const std::uint8_t kind = kPrefixTable[b];
        if (kind == PrefixNone)
            break;
        if (kind == PrefixRex) {
            rex = b;
            if constexpr (FillInfo) info.RexPrefix = b;
            pos += 1;
            continue;
        }
        if (kind == PrefixRepneKind) {
            repnePrefix = true;
        } else if (kind == PrefixOperandSizeKind) {
            operandSizeOverride = true;
        } else if (kind == PrefixAddressSizeKind) {
            addressSizeOverride = true;
        } else if (kind == PrefixRepKind) {
            repPrefix = true;
        } else if constexpr (FillInfo) {
            if (kind == PrefixFsGsKind)
                info.SegmentPrefix = b;
        }
        rex = 0;
        if constexpr (FillInfo) info.RexPrefix = 0;
        pos += 1;
    }

    const bool rexW = (rex & RexWBit) != 0;
    const std::size_t operandImmediateSize = operandSizeOverride && !rexW ? ImmSize16 : ImmSize32;

    if constexpr (FillInfo) info.OpcodeOffset = pos;

    if (pos >= available)
        throw CodegenException("Instruction truncated after prefixes");

    std::uint8_t opcode = data[pos];
    pos += 1;
    bool twoByteOpcode = false;
    bool vexPresent = false;
    bool evexPresent = false;
    std::uint8_t vexMap = 0;
    std::uint8_t xopMap = 0;
    std::uint8_t threeByteMap = 0;
    bool threeByteEscape = false;

    if (opcode == OneByteVex2) {
        if (pos >= available) throw CodegenException("Instruction truncated after VEX2 prefix");
        vexPresent = true;
        vexMap = 1;
        pos += 1;
    } else if (opcode == OneByteVex3) {
        if (pos >= available) throw CodegenException("Instruction truncated after VEX3 prefix");
        vexPresent = true;
        vexMap = static_cast<std::uint8_t>(data[pos] & Vex3MapMask);
        pos += 1;
        if (pos >= available) throw CodegenException("Instruction truncated after VEX3 prefix");
        pos += 1;
    } else if (opcode == XopPrefix && pos < available && (data[pos] & Vex3MapMask) >= XopMapMin) {
        if (pos + 1 >= available) throw CodegenException("Instruction truncated after XOP prefix");
        xopMap = static_cast<std::uint8_t>(data[pos] & Vex3MapMask);
        pos += 2;
    } else if (opcode == EvexPrefix) {
        if (pos + 2 >= available) throw CodegenException("Instruction truncated after EVEX prefix");
        evexPresent = true;
        vexMap = static_cast<std::uint8_t>(data[pos] & EvexMapMask);
        pos += 3;
    } else if (opcode == TwoByteOpcodeEscape) {
        if (pos >= available) throw CodegenException("Instruction truncated after two-byte opcode escape");
        twoByteOpcode = true;
        opcode = data[pos];
        pos += 1;
        if constexpr (FillInfo) {
            info.IsTwoByteOpcode = true;
            info.Opcode = opcode;
        }
        if (opcode == ThreeByteEscape38 || opcode == ThreeByteEscape3A) {
            threeByteEscape = true;
            threeByteMap = opcode;
            if (pos >= available) throw CodegenException("Instruction truncated after three-byte opcode escape");
            opcode = data[pos];
            pos += 1;
        }
    } else if constexpr (FillInfo) {
        info.Opcode = opcode;
    }

    const bool isVector = vexPresent || evexPresent || xopMap != 0;
    if (isVector) {
        if (pos >= available) throw CodegenException("Instruction truncated after VEX prefix");
        opcode = data[pos];
        pos += 1;
    }

    const std::size_t afterOpcodePos = pos;
    bool hasModRm = false;
    std::size_t immediateSize = ImmSizeNone;
    bool registerOnlyModRm = false;

    if (xopMap != 0) {
        hasModRm = true;
        if (xopMap == XopMap8) immediateSize = ImmSize8;
        else if (xopMap == XopMapA) immediateSize = ImmSize32;
    } else if (vexPresent || evexPresent) {
        if (vexPresent && vexMap == 1 && opcode >= VexNoModRmMin && opcode <= VexNoModRmMax) {
            hasModRm = false;
        } else {
            hasModRm = true;
            const bool vectorImmediate = vexMap == 1 && ((opcode >= 0x70 && opcode <= 0x73) || opcode == 0xC2 || opcode == 0xC4 || opcode == 0xC5 || opcode == 0xC6);
            const std::uint8_t mapImm3a = evexPresent ? EvexMap0F3A : Vex3Map0F3A;
            if (vexMap == mapImm3a || vectorImmediate)
                immediateSize = ImmSize8;
        }
    } else if (threeByteEscape) {
        hasModRm = true;
        if (threeByteMap == ThreeByteEscape3A)
            immediateSize = ImmSize8;
    } else if (!twoByteOpcode) {
        const std::uint8_t attr = kOneByteTable[opcode];
        hasModRm = (attr & kAttrModRm) != 0;
        switch (attr & kAttrImmMask) {
        case ImmKind8:
            immediateSize = ImmSize8;
            break;
        case ImmKind16:
            immediateSize = ImmSize16;
            break;
        case ImmKindEnter:
            immediateSize = ImmSizeEnter;
            break;
        case ImmKindOp:
            immediateSize = operandImmediateSize;
            break;
        case ImmKindMovReg:
            immediateSize = rexW ? ImmSize64 : operandImmediateSize;
            break;
        case ImmKindMoffs:
            immediateSize = addressSizeOverride ? ImmSize32 : ImmSize64;
            break;
        default:
            break;
        }
    } else {
        const std::uint8_t attr = kTwoByteTable[opcode];
        hasModRm = (attr & kAttrModRm) != 0;
        registerOnlyModRm = (attr & kAttrRegOnlyModRm) != 0;
        const std::uint8_t immKind = attr & kAttrImmMask;
        if (immKind == ImmKind8) {
            immediateSize = ImmSize8;
        } else if (immKind == ImmKindOp) {
            immediateSize = operandImmediateSize;
        } else if (immKind == ImmKindSse4a78) {
            if (!operandSizeOverride && !repnePrefix)
                throw CodegenException("Unsupported 0F 78 opcode without SSE4A prefix");
            immediateSize = ImmSize16;
        } else if (attr & kAttrSse4a79) {
            if (!operandSizeOverride && !repnePrefix)
                throw CodegenException("Unsupported 0F 79 opcode without SSE4A prefix");
        }
    }

    if (!hasModRm) {
        if (pos + immediateSize > kMaxInstructionLength) throw CodegenException("Instruction exceeds 15 bytes");
        if (pos + immediateSize > available) throw CodegenException("Instruction truncated in immediate operand");
        const std::size_t totalLength = pos + immediateSize;
        if constexpr (!FillInfo)
            return totalLength;

        info.Length = totalLength;
        if constexpr (FillInfo) {
            info.AddressSize32 = addressSizeOverride;
            if (isVector) {
                info.FlowKind = ControlFlowKind::Sequential;
                return totalLength;
            }
            const std::uint8_t op = info.Opcode;
            const bool relativeNearBranch = twoByteOpcode
                ? op >= TwoByteJccRel32Min && op <= TwoByteJccRel32Max
                : op == OneByteCallRel32 || op == OneByteJmpRel32 || op == OneByteJmpRel8 ||
                  (op >= OneByteJccRel8Min && op <= OneByteJccRel8Max) ||
                  op == OneByteJrcxz || (op >= OneByteLoop && op <= OneByteLoopMax);
            if (relativeNearBranch && operandSizeOverride && (info.RexPrefix & RexWBit) == 0) {
                info.TruncatesBranchTarget = true;
                info.FlowKind = twoByteOpcode || (op != OneByteCallRel32 && op != OneByteJmpRel32 && op != OneByteJmpRel8)
                    ? ControlFlowKind::ConditionalBranch
                    : op == OneByteCallRel32 ? ControlFlowKind::Call : ControlFlowKind::UnconditionalJump;
                return totalLength;
            }
            if (!twoByteOpcode) {
                if (op == OneByteCallRel32 || op == OneByteJmpRel32) {
                    std::int32_t disp = 0;
                    std::memcpy(&disp, data + afterOpcodePos, 4);
                    info.FlowKind = op == OneByteCallRel32 ? ControlFlowKind::Call : ControlFlowKind::UnconditionalJump;
                    info.HasBranchTarget = true;
                    info.BranchDisp = disp;
                    return totalLength;
                }
                if (op == OneByteJmpRel8 || (op >= OneByteJccRel8Min && op <= OneByteJccRel8Max) ||
                    op == OneByteJrcxz || (op >= OneByteLoop && op <= OneByteLoopMax)) {
                    info.FlowKind = op == OneByteJmpRel8 ? ControlFlowKind::UnconditionalJump : ControlFlowKind::ConditionalBranch;
                    info.HasBranchTarget = true;
                    info.BranchDisp = static_cast<std::int8_t>(data[afterOpcodePos]);
                    return totalLength;
                }
                if (op == 0xC3 || op == 0xCB || op == 0xC2 || op == 0xCA) {
                    info.FlowKind = ControlFlowKind::Return;
                    return totalLength;
                }
                if ((op >= 0x6c && op <= 0x6f) || (op >= 0xa0 && op <= 0xa7) || (op >= 0xaa && op <= 0xaf) || op == 0xd7)
                    info.HasMemoryOperand = true;
                if (op == 0x6c || op == 0x6d || op == 0xaa || op == 0xab || op == 0xae || op == 0xaf)
                    info.SegmentPrefix = 0;
            } else {
                if (op == 0x0B) {
                    info.FlowKind = ControlFlowKind::Trap;
                    return totalLength;
                }
                if (op >= TwoByteJccRel32Min && op <= TwoByteJccRel32Max) {
                    std::int32_t disp = 0;
                    std::memcpy(&disp, data + afterOpcodePos, 4);
                    info.FlowKind = ControlFlowKind::ConditionalBranch;
                    info.HasBranchTarget = true;
                    info.BranchDisp = disp;
                    return totalLength;
                }
            }
            info.FlowKind = ControlFlowKind::Sequential;
        }
        return totalLength;
    }

    if (pos >= available)
        throw CodegenException("Instruction truncated before ModRM byte");

    const std::size_t modrmPos = pos;
    const std::uint8_t modrm = data[pos];
    pos += 1;

    const auto mod = registerOnlyModRm ? ModRmModRegister : static_cast<std::uint8_t>((modrm >> ModRmModShift) & ModRmModMask);
    const auto reg = static_cast<std::uint8_t>((modrm >> ModRmRegShift) & ModRmRegMask);
    const auto rm = static_cast<std::uint8_t>(modrm & ModRmRmMask);

    if (!isVector && !twoByteOpcode &&
        (opcode == OneByteTestGrp3Rm8 || opcode == OneByteTestGrp3Rm) &&
        reg <= Grp3RegTestMax) {
        immediateSize = opcode == OneByteTestGrp3Rm8 ? ImmSize8 : operandImmediateSize;
    }

    if (mod != ModRmModRegister && rm == ModRmRmSibPresent) {
        if (pos >= available)
            throw CodegenException("Instruction truncated before SIB byte");
        const std::uint8_t sib = data[pos];
        const auto base = static_cast<std::uint8_t>(sib & SibBaseMask);
        pos += 1;
        if (mod == ModRmModIndirect && base == SibBaseDisp32)
            pos += Disp32Size;
    }

    if (mod == ModRmModDisp8) {
        pos += Disp8Size;
    } else if (mod == ModRmModDisp32 || (mod == ModRmModIndirect && rm == ModRmRmRipRelative)) {
        pos += Disp32Size;
    }

    pos += immediateSize;

    if (pos > kMaxInstructionLength) throw CodegenException("Instruction exceeds 15 bytes");
    if (pos > available) throw CodegenException("Instruction truncated in displacement or immediate operand");

    if constexpr (!FillInfo)
        return pos;

    info.Length = pos;
    info.AddressSize32 = addressSizeOverride;
    info.HasModRm = true;
    info.ModRmByte = modrm;
    info.ModRmOffset = modrmPos;
    info.ModRmRegField = reg;
    if (mod != ModRmModRegister)
        info.HasMemoryOperand = true;
    if (!registerOnlyModRm && mod == ModRmModIndirect && rm == ModRmRmRipRelative) {
        info.HasRipRelativeDisp = true;
        info.RipRelativeDispOffset = modrmPos + 1;
    }

    if (isVector) {
        if (vexPresent && vexMap == 1 && opcode == TwoByteMaskmov && ((modrm >> ModRmModShift) & ModRmModMask) == ModRmModRegister)
            info.HasMemoryOperand = true;
        info.FlowKind = ControlFlowKind::Sequential;
        return pos;
    }

    const std::uint8_t op = info.Opcode;
    if (!twoByteOpcode) {
        if (op == OneByteGrp5Rm) {
            if (reg == 2) {
                info.FlowKind = info.HasRipRelativeDisp ? ControlFlowKind::Call : ControlFlowKind::IndirectCall;
                return pos;
            }
            if (reg == 4) {
                if (info.HasRipRelativeDisp) {
                    std::int32_t disp = 0;
                    std::memcpy(&disp, data + modrmPos + 1, 4);
                    info.FlowKind = ControlFlowKind::UnconditionalJump;
                    info.HasBranchTarget = true;
                    info.BranchDisp = disp;
                } else {
                    info.FlowKind = ControlFlowKind::IndirectJump;
                }
                return pos;
            }
            if (reg == 3 || reg == 5) {
                info.FlowKind = reg == 3 ? ControlFlowKind::IndirectCall : ControlFlowKind::IndirectJump;
                return pos;
            }
        }
        if (op == OneByteLea)
            info.HasMemoryOperand = false;
    } else {
        if (op == TwoByteUd1 || op == TwoByteUd0) {
            info.FlowKind = ControlFlowKind::Trap;
            return pos;
        }
        if (op == TwoByteMaskmov && mod == ModRmModRegister)
            info.HasMemoryOperand = true;
        else if (op == TwoByteGrp7 && (modrm == 0xC8 || modrm == 0xFA || modrm == 0xFC))
            info.HasMemoryOperand = true;
        else if (op == TwoByteGrp15 && repPrefix && reg == 6 && mod == ModRmModRegister)
            info.HasMemoryOperand = true;
        else if (op == TwoByteNopModRm)
            info.HasMemoryOperand = false;
    }

    info.FlowKind = ControlFlowKind::Sequential;
    return pos;
}

}

std::size_t X64InstructionDecoder::Decode(const std::uint8_t* data, std::size_t available) const {
    if (const std::size_t fastLen = TryDecodeLengthFast(data, available); fastLen != 0)
        return fastLen;
    DecodedInstructionInfo unused{};
    return DecodeImpl<false>(data, available, unused);
}

DecodedInstructionInfo X64InstructionDecoder::DecodeInstruction(
    const std::uint8_t* data,
    std::size_t available
) const {
    DecodedInstructionInfo info{};
    std::size_t fastLen = 0;
    if (TryDecodeFast(data, available, info, fastLen))
        return info;
    DecodeImpl<true>(data, available, info);
    return info;
}

}
