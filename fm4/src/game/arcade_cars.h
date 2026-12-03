// The arcade cars' unlock (the design). The cars converted
// from the player's own arcade ROMs (scripts\data\model3car.py) are installed hidden and locked
// (Data_Car.IsUnicorn = 1: FM4 keeps a unicorn out of the dealership, gifts, auctions, AI fields and
// career lists). A code entered on the title screen (app\arcade_code.h) unlocks one game's cars for
// the profile: its voice plays ("SCUD RACE!") - the only feedback, nothing is shown - and from then
// on the cars are in Quick Race's car lists, at once, no restart. With no car of that game converted
// nothing happens.
//
// Each arcade car package carries an FM4ever\ folder (written by model3car.py): arcade.txt (the
// unlock group, game=scud / daytona, and car=<Data_Car id>), and the voices from the player's ROM,
// unlock.wav (the game's call) and call.wav (the car's own, played when the car is chosen in Quick
// Race's car list). Nothing of the arcade games is in FM4ever itself.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>

#include <rex/ppc/context.h>

namespace fm4::arcade_cars {

// Reads the installed arcade car packages (`packages` = the content store's 00000002 folder), before
// the game reads its database.
void Scan(const std::filesystem::path& packages);

// The built-in package's statement keeping the installed arcade cars hidden ("" when there are
// none): the cars installed before their packages were built hidden are hidden too.
std::string HideSql();

// " AND Id NOT IN (...)" for the unicorn cars' unlock, which must not show the arcade cars ("" when
// there are none).
std::string NotArcadeCars();

// The signed-in profile's saves folder (<user data>\<xuid>\<title>): its unlocks are kept there, in
// FM4ever-arcade.txt (not in the game's save).
void SetProfileFolder(const std::filesystem::path& folder);

// sub_823AA770 (the game's sprintf of SQL, hooked in game\makes.cpp) is about to format: the car
// select's list in Quick Race takes the unlocked arcade cars.
void OnSqlFormat(PPCContext& ctx, uint8_t* base);

// Every frame CSplash takes input (game\quit_game.cpp's hook, after the game's own input; `screen`
// the CSplash): reads the codes while the title screen is up.
void OnTitleFrame(PPCContext& ctx, uint8_t* base, uint32_t screen);

}  // namespace fm4::arcade_cars
