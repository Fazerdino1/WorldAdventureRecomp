#pragma once

#include <string>

namespace swa {

/// High-level emulation of the Starlet/IOS side of IPC. Every IOS request the SDK sends goes
/// through __ios_Ipc2 (0x80435794), which is replaced to service the request on the host:
/// /dev/di reads come from the extracted disc, NAND paths from a host directory.
void ios_register_hle(const std::string& data_dir, const std::string& nand_dir);

}  // namespace swa
