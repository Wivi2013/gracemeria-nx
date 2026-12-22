#include <rex/ppc.h>
#include <rex/cvar.h>
#include <rex/filesystem.h>
#include <rex/hash.h>
#include <rex/runtime.h>
#include "renut_logging.h"

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_set>

#if defined(_MSC_VER)
#include <stdlib.h>
#define RENUT_BSWAP32(x) _byteswap_ulong(x)
#else
#define RENUT_BSWAP32(x) __builtin_bswap32(x)
#endif

REXCVAR_DEFINE_BOOL(dump_guest_shaders, false, "Nuts&Bolts/Graphics",
	"Dump guest shader blobs to a 'shaders' folder next to the exe as they are "
	"created. Writes <vs|ps>_<hash>.bin (the whole pFunction) and "
	"<vs|ps>_<hash>.ucode (microcode only). Each unique shader is written once.");

namespace {

constexpr uint32_t kMaxBlobBytes = 1u << 20;

constexpr uint32_t kMinHeaderBytes = 12;

std::mutex g_dumpMutex;
std::unordered_set<uint64_t> g_dumped;

bool writeFile(const std::filesystem::path& path, const uint8_t* data, size_t size)
{
	std::ofstream file(path, std::ios::binary | std::ios::trunc);
	if (!file) {
		RNUT_ERROR("shader dump: could not open {}", path.string());
		return false;
	}
	file.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(size));
	if (!file) {
		RNUT_ERROR("shader dump: write failed for {}", path.string());
		return false;
	}
	return true;
}

void dumpShaderBlob(PPCRegister& r3, const char* tag)
{
	if (!REXCVAR_GET(dump_guest_shaders)) return;

	const uint32_t pFunction = r3.u32;
	if (!pFunction) return;

	const uint8_t* base = rex::Runtime::instance()->virtual_membase();
	const uint8_t* blob = base + pFunction;
	const uint32_t* words = reinterpret_cast<const uint32_t*>(blob);

	const uint32_t flags = RENUT_BSWAP32(words[0]);
	const uint32_t headerSize = RENUT_BSWAP32(words[1]);
	const uint32_t ucodeSize = RENUT_BSWAP32(words[2]);

	if (headerSize < kMinHeaderBytes || headerSize > kMaxBlobBytes ||
		ucodeSize == 0 || ucodeSize > kMaxBlobBytes) {
		RNUT_WARN("shader dump: implausible {} blob at {:#x} (header {}, ucode {}) - skipped",
			tag, pFunction, headerSize, ucodeSize);
		return;
	}

	const uint8_t* ucode = blob + headerSize;
	const size_t total = static_cast<size_t>(headerSize) + ucodeSize;

	const uint64_t hash = XXH3_64bits(blob, total);
	{
		std::lock_guard<std::mutex> lock(g_dumpMutex);
		if (!g_dumped.insert(hash).second) return;
	}

	const std::filesystem::path outDir =
		rex::filesystem::GetExecutableFolder() / "shaders";

	std::error_code ec;
	std::filesystem::create_directories(outDir, ec);
	if (ec) {
		RNUT_ERROR("shader dump: cannot create {} ({})", outDir.string(), ec.message());
		return;
	}

	char stem[32];
	std::snprintf(stem, sizeof(stem), "%s_%016llx", tag,
		static_cast<unsigned long long>(hash));

	if (!writeFile(outDir / (std::string(stem) + ".bin"), blob, total)) return;
	if (!writeFile(outDir / (std::string(stem) + ".ucode"), ucode, ucodeSize)) return;

	RNUT_INFO("shader dump: {} (flags {:#x}, header {} B, ucode {} B) from {:#x}",
		stem, flags, headerSize, ucodeSize, pFunction);
}

}

void dumpVertexShader_hook(PPCRegister& r3)
{
	dumpShaderBlob(r3, "vs");
}

void dumpPixelShader_hook(PPCRegister& r3)
{
	dumpShaderBlob(r3, "ps");
}
