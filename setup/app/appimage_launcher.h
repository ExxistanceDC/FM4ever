// FM4ever Setup (Linux): the start of FM4ever-Setup-x86_64.AppImage (fm4setup/program_copy.h). Built on
// Linux only.
#pragma once

namespace fm4setup {

// Whether this setup runs from inside an AppImage: the AppImage runtime's APPIMAGE and APPDIR are set and this
// program is in APPDIR.
bool RunningFromAppImage();

// The AppImage's start: finds the install (or asks Normal / Portable on a first run), copies the program folder
// into it, makes the menu entries, then runs the installed FM4ever-Setup in this process's place with the same
// arguments. Returns an exit code only when it doesn't hand over. (Not --appimage-*: the AppImage runtime takes
// every such argument as its own.)
//   --fm4ever-find                 (tests) prints the installs found and exits
//   --fm4ever-install=normal|found|<folder>
//                                   (tests) no window: copies into the normal folder, the first install found, or a
//                                   portable install in <folder>; prints what it did and exits
int AppImageMain(int argc, char** argv);

}  // namespace fm4setup
