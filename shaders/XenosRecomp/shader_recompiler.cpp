#include "shader_recompiler.h"
#include "shader_common.h"
#include <stdexcept>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <cctype>
#include <string_view>
#include <unordered_set>
#include <vector>

static bool precisePositionEnabled(bool isPixelShader)
{
    const char* value = std::getenv("MASSEFFECT_SHADER_PRECISE_POSITION");
    return !isPixelShader && value && std::strcmp(value, "1") == 0;
}

static constexpr char SWIZZLES[] = 
{ 
    'x',
    'y', 
    'z', 
    'w', 
    '0', 
    '1',
    '_',
    '_'
};

static constexpr const char* USAGE_TYPES[] =
{
    "float4",
    "float4",
    "uint4",
    "float4",
    "float4",
    "float4",
    "float4",
    "float4",
    "float4",
    "float4",
    "float4",
    "float4",
    "float4",
    "float4",
};

static constexpr const char* USAGE_VARIABLES[] =
{
    "Position",
    "BlendWeight",
    "BlendIndices",
    "Normal",
    "PointSize",
    "TexCoord",
    "Tangent",
    "Binormal",
    "TessFactor",
    "PositionT",
    "Color",
    "Fog",
    "Depth",
    "Sample"
};

static constexpr const char* USAGE_SEMANTICS[] =
{
    "POSITION",
    "BLENDWEIGHT",
    "BLENDINDICES",
    "NORMAL",
    "PSIZE",
    "TEXCOORD",
    "TANGENT",
    "BINORMAL",
    "TESSFACTOR",
    "POSITIONT",
    "COLOR",
    "FOG",
    "DEPTH",
    "SAMPLE"
};

struct DeclUsageLocation
{
    DeclUsage usage;
    uint32_t usageIndex;
    uint32_t location;
};

static constexpr DeclUsageLocation USAGE_LOCATIONS[] =
{
    { DeclUsage::Position, 0, 0 },
    { DeclUsage::Normal, 0, 1 },
    { DeclUsage::Tangent, 0, 2 },
    { DeclUsage::Binormal, 0, 3 },
    { DeclUsage::TexCoord, 0, 4 },
    { DeclUsage::TexCoord, 1, 5 },
    { DeclUsage::TexCoord, 2, 6 },
    { DeclUsage::TexCoord, 3, 7 },
    { DeclUsage::Color, 0, 8 },
    { DeclUsage::BlendIndices, 0, 9 },
    { DeclUsage::BlendWeight, 0, 10 },
    { DeclUsage::Color, 1, 11 },
    { DeclUsage::TexCoord, 4, 12 },
    { DeclUsage::TexCoord, 5, 13 },
    { DeclUsage::TexCoord, 6, 14 },
    { DeclUsage::TexCoord, 7, 15 },
    { DeclUsage::Position, 1, 15 },
};

static constexpr std::pair<DeclUsage, size_t> INTERPOLATORS[] =
{
    { DeclUsage::TexCoord, 0 },
    { DeclUsage::TexCoord, 1 },
    { DeclUsage::TexCoord, 2 },
    { DeclUsage::TexCoord, 3 },
    { DeclUsage::TexCoord, 4 },
    { DeclUsage::TexCoord, 5 },
    { DeclUsage::TexCoord, 6 },
    { DeclUsage::TexCoord, 7 },
    { DeclUsage::TexCoord, 8 },
    { DeclUsage::TexCoord, 9 },
    { DeclUsage::TexCoord, 10 },
    { DeclUsage::TexCoord, 11 },
    { DeclUsage::TexCoord, 12 },
    { DeclUsage::TexCoord, 13 },
    { DeclUsage::TexCoord, 14 },
    { DeclUsage::TexCoord, 15 },
    { DeclUsage::Color, 0 },
    { DeclUsage::Color, 1 }
    , { DeclUsage::Color, 2 }
    , { DeclUsage::Color, 3 }
    , { DeclUsage::Color, 4 }
    , { DeclUsage::Color, 5 }
};

static constexpr std::string_view TEXTURE_DIMENSIONS[] = 
{
    "2D",
    "3D", 
    "Cube" 
};

static FetchDestinationSwizzle getDestSwizzle(uint32_t dstSwizzle, uint32_t index)
{
    return FetchDestinationSwizzle((dstSwizzle >> (index * 3)) & 0x7);
}

void ShaderRecompiler::printDstSwizzle(uint32_t dstSwizzle, bool operand)
{
    for (size_t i = 0; i < 4; i++)
    {
        const auto swizzle = getDestSwizzle(dstSwizzle, i);
        if (swizzle >= FetchDestinationSwizzle::X && swizzle <= FetchDestinationSwizzle::W)
            out += SWIZZLES[operand ? uint32_t(swizzle) : i];
    }
}

void ShaderRecompiler::printDstSwizzle01(uint32_t dstRegister, uint32_t dstSwizzle)
{
    for (size_t i = 0; i < 4; i++)
    {
        const auto swizzle = getDestSwizzle(dstSwizzle, i);
        if (swizzle == FetchDestinationSwizzle::Zero)
        {
            indent();
            println("r{}.{} = 0.0;", dstRegister, SWIZZLES[i]);
        }
        else if (swizzle == FetchDestinationSwizzle::One)
        {
            indent();
            println("r{}.{} = 1.0;", dstRegister, SWIZZLES[i]);
        }
    }
}

static uint32_t banjoSlotLocation(uint32_t slot);

void ShaderRecompiler::recompile(const VertexFetchInstruction& instr, uint32_t address)
{
    if (instr.isPredicated)
        openPredicate(instr.predicateCondition);
    else
        closePredicate();
    const size_t markPredicate = out.size();

    if (auto indexed = indexedFetches.find(address); indexed != indexedFetches.end())
    {
        if (!instr.isMiniFetch)
        {
            indent();
            print("banjoVfetchIndex = int(floor(r{}.{}{})) * {};\n", instr.srcRegister,
                SWIZZLES[instr.srcSwizzle & 0x3], instr.isIndexRounded ? " + 0.5" : "", uint32_t(instr.stride));
        }
        indent();
        print("r{}.", instr.dstRegister);
        printDstSwizzle(instr.dstSwizzle, false);
        if (uint32_t(instr.format) == 38 && uint32_t(instr.stride) % 4 == 0 && uint32_t(instr.offset) % 4 == 0)
            print(" = banjoVfetchAligned4({}, banjoVfetchIndex + {}).", indexed->second, int32_t(instr.offset));
        else
            print(" = banjoVfetch({}, banjoVfetchIndex + {}, {}, {}, {}, {}).", indexed->second, int32_t(instr.offset),
                uint32_t(instr.format), uint32_t(instr.formatCompAll), uint32_t(instr.numFormatAll), int32_t(instr.expAdjust));
        printDstSwizzle(instr.dstSwizzle, true);
        out += ";\n";
        printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);
        closeIfWritesPredicate(markPredicate);
        return;
    }

    indent();
    print("r{}.", instr.dstRegister);
    printDstSwizzle(instr.dstSwizzle, false);

    out += " = ";

    auto findResult = vertexElements.find(address);
    if (findResult == vertexElements.end() && linkByRegister)
    {
        out += "0.0;\n";
        printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);
        closeIfWritesPredicate(markPredicate);
        return;
    }
    if (findResult == vertexElements.end())
    {
        std::string declared;
        for (auto& [addr, element] : vertexElements)
            declared += fmt::format(" {}:{}{}", addr, uint32_t(element.usage), uint32_t(element.usageIndex));
        throw std::runtime_error(fmt::format("vertex FETCH without a declared element (address {}, declared{})", address, declared));
    }

    int32_t remapLocation = -1;
    if (linkByRegister && findResult->second.usage == DeclUsage::TexCoord)
        remapLocation = int32_t(banjoSlotLocation(uint32_t(findResult->second.usageIndex)));
    else
    for (auto& usageLocation : USAGE_LOCATIONS)
    {
        if (usageLocation.usage == findResult->second.usage && usageLocation.usageIndex == findResult->second.usageIndex)
        {
            remapLocation = int32_t(usageLocation.location);
            break;
        }
    }
    if (remapLocation >= 0)
        out += "remapInput(float4(";

    switch (findResult->second.usage)
    {

    case DeclUsage::TexCoord:
        print("tfetchTexcoord(g_SwappedTexcoords, ");
        break;
    }

    print("i{}{}", USAGE_VARIABLES[uint32_t(findResult->second.usage)], uint32_t(findResult->second.usageIndex));

    switch (findResult->second.usage)
    {

    case DeclUsage::TexCoord:
        print(", {})", uint32_t(findResult->second.usageIndex));
        break;
    }

    if (remapLocation >= 0)
        print("), g_InputRemap({}))", remapLocation);

    out += '.';
    printDstSwizzle(instr.dstSwizzle, true);

    out += ";\n";

    printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);

    closeIfWritesPredicate(markPredicate);
}

void ShaderRecompiler::recompile(const TextureFetchInstruction& instr, bool bicubic)
{
    if (instr.opcode != FetchOpcode::TextureFetch && instr.opcode != FetchOpcode::GetTextureWeights)
        return;

    if (instr.isPredicated)
        openPredicate(instr.predCondition);
    else
        closePredicate();
    const size_t markPredicate = out.size();

    auto printSrcRegister = [&](size_t componentCount)
        {
            print("r{}.", instr.srcRegister);

            for (size_t i = 0; i < componentCount; i++)
                out += SWIZZLES[((instr.srcSwizzle >> (i * 2))) & 0x3];
        };

    std::string constName;
    const char* constNamePtr = nullptr;
#ifdef UNLEASHED_RECOMP
    bool subtractFromOne = false;
#endif

    auto findResult = samplers.find(instr.constIndex);
    if (findResult != samplers.end())
    {
        constNamePtr = findResult->second;

    #ifdef UNLEASHED_RECOMP
        subtractFromOne = hasMtxPrevInvViewProjection && strcmp(constNamePtr, "sampZBuffer") == 0;
    #endif
    }
    else
    {
        constName = fmt::format("s{}", instr.constIndex);
        constNamePtr = constName.c_str();
    }

#ifdef UNLEASHED_RECOMP
    if (instr.constIndex == 0 && instr.dimension == TextureDimension::Texture2D)
    {
        indent();
        print("pixelCoord = getPixelCoord({}_Texture2DDescriptorIndex, ", constNamePtr);
        printSrcRegister(2);
        out += ");\n";
    }
#endif

    indent();
    print("r{}.", instr.dstRegister);
    printDstSwizzle(instr.dstSwizzle, false);

    out += " = ";
    switch (instr.opcode)
    {
    case FetchOpcode::TextureFetch:
    {
    #ifdef UNLEASHED_RECOMP
        if (subtractFromOne)
            out += "1.0 - ";
    #endif

        out += "tfetch";
        break;
    }
    case FetchOpcode::GetTextureWeights:
    {
        out += "getWeights";
        break;
    }
    }

    std::string_view dimension;
    uint32_t componentCount = 0;

    switch (instr.dimension)
    {
    case TextureDimension::Texture1D:
        dimension = "1D";
        componentCount = 1;
        break;
    case TextureDimension::Texture2D:
        dimension = "2D";
        componentCount = 2;
        break;
    case TextureDimension::Texture3D:
        dimension = "3D";
        componentCount = 3;
        break;
    case TextureDimension::TextureCube:
        dimension = "Cube";
        componentCount = 3;
        break;
    }

    out += dimension;

#ifdef UNLEASHED_RECOMP
    if (bicubic)
        out += "Bicubic";
#endif

    print("({0}_Texture{1}DescriptorIndex, {0}_SamplerDescriptorIndex, ", constNamePtr, dimension);
    printSrcRegister(componentCount);

    switch (instr.dimension)
    {
    case TextureDimension::Texture2D:
        print(", float2({}, {}), {}_InvSize", instr.offsetX * 0.5f, instr.offsetY * 0.5f, constNamePtr);
        break;
    case TextureDimension::TextureCube:
        out += ", cubeMapData";
        break;
    }

    if (instr.opcode == FetchOpcode::TextureFetch && instr.dimension != TextureDimension::Texture1D)
    {
    #ifdef UNLEASHED_RECOMP
        if (!bicubic)
    #endif
        print(", s{}_Signs", instr.constIndex);
    }

    out += ").";

    printDstSwizzle(instr.dstSwizzle, true);

    out += ";\n";

    printDstSwizzle01(instr.dstRegister, instr.dstSwizzle);

    closeIfWritesPredicate(markPredicate);
}

void ShaderRecompiler::recompile(const AluInstruction& instr)
{
    const bool precisePosition = precisePositionEnabled(isPixelShader);
    if (instr.isPredicated)
        openPredicate(instr.predicateCondition);
    else
        closePredicate();
    const size_t markPredicate = out.size();

    enum
    {
        VECTOR_0,
        VECTOR_1,
        VECTOR_2,
        SCALAR_0,
        SCALAR_1,
        SCALAR_CONSTANT_0,
        SCALAR_CONSTANT_1
    };

    std::string scalarOperandOverrides[7];
    bool forceFullMask = false;
    auto op = [&](size_t operand)
        {
            if (!scalarOperandOverrides[operand].empty())
                return scalarOperandOverrides[operand];
            size_t reg = 0;
            size_t swizzle = 0;
            bool select = true;
            bool negate = false;
            bool abs = false;

            switch (operand)
            {
            case SCALAR_CONSTANT_0:
                reg = instr.src3Register;
                swizzle = instr.src3Swizzle;
                select = false;
                negate = instr.src3Negate;
                abs = instr.absConstants;
                break;

            case SCALAR_CONSTANT_1:
                reg = (uint32_t(instr.scalarOpcode) & 1) | (instr.src3Select << 1) | (instr.src3Swizzle & 0x3C);
                swizzle = instr.src3Swizzle;
                select = true;
                negate = instr.src3Negate;
                abs = instr.absConstants;
                break;

            default:
                switch (operand)
                {
                case VECTOR_0:
                    reg = instr.src1Register;
                    swizzle = instr.src1Swizzle;
                    select = instr.src1Select;
                    negate = instr.src1Negate;
                    break;
                case VECTOR_1:
                    reg = instr.src2Register;
                    swizzle = instr.src2Swizzle;
                    select = instr.src2Select;
                    negate = instr.src2Negate;
                    break;
                case VECTOR_2:
                case SCALAR_0:
                case SCALAR_1:
                    reg = instr.src3Register;
                    swizzle = instr.src3Swizzle;
                    select = instr.src3Select;
                    negate = instr.src3Negate;
                    break;
                }

                if (select)
                {
                    abs = (reg & 0x80) != 0;
                    reg &= 0x3F;
                }
                else
                {
                    abs = instr.absConstants;
                }

                break;
            }

            std::string regFormatted;

            if (select)
            {
                regFormatted = fmt::format("r{}", reg);
            }
            else
            {
                const bool relative = operand == VECTOR_0 ? instr.const0Relative :
                    operand == VECTOR_1 ? (instr.src1Select ? instr.const0Relative : instr.const1Relative) :
                    (instr.src1Select && instr.src2Select ? instr.const0Relative : instr.const1Relative);
                auto findResult = float4Constants.find(reg);
                if (findResult != float4Constants.end())
                {
                    const char* constantName = reinterpret_cast<const char*>(constantTableData + findResult->second->name);
                    if (findResult->second->registerCount > 1)
                    {
                    #ifdef UNLEASHED_RECOMP
                        if (hasMtxProjection && strcmp(constantName, "g_MtxProjection") == 0)
                        {
                            regFormatted = fmt::format("(iterationIndex == 0 ? mtxProjectionReverseZ[{0}] : mtxProjection[{0}])",
                                reg - findResult->second->registerIndex);
                        }
                        else
                    #endif
                        {
                            regFormatted = fmt::format("{}({}{})", constantName,
                                reg - findResult->second->registerIndex, relative ? (instr.constAddressRegisterRelative ? " + a0" : " + aL") : "");
                        }
                    }
                    else
                    {
                        if (relative)
                            throw std::runtime_error("relative addressing of a scalar constant is pending");
                        regFormatted = constantName;
                    }
                }
                else
                {
                    if (relative)
                    {
                        const char* offsetRegister = instr.constAddressRegisterRelative ? "a0" : "aL";
                        regFormatted = fmt::format("(MASSEFFECT_UBO ? g_Ubo{0}.v[min(uint({1} + {2}), 255u)] : vk::RawBufferLoad<float4>(g_PushConstants.{0}ShaderConstants + min(uint({1} + {2}), 255u) * 16, 0x10))",
                            isPixelShader ? "Pixel" : "Vertex", reg, offsetRegister);
                    }
                    else if (literalFloat4.count(reg))
                        regFormatted = fmt::format("c{}", reg);
                    else
                        regFormatted = fmt::format("(MASSEFFECT_UBO ? g_Ubo{0}.v[{1}] : vk::RawBufferLoad<float4>(g_PushConstants.{0}ShaderConstants + {2}, 0x10))",
                            isPixelShader ? "Pixel" : "Vertex", reg, reg * 16);
                }
            }

            std::string result;

            if (negate)
                result += '-';

            if (abs)
                result += "abs(";

            result += regFormatted;
            result += '.';

            switch (operand)
            {
            case VECTOR_0:
            case VECTOR_1:
            case VECTOR_2:
            {
                uint32_t mask;

                switch (instr.vectorOpcode)
                {
                case AluVectorOpcode::Dp2Add:
                    mask = (operand == VECTOR_2) ? 0b1 : 0b11;
                    break;

                case AluVectorOpcode::Dp3:
                    mask = 0b111;
                    break;

                case AluVectorOpcode::Dp4:
                case AluVectorOpcode::Max4:
                    mask = 0b1111;
                    break;

                default:
                    mask = forceFullMask ? 0b1111 : instr.vectorWriteMask != 0 ? instr.vectorWriteMask : 0b1;
                    break;
                }

                for (size_t i = 0; i < 4; i++)
                {
                    if ((mask >> i) & 0x1)
                        result += SWIZZLES[((swizzle >> (i * 2)) + i) & 0x3];
                }

                break;
            }

            case SCALAR_0:
            case SCALAR_CONSTANT_0:
                result += SWIZZLES[((swizzle >> 6) + 3) & 0x3];
                break;

            case SCALAR_1:
            case SCALAR_CONSTANT_1:
                result += SWIZZLES[swizzle & 0x3];
                break;
            }

            if (abs)
                result += ")";

            return result;
        };

    switch (instr.vectorOpcode)
    {
    case AluVectorOpcode::KillEq:
        indent();
        println("clip(banjoSel(any({} == {}), -1, 1));", op(VECTOR_0), op(VECTOR_1));
        break;
    
    case AluVectorOpcode::KillGt:
        indent();
        println("clip(banjoSel(any({} > {}), -1, 1));", op(VECTOR_0), op(VECTOR_1));
        break;
    
    case AluVectorOpcode::KillGe:
        indent();
        println("clip(banjoSel(any({} >= {}), -1, 1));", op(VECTOR_0), op(VECTOR_1));
        break;
    
    case AluVectorOpcode::KillNe:
        indent();
        println("clip(banjoSel(any({} != {}), -1, 1));", op(VECTOR_0), op(VECTOR_1));
        break;
    }

    bool closeIfBracket = false;

    std::string_view exportRegister;
    if (instr.exportData)
    {
        if (isPixelShader)
        {
            switch (ExportRegister(instr.vectorDest))
            {
            case ExportRegister::PSColor0:
                exportRegister = "oC0";
                break;        
            case ExportRegister::PSColor1:
                exportRegister = "oC1";
                break;        
            case ExportRegister::PSColor2:
                exportRegister = "oC2";
                break;            
            case ExportRegister::PSColor3:
                exportRegister = "oC3";
                break;           
            case ExportRegister::PSDepth:
                exportRegister = "oDepth4";
                break;
            }
        }
        else
        {
            switch (ExportRegister(instr.vectorDest))
            {
            case ExportRegister::VSPosition:
                exportRegister = "oPos";

            #ifdef UNLEASHED_RECOMP
                if (hasMtxProjection)
                {
                    indent();
                    out += "if ((g_SpecConstants() & SPEC_CONSTANT_REVERSE_Z) == 0 || iterationIndex == 0)\n";
                    indent();
                    out += "{\n";
                    ++indentation;

                    closeIfBracket = true;
                }
            #endif

                break;

            default:
            {
                auto findResult = interpolators.find(instr.vectorDest);
                if (findResult == interpolators.end() && instr.vectorDest == 63)
                {
                    exportRegister = "oPts";
                    break;
                }
                if (findResult == interpolators.end() && instr.vectorDest >= 32 && instr.vectorDest <= 37)
                {
                    static constexpr std::string_view kMemexportRegisters[] = {"eA", "eM0", "eM1", "eM2", "eM3", "eM4"};
                    exportRegister = kMemexportRegisters[instr.vectorDest - 32];
                    break;
                }
                if (findResult == interpolators.end())
                    {
                    std::string declared;
                    for (auto& [register_value, name] : interpolators)
                        declared += fmt::format(" {}:{}", register_value, name);
                    throw std::runtime_error(fmt::format("vertex export without a declared interpolator (register {}, declared{})", uint32_t(instr.vectorDest), declared));
                }
                exportRegister = findResult->second;
                break;
            }
            }
        }
    }

    if (instr.vectorOpcode >= AluVectorOpcode::SetpEqPush && instr.vectorOpcode <= AluVectorOpcode::SetpGePush)
    {
        indent();
        print("p0 = banjoAnd({} == 0.0, {} ", op(VECTOR_0), op(VECTOR_1));

        switch (instr.vectorOpcode)
        {
        case AluVectorOpcode::SetpEqPush:
            out += "==";
            break;
        case AluVectorOpcode::SetpNePush:
            out += "!=";
            break;
        case AluVectorOpcode::SetpGtPush:
            out += ">";
            break;
        case AluVectorOpcode::SetpGePush:
            out += ">=";
            break;
        }

        out += " 0.0);\n";
    }
    bool setsA0 = false;
    if (!(instr.vectorOpcode >= AluVectorOpcode::SetpEqPush && instr.vectorOpcode <= AluVectorOpcode::SetpGePush) &&
        instr.vectorOpcode >= AluVectorOpcode::MaxA)
    {
        forceFullMask = true;
        const std::string source = op(VECTOR_0);
        forceFullMask = false;
        indent();
        println("banjoNextA0 = (int)clamp(floor(({}).w + 0.5), -256.0, 255.0);", source);
        setsA0 = true;
    }

    uint32_t vectorWriteMask = instr.vectorWriteMask;
    if (instr.exportData && !exportRegister.empty())
        vectorWriteMask &= ~instr.scalarWriteMask;

    bool scalarSnapshotScope = false;
    if (!instr.exportData && vectorWriteMask != 0)
    {
        bool used[7]{};
        switch (instr.scalarOpcode)
        {
        case AluScalarOpcode::Adds: case AluScalarOpcode::Muls:
        case AluScalarOpcode::Maxs: case AluScalarOpcode::Mins:
        case AluScalarOpcode::MaxAs: case AluScalarOpcode::MaxAsf:
        case AluScalarOpcode::Subs:
            used[SCALAR_0] = used[SCALAR_1] = true;
            break;
        case AluScalarOpcode::Mulsc0: case AluScalarOpcode::Mulsc1:
        case AluScalarOpcode::Addsc0: case AluScalarOpcode::Addsc1:
        case AluScalarOpcode::Subsc0: case AluScalarOpcode::Subsc1:
            used[SCALAR_CONSTANT_1] = true;
            break;
        case AluScalarOpcode::SetpClr: case AluScalarOpcode::RetainPrev:
            break;
        default:
            used[SCALAR_0] = uint32_t(instr.scalarOpcode) <= 40 ||
                instr.scalarOpcode == AluScalarOpcode::Sin ||
                instr.scalarOpcode == AluScalarOpcode::Cos;
            break;
        }
        std::string capturedExpressions[7];
        for (size_t operand = SCALAR_0; operand <= SCALAR_CONSTANT_1; ++operand)
        {
            if (!used[operand]) continue;
            const bool special = operand == SCALAR_CONSTANT_1;
            if (!special && !instr.src3Select) continue;
            const uint32_t reg = special ? ((uint32_t(instr.scalarOpcode) & 1) |
                (instr.src3Select << 1) | (instr.src3Swizzle & 0x3C)) :
                (instr.src3Register & 0x3F);
            const uint32_t lane = operand == SCALAR_0 ?
                (((instr.src3Swizzle >> 6) + 3) & 3) : (instr.src3Swizzle & 3);
            if (reg != instr.vectorDest || !(vectorWriteMask & (1u << lane))) continue;
            const std::string expression = op(operand);
            for (size_t prior = SCALAR_0; prior < operand; ++prior)
                if (capturedExpressions[prior] == expression)
                    scalarOperandOverrides[operand] = scalarOperandOverrides[prior];
            if (!scalarOperandOverrides[operand].empty()) continue;
            capturedExpressions[operand] = expression;
            scalarOperandOverrides[operand] = fmt::format("me_alu_scalar_{}_{}", markPredicate, operand);
            if (!scalarSnapshotScope)
            {
                indent();
                out += "{\n";
                ++indentation;
                scalarSnapshotScope = true;
            }
            indent();
            println("{}float {} = {};", precisePosition ? "precise " : "",
                    scalarOperandOverrides[operand], expression);
        }
    }

    if (exportRegister == "eA")
    {
        indent();
        out += "banjoMemexportStore(eA, eM0, eM1, eM2, eM3, eM4, eMWritten);\n";
        indent();
        out += "eMWritten = 0u;\n";
    }

    if (vectorWriteMask != 0)
    {
        indent();
        if (!exportRegister.empty())
        {
            out += exportRegister;
            out += '.';
        }
        else
        {
            print("r{}.", instr.vectorDest);
        }

        for (size_t i = 0; i < 4; i++)
        {
            if ((vectorWriteMask >> i) & 0x1)
                out += SWIZZLES[i];
        }

        out += " = ";

        if (instr.vectorSaturate)
            out += "saturate(";

        switch (instr.vectorOpcode)
        {
        case AluVectorOpcode::Add:
            print("{} + {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Mul:
            print("{} * {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Max:
        case AluVectorOpcode::MaxA:
        case AluVectorOpcode::Min:
        {
            std::string a = op(VECTOR_0);
            std::string b = op(VECTOR_1);
            if (a == b)
                out += a;
            else
                print("{}({}, {})", instr.vectorOpcode == AluVectorOpcode::Min ? "min" : "max", a, b);
            break;
        }

        case AluVectorOpcode::Seq:
            print("{} == {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sgt:
            print("{} > {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sge:
            print("{} >= {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Sne:
            print("{} != {}", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Frc:
            print("frac({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Trunc:
            print("trunc({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Floor:
            print("floor({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::Mad:
            print("{} * {} + {}", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndEq:
            print("select({} == 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndGe:
            print("select({} >= 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::CndGt:
            print("select({} > 0.0, {}, {})", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::Dp4:
        case AluVectorOpcode::Dp3:
            if (precisePosition)
            {
                const std::string a = op(VECTOR_0), b = op(VECTOR_1);
                const uint32_t count = instr.vectorOpcode == AluVectorOpcode::Dp4 ? 4 : 3;
                std::string sum = fmt::format("(({}).x * ({}).x)", a, b);
                for (uint32_t component = 1; component < count; ++component)
                    sum = fmt::format("({} + (({}).{} * ({}).{}))", sum, a,
                                      SWIZZLES[component], b, SWIZZLES[component]);
                out += sum;
            }
            else print("dot({}, {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Dp2Add:
            if (precisePosition)
            {
                const std::string a = op(VECTOR_0), b = op(VECTOR_1);
                print("(((({}).x * ({}).x) + (({}).y * ({}).y)) + ({}))", a, b, a, b, op(VECTOR_2));
            }
            else print("dot({}, {}) + {}", op(VECTOR_0), op(VECTOR_1), op(VECTOR_2));
            break;

        case AluVectorOpcode::Cube:
            print("cube(r{}, cubeMapData)", instr.src1Register);
            break;

        case AluVectorOpcode::Max4:
            print("max4({})", op(VECTOR_0));
            break;

        case AluVectorOpcode::SetpEqPush:
        case AluVectorOpcode::SetpNePush:
        case AluVectorOpcode::SetpGtPush:
        case AluVectorOpcode::SetpGePush:
            print("banjoSel0(p0, {} + 1.0)", op(VECTOR_0));
            break;

        case AluVectorOpcode::KillEq:
            print("any({} == {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::KillGt:
            print("any({} > {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::KillGe:
            print("any({} >= {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::KillNe:
            print("any({} != {})", op(VECTOR_0), op(VECTOR_1));
            break;

        case AluVectorOpcode::Dst:
            print("dst({}, {})", op(VECTOR_0), op(VECTOR_1));
            break;
        }

        if (instr.vectorSaturate)
            out += ')';

        out += ";\n";
    }

    if (setsA0)
    {
        indent();
        out += "a0 = banjoNextA0;\n";
    }

    if (instr.scalarOpcode != AluScalarOpcode::RetainPrev)
    {
        if (instr.scalarOpcode >= AluScalarOpcode::SetpEq && instr.scalarOpcode <= AluScalarOpcode::SetpRstr)
        {
            indent();
            out += "p0 = ";

            switch (instr.scalarOpcode)
            {
            case AluScalarOpcode::SetpEq:
                print("{} == 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpNe:
                print("{} != 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpGt:
                print("{} > 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpGe:
                print("{} >= 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpInv:
                print("{} == 1.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpPop:
                print("{} - 1.0 <= 0.0", op(SCALAR_0));
                break;

            case AluScalarOpcode::SetpClr:
                out += "false";
                break;

            case AluScalarOpcode::SetpRstr:
                print("{} == 0.0", op(SCALAR_0));
                break;
            }

            out += ";\n";
        }

        indent();
        out += "ps = ";
        if (instr.scalarSaturate)
            out += "saturate(";

        switch (instr.scalarOpcode)
        {
        case AluScalarOpcode::Adds:
            print("{} + {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::AddsPrev:
            print("{} + ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::Muls:
            print("{} * {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::MulsPrev:
        case AluScalarOpcode::MulsPrev2:
            print("{} * ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::Maxs:
        case AluScalarOpcode::MaxAs:
        case AluScalarOpcode::MaxAsf:
        case AluScalarOpcode::Mins:
        {
            std::string a = op(SCALAR_0);
            std::string b = op(SCALAR_1);
            if (a == b)
                out += a;
            else
                print("{}({}, {})", instr.scalarOpcode == AluScalarOpcode::Mins ? "min" : "max", a, b);
            break;
        }

        case AluScalarOpcode::Seqs:
            print("{} == 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sgts:
            print("{} > 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sges:
            print("{} >= 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Snes:
            print("{} != 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Frcs:
            print("frac({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Truncs:
            print("trunc({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Floors:
            print("floor({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Exp:
            print("exp2({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Logc:
        case AluScalarOpcode::Log:
            print("clamp(log2({}), BANJO_FLT_LO, BANJO_FLT_HI)", op(SCALAR_0));
            break;

        case AluScalarOpcode::Rcpc:
        case AluScalarOpcode::Rcpf:
        case AluScalarOpcode::Rcp:
            print("clamp(rcp({}), BANJO_FLT_LO, BANJO_FLT_HI)", op(SCALAR_0));
            break;

        case AluScalarOpcode::Rsqc:
        case AluScalarOpcode::Rsqf:
        case AluScalarOpcode::Rsq:
            print("clamp(rsqrt({}), BANJO_FLT_LO, BANJO_FLT_HI)", op(SCALAR_0));
            break;

        case AluScalarOpcode::Subs:
            print("{} - {}", op(SCALAR_0), op(SCALAR_1));
            break;

        case AluScalarOpcode::SubsPrev:
            print("{} - ps", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpEq:
        case AluScalarOpcode::SetpNe:
        case AluScalarOpcode::SetpGt:
        case AluScalarOpcode::SetpGe:
            out += "banjoSel(p0, 0.0, 1.0)";
            break;

        case AluScalarOpcode::SetpInv:
            print("banjoSel(p0, 0.0, banjoSel({0} == 0.0, 1.0, {0}))", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpPop:
            print("banjoSel(p0, 0.0, {} - 1.0)", op(SCALAR_0));
            break;

        case AluScalarOpcode::SetpClr:
            out += "FLT_MAX";
            break;

        case AluScalarOpcode::SetpRstr:
            print("banjoSel(p0, 0.0, {})", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsEq:
            print("{} == 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsGt:
            print("{} > 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsGe:
            print("{} >= 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsNe:
            print("{} != 0.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::KillsOne:
            print("{} == 1.0", op(SCALAR_0));
            break;

        case AluScalarOpcode::Sqrt:
            print("sqrt({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Mulsc0:
        case AluScalarOpcode::Mulsc1:
            print("{} * {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Addsc0:
        case AluScalarOpcode::Addsc1:
            print("{} + {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Subsc0:
        case AluScalarOpcode::Subsc1:
            print("{} - {}", op(SCALAR_CONSTANT_0), op(SCALAR_CONSTANT_1));
            break;

        case AluScalarOpcode::Sin:
            print("sin({})", op(SCALAR_0));
            break;

        case AluScalarOpcode::Cos:
            print("cos({})", op(SCALAR_0));
            break;
        }

        if (instr.scalarSaturate)
            out += ')';

        out += ";\n";

        switch (instr.scalarOpcode)
        {
        case AluScalarOpcode::MaxAs:
            indent();
            println("a0 = (int)clamp(floor({} + 0.5), -256.0, 255.0);", op(SCALAR_0));
            break;     
        case AluScalarOpcode::MaxAsf:
            indent();
            println("a0 = (int)clamp(floor({}), -256.0, 255.0);", op(SCALAR_0));
            break;
        }
    }

    uint32_t scalarWriteMask = instr.scalarWriteMask;
    if (instr.exportData && !exportRegister.empty())
        scalarWriteMask &= ~instr.vectorWriteMask;

    if (scalarWriteMask != 0)
    {
        indent();
        if (!exportRegister.empty())
        {
            out += exportRegister;
            out += '.';
        }
        else
        {
            print("r{}.", instr.scalarDest);
        }

        for (size_t i = 0; i < 4; i++)
        {
            if ((scalarWriteMask >> i) & 0x1)
                out += SWIZZLES[i];
        }

        out += " = ps;\n";
    }

    if (instr.exportData && !exportRegister.empty())
    {
        uint32_t zeroMask = instr.scalarDestRelative ? (0b1111 & ~(instr.vectorWriteMask | instr.scalarWriteMask)) : 0;
        uint32_t oneMask = instr.vectorWriteMask & instr.scalarWriteMask;

        for (size_t i = 0; i < 4; i++)
        {
            uint32_t mask = 1 << i;
            if (zeroMask & mask)
            {
                indent();
                println("{}.{} = 0.0;", exportRegister, SWIZZLES[i]);
            }
            else if (oneMask & mask)
            {
                indent();
                println("{}.{} = 1.0;", exportRegister, SWIZZLES[i]);
            }
        }
        if (exportRegister.size() == 3 && exportRegister[0] == 'e' && exportRegister[1] == 'M')
        {
            indent();
            println("eMWritten |= {}u;", 1u << uint32_t(exportRegister[2] - '0'));
        }
    }

    if (instr.scalarOpcode >= AluScalarOpcode::KillsEq && instr.scalarOpcode <= AluScalarOpcode::KillsOne)
    {
        indent();
        out += "clip(banjoSel(ps != 0.0, -1, 1));\n";
    }

    if (scalarSnapshotScope)
    {
        --indentation;
        indent();
        out += "}\n";
    }

    if (closeIfBracket)
    {
        --indentation;
        indent();
        out += "}\n";
    }

    closeIfWritesPredicate(markPredicate);
}

static std::vector<std::pair<uint32_t, uint32_t>> vertexFetchesByRegister(const std::vector<uint32_t>& w)
{
    std::vector<std::pair<uint32_t, uint32_t>> fetches;
    uint32_t end = uint32_t(w.size() / 3);
    for (uint32_t pair = 0; pair < end && pair * 3 + 2 < w.size(); pair++)
    {
        const uint64_t cf[2] = {
            uint64_t(w[pair * 3]) | (uint64_t(w[pair * 3 + 1] & 0xFFFF) << 32),
            uint64_t(w[pair * 3 + 1] >> 16) | (uint64_t(w[pair * 3 + 2]) << 16) };
        for (uint64_t c : cf)
        {
            const uint32_t opcode = uint32_t(c >> 44) & 0xF;
            const bool exec = (opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14;
            if (!exec)
                continue;
            const uint32_t address = uint32_t(c) & 0xFFF, count = uint32_t(c >> 12) & 0x7;
            const uint32_t sequence = uint32_t(c >> 16) & 0xFFF;
            if (address != 0)
                end = std::min(end, address);
            for (uint32_t i = 0; i < count; i++)
            {
                const uint32_t index = address + i;
                if (!((sequence >> (i * 2)) & 0x1) || index * 3 + 2 >= w.size())
                    continue;
                const uint32_t d0 = w[index * 3], d1 = w[index * 3 + 1];
                if ((d0 & 0x1F) == 0)
                    fetches.emplace_back(index, (d0 >> 12) & 0x3F);
            }
        }
    }
    return fetches;
}

static std::unordered_set<uint32_t> vertexFetchesAfterR0Write(const std::vector<uint32_t>& w)
{
    std::unordered_set<uint32_t> after;
    bool written = false;
    uint32_t end = uint32_t(w.size() / 3);
    for (uint32_t pair = 0; pair < end && pair * 3 + 2 < w.size(); pair++)
    {
        const uint64_t cf[2] = {
            uint64_t(w[pair * 3]) | (uint64_t(w[pair * 3 + 1] & 0xFFFF) << 32),
            uint64_t(w[pair * 3 + 1] >> 16) | (uint64_t(w[pair * 3 + 2]) << 16) };
        for (uint64_t c : cf)
        {
            const uint32_t opcode = uint32_t(c >> 44) & 0xF;
            if (!((opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14))
                continue;
            const uint32_t address = uint32_t(c) & 0xFFF, count = uint32_t(c >> 12) & 0x7;
            const uint32_t sequence = uint32_t(c >> 16) & 0xFFF;
            if (address != 0)
                end = std::min(end, address);
            for (uint32_t i = 0; i < count; i++)
            {
                const uint32_t index = address + i;
                if (index * 3 + 2 >= w.size())
                    continue;
                const uint32_t w0 = w[index * 3], w1 = w[index * 3 + 1];
                if ((sequence >> (i * 2)) & 0x1)
                {
                    if ((w0 & 0x1F) == 0 && written)
                        after.insert(index);
                    if (((w0 >> 12) & 0x3F) == 0 && !((w0 >> 18) & 0x1) && (w1 & 0x7) != 7)
                        written = true;
                }
                else if (!((w0 >> 15) & 0x1))
                {
                    if ((w0 & 0x3F) == 0 && !((w0 >> 6) & 0x1) && ((w0 >> 16) & 0x1))
                        written = true;
                    if (((w0 >> 8) & 0x3F) == 0 && !((w0 >> 14) & 0x1) && ((w0 >> 20) & 0x1))
                        written = true;
                }
            }
        }
    }
    return after;
}

struct BanjoVertexFetchSplit
{
    std::vector<std::pair<uint32_t, uint32_t>> attributes;
    std::unordered_map<uint32_t, uint32_t> indexed;
    std::vector<uint32_t> indexedConstants;
};

static BanjoVertexFetchSplit classifyVertexFetches(const std::vector<uint32_t>& w)
{
    BanjoVertexFetchSplit split;
    std::vector<std::pair<uint32_t, uint32_t>> attributeRegisters;
    bool lastFullIsAttribute = true;
    uint32_t lastFullBuffer = 0;
    const auto afterR0Write = vertexFetchesAfterR0Write(w);
    for (auto& [index, reg] : vertexFetchesByRegister(w))
    {
        const uint32_t d0 = w[index * 3], d1 = w[index * 3 + 1];
        const bool mini = (d1 >> 30) & 0x1;
        if (!mini)
        {
            const uint32_t src = (d0 >> 5) & 0x3F, srcRelative = (d0 >> 11) & 0x1, srcSwizzle = (d0 >> 30) & 0x3;
            lastFullIsAttribute = src == 0 && !srcRelative && srcSwizzle == 0 && !afterR0Write.count(index);
            if (!lastFullIsAttribute)
            {
                const uint32_t constant = ((d0 >> 20) & 0x1F) * 3 + ((d0 >> 25) & 0x3);
                auto it = std::find(split.indexedConstants.begin(), split.indexedConstants.end(), constant);
                lastFullBuffer = uint32_t(it - split.indexedConstants.begin());
                if (it == split.indexedConstants.end())
                {
                    if (split.indexedConstants.size() >= 2)
                        throw std::runtime_error("more than 2 indexed vertex fetch constants");
                    split.indexedConstants.push_back(constant);
                }
            }
        }
        if (lastFullIsAttribute)
            attributeRegisters.emplace_back(index, reg);
        else
            split.indexed.emplace(index, lastFullBuffer);
    }
    uint32_t registersUsed = 0;
    for (auto& [index, reg] : attributeRegisters)
    {
        if (reg >= 16)
            throw std::runtime_error("vertex fetch to a register without a location (>= r16)");
        registersUsed |= 1u << reg;
    }
    uint32_t slotsTaken = 0;
    for (auto& [index, reg] : attributeRegisters)
    {
        uint32_t slot = reg;
        if (slotsTaken & (1u << slot))
        {
            slot = 0;
            while (slot < 16 && ((registersUsed | slotsTaken) & (1u << slot)))
                slot++;
            if (slot >= 16)
                throw std::runtime_error("no free vertex input slot for a repeated fetch register");
        }
        slotsTaken |= 1u << slot;
        split.attributes.emplace_back(index, slot);
    }
    return split;
}

static std::vector<uint32_t> banjoTextureFetchRegisters(const std::vector<uint32_t>& w)
{
    std::vector<uint32_t> registers;
    uint32_t end = uint32_t(w.size() / 3);
    for (uint32_t pair = 0; pair < end && pair * 3 + 2 < w.size(); pair++)
    {
        const uint64_t cf[2] = {
            uint64_t(w[pair * 3]) | (uint64_t(w[pair * 3 + 1] & 0xFFFF) << 32),
            uint64_t(w[pair * 3 + 1] >> 16) | (uint64_t(w[pair * 3 + 2]) << 16) };
        for (uint64_t c : cf)
        {
            const uint32_t opcode = uint32_t(c >> 44) & 0xF;
            if (!((opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14))
                continue;
            const uint32_t address = uint32_t(c) & 0xFFF, count = uint32_t(c >> 12) & 0x7;
            const uint32_t sequence = uint32_t(c >> 16) & 0xFFF;
            if (address != 0)
                end = std::min(end, address);
            for (uint32_t i = 0; i < count; i++)
            {
                const uint32_t index = address + i;
                if (!((sequence >> (i * 2)) & 0x1) || index * 3 + 2 >= w.size())
                    continue;
                const uint32_t d0 = w[index * 3], opcodeFetch = d0 & 0x1F;
                if (opcodeFetch != 1 && opcodeFetch != 19)
                    continue;
                const uint32_t reg = (d0 >> 20) & 0x1F;
                if (std::find(registers.begin(), registers.end(), reg) == registers.end())
                    registers.push_back(reg);
            }
        }
    }
    std::sort(registers.begin(), registers.end());
    return registers;
}

static bool banjoReadsR1First(const std::vector<uint32_t>& w)
{
    uint32_t end = uint32_t(w.size() / 3);
    for (uint32_t pair = 0; pair < end && pair * 3 + 2 < w.size(); pair++)
    {
        const uint64_t cf[2] = {
            uint64_t(w[pair * 3]) | (uint64_t(w[pair * 3 + 1] & 0xFFFF) << 32),
            uint64_t(w[pair * 3 + 1] >> 16) | (uint64_t(w[pair * 3 + 2]) << 16) };
        for (uint64_t c : cf)
        {
            const uint32_t opcode = uint32_t(c >> 44) & 0xF;
            if (!((opcode >= 1 && opcode <= 6) || opcode == 13 || opcode == 14))
                continue;
            const uint32_t address = uint32_t(c) & 0xFFF, count = uint32_t(c >> 12) & 0x7;
            const uint32_t sequence = uint32_t(c >> 16) & 0xFFF;
            if (address != 0)
                end = std::min(end, address);
            for (uint32_t i = 0; i < count; i++)
            {
                const uint32_t index = address + i;
                if (index * 3 + 2 >= w.size())
                    continue;
                const uint32_t w0 = w[index * 3], w2 = w[index * 3 + 2];
                if ((sequence >> (i * 2)) & 0x1)
                {
                    if (((w0 >> 5) & 0x3F) == 1 && !((w0 >> 11) & 0x1))
                        return true;
                    if (((w0 >> 12) & 0x3F) == 1 && !((w0 >> 18) & 0x1))
                        return false;
                }
                else
                {
                    for (uint32_t k = 0; k < 3; k++)
                        if (((w2 >> (29 + k)) & 0x1) && ((w2 >> (k * 8)) & 0x3F) == 1)
                            return true;
                    if (!((w0 >> 15) & 0x1) && (w0 & 0x3F) == 1 && !((w0 >> 6) & 0x1) && ((w0 >> 16) & 0xF))
                        return false;
                    if (!((w0 >> 15) & 0x1) && ((w0 >> 8) & 0x3F) == 1 && !((w0 >> 14) & 0x1) && ((w0 >> 20) & 0xF))
                        return false;
                }
            }
        }
    }
    return false;
}

static constexpr uint32_t BANJO_VS_TEXTURE_SLOTS = 4;
static constexpr uint32_t BANJO_VS_TEXTURE_BYTES = 560;
static constexpr uint32_t BANJO_PS_HIGH_TEXTURE_BYTES = 736;

static uint32_t banjoSlotLocation(uint32_t slot)
{
    return slot < 4 ? 4 + slot : slot < 8 ? 12 + (slot - 4) : slot < 12 ? slot - 8 : 8 + (slot - 12);
}

static bool vertexIndexMayBeRead(const be<uint32_t>* code, uint32_t shaderSize,
                                 const std::unordered_map<uint32_t, uint32_t>& indexedFetches)
{
    union { ControlFlowInstruction controlFlow[2]; struct { uint32_t code0, code1, code2, code3; } w; } cfu;
    uint32_t instrSize = shaderSize;
    for (uint32_t at = 0, word = 0; at < instrSize; at += 12, word += 3)
    {
        cfu.w.code0 = code[word];
        cfu.w.code1 = code[word + 1] & 0xFFFF;
        cfu.w.code2 = (code[word + 1] >> 16) | (code[word + 2] << 16);
        cfu.w.code3 = code[word + 2] >> 16;
        for (auto& cf : cfu.controlFlow)
        {
            uint32_t address = 0;
            switch (cf.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cf.exec.address;
                break;
            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cf.condExec.address;
                break;
            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cf.condExecPred.address;
                break;
            default:
                break;
            }
            if (address != 0)
                instrSize = std::min<uint32_t>(instrSize, address * 12);
        }
    }
    bool uncertain = false;
    for (uint32_t at = 0, word = 0; at < instrSize; at += 12, word += 3)
    {
        cfu.w.code0 = code[word];
        cfu.w.code1 = code[word + 1] & 0xFFFF;
        cfu.w.code2 = (code[word + 1] >> 16) | (code[word + 2] << 16);
        cfu.w.code3 = code[word + 2] >> 16;
        for (auto& cf : cfu.controlFlow)
        {
            uint32_t address = 0, count = 0, sequence = 0;
            bool conditional = uncertain, ends = false;
            switch (cf.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cf.exec.address;
                count = cf.exec.count;
                sequence = cf.exec.sequence;
                ends = cf.opcode == ControlFlowOpcode::ExecEnd;
                break;
            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cf.condExec.address;
                count = cf.condExec.count;
                sequence = cf.condExec.sequence;
                conditional = true;
                break;
            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cf.condExecPred.address;
                count = cf.condExecPred.count;
                sequence = cf.condExecPred.sequence;
                conditional = true;
                break;
            case ControlFlowOpcode::CondJmp:
            case ControlFlowOpcode::LoopStart:
            case ControlFlowOpcode::LoopEnd:
                uncertain = true;
                continue;
            default:
                continue;
            }
            for (uint32_t i = 0; i < count; ++i, sequence >>= 2)
            {
                const uint32_t index = address + i;
                if (size_t(index) * 12 + 12 > shaderSize)
                    return true;
                union { VertexFetchInstruction vertexFetch; TextureFetchInstruction textureFetch; AluInstruction alu;
                        struct { uint32_t code0, code1, code2; } w; } iu;
                iu.w.code0 = code[index * 3];
                iu.w.code1 = code[index * 3 + 1];
                iu.w.code2 = code[index * 3 + 2];
                if (sequence & 0x1)
                {
                    if (iu.vertexFetch.opcode == FetchOpcode::VertexFetch)
                    {
                        if (indexedFetches.count(index) && iu.vertexFetch.srcRegister == 0)
                            return true;
                        if (iu.vertexFetch.dstRegister == 0 && !iu.vertexFetch.dstRegisterAam &&
                            (iu.vertexFetch.dstSwizzle & 7) != 7 && !conditional && !iu.vertexFetch.isPredicated)
                            return false;
                    }
                    else
                    {
                        if (iu.textureFetch.srcRegister == 0)
                            return true;
                        if (iu.textureFetch.dstRegister == 0 && !iu.textureFetch.dstRegisterAm &&
                            (iu.textureFetch.dstSwizzle & 7) != 7 && !conditional && !iu.textureFetch.isPredicated)
                            return false;
                    }
                    continue;
                }
                const AluInstruction& alu = iu.alu;
                const auto reads0 = [](uint32_t select, uint32_t reg) { return select && (reg & 0x3F) == 0; };
                const uint32_t vop = uint32_t(alu.vectorOpcode);
                const bool vectorOneOperand = vop == 8 || vop == 9 || vop == 10 || vop == 19;
                const bool vectorThreeOperands = vop == 11 || vop == 12 || vop == 13 || vop == 14 || vop == 17;
                if (reads0(alu.src1Select, alu.src1Register))
                    return true;
                if (!vectorOneOperand && reads0(alu.src2Select, alu.src2Register))
                    return true;
                if (vectorThreeOperands && reads0(alu.src3Select, alu.src3Register))
                    return true;
                const uint32_t sop = uint32_t(alu.scalarOpcode);
                const bool zeroIdiom = alu.scalarOpcode == AluScalarOpcode::Sgts && alu.src3Negate &&
                                       (alu.src3Register & 0x80) != 0;
                if (sop >= 42 && sop <= 47)
                {
                    const uint32_t reg = (sop & 1) | (alu.src3Select << 1) | (alu.src3Swizzle & 0x3C);
                    if (reg == 0)
                        return true;
                }
                else if (alu.scalarOpcode != AluScalarOpcode::RetainPrev && !zeroIdiom &&
                         reads0(alu.src3Select, alu.src3Register))
                {
                    return true;
                }
                if (!conditional && !alu.isPredicated && !alu.exportData)
                {
                    const bool vectorWrites = vop < 20 || vop == 28;
                    if (vectorWrites && alu.vectorDest == 0 && !alu.vectorDestRelative && (alu.vectorWriteMask & 1))
                        return false;
                    const bool scalarWrites = (sop < 23 || sop == 25 || sop == 26 || sop == 40 || (sop >= 42 && sop <= 49));
                    if (scalarWrites && alu.scalarDest == 0 && !alu.scalarDestRelative && (alu.scalarWriteMask & 1))
                        return false;
                }
            }
            if (ends && !conditional)
                return false;
        }
    }
    return true;
}

static constexpr size_t kBanjoFlatMaxStatements = 24;
static constexpr size_t kBanjoFlatMaxStatementsPs = 12;

static bool banjoFlatIdentifierAllowed(std::string_view id)
{
    if (id.size() >= 2 && id[0] == 'r' && std::all_of(id.begin() + 1, id.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return true;
    if (id.size() >= 2 && id[0] == 'c' && std::all_of(id.begin() + 1, id.end(), [](char c) { return c >= '0' && c <= '9'; }))
        return true;
    static const std::unordered_set<std::string_view> allowed = {
        "ps", "p0", "a0", "banjoVfetchIndex",
        "dot", "saturate", "clamp", "rsqrt", "sqrt", "abs", "max", "min", "exp2", "log2", "floor", "frac", "ceil",
        "trunc", "round", "sign", "isnan", "isinf", "mad", "lerp", "step", "sin", "cos", "exp", "log",
        "int", "uint", "float", "float2", "float3", "float4", "bool", "bool2", "bool3", "bool4",
        "select", "and", "or", "banjoSel", "banjoSel0", "banjoAnd", "banjoOr", "asfloat", "asuint", "asint",
        "FLT_MIN", "FLT_MAX", "banjoVfetch", "banjoVfetchAligned4",
        "BANJO_FLT_LO", "BANJO_FLT_HI",
        "MASSEFFECT_UBO", "g_UboVertex", "g_UboPixel", "vk", "RawBufferLoad", "g_PushConstants",
        "VertexShaderConstants", "PixelShaderConstants",
    };
    return allowed.count(id) != 0;
}

static std::string banjoFlatStatement(std::string_view stmt)
{
    if (stmt.size() < 6 || stmt.back() != ';')
        return {};
    const size_t eq = stmt.find(" = ");
    if (eq == std::string_view::npos)
        return {};
    std::string_view lhs = stmt.substr(0, eq);
    const std::string_view rhs = stmt.substr(eq + 3, stmt.size() - eq - 4);
    const size_t dot = lhs.find('.');
    std::string_view base = lhs.substr(0, dot);
    if (dot != std::string_view::npos)
    {
        const std::string_view mask = lhs.substr(dot + 1);
        if (mask.empty() || mask.size() > 4 || mask.find_first_not_of("xyzw") != std::string_view::npos)
            return {};
    }
    const bool isRegister = base.size() >= 2 && base[0] == 'r' &&
        std::all_of(base.begin() + 1, base.end(), [](char c) { return c >= '0' && c <= '9'; });
    if (!isRegister && base != "ps" && base != "p0" && base != "banjoVfetchIndex")
        return {};
    if (!isRegister && dot != std::string_view::npos)
        return {};
    for (size_t i = 0; i < rhs.size();)
    {
        const char c = rhs[i];
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_')
        {
            size_t j = i;
            while (j < rhs.size() && (std::isalnum(uint8_t(rhs[j])) || rhs[j] == '_'))
                ++j;
            const std::string_view id = rhs.substr(i, j - i);
            const bool member = i > 0 && rhs[i - 1] == '.';
            if (member ? !(id == "v" || id == "VertexShaderConstants" || id == "PixelShaderConstants" ||
                           id.find_first_not_of("xyzw") == std::string_view::npos)
                       : !banjoFlatIdentifierAllowed(id))
                return {};
            i = j;
        }
        else if (c >= '0' && c <= '9')
        {
            while (i < rhs.size() && (std::isalnum(uint8_t(rhs[i])) || rhs[i] == '.'))
                ++i;
        }
        else if (c == '[')
        {
            const size_t close = rhs.find(']', i);
            if (close == std::string_view::npos || close == i + 1)
                return {};
            for (size_t k = i + 1; k < close; ++k)
                if (rhs[k] < '0' || rhs[k] > '9')
                    return {};
            i = close + 1;
        }
        else if (std::strchr(" +-*/<>=!&|?:(),.~^%", c) != nullptr)
            ++i;
        else
            return {};
    }
    return std::string(base);
}

static void banjoFlattenPredicated(std::string& out, size_t from, bool pixel)
{
    const size_t maxStatements = pixel ? kBanjoFlatMaxStatementsPs : kBanjoFlatMaxStatements;
    const char* const bit = pixel ? "SPEC_CONSTANT_PRED_BRANCHES_PS" : "SPEC_CONSTANT_PRED_BRANCHES";
    const char* const what = pixel ? "pixel" : "vertex";
    std::vector<std::string> lines;
    for (size_t at = from; at <= out.size();)
    {
        size_t end = out.find('\n', at);
        if (end == std::string::npos)
            end = out.size();
        lines.emplace_back(out, at, end - at);
        at = end + 1;
    }
    std::string result;
    result.reserve(out.size() - from + out.size() / 4);
    for (size_t i = 0; i < lines.size(); ++i)
    {
        const std::string& line = lines[i];
        const size_t tabs = line.find_first_not_of('\t');
        const std::string_view head = tabs == std::string::npos ? std::string_view() : std::string_view(line).substr(tabs);
        const bool negated = head == "if (!p0)";
        size_t closeAt = 0;
        std::vector<std::string> written;
        bool flatten = false;
        if ((head == "if (p0)" || negated) && i + 1 < lines.size() && lines[i + 1] == line.substr(0, tabs) + "{")
        {
            const std::string inner(tabs + 1, '\t'), close = line.substr(0, tabs) + "}";
            flatten = true;
            size_t j = i + 2;
            for (; j < lines.size() && lines[j] != close; ++j)
            {
                const std::string& body = lines[j];
                if (body.compare(0, inner.size(), inner) != 0 || body.size() == inner.size() || body[inner.size()] == '\t')
                {
                    flatten = false;
                    break;
                }
                const std::string var = banjoFlatStatement(std::string_view(body).substr(inner.size()));
                if (var.empty())
                {
                    flatten = false;
                    break;
                }
                if (std::find(written.begin(), written.end(), var) == written.end())
                    written.push_back(var);
            }
            const size_t statements = j - (i + 2);
            if (j >= lines.size() || statements == 0 || statements > maxStatements)
                flatten = false;
            closeAt = j;
        }
        if (!flatten)
        {
            result += line;
            if (i + 1 < lines.size())
                result += '\n';
            continue;
        }
        const std::string t = line.substr(0, tabs);
        const auto type = [](const std::string& var) {
            return var == "ps" ? "float" : var == "p0" ? "bool" : var == "banjoVfetchIndex" ? "int" : "float4";
        };
        result += t + "{\n";
        result += fmt::format("{}\t// banjo_gpu_pred_select: runs for every {}, kept only where the predicate holds\n", t, what);
        result += t + (negated ? "\tconst bool banjoPred = !p0;\n" : "\tconst bool banjoPred = p0;\n");
        result += fmt::format("{}\t[branch] if (or(banjoPred, (g_SpecConstants() & {}) == 0))\n", t, bit);
        result += t + "\t{\n";
        for (const std::string& var : written)
            result += fmt::format("{}\t\tconst {} banjoKeep_{} = {};\n", t, type(var), var, var);
        for (size_t j = i + 2; j < closeAt; ++j)
            result += "\t" + lines[j] + "\n";
        for (const std::string& var : written)
        {
            if (std::string_view(type(var)) == "float4")
                result += fmt::format("{}\t\t{} = select(bool4(banjoPred, banjoPred, banjoPred, banjoPred), {}, banjoKeep_{});\n",
                    t, var, var, var);
            else
                result += fmt::format("{}\t\t{} = select(banjoPred, {}, banjoKeep_{});\n", t, var, var, var);
        }
        result += t + "\t}\n";
        result += t + "}";
        if (closeAt + 1 < lines.size())
            result += '\n';
        i = closeAt;
    }
    out.replace(from, out.size() - from, result);
}

void ShaderRecompiler::recompile(const uint8_t* shaderData, const std::string_view& include)
{
    const auto shaderContainer = reinterpret_cast<const ShaderContainer*>(shaderData);

    assert((shaderContainer->flags & 0xFFFF0000) == 0x102A0000);
    if (shaderContainer->flags & 0x1)
        out += "#define Sample(s, c) SampleLevel(s, c, 0)\n";
    out += include;
    out += '\n';

    isPixelShader = (shaderContainer->flags & 0x1) == 0;
    const bool precisePosition = precisePositionEnabled(isPixelShader);
    const auto codeMetadata = reinterpret_cast<const Shader*>(shaderData + shaderContainer->shaderOffset);
    const auto validFloatDefinition = [&](const Float4Definition& definition) {
        const uint64_t begin = definition.physicalOffset;
        const uint64_t end = begin + ((uint64_t(definition.count) + 3) / 4) * 16;
        const uint64_t codeBegin = codeMetadata->physicalOffset;
        const uint64_t codeEnd = codeBegin + uint32_t(codeMetadata->size);
        return end <= uint32_t(shaderContainer->physicalSize) &&
            (end <= codeBegin || begin >= codeEnd);
    };

    static const ConstantTableContainer kEmptyConstantTable{};
    const auto constantTableContainer = shaderContainer->constantTableOffset != NULL
        ? reinterpret_cast<const ConstantTableContainer*>(shaderData + shaderContainer->constantTableOffset)
        : &kEmptyConstantTable;
    linkByRegister = shaderContainer->constantTableOffset == NULL ||
        constantTableContainer->constantTable.constants == 0;
    constantTableData = reinterpret_cast<const uint8_t*>(&constantTableContainer->constantTable);
    literalFloat4.clear();
    if (shaderContainer->definitionTableOffset != NULL)
    {
        auto definitions = reinterpret_cast<const DefinitionTable*>(shaderData + shaderContainer->definitionTableOffset)->definitions;
        while (*definitions != 0)
        {
            auto definition = reinterpret_cast<const Float4Definition*>(definitions);
            if (validFloatDefinition(*definition))
                for (uint16_t i = 0; i < (definition->count + 3) / 4; i++)
                    literalFloat4.insert(definition->registerIndex + i - (isPixelShader ? 256 : 0));
            definitions += 2;
        }
    }

    out += "#ifdef __spirv__\n\n";

    std::vector<uint32_t> vsTextureRegisters;
    bool banjoTessDomainShader = false;
    if (!isPixelShader)
    {
        const auto* words = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + codeMetadata->physicalOffset);
        std::vector<uint32_t> microcode(codeMetadata->size / 4);
        for (size_t i = 0; i < microcode.size(); i++)
            microcode[i] = words[i];
        vsTextureRegisters = banjoTextureFetchRegisters(microcode);
        banjoTessDomainShader = banjoReadsR1First(microcode);
        if (vsTextureRegisters.size() > BANJO_VS_TEXTURE_SLOTS)
            throw std::runtime_error("more than 4 texture registers in a vertex shader");
    }
    const auto vsTextureSlot = [&](uint32_t reg) -> int32_t {
        auto it = std::find(vsTextureRegisters.begin(), vsTextureRegisters.end(), reg);
        return it == vsTextureRegisters.end() ? -1 : int32_t(it - vsTextureRegisters.begin());
    };
    const auto defineVsTexture = [&](const std::string_view name, uint32_t slot, uint32_t area = BANJO_VS_TEXTURE_BYTES) {
        const uint32_t b = area + slot * 24;
        for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            println("#define {}_Texture{}DescriptorIndex (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT({}) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {}))",
                name, TEXTURE_DIMENSIONS[j], b + j * 4, b + j * 4);
        println("#define {}_SamplerDescriptorIndex (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT({}) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {}))",
            name, b + 12, b + 12);
        println("#define {}_InvSize (MASSEFFECT_UBO ? float2(MASSEFFECT_SHARED_FLOAT({}), MASSEFFECT_SHARED_FLOAT({})) : vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + {}))",
            name, b + 16, b + 20, b + 16);
    };
    for (uint32_t reg : vsTextureRegisters)
    {
        char name[16];
        std::snprintf(name, sizeof(name), "s%u", reg);
        defineVsTexture(name, uint32_t(vsTextureSlot(reg)));
        println("#define s{0}_Texture1DDescriptorIndex s{0}_Texture2DDescriptorIndex", reg);
    }

#ifdef UNLEASHED_RECOMP
    bool isMetaInstancer = false;
    bool hasIndexCount = false;
#endif

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

    #ifdef UNLEASHED_RECOMP
        if (!isPixelShader)
        {
            if (strcmp(constantName, "g_MtxProjection") == 0)
                hasMtxProjection = true;
            else if (strcmp(constantName, "g_InstanceTypes") == 0)
                isMetaInstancer = true;
            else if (strcmp(constantName, "g_IndexCount") == 0)
                hasIndexCount = true;
        }
        else
        {
            if (strcmp(constantName, "g_MtxPrevInvViewProjection") == 0)
                hasMtxPrevInvViewProjection = true;
        }
    #endif

        switch (constantInfo->registerSet)
        {
        case RegisterSet::Float4:
        {
            const char* shaderName = isPixelShader ? "Pixel" : "Vertex";

            if (constantInfo->registerCount > 1)
            {
                uint32_t tailCount = 256 - constantInfo->registerIndex;

                println("#define {}(INDEX) select((INDEX) < {}, (MASSEFFECT_UBO ? g_Ubo{}.v[{} + min(INDEX, {})] : vk::RawBufferLoad<float4>(g_PushConstants.{}ShaderConstants + ({} + min(INDEX, {})) * 16, 0x10)), 0.0)",
                    constantName, tailCount, shaderName, constantInfo->registerIndex.get(), tailCount - 1,
                    shaderName, constantInfo->registerIndex.get(), tailCount - 1);
            }
            else
            {
                println("#define {} (MASSEFFECT_UBO ? g_Ubo{}.v[{}] : vk::RawBufferLoad<float4>(g_PushConstants.{}ShaderConstants + {}, 0x10))",
                    constantName, shaderName, constantInfo->registerIndex.get(), shaderName, constantInfo->registerIndex * 16);
            }
            
            for (uint16_t j = 0; j < constantInfo->registerCount; j++)
                float4Constants.emplace(constantInfo->registerIndex + j, constantInfo);

            break;
        }

        case RegisterSet::Sampler:
        {
            for (uint16_t reg = 0; reg < std::max<uint16_t>(1, constantInfo->registerCount); reg++)
            {
            const uint32_t registerIndex = constantInfo->registerIndex + reg;
            char fallbackName[16];
            std::snprintf(fallbackName, sizeof(fallbackName), "s%u", registerIndex);
            const char* samplerName = reg == 0 ? constantName : fallbackName;
            if (const int32_t vsSlot = vsTextureSlot(registerIndex); vsSlot >= 0)
            {
                if (reg == 0)
                {
                    defineVsTexture(samplerName, uint32_t(vsSlot));
                    samplers.emplace(registerIndex, constantName);
                }
                continue;
            }
            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            {
                println("#define {}_Texture{}DescriptorIndex (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT({}) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {}))",
                    samplerName, TEXTURE_DIMENSIONS[j], j * 64 + registerIndex * 4, j * 64 + registerIndex * 4);
            }

            println("#define {}_SamplerDescriptorIndex (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT({}) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {}))",
                samplerName, std::size(TEXTURE_DIMENSIONS) * 64 + registerIndex * 4, std::size(TEXTURE_DIMENSIONS) * 64 + registerIndex * 4);

            {
                const uint32_t invBase = 360 + registerIndex * 8;
                println("#define {}_InvSize (MASSEFFECT_UBO ? float2(MASSEFFECT_SHARED_FLOAT({}), MASSEFFECT_SHARED_FLOAT({})) : vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + {}))",
                    samplerName, invBase, invBase + 4, invBase);
            }

            if (reg == 0)
                samplers.emplace(registerIndex, constantName);
            }
            break;
        }

        }
    }

    for (uint32_t reg = 0; reg < 32; reg++)
    {
        if (isPixelShader && (reg == 16 || reg == 17))
        {
            println("#ifndef s{}_SamplerDescriptorIndex", reg);
            char name[16];
            std::snprintf(name, sizeof(name), "s%u", reg);
            defineVsTexture(name, reg - 16, BANJO_PS_HIGH_TEXTURE_BYTES);
            println("#define s{0}_Texture1DDescriptorIndex s{0}_Texture2DDescriptorIndex", reg);
            println("#endif");
            continue;
        }
        println("#ifndef s{}_SamplerDescriptorIndex", reg);
        for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            println("#define s{}_Texture{}DescriptorIndex (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT({}) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {}))",
                reg, TEXTURE_DIMENSIONS[j], j * 64 + reg * 4, j * 64 + reg * 4);
        println("#define s{}_SamplerDescriptorIndex (MASSEFFECT_UBO ? MASSEFFECT_SHARED_UINT({}) : vk::RawBufferLoad<uint>(g_PushConstants.SharedConstants + {}))",
            reg, std::size(TEXTURE_DIMENSIONS) * 64 + reg * 4, std::size(TEXTURE_DIMENSIONS) * 64 + reg * 4);
        println("#define s{0}_Texture1DDescriptorIndex s{0}_Texture2DDescriptorIndex", reg);
        println("#define s{}_InvSize (MASSEFFECT_UBO ? float2(MASSEFFECT_SHARED_FLOAT({}), MASSEFFECT_SHARED_FLOAT({})) : vk::RawBufferLoad<float2>(g_PushConstants.SharedConstants + {}))",
            reg, 360 + reg * 8, 364 + reg * 8, 360 + reg * 8);
        println("#endif");
    }

    out += "\n#else\n\n";

    println("cbuffer {}ShaderConstants : register(b{}, space4)", isPixelShader ? "Pixel" : "Vertex", isPixelShader ? 1 : 0);
    out += "{\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Float4)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

            print("\tfloat4 {}", constantName);

            if (constantInfo->registerCount > 1)
                print("[{}]", constantInfo->registerCount.get());

            println(" : packoffset(c{});", constantInfo->registerIndex.get());

            if (constantInfo->registerCount > 1)
            {
                uint32_t tailCount = 256 - constantInfo->registerIndex;
                println("#define {0}(INDEX) select((INDEX) < {1}, {0}[min(INDEX, {2})], 0.0)", constantName, tailCount, tailCount - 1);
            }
        }
    }

    out += "};\n\n";

    out += "cbuffer SharedConstants : register(b2, space4)\n";
    out += "{\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Sampler)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);

            for (size_t j = 0; j < std::size(TEXTURE_DIMENSIONS); j++)
            {
                println("\tuint {}_Texture{}DescriptorIndex : packoffset(c{}.{});",
                    constantName, TEXTURE_DIMENSIONS[j], j * 4 + constantInfo->registerIndex / 4, SWIZZLES[constantInfo->registerIndex % 4]);
            }

            println("\tuint {}_SamplerDescriptorIndex : packoffset(c{}.{});",
                constantName, 4 * std::size(TEXTURE_DIMENSIONS) + constantInfo->registerIndex / 4, SWIZZLES[constantInfo->registerIndex % 4]);
        }
    }

    out += "\tDEFINE_SHARED_CONSTANTS();\n";
    out += "};\n\n";

    out += "#endif\n";

    for (uint32_t i = 0; i < constantTableContainer->constantTable.constants; i++)
    {
        const auto constantInfo = reinterpret_cast<const ConstantInfo*>(
            constantTableData + constantTableContainer->constantTable.constantInfo + i * sizeof(ConstantInfo));

        if (constantInfo->registerSet == RegisterSet::Bool)
        {
            const char* constantName = reinterpret_cast<const char*>(constantTableData + constantInfo->name);
            println("\t#define {} (1 << {})", constantName, constantInfo->registerIndex + (isPixelShader ? 16 : 0));
            boolConstants.emplace(constantInfo->registerIndex + (isPixelShader ? 128 : 0), constantName);
        }
    }

    out += '\n';

    const auto shader = reinterpret_cast<const Shader*>(shaderData + shaderContainer->shaderOffset);

    out += "#ifndef __spirv__\n";

    if (isPixelShader)
        out += "[shader(\"pixel\")]\n";
    else
        out += "[shader(\"vertex\")]\n";

    out += "#endif\n";

    out += "void main(\n";

    if (isPixelShader)
    {
        out += "\tin float4 iPos : SV_Position,\n";

        for (auto& [usage, usageIndex] : INTERPOLATORS)
            println("\tin float4 i{0}{1} : {2}{1},", USAGE_VARIABLES[uint32_t(usage)], usageIndex, USAGE_SEMANTICS[uint32_t(usage)]);

        out += "#ifdef __spirv__\n";
        out += "\tin bool iFace : SV_IsFrontFace\n";
        out += "#else\n";
        out += "\tin uint iFace : SV_IsFrontFace\n";
        out += "#endif\n";

        auto pixelShader = reinterpret_cast<const PixelShader*>(shader);
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR0)
            out += ",\n\tout float4 oC0 : SV_Target0";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR1)
            out += ",\n\tout float4 oC1 : SV_Target1";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR2)
            out += ",\n\tout float4 oC2 : SV_Target2";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_COLOR3)
            out += ",\n\tout float4 oC3 : SV_Target3";
        if (pixelShader->outputs & PIXEL_SHADER_OUTPUT_DEPTH)
            out += ",\n\tout float oDepth : SV_Depth";
    }
    else
    {
        auto vertexShader = reinterpret_cast<const VertexShader*>(shader);
        std::vector<std::pair<uint32_t, uint32_t>> fetchesByRegister;
        if (linkByRegister)
        {
            const auto* words = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + shader->physicalOffset);
            std::vector<uint32_t> microcode(shader->size / 4);
            for (size_t i = 0; i < microcode.size(); i++)
                microcode[i] = words[i];
            auto split = classifyVertexFetches(microcode);
            fetchesByRegister = std::move(split.attributes);
            indexedFetches = std::move(split.indexed);
        }
        const uint32_t elementCount = linkByRegister ? uint32_t(fetchesByRegister.size()) : uint32_t(vertexShader->vertexElementCount);
        for (uint32_t i = 0; i < elementCount; i++)
        {
            union
            {
                VertexElement vertexElement;
                uint32_t value;
            };

            if (linkByRegister)
            {
                value = 0;
                vertexElement.address = fetchesByRegister[i].first;
                vertexElement.usage = DeclUsage::TexCoord;
                vertexElement.usageIndex = fetchesByRegister[i].second;
            }
            else
                value = vertexShader->vertexElementsAndInterpolators[vertexShader->field18 + i];

            const char* usageType = USAGE_TYPES[uint32_t(vertexElement.usage)];

        #ifdef UNLEASHED_RECOMP
            if ((vertexElement.usage == DeclUsage::TexCoord && vertexElement.usageIndex == 2 && isMetaInstancer) ||
                (vertexElement.usage == DeclUsage::Position && vertexElement.usageIndex == 1))
            {
                usageType = "uint4";
            }
        #endif

            out += '\t';

            if (linkByRegister)
                print("[[vk::location({})]] ", banjoSlotLocation(uint32_t(vertexElement.usageIndex)));
            else
            for (auto& usageLocation : USAGE_LOCATIONS)
            {
                if (usageLocation.usage == vertexElement.usage && usageLocation.usageIndex == vertexElement.usageIndex)
                {
                    print("[[vk::location({})]] ", usageLocation.location);
                    break;
                }
            }

            println("in {0} i{1}{2} : {3}{2},", usageType, USAGE_VARIABLES[uint32_t(vertexElement.usage)],
                uint32_t(vertexElement.usageIndex), USAGE_SEMANTICS[uint32_t(vertexElement.usage)]);

            vertexElements.emplace(uint32_t(vertexElement.address), vertexElement);
        }

    #ifdef UNLEASHED_RECOMP
        if (hasIndexCount)
        {
            out += "\tin uint iVertexId : SV_VertexID,\n";
            out += "\tin uint iInstanceId : SV_InstanceID,\n";
        }
    #else
        out += "\tin uint iVertexId : SV_VertexID,\n";
    #endif

        out += precisePosition ? "\t[[vk::ext_decorate(18)]] out precise float4 oPos : SV_Position" : "\tout float4 oPos : SV_Position";

        for (auto& [usage, usageIndex] : INTERPOLATORS)
            print(",\n\tout float4 banjo_o{0}{1} : {2}{1}", USAGE_VARIABLES[uint32_t(usage)], usageIndex, USAGE_SEMANTICS[uint32_t(usage)]);
    }

    out += ")\n";
    out += "{\n";

#ifdef UNLEASHED_RECOMP
    if (hasMtxProjection)
    {
        specConstantsMask |= SPEC_CONSTANT_REVERSE_Z;

        out += "\toPos = 0.0;\n";

        out += "\tfloat4x4 mtxProjection = float4x4(g_MtxProjection(0), g_MtxProjection(1), g_MtxProjection(2), g_MtxProjection(3));\n";
        out += "\tfloat4x4 mtxProjectionReverseZ = mul(mtxProjection, float4x4(1, 0, 0, 0, 0, 1, 0, 0, 0, 0, -1, 0, 0, 0, 1, 1));\n";

        out += "\t[unroll] for (int iterationIndex = 0; iterationIndex < 2; iterationIndex++)\n";
        out += "\t{\n";
    }
#endif

    if (shaderContainer->definitionTableOffset != NULL)
    {
        auto definitionTable = reinterpret_cast<const DefinitionTable*>(shaderData + shaderContainer->definitionTableOffset);
        auto definitions = definitionTable->definitions;
        while (*definitions != 0)
        {
            auto definition = reinterpret_cast<const Float4Definition*>(definitions);
            if (!validFloatDefinition(*definition))
            {
                println("\t// Relocated definition c{}: read the guest registers, not overlapping microcode.",
                    definition->registerIndex - (isPixelShader ? 256 : 0));
                definitions += 2;
                continue;
            }
            auto value = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + definition->physicalOffset);
            for (uint16_t i = 0; i < (definition->count + 3) / 4; i++)
            {
                uint32_t mask = 0;
                for (uint32_t k = 0; k < 4; ++k)
                    if (value[k].get() & 0xFFFu) mask |= 1u << k;
                const uint32_t reg = definition->registerIndex + i - (isPixelShader ? 256 : 0);
                if (mask && reg < 256)
                    println("\tfloat4 c{} = BANJO_LITERAL_{}({}, 0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}, {});", reg,
                        isPixelShader ? "PS" : "VS", reg, value[0].get(), value[1].get(), value[2].get(), value[3].get(), mask);
                else
                    println("\tfloat4 c{} = asfloat(uint4(0x{:X}, 0x{:X}, 0x{:X}, 0x{:X}));",
                        reg, value[0].get(), value[1].get(), value[2].get(), value[3].get());

                value += 4;
            }
            definitions += 2;
        }
        ++definitions;
        while (*definitions != 0)
        {
            auto definition = reinterpret_cast<const Int4Definition*>(definitions);
            for (uint16_t i = 0; i < definition->count; i++)
            {
                union Bytes4
                {
                    uint32_t value;
                    struct { int8_t x, y, z, w; } b;
                } u;

                u.value = definition->values[i].get();

                println("\tint4 i{} = int4({}, {}, {}, {});",
                    (definition->registerIndex - 8992) / 4 + i, u.b.x, u.b.y, u.b.z, u.b.w);
            }
            definitions += 2;
            definitions += definition->count;
        }

        out += "\n";
    }

    bool printedRegisters[32]{};

    if (linkByRegister && !isPixelShader)
    {
        for (uint32_t i = 0; i < 16; i++)
            interpolators.emplace(i, fmt::format("oTexCoord{}", i));
    }

    uint32_t interpolatorCount = (shader->interpolatorInfo >> 5) & 0x1F;

    for (uint32_t i = 0; i < interpolatorCount; i++)
    {
        union
        {
            Interpolator interpolator;
            uint32_t value;
        };
    
        if (isPixelShader)
        {
            value = reinterpret_cast<const PixelShader*>(shader)->interpolators[i];
            if (linkByRegister)
                println("\tfloat4 r{0} = iTexCoord{0};", uint32_t(interpolator.reg));
            else
                println("\tfloat4 r{} = i{}{};", uint32_t(interpolator.reg), USAGE_VARIABLES[uint32_t(interpolator.usage)], uint32_t(interpolator.usageIndex));
            printedRegisters[interpolator.reg] = true;
        }
        else
        {
            auto vertexShader = reinterpret_cast<const VertexShader*>(shader);
            value = vertexShader->vertexElementsAndInterpolators[vertexShader->field18 + vertexShader->vertexElementCount + i];
            if (!linkByRegister)
                interpolators.emplace(i, fmt::format("o{}{}", USAGE_VARIABLES[uint32_t(interpolator.usage)], uint32_t(interpolator.usageIndex)));
        }
    }

    if (!isPixelShader)
    {
    #ifdef UNLEASHED_RECOMP
        if (!hasMtxProjection)
            out += "\toPos = 0.0;\n";
    #endif

        for (auto& [usage, usageIndex] : INTERPOLATORS)
        {
            if (linkByRegister)
                println("\tfloat4 o{}{} = float4(0.0, 0.0, 0.0, 1.0);", USAGE_VARIABLES[uint32_t(usage)], usageIndex);
            else
                println("\tfloat4 o{}{} = 0.0;", USAGE_VARIABLES[uint32_t(usage)], usageIndex);
        }

        out += "\n";
    }

    for (size_t i = 0; i < 32; i++)
    {
        if (!printedRegisters[i])
        {
            if (precisePosition) print("\tprecise float4 r{} = ", i);
            else print("\tfloat4 r{} = ", i);
            if (isPixelShader && i == ((shader->fieldC >> 8) & 0xFF))
            {
                out += "float4((iPos.xy - 0.5) * float2(iFace ? 1.0 : -1.0, 1.0), 0.0, 0.0);\n";
            }
        #ifdef UNLEASHED_RECOMP
            else if (!isPixelShader && hasIndexCount && i == 0)
            {
                out += "float4(iVertexId + g_IndexCount.x * iInstanceId, 0.0, 0.0, 0.0);\n";
            }
        #else
            else if (!isPixelShader && i == 0 && !vertexIndexMayBeRead(
                reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + shader->physicalOffset),
                shader->size, indexedFetches))
            {
                specConstantsMask |= SPEC_CONSTANT_VERTEX_INDEX_UNUSED;
                out += "(g_SpecConstants() & SPEC_CONSTANT_VERTEX_INDEX_UNUSED) != 0 ? float4(0.0, 0.0, 0.0, 0.0) : "
                       "float4(float(iVertexId + g_VertexIndexBase), 0.0, 0.0, 0.0);\n";
            }
            else if (!isPixelShader && i == 0)
            {
                out += "float4(float(iVertexId + g_VertexIndexBase), 0.0, 0.0, 0.0);\n";
            }
        #endif
            else
            {
                out += "0.0;\n";
            }
        }
    }

    if (!isPixelShader && banjoTessDomainShader)
        out += "\tif (g_TessLevel != 0u) banjoTessDomain(iVertexId, r0, r1);\n";
    out += "\tint a0 = 0;\n";
    out += "\tint banjoNextA0 = 0;\n";
    out += "\tint aL = 0;\n";
    if (!isPixelShader)
        out += "\tfloat4 oUnused = 0.0;\n\tfloat4 oPts = 0.0;\n"
               "\tfloat4 eA = 0.0;\n\tfloat4 eM0 = 0.0;\n\tfloat4 eM1 = 0.0;\n\tfloat4 eM2 = 0.0;\n"
               "\tfloat4 eM3 = 0.0;\n\tfloat4 eM4 = 0.0;\n\tuint eMWritten = 0u;\n";
    if (isPixelShader && (reinterpret_cast<const PixelShader*>(shader)->outputs & PIXEL_SHADER_OUTPUT_DEPTH))
        out += "\tfloat4 oDepth4 = 0.0;\n";
    if (!isPixelShader)
        out += "\tint banjoVfetchIndex = 0;\n";
    out += "\tbool p0 = false;\n";
    out += precisePosition ? "\tprecise float ps = 0.0;\n" : "\tfloat ps = 0.0;\n";
    if (isPixelShader)
    {
#ifdef UNLEASHED_RECOMP
        out += "\tfloat2 pixelCoord = 0.0;\n";
#endif
        out += "\tCubeMapData cubeMapData = (CubeMapData)0;\n";
    }

    const be<uint32_t>* code = reinterpret_cast<const be<uint32_t>*>(shaderData + shaderContainer->virtualSize + shader->physicalOffset);

    union ControlFlowWords
    {
        ControlFlowInstruction controlFlow[2];
        struct { uint32_t code0, code1, code2, code3; } w;
    } cfu;
    uint32_t& code0 = cfu.w.code0;
    uint32_t& code1 = cfu.w.code1;
    uint32_t& code2 = cfu.w.code2;
    uint32_t& code3 = cfu.w.code3;

    auto controlFlowCode = code;
    uint32_t instrAddress = 0;
    uint32_t instrSize = shader->size;
    bool simpleControlFlow = true;
    bool forwardOnlyControlFlow = true;
    uint32_t scanPc = 0;
    std::unordered_map<uint32_t, std::pair<bool, uint32_t>> scanJumps;
    std::unordered_set<uint32_t> scanConditionalReturns, scanReturns;

    while (instrAddress < instrSize)
    {
        code0 = controlFlowCode[0];
        code1 = controlFlowCode[1] & 0xFFFF;
        code2 = (controlFlowCode[1] >> 16) | (controlFlowCode[2] << 16);
        code3 = controlFlowCode[2] >> 16;

        for (auto& cfInstr : cfu.controlFlow)
        {
            uint32_t address = 0;

            switch (cfInstr.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cfInstr.exec.address;
                if (cfInstr.opcode == ControlFlowOpcode::ExecEnd)
                    scanReturns.insert(scanPc);
                break;

            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cfInstr.condExec.address;
                if (cfInstr.opcode == ControlFlowOpcode::CondExecEnd ||
                    cfInstr.opcode == ControlFlowOpcode::CondExecPredCleanEnd)
                    scanConditionalReturns.insert(scanPc);
                break;

            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cfInstr.condExecPred.address;
                if (cfInstr.opcode == ControlFlowOpcode::CondExecPredEnd)
                    scanConditionalReturns.insert(scanPc);
                break;

            case ControlFlowOpcode::CondJmp:
            {
                if (cfInstr.condJmp.isUnconditional || cfInstr.condJmp.direction)
                    simpleControlFlow = false;
                else
                    ++ifEndLabels[cfInstr.condJmp.address];

                if (uint32_t(cfInstr.condJmp.address) <= scanPc)
                    forwardOnlyControlFlow = false;
                scanJumps[scanPc] = {bool(cfInstr.condJmp.isUnconditional), uint32_t(cfInstr.condJmp.address)};
                break;
            }

            case ControlFlowOpcode::LoopStart:
            case ControlFlowOpcode::LoopEnd:
                forwardOnlyControlFlow = false;
                break;
            }

            if (address != 0)
                instrSize = std::min<uint32_t>(instrSize, address * 12);
            ++scanPc;
        }

        controlFlowCode += 3;
        instrAddress += 12;
    }

    /*
     * Mass Effect: forward-only jumps without loops are emitted as straight-line code: each CF
     * instruction runs under `if (skipTo <= its index)` and a jump sets skipTo to its target.
     * Exactly the same order and semantics as the pc dispatcher below, without its loop and switch.
     * The dispatcher made the skinned VS cost ~5 us per vertex on the Switch (NVK/Maxwell): every
     * case went back through the loop header, so nothing stayed in registers across the 80+ cases.
     * Like the explicit dispatch, it has no switch fall-through either (the Metal concern below).
     */
    bool skipControlFlow = !simpleControlFlow && forwardOnlyControlFlow;

    std::unordered_map<uint32_t, uint32_t> structuredCloseAt;
    std::unordered_set<uint32_t> structuredElseAt;
    uint32_t structuredOpenAtEnd = 0;
    bool structured = false;
    const uint32_t cfCount = (instrSize / 12) * 2;
    if (skipControlFlow)
    {
        struct Region { uint32_t end; bool isElse; uint32_t opener; };
        std::vector<Region> stack;
        std::vector<std::vector<std::pair<uint32_t, bool>>> guards(cfCount);
        structured = true;
        for (uint32_t p = 0; p < cfCount && structured; ++p)
        {
            while (!stack.empty() && stack.back().end == p)
            {
                stack.pop_back();
                ++structuredCloseAt[p];
            }
            for (const Region& r : stack)
                guards[p].push_back({r.opener, r.isElse});
            const auto j = scanJumps.find(p);
            if (j == scanJumps.end())
                continue;
            const bool unconditional = j->second.first;
            const uint32_t target = j->second.second;
            if (target <= p)
            {
                structured = false;
            }
            else if (!unconditional)
            {
                if (!stack.empty() && target > stack.back().end)
                    structured = false;
                else
                    stack.push_back({target, false, p});
            }
            else if (stack.empty() || stack.back().end != p + 1 || stack.back().isElse || target <= p + 1 ||
                     (stack.size() >= 2 && target > stack[stack.size() - 2].end))
            {
                structured = false;
            }
            else
            {
                stack.back().end = target;
                stack.back().isElse = true;
                structuredElseAt.insert(p + 1);
            }
        }
        structuredOpenAtEnd = uint32_t(stack.size());

        std::vector<uint32_t> decisions;
        for (uint32_t p = 0; p < cfCount; ++p)
        {
            const auto j = scanJumps.find(p);
            if ((j != scanJumps.end() && !j->second.first) || scanConditionalReturns.count(p))
                decisions.push_back(p);
        }
        if (structured && decisions.size() > 20)
            structured = false;
        for (uint64_t outcome = 0; structured && outcome < (uint64_t(1) << decisions.size()); ++outcome)
        {
            const auto taken = [&](uint32_t p) {
                for (size_t k = 0; k < decisions.size(); ++k)
                    if (decisions[k] == p)
                        return ((outcome >> k) & 1) != 0;
                return false;
            };
            std::vector<uint32_t> skipRun, structuredRun;
            uint32_t skipTo = 0;
            for (uint32_t p = 0; p < cfCount; ++p)
            {
                if (skipTo > p)
                    continue;
                skipRun.push_back(p);
                if (scanReturns.count(p) || (scanConditionalReturns.count(p) && taken(p)))
                    break;
                const auto j = scanJumps.find(p);
                if (j != scanJumps.end() && (j->second.first || taken(p)))
                    skipTo = j->second.second;
            }
            for (uint32_t p = 0; p < cfCount; ++p)
            {
                bool runs = true;
                for (const auto& [opener, inElse] : guards[p])
                    runs = runs && (taken(opener) == inElse);
                if (!runs)
                    continue;
                structuredRun.push_back(p);
                if (scanReturns.count(p) || (scanConditionalReturns.count(p) && taken(p)))
                    break;
            }
            if (skipRun != structuredRun)
            {
                structured = false;
                fprintf(stderr, "sa2_gpu_structured_cf: outcome %llu runs other CF instructions: skipTo form only\n",
                        (unsigned long long)outcome);
            }
        }
    }

    const int emitPasses = structured ? 2 : 1;
    bool structuredPass = false;
    uint32_t cfIndentation = 1;
    uint32_t pc = 0;
    for (int emitPass = 0; emitPass < emitPasses; ++emitPass)
    {
    if (structured)
    {
        predOpen_ = -1;
        predGuaranteed_ = -1;
        markClosing_ = closingEnd_ = std::string::npos;
        cfIndentation = 2;
        indentation = 2;
        if (emitPass == 0)
        {
            specConstantsMask |= SPEC_CONSTANT_STRUCTURED_CF;
            out += "\n\t[branch] if (g_SpecConstants() & SPEC_CONSTANT_STRUCTURED_CF)\n\t{\n";
            simpleControlFlow = true;
            skipControlFlow = false;
            structuredPass = true;
        }
        else
        {
            out += "\t}\n\telse\n\t{\n\t\tuint skipTo = 0;\n";
            simpleControlFlow = false;
            skipControlFlow = true;
            structuredPass = false;
        }
    }
    else if (simpleControlFlow)
    {
        out += '\n';
        indentation = 1;
    }
    else if (skipControlFlow)
    {
        out += "\n\tuint skipTo = 0;\n";
        indentation = 1;
    }
    else
    {
        out += "\n\tuint pc = 0;\n";
        out += "\twhile (true)\n";
        out += "\t{\n";
        out += "\t\tswitch (pc)\n";
        out += "\t\t{\n";
    }

    controlFlowCode = code;
    instrAddress = 0;
    pc = 0;

    while (instrAddress < instrSize)
    {
        code0 = controlFlowCode[0];
        code1 = controlFlowCode[1] & 0xFFFF;
        code2 = (controlFlowCode[1] >> 16) | (controlFlowCode[2] << 16);
        code3 = controlFlowCode[2] >> 16;

        for (auto& cfInstr : cfu.controlFlow)
        {
            if (skipControlFlow)
            {
                indentation = cfIndentation;
                indent();
                println("if (skipTo <= {})", pc);
                indent();
                out += "{\n";
                ++indentation;
            }
            else if (!simpleControlFlow)
            {
                indentation = 3;
                println("\t\tcase {}:", pc);
            }
            else if (structuredPass)
            {
                if (const auto closes = structuredCloseAt.find(pc); closes != structuredCloseAt.end())
                {
                    for (uint32_t i = 0; i < closes->second; i++)
                    {
                        --indentation;
                        indent();
                        out += "}\n";
                    }
                }
                if (structuredElseAt.count(pc))
                {
                    --indentation;
                    indent();
                    out += "}\n";
                    indent();
                    out += "else\n";
                    indent();
                    out += "{\n";
                    ++indentation;
                }
            }
            else
            {
                auto findResult = ifEndLabels.find(pc);
                if (findResult != ifEndLabels.end())
                {
                    for (uint32_t i = 0; i < findResult->second; i++)
                    {
                        --indentation;
                        indent();
                        out += "}\n";
                    }
                }
            }

            ++pc;

            uint32_t address = 0;
            uint32_t count = 0;
            uint32_t sequence = 0;
            bool shouldReturn = false;
            bool shouldCloseCurlyBracket = false;
            int conditionPredicateCf = -1;

            closePredicate();

            switch (cfInstr.opcode)
            {
            case ControlFlowOpcode::Exec:
            case ControlFlowOpcode::ExecEnd:
                address = cfInstr.exec.address;
                count = cfInstr.exec.count;
                sequence = cfInstr.exec.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::ExecEnd);
                break;

            case ControlFlowOpcode::CondExec:
            case ControlFlowOpcode::CondExecEnd:
            case ControlFlowOpcode::CondExecPredClean:
            case ControlFlowOpcode::CondExecPredCleanEnd:
                address = cfInstr.condExec.address;
                count = cfInstr.condExec.count;
                sequence = cfInstr.condExec.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::CondExecEnd || cfInstr.opcode == ControlFlowOpcode::CondExecPredCleanEnd);
                {
                    const auto boolean = boolConstants.find(cfInstr.condExec.boolAddress);
                    indent();
                    if (boolean == boolConstants.end())
                        println("if (BANJO_BOOL({}) {}= 0)", uint32_t(cfInstr.condExec.boolAddress), cfInstr.condExec.condition ? "!" : "=");
                    else
                        println("if ((g_Booleans & {}) {}= 0)", boolean->second, cfInstr.condExec.condition ? "!" : "=");
                    indent();
                    out += "{\n";
                    ++indentation;
                    shouldCloseCurlyBracket = true;
                }
                break;

            case ControlFlowOpcode::CondExecPred:
            case ControlFlowOpcode::CondExecPredEnd:
                address = cfInstr.condExecPred.address;
                count = cfInstr.condExecPred.count;
                sequence = cfInstr.condExecPred.sequence;
                shouldReturn = (cfInstr.opcode == ControlFlowOpcode::CondExecPredEnd);
                conditionPredicateCf = cfInstr.condExecPred.condition ? 1 : 0;
                if (!reopenClosing(conditionPredicateCf))
                {
                    indent();
                    println("if ({}p0)", conditionPredicateCf ? "" : "!");
                    indent();
                    out += "{\n";
                    ++indentation;
                }
                shouldCloseCurlyBracket = true;
                predGuaranteed_ = conditionPredicateCf;
                break;

            case ControlFlowOpcode::LoopStart:
                if (simpleControlFlow)
                {
                    indent();
                #ifdef UNLEASHED_RECOMP
                    print("[unroll] ");
                #endif
                    println("for (aL = 0; aL < i{}.x; aL++)", uint32_t(cfInstr.loopStart.loopId));
                    indent();
                    out += "{\n";
                    ++indentation;
                }
                else 
                {
                    out += "\t\t\taL = 0;\n";
                }
                break;

            case ControlFlowOpcode::LoopEnd:
                if (simpleControlFlow)
                {
                    --indentation;
                    indent();
                    out += "}\n";
                }
                else
                {
                    out += "\t\t\t++aL;\n";
                    println("\t\t\tif (aL < i{}.x)", uint32_t(cfInstr.loopEnd.loopId));
                    out += "\t\t\t{\n";
                    println("\t\t\t\tpc = {};", uint32_t(cfInstr.loopEnd.address));
                    out += "\t\t\t\tcontinue;\n";
                    out += "\t\t\t}\n";
                }
                break;

            case ControlFlowOpcode::CondJmp:
            {
                if (cfInstr.condJmp.isUnconditional && structuredPass)
                {
                }
                else if (cfInstr.condJmp.isUnconditional)
                {
                    assert(!simpleControlFlow);
                    if (skipControlFlow)
                    {
                        indent();
                        println("skipTo = {};", uint32_t(cfInstr.condJmp.address));
                    }
                    else
                    {
                        println("\t\t\tpc = {};", uint32_t(cfInstr.condJmp.address));
                        out += "\t\t\tcontinue;\n";
                    }
                }
                else
                {
                    indent();
                    if (cfInstr.condJmp.isPredicated)
                    {
                        println("if ({}p0)", cfInstr.condJmp.condition ^ simpleControlFlow ? "" : "!");
                    }
                    else
                    {
                        auto findResult = boolConstants.find(cfInstr.condJmp.boolAddress);
                        if (findResult != boolConstants.end())
                            println("if ((g_Booleans & {}) {}= 0)", findResult->second, cfInstr.condJmp.condition ^ simpleControlFlow ? "!" : "=");
                        else
                            println("if (BANJO_BOOL({}) {}= 0)", uint32_t(cfInstr.condJmp.boolAddress), cfInstr.condJmp.condition ^ simpleControlFlow ? "!" : "=");
                    }

                    if (simpleControlFlow)
                    {
                        indent();
                        out += "{\n";
                        ++indentation;
                    }
                    else if (skipControlFlow)
                    {
                        indent();
                        out += "{\n";
                        indent();
                        println("\tskipTo = {};", uint32_t(cfInstr.condJmp.address));
                        indent();
                        out += "}\n";
                    }
                    else
                    {
                        out += "\t\t\t{\n";
                        println("\t\t\t\tpc = {};", uint32_t(cfInstr.condJmp.address));
                        out += "\t\t\t\tcontinue;\n";
                        out += "\t\t\t}\n";
                    }
                }
                break;
            }
            }

            auto instructionCode = code + address * 3;
            
            for (uint32_t i = 0; i < count; i++)
            {
                union InstrWords
                {
                    VertexFetchInstruction vertexFetch;
                    TextureFetchInstruction textureFetch;
                    AluInstruction alu;
                    struct { uint32_t code0, code1, code2; } w;
                } iu;
                VertexFetchInstruction& vertexFetch = iu.vertexFetch;
                TextureFetchInstruction& textureFetch = iu.textureFetch;
                AluInstruction& alu = iu.alu;

                iu.w.code0 = instructionCode[0];
                iu.w.code1 = instructionCode[1];
                iu.w.code2 = instructionCode[2];
            
                if ((sequence & 0x1) != 0)
                {
                    if (vertexFetch.opcode == FetchOpcode::VertexFetch)
                    {
                        recompile(vertexFetch, address + i);
                    }
                    else
                    {
                    #ifdef UNLEASHED_RECOMP
                        if (textureFetch.constIndex == 10)
                        {
                            specConstantsMask |= SPEC_CONSTANT_BICUBIC_GI_FILTER;

                            indent();
                            out += "if (g_SpecConstants() & SPEC_CONSTANT_BICUBIC_GI_FILTER)";
                            indent();
                            out += '{';

                            ++indentation;
                            recompile(textureFetch, true);
                            --indentation;

                            indent();
                            out += "}";
                            indent();
                            out += "else";
                            indent();
                            out += '{';

                            ++indentation;
                            recompile(textureFetch, false);
                            --indentation;

                            indent();
                            out += '}';
                        }
                        else
                    #endif
                        {
                            recompile(textureFetch, false);
                        }
                    }
                }
                else
                {
                    recompile(alu);
                }
            
                sequence >>= 2;
                instructionCode += 3;
            }

            closePredicate();

            if (shouldReturn)
            {
                if (isPixelShader)
                {
                    if (reinterpret_cast<const PixelShader*>(shader)->outputs & PIXEL_SHADER_OUTPUT_DEPTH)
                    {
                        indent();
                        out += "oDepth = oDepth4.x;\n";
                    }
                    specConstantsMask |= SPEC_CONSTANT_ALPHA_TEST;

                    indent();
                    out += "[branch] if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TEST)";
                    indent();
                    out += '{';

                    indent();
                    out += "\tclip(alphaTestValue(oC0.w));\n";

                    indent();
                    out += "}";

                #ifdef UNLEASHED_RECOMP
                    specConstantsMask |= SPEC_CONSTANT_ALPHA_TO_COVERAGE;

                    indent();
                    out += "else if (g_SpecConstants() & SPEC_CONSTANT_ALPHA_TO_COVERAGE)";
                    indent();
                    out += '{';

                    indent();
                    out += "\toC0.w *= 1.0 + computeMipLevel(pixelCoord) * 0.25;\n";
                    indent();
                    out += "\toC0.w = 0.5 + (oC0.w - g_AlphaThreshold) / max(fwidth(oC0.w), 1e-6);\n";

                    indent();
                    out += '}';
                #endif
                #ifndef UNLEASHED_RECOMP
                    specConstantsMask |= SPEC_CONSTANT_BLEND_SKIP_ALPHA | SPEC_CONSTANT_BLEND_SKIP_ZERO;
                    out += "\n";
                    indent();
                    out += "if ((g_SpecConstants() & SPEC_CONSTANT_BLEND_SKIP_ALPHA) != 0 && oC0.w <= 0.0) discard;\n";
                    indent();
                    out += "if ((g_SpecConstants() & SPEC_CONSTANT_BLEND_SKIP_ZERO) != 0 && all(oC0 <= 0.0)) discard;\n";
                #endif
                }
                else
                {
                #ifdef UNLEASHED_RECOMP
                    if (!hasMtxProjection)
                #endif
                    {
                        out += "\toPos.xy = oPos.xy * g_NdcScale + g_NdcOffset * oPos.w;\n";
                        out += "\toPos.xy += g_HalfPixelOffset * oPos.w;\n";
                    }
                    out += "\tif (oPts.z != 0.0) oPos = asfloat(uint4(0x7FC00000u, 0x7FC00000u, 0x7FC00000u, 0x7FC00000u));\n";
                    out += "\tbanjoMemexportStore(eA, eM0, eM1, eM2, eM3, eM4, eMWritten);\n";
                    for (size_t l = 0; l < std::size(INTERPOLATORS); ++l)
                        println("\tif (BANJO_PS_READS({0})) banjo_o{1}{2} = o{1}{2}; else if (BANJO_OUTPUTS_WRITE_ZERO) banjo_o{1}{2} = 0.0;",
                                l, USAGE_VARIABLES[uint32_t(INTERPOLATORS[l].first)], INTERPOLATORS[l].second);
                }

                if (simpleControlFlow || skipControlFlow)
                {
                    indent();
                #ifdef UNLEASHED_RECOMP
                    if (hasMtxProjection)
                    {
                        out += "continue;\n";
                    }
                    else
                #endif
                    {
                        out += "return;\n";
                    }
                }
                else
                {
                    out += "\t\t\tbreak;\n";
                }
            }

            if (shouldCloseCurlyBracket)
            {
                --indentation;
                const size_t markKeyCf = out.size();
                indent();
                out += "}\n";
                noteClosingCf(markKeyCf, shouldReturn ? -1 : conditionPredicateCf);
            }
            predGuaranteed_ = -1;  // end of the EXEC block: it no longer guarantees anything
            // Do not rely on implicit switch fall-through for complex Xenos control flow. Large skinned
            // vertex shaders produce dozens of cases, and the Vulkan -> Metal path may lower the long
            // fall-through chain incorrectly. Dispatching the next CF instruction explicitly is exactly
            // equivalent, and also makes every case a closed basic block in SPIR-V/MSL.
            if (skipControlFlow)
            {
                --indentation;
                indent();
                out += "}\n";
            }
            else if (!simpleControlFlow && !shouldReturn)
            {
                println("\t\t\tpc = {};", pc);
                out += "\t\t\tcontinue;\n";
            }
        }

        controlFlowCode += 3;
        instrAddress += 12;
    }

    if (structuredPass)
    {
        for (uint32_t i = 0; i < structuredOpenAtEnd; i++)
        {
            --indentation;
            indent();
            out += "}\n";
        }
    }
    if (!simpleControlFlow && !skipControlFlow)
    {
        out += "\t\t\tbreak;\n";
        out += "\t\t}\n";
        out += "\t\tbreak;\n";
        out += "\t}\n";
    }
    }
    if (structured)
        out += "\t}\n";

#ifdef UNLEASHED_RECOMP
    if (hasMtxProjection)
        out += "\t}\n";

    if (!isPixelShader && hasMtxProjection)
        out += "\toPos.xy += g_HalfPixelOffset * oPos.w;\n";
#endif

#ifdef MASSEFFECT_RECOMP
    {
        const size_t mainAt = out.rfind("void main(\n");
        if (mainAt != std::string::npos)
            banjoFlattenPredicated(out, mainAt, isPixelShader);
    }
#endif

    out += "}";
}
