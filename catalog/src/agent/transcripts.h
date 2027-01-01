#pragma once
#include "platform/json_text.h"
#include <cstdint>
#include <filesystem>
#include <string>
#include <utility>
#include <vector>

/// The conversations that Claude Code keeps, one file for each. The editor only reads them.
namespace uz::editor {

/// A conversation of before, as the list shows it.
struct PastConversation {
    std::string session;
    std::filesystem::path file;
    std::string title;
    /// Of the last message, in seconds since 1970.
    int64_t time = 0;
    uintmax_t size = 0;
    /// Id of the account that has the file.
    std::string account;
};

/// An account by its id, and its folder.
using AccountFolders = std::vector<std::pair<std::string, std::filesystem::path>>;

/// The conversations that were had in a folder, with any of the accounts, the newest first. It reads only the two ends of
/// each file, and takes a moment with many of them, so call it on another thread.
std::vector<PastConversation> ListConversations(const AccountFolders& accounts, const std::filesystem::path& folder);
/// File of a conversation, empty when this account does not have it.
std::filesystem::path FindConversation(const std::filesystem::path& account, const std::string& session);

struct ReadConversation {
    /// The messages that count, in order: what was cut away or tried in another way is not here.
    std::vector<Json> messages;
    std::string title;
    /// Somebody gave it that title. Otherwise it is only the start of the first message.
    bool hasName = false;
    /// There is more before the first message.
    bool isCut = false;
    std::string problem;
};
/// Reads the end of a file up to this many bytes, 0 for all of it. For another thread too.
ReadConversation ReadTranscript(const std::filesystem::path& file, uintmax_t largest);

} // namespace uz::editor
