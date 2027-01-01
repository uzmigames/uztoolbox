#pragma once
#include "ui/theme.h"

/// Colors and measures of the panel of the agent. They were read from the page of the extension of Claude Code 2.1.358 as it
/// is on the screen of VS Code 1.151 in its dark theme, so that both panels look the same. A length is at 100 percent.
namespace uz::editor::look {

inline constexpr ImU32 kBack = IM_COL32(18, 19, 20, 255);
/// The message of the person, the box where one is written, a question.
inline constexpr ImU32 kBox = IM_COL32(25, 26, 27, 255);
inline constexpr ImU32 kMenu = IM_COL32(32, 33, 34, 255);
inline constexpr ImU32 kCode = IM_COL32(36, 37, 38, 255);
inline constexpr ImU32 kPlate = IM_COL32(38, 38, 38, 255);
inline constexpr ImU32 kLine = IM_COL32(69, 69, 69, 255);
/// Around an answer that can be chosen.
inline constexpr ImU32 kThinLine = IM_COL32(255, 255, 255, 26);
inline constexpr ImU32 kSelection = IM_COL32(255, 255, 255, 34);
inline constexpr ImU32 kHover = IM_COL32(255, 255, 255, 20);
inline constexpr ImU32 kText = IM_COL32(191, 191, 191, 255);
/// Over kSelection.
inline constexpr ImU32 kBright = IM_COL32(237, 237, 237, 255);
inline constexpr ImU32 kMuted = IM_COL32(140, 140, 140, 255);
inline constexpr ImU32 kFaint = IM_COL32(104, 104, 105, 255);
inline constexpr ImU32 kHint = IM_COL32(85, 85, 85, 255);
inline constexpr ImU32 kPill = IM_COL32(191, 191, 191, 26);
inline constexpr ImU32 kOrange = IM_COL32(217, 119, 87, 255);
inline constexpr ImU32 kGlow = IM_COL32(217, 119, 87, 31);
inline constexpr ImU32 kSend = IM_COL32(198, 97, 63, 255);
inline constexpr ImU32 kSendHover = IM_COL32(217, 119, 87, 255);
/// The marked answer of a question.
inline constexpr ImU32 kButton = IM_COL32(41, 122, 160, 255);
inline constexpr ImU32 kLink = IM_COL32(72, 160, 199, 255);
inline constexpr ImU32 kDone = IM_COL32(116, 201, 145, 255);
inline constexpr ImU32 kFailed = IM_COL32(199, 78, 57, 255);

/// Of the messages, and of the box under them, from the edges of the panel.
inline constexpr float kMessageSide = 20;
inline constexpr float kBoxSide = 16;
inline constexpr float kTitle = 14; ///< of a question
inline constexpr float kPillHeight = 18;
inline constexpr float kFooterIcon = 14;
inline constexpr float kModeIcon = 12;
inline constexpr float kMenuIcon = 14;
inline constexpr float kMenuRow = 27.5f;
inline constexpr float kModelRow = 41;
inline constexpr float kAnswer = 29;
inline constexpr float kAnswerGap = 8;

} // namespace uz::editor::look
