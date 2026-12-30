// Shared-memory control block (core/protocol.h) mapped by name per game process.
#pragma once
#include <windows.h>
#include <memory>
#include <string>
#include "core/profile.h"
#include "core/protocol.h"
#include "handle.h"

namespace cadence::win {

std::wstring mapping_name(DWORD pid);

class SharedBlock {
public:
    // Creates the block (or opens it if it exists). Fresh blocks are initialised with defaults.
    static std::unique_ptr<SharedBlock> create(DWORD pid);
    // Opens an existing block (Cadence is loaded in pid). nullptr if absent / incompatible.
    static std::unique_ptr<SharedBlock> open(DWORD pid);

    proto::Shared& get() { return *shared_; }
    const proto::Shared& get() const { return *shared_; }
    DWORD pid() const { return pid_; }
    bool fresh() const { return fresh_; }

private:
    SharedBlock() = default;
    UniqueHandle map_;
    UniqueView view_;
    proto::Shared* shared_ = nullptr;
    DWORD pid_ = 0;
    bool fresh_ = false;
};

// Profile -> wire config, written with the config_seq protocol.
proto::Config to_wire(const Profile& p);
Profile from_wire(const proto::Config& c);
void publish_config(proto::Shared& s, const proto::Config& c);

}  // namespace cadence::win
