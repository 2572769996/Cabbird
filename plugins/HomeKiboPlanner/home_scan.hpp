#pragma once

#include "cabbird/plugin_support/native_reply.hpp"

#include <string>

namespace home_kibo {
// Metadata is cached per generation. Only the reply's GC handles survive a Game
// callback; managed object pointers never leave the callback that borrowed them.
struct NativeState {
    cabbird::plugins::native::Cache cache;
    cabbird::plugins::native::ReplyInbox reply;
};

// Game domain only: reads the managed stores and configuration tables.
bool Scan(const CabbirdIl2CppApiV2& api, NativeState& state,
          std::string& output, std::string& error);
}  // namespace home_kibo
