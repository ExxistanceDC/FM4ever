// One FM4ever per user data folder. A second start while a copy runs
// with the same saves (the profile, the career, the save backups beside them) does not run the game: on Windows it
// brings the running copy's window to the front, then it ends quietly, with no message. Two copies with different
// user data folders (the dev tree's data\user and a test run's data\user-test, two portable installs) both run.
//
// The key is a lock on the file fm4ever.lock inside the user data folder itself, so every spelling of the folder
// (relative, \\?\, another case, a link) is the same key, and the lock goes with the process however it ends.
// Windows: LockFileEx on a byte past the file's end; Linux: flock. The holder's process id is the file's text.
#pragma once

#include <filesystem>

namespace fm4::single_instance {

// Fm4App::OnPostInitLogging, once every config file is loaded and before anything writes to the user data folder.
// Returns when this process holds the folder (or the lock can't be had at all: a folder that can't take the file is
// left to the write check that follows, and the start goes on). Otherwise the process ends here, exit code 0.
//
// A copy that is still starting (no window yet) or closing (window gone) is waited for, up to 10 s: one that closes
// lets this start go on, so quitting and starting again straight away works.
void Claim(const std::filesystem::path& user_data_root);

}  // namespace fm4::single_instance
