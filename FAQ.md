# FM4ever FAQ

## Common Questions

**Which versions of the game work?**
US, European, Australian and Japanese discs, including Rev 1 (Game of the Year) and the Essentials Edition. Disc
images (.iso or .zip) and extracted folders both work.

**Is there a Mac version?**
Not yet. It's on the [roadmap](README.md#roadmap).

**Does FM4ever have online features?**
Not currently, but it's a potential roadmap item. What would come back online first would likely be single-player-focused features like Rivals, car clubs and the Storefront.

## Setup and content

**Do I need the other Forza games?**
Not really, but it's recommended for the full FM4ever experience. Everything beyond FM4's discs and title update is optional. Each game or pack you add brings its cars or
tracks; anything you don't add is simply left out. See the [optional content list](README.md#optional-content).

**Which cars are in FM4ever?**
See the [Car List](CARS.md). It has every car by manufacturer and year, with the game each one comes from. The packs of
newer cars are in [Car Packs](CAR-PACKS.md).

**How do the Forza Motorsport (2023) cars work?**
If you own Forza Motorsport (2023) on Steam, Setup reads the cars for each FM4ever car pack straight from your
install. You don't need to have unlocked those cars in FM2023.

**Do I need to keep my disc images after installing?**
No. Setup copies FM4's files into the install, so you can delete your disc images afterwards. For other Forza games
you've imported, keep them only if you want future updates to those cars and tracks; Setup would need that particular
game again to rebuild them.

**Setup shows an update for a ported car or track, but it won't install it. Why?**
Setup doesn't keep a copy of your other games. To rebuild a car or track with a newer version, it needs the game
it came from again. Add that disc or pack in Setup, and the update becomes available. Until then, your installed
version keeps working.

**Can I bring over my Xbox 360 career or save from Xenia?**
Yes to both. In Setup's user profile step, pick your FM4 save file or a folder that holds it. Same for Xenia saves. Your
garage, liveries, credits and progress carry over, and the original save isn't changed.

**What's the difference between a Normal and a Portable install?**
A Normal install keeps your saves and installed content in your user folder, so they survive updates and
reinstalls. A Portable install keeps everything, saves included, in one folder you can move to a USB drive or
another PC.

**Where are my saves?**
- Normal install on Windows: `%LOCALAPPDATA%\FM4ever`
- Normal install on Linux: `~/.local/share/FM4ever`
- Portable install: inside the install folder

FM4ever also backs up your save automatically every time you start it.

**Where are my screenshots?**
Press F12 in game for a full-resolution screenshot. Screenshots are saved as PNG files in a `screenshots` folder:
- Normal install on Windows: `%LOCALAPPDATA%\FM4ever\screenshots`
- Normal install on Linux: `~/.local/share/FM4ever/screenshots`
- Portable install: `screenshots` inside the install folder

Photo mode's BIG SHOT photos are saved to the same folder.

## Graphics and performance

**Why don't I see the DLSS option in-game?**
DLSS shows up under PC GRAPHICS > UPSCALING only on a GeForce RTX card, and only once you've added your own copy
of NVIDIA's DLSS file in Setup (Optional content > NVIDIA DLSS). FM4ever can't include that file for licensing
reasons. FSR works on any card with no extra download.

**Will a high frame rate break the physics?**
No. The game's physics keep their original timing at any frame rate.

**How do I check my performance?**
Use the built-in benchmark: it plays a 70-second full-grid replay at your current settings and shows the results.
You can also turn on the performance overlay for live metrics.

## Problems and reporting

**How do I report a bug?**
Use the [bug report form](https://github.com/ExxistanceDC/FM4ever/issues/new/choose). A log helps a lot: turn on
DIAGNOSTIC LOG (FULL) on the DIAGNOSTICS page in Options, make the problem happen again, then attach the newest
`fm4_<number>.log` from the `logs` folder (in `%LOCALAPPDATA%\FM4ever` for a Normal install on Windows, or the
install folder for a Portable one).

**Does FM4ever keep my data private?**
Absolutely. Diagnostic logging is turned OFF by default. Additionally, even if you turn it on, your username in folder paths and your gamertag are anonymized. A FULL log does name your graphics card and displays, so you can see what you're sharing before you attach it. Checking for new versions is optional; Setup asks first if you want to turn it on,
and nothing about you or your PC is sent.

**Can you implement XYZ feature?**
I can try! One thing to bear in mind is that my approach to this project is "OEM+", meaning, the original intent of FM4 needs to be honored. So anything wildly outside that scope is not something I would be interested in adding. See [CONTRIBUTING.md](CONTRIBUTING.md) for more info.
