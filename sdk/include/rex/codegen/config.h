/**
 * @file        rexcodegen/internal/config.h
 * @brief       Recompiler configuration types
 *
 * @copyright   Copyright (c) 2026 Tom Clay <tomc@tctechstuff.com>
 *              All rights reserved.
 *
 * @license     BSD 3-Clause License
 *              See LICENSE file in the project root for full license text.
 */

#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <toml++/toml.hpp>

#include <rex/codegen/function_graph.h>

namespace rex::codegen {

struct MidAsmHook {
  std::string name;
  std::vector<std::string> registers;

  bool ret = false;
  bool returnOnTrue = false;
  bool returnOnFalse = false;

  uint32_t jumpAddress = 0;
  uint32_t jumpAddressOnTrue = 0;
  uint32_t jumpAddressOnFalse = 0;

  bool afterInstruction = false;
};

struct FunctionConfig {
  uint32_t size = 0;
  uint32_t end = 0;
  std::string name;
  uint32_t parent = 0;

  bool shareRegisters = false;

  uint32_t getSize(uint32_t address) const {
    return size ? size : (end > address ? end - address : 0);
  }
  bool isChunk() const { return parent != 0; }
};

struct SectionInfo {
  std::string name;
  uint64_t address = 0;
  uint64_t size = 0;
  std::string flags;
};

struct FunctionEntry {
  uint64_t address = 0;
  uint64_t size = 0;
  std::string name;
};

struct RecompilerConfig {
  std::string projectName = "rex";
  std::string filePath;
  std::string outDirectoryPath;
  std::string templateDir;

  std::vector<std::string> loadedFiles;

  bool skipLr = false;
  bool elideLrStores = false;
  bool dformDispSplit = false;
  bool fctiwzInline = false;
  bool fpMovesModeless = false;
  bool fpComparesModeless = false;
  bool fpModeLookahead = false;
  bool fpModeLookaheadPastBranch = true;
  bool rotateWordNarrow = false;
  bool rotateWordShifts = false;
  bool fctiInline = false;
  bool fctid2p63Exact = true;
  bool shiftCarryExact = true;
  bool fpCopyPairs = false;
  bool fpCopyForwarding = false;
  bool fpCopyOnlyFunctions = false;
  bool dcbtPrefetch = false;
  bool divInline = false;
  bool vmxExactMinMax = false;
  bool vmxFusedMadd = false;
  bool vmxExpteRange = false;
  bool vmxCmpbNan = false;
  bool vmxDotOverflowQnan = false;
  bool vcmpbfpCr6Exact = false;
  bool vupkd3dExact = false;
  bool vupkd3dPacked64Exact = true;
  bool fpscrMovesExact = false;
  bool extraInstructions = false;
  bool spinHintYield = true;
  bool vmx360Estimates = false;
  bool vmxDot360 = false;
  bool exactFp = false;
  std::unordered_set<uint32_t> exactFpFunctions;
  bool exactFpLog = false;
  bool fpOriginLog = false;
  std::unordered_set<uint32_t> lrKeepReturns;
  bool ctrAsLocalVariable = false;
  bool xerAsLocalVariable = false;
  bool reservedRegisterAsLocalVariable = false;
  bool skipMsr = false;
  bool crRegistersAsLocalVariables = false;
  bool nonArgumentRegistersAsLocalVariables = false;
  std::unordered_set<uint32_t> nonArgumentKeep;
  bool nonVolatileRegistersAsLocalVariables = false;
  std::vector<std::pair<uint32_t, uint32_t>> nonVolatileLocalExclude;
  uint32_t nonVolatileKeepR = 0;
  uint32_t nonVolatileKeepF = 0;
  uint64_t nonVolatileKeepV[2] = {};
  bool nonVolatileKept(char kind, size_t index) const {
    if (kind == 'r') return index < 32 && (nonVolatileKeepR >> index & 1);
    if (kind == 'f') return index < 32 && (nonVolatileKeepF >> index & 1);
    return index < 128 && (nonVolatileKeepV[index / 64] >> (index % 64) & 1);
  }
  bool nonVolatileLocalExcluded(uint32_t address) const {
    for (const auto& [first, end] : nonVolatileLocalExclude)
      if (address >= first && address < end)
        return true;
    return false;
  }
  bool generateExceptionHandlers = false;

  bool argsInRegisters = false;
  std::string argsInRegistersExcludeFile;
  bool argsInRegistersInstrument = false;
  bool argsInRegistersPoison = false;

  uint32_t maxJumpExtension = 65536;
  uint32_t dataRegionThreshold = 16;
  uint32_t largeFunctionThreshold = 1048576;

  std::optional<bool> isDll;

  std::unordered_map<uint32_t, FunctionConfig> functions;
  std::unordered_map<uint32_t, JumpTable> switchTables;
  std::unordered_map<uint32_t, MidAsmHook> midAsmHooks;
  uint32_t longJmpAddress = 0;
  uint32_t setJmpAddress = 0;

  std::unordered_map<std::string, uint32_t> rexcrtFunctions;

  std::unordered_map<uint32_t, uint32_t> invalidInstructionHints;
  std::unordered_set<uint32_t>
      knownIndirectCallHints;
  std::vector<uint32_t> exceptionHandlerFuncHints;

  bool Load(const std::string_view& configFilePath);

  bool LoadFromTable(const toml::table& tbl, const std::filesystem::path& base_dir);

  struct ValidationResult {
    bool valid = true;
    std::vector<std::string> warnings;
    std::vector<std::string> errors;

    explicit operator bool() const { return valid; }
  };

  ValidationResult Validate() const;
};

}
