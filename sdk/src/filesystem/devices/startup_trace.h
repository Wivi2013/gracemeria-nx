#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <span>
#include <string>

#include <rex/filesystem.h>

namespace rex::filesystem {

class HostPathDevice;

namespace startup_trace {

void OnMount(HostPathDevice* device);

uint32_t OnOpen(HostPathDevice* device, const std::string& path);

bool OnRead(uint32_t tag, uint64_t offset, std::span<uint8_t> buffer, size_t* out_bytes_read);

std::unique_ptr<FileHandle> TakePreopened(HostPathDevice* device, const std::string& path);

bool VerifyEnabled();
void ReportVerify(uint32_t tag, uint64_t offset, size_t length, bool equal);

}
}
