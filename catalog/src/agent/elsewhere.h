#pragma once
#include "agent/transcripts.h"
#include <set>
#include <string>

namespace uz::editor {

/// The conversations that a Claude Code of this computer has open now. Each account folder has a small file for every one that
/// runs, with its process and its session; what lies beside them is not read.
class LiveSessions {
public:
    /// Looks at the folders again when the last look is old.
    bool Has(const AccountFolders& accounts, const std::string& session) const;

private:
    mutable std::set<std::string> m_sessions;
    mutable double m_next = 0;
};

} // namespace uz::editor
