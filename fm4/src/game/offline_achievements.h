// The online achievements made earnable offline; see offline_achievements.cpp.
#pragma once

#include <filesystem>
#include <string>

namespace fm4::offline_achievements {

// The signed-in profile's saves folder (<user data>\<xuid>\<title>): FM4ever-achievements.txt (the days
// the game was started on, the Hot Lap environments done) and setup's import marker FM4ever-imported.txt
// are there. Before the module launches.
void SetProfileFolder(const std::filesystem::path& folder);

// The unicorn cars' unlock keeps the former unicorns in a table of the game's database
// (FM4ever_Unicorns), so Unicorn Hunter can still count them: the statements that fill it, one per line,
// run by the unicorn package before its UPDATE. `not_arcade` = arcade_cars::NotArcadeCars().
std::string FormerUnicornsSql(const std::string& not_arcade);

}  // namespace fm4::offline_achievements
