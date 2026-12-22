#pragma once
#include <unordered_set>

#include "shader.h"
#include "shader_code.h"

struct StringBuffer
{
    std::string out;

    template<class... Args>
    void print(fmt::format_string<Args...> fmt, Args&&... args)
    {
        fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
    }

    template<class... Args>
    void println(fmt::format_string<Args...> fmt, Args&&... args)
    {
        fmt::vformat_to(std::back_inserter(out), fmt.get(), fmt::make_format_args(args...));
        out += '\n';
    }
};

struct ShaderRecompiler : StringBuffer
{
    uint32_t indentation = 0;
    bool isPixelShader = false;
    bool linkByRegister = false;
    const uint8_t* constantTableData = nullptr;
    std::unordered_map<uint32_t, VertexElement> vertexElements;
    std::unordered_map<uint32_t, uint32_t> indexedFetches;
    std::unordered_map<uint32_t, std::string> interpolators;
    std::unordered_map<uint32_t, const ConstantInfo*> float4Constants;
    std::unordered_map<uint32_t, const char*> boolConstants;
    std::unordered_map<uint32_t, const char*> samplers;
    std::unordered_set<uint32_t> literalFloat4;
    std::unordered_map<uint32_t, uint32_t> ifEndLabels;
    uint32_t specConstantsMask = 0;

#ifdef UNLEASHED_RECOMP
    bool hasMtxProjection = false;
    bool hasMtxPrevInvViewProjection = false;
#endif

    void indent()
    {
        for (uint32_t i = 0; i < indentation; i++)
            out += '\t';
    }

    int predOpen_ = -1;

    size_t markClosing_ = std::string::npos;
    size_t closingEnd_ = std::string::npos;
    int closingCondition_ = -1;

    bool reopenClosing(int want)
    {
        if (predOpen_ >= 0 || closingCondition_ != want)
            return false;
        if (closingEnd_ == std::string::npos || closingEnd_ != out.size())
            return false;
        out.resize(markClosing_);
        ++indentation;
        markClosing_ = closingEnd_ = std::string::npos;
        return true;
    }

    void noteClosingCf(size_t markKey, int condition)
    {
        if (condition >= 0 && predGuaranteed_ == condition)
        {
            markClosing_ = markKey;
            closingEnd_ = out.size();
            closingCondition_ = condition;
        }
        else
        {
            markClosing_ = closingEnd_ = std::string::npos;
        }
    }

    int predGuaranteed_ = -1;

    void openPredicate(bool condition)
    {
        const int want = condition ? 1 : 0;
        if (predOpen_ == want)
            return;
        if (predOpen_ < 0 && predGuaranteed_ == want)
            return;
        if (reopenClosing(want))
        {
            predOpen_ = want;
            return;
        }
        closePredicate();
        indent();
        println("if ({}p0)", condition ? "" : "!");
        indent();
        out += "{\n";
        ++indentation;
        predOpen_ = want;
    }

    void closePredicate()
    {
        if (predOpen_ < 0)
            return;
        --indentation;
        const size_t mark = out.size();
        indent();
        out += "}\n";
        markClosing_ = mark;
        closingEnd_ = out.size();
        closingCondition_ = predOpen_;
        predOpen_ = -1;
    }

    void closeIfWritesPredicate(size_t mark)
    {
        if (out.find("p0 = ", mark) == std::string::npos)
            return;
        closePredicate();
        predGuaranteed_ = -1;
        markClosing_ = closingEnd_ = std::string::npos;
    }

    void printDstSwizzle(uint32_t dstSwizzle, bool operand);
    void printDstSwizzle01(uint32_t dstRegister, uint32_t dstSwizzle);

    void recompile(const VertexFetchInstruction& instr, uint32_t address);
    void recompile(const TextureFetchInstruction& instr, bool bicubic);
    void recompile(const AluInstruction& instr);

    void recompile(const uint8_t* shaderData, const std::string_view& include);
};
