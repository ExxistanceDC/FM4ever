<div align="center">

<img src="media/logo.png" alt="Forza Motorsport 4ever" width="320">

# Forza Motorsport 4*ever*

**A static recompilation with the intent of building the ultimate version of the GOAT racing game, Forza Motorsport 4**

![Platform](https://img.shields.io/badge/platform-Windows%20%2F%20Linux-0078D6)
![License](https://img.shields.io/badge/license-PolyForm%20Strict%201.0.0-lightgrey)
![Status](https://img.shields.io/badge/status-beta-orange)

<a href="https://github.com/ExxistanceDC/FM4ever/issues/new/choose"><img src="media/beta-banner.svg" alt="FM4ever is currently in Beta. The first release is 0.7.0. While it's feature complete, I want to iron out any potential installer issues and major bugs before updating it to 1.0. Please report any issues that you may find." width="800"></a>

</div>

## Table of Contents

1. [Overview](#overview)
2. [Feature Tour](#feature-tour)
   - [FM4 has never looked this good](#fm4-has-never-looked-this-good)
   - [FM4 has never played so well](#fm4-has-never-played-so-well)
   - [Built for your monitor](#built-for-your-monitor)
   - [The greatest car list ever, made greater](#the-greatest-car-list-ever-made-greater)
   - [Return of the Greats](#return-of-the-greats)
   - [Play on the Go](#play-on-the-go)
   - [Built for your input of choice](#built-for-your-input-of-choice)
   - [Play Your Way](#play-your-way)
   - [Continue the action](#continue-the-action)
3. [The Return of Car Packs](#the-return-of-car-packs)
4. [About the Game](#about-the-game)
5. [Requirements](#requirements)
6. [How to Install](#how-to-install)
7. [How You Can Contribute](#how-you-can-contribute)
8. [Roadmap](#roadmap)
9. [Credits](#credits)
10. [License](#license)
11. [Disclaimer](#disclaimer)
12. [Changelog](#changelog)
13. [FAQ](FAQ.md)

## Overview

FM4ever is my take on the hottest gaming trend of 2026 (*so far), static recompilation. This started out as a
personal experiment playing around with Opus 5.5, but honestly, seeing FM4 look and play this well
is such an insanely awesome experience that it deserves to be shared.

**You may be asking yourself, aren't there like nine FM4 recomps out there?**

A fair question. We here at "Studio Exxistance" (heh) realize that you have a choice in your
AI-assisted recomps. That's why I've brought my A-game to this, bringing key enhancements to the
table, like native GPU rendering for fantastic performance and giving players the option to import an **absolute metric f\*\*kton of content** from other Forza games. Additionally, since this will be the only recomp I'm going to bother with, it means I'll give all my attention to supporting it.

My vision for this is to make it an "OEM+" version of FM4, a version of FM4 that never stopped being supported and kept players entertained for years on end.

## Feature Tour

### FM4 has never looked this good

Enjoy FM4 at higher resolutions than ever (up to 5K) with native Direct3D 12 or Vulkan rendering.

<img src="media/resolution-slider.gif" alt="A slider sweeping across a race at Rally di Positano: 4K on one side, simulated 720p on the other" width="800">

- Four graphics presets: LOW, DEFAULT (the default Xbox 360 presentation), ULTRA, and EXTREME. Or dial in every
  setting yourself in true PC master race fashion
- DLSS and FSR upscaling, with a configurable base resolution setting and FSR sharpening
- HDR support with peak and menu brightness adjustment
- Up to 16x anisotropic filtering
- Optional higher in-race car LODs, so that the cars look their best
- Adjustable cockpit FOV either through settings or during a race

---

### FM4 has never played so well

High frame rates extend throughout the game. Now the dealership, paint room, replays, and more run at your chosen frame rate. (And special care has been taken to ensure game
physics remain in step with their original values for no physics wonkiness.)

<img src="media/high-frame-rate.gif" alt="The same race clip side by side, chasing a Mazda RX-7 toward the mountains: 60 fps on the left, 120 fps on the right" width="800">

---

### Built for your monitor

<img src="media/ultrawide-compare.gif" alt="16:9 widening out to 21:9, Le Mans Bugatti's starting grid" width="800">

- Ultrawide monitor support (21:9 and 32:9) that extends to the menus, with newly hand-drawn menu textures throughout
- Windowed, Borderless, and Exclusive Fullscreen display options. Alt + Enter flips between borderless fullscreen
  and windowed
- Window size, position and monitor are all remembered
- Proper 16:10 menu layouts as well, with taller 3D
  scenes and full-size menus
- VRR support (G-SYNC and FreeSync)
- Full-resolution screenshot support by pressing F12
- Optional performance overlay with frame rate, frame time and VRR status
- In-game benchmarking utility. Press a button, watch a 70 second replay with a full grid, get your
  numbers at whatever graphical settings you're using. Optionally, you can save a report so you can see your performance over time.

<details>
<summary>Benchmark utility</summary>

<img src="media/benchmark.png" alt="In-game benchmark results: 120 fps average on a full grid at 4K" width="800">

</details>

---

### The greatest car list ever, made greater

Every unique car from Forza Motorsport 3, Forza Horizon, and Forza Horizon 2—and more—has been ported to FM4, with their own engine sounds, integrated dealership thumbnails, and balanced the FM4 way. Three new manufacturers (Bowler, Eagle and Alpine) join the
dealership. DLC cars and ported cars also show
up as opponents in career events. (Of course, you can just have the stock FM4 experience as well.)

See every car and where it comes from in the [Car List](CARS.md).

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: dark)" srcset="media/800cars-dark.png">
    <img src="media/800cars.png" alt="800+ cars">
  </picture>
</p>

<img src="media/manufacturers.gif" alt="Scrolling through the manufacturer select screen, past Alpine, Bowler and Eagle" width="800">

---

### Return of the Greats

New York Circuit, Le Mans Bugatti, Rally di Positano, and Sidewinder Proving Grounds return from
Forza Motorsport 3. Tokyo Circuit joins them from the original Forza Motorsport (2005). Five
classic tracks revived with new FM4-specific textures.

<img src="media/new-circuits.gif" alt="The pre-race camera pans of Tokyo Circuit, New York Circuit, Sidewinder Proving Grounds and Rally di Positano" width="800">

---

### Play on the Go

FM4ever runs great on Steam Deck too, targeting the Deck's native 1280 x 800 resolution at 60 fps with a native Vulkan renderer.

<img src="media/steam-deck.png" alt="Steam Deck showing FM4ever in a race: a Ferrari 458 Spider on the starting grid, race HUD filling the 16:10 screen" width="800">

- A dedicated STEAM DECK graphics preset, so performance is tuned right out of the box
- Menus and races fill the Deck's screen properly so you get the full experience
- Installs as a single AppImage, with an option to add FM4ever straight to Steam via FM4ever Setup Installer

---

### Built for your input of choice

FM4ever supports your input of choice - Xbox, PlayStation, or Nintendo controllers, keyboard and
mouse, or even a wheel, with enhancements for each. Menu prompts and the CONTROLLER page itself
switch automatically to match whatever device you're using.

<img src="media/controllers.gif" alt="FM4ever's HOW TO PLAY pictures cycling through an Xbox pad, a DualSense, a Nintendo pad and a keyboard" width="800">

- Support for PlayStation DualSense features:
  - Adaptive triggers: the brake (L2) will stay free for most of its pull, then firm up like a real
    pedal at the end, with an ABS pulse under your finger while ABS is engaged. (If you've got ABS off, you'll get a warning buzz just before the wheels lock). The throttle (R2) stays light and steady, and with the ROAD FEEL option, you'll get a slight buzz over curbs, rumble strips, grass, gravel and cobbles. Options for each trigger: Off /
    Weak / Medium / Strong; ABS pulse: Off / Low / Medium
  - The light bar doubles as a shift light: green at low revs, orange near the redline, flashing red at it
  - Not included (yet): HD haptics/audio, gyro, touchpad

- Support for Xbox Series controller Impulse triggers
	- Triggers pulse under braking when ABS is engaged while the throttle trigger will buzz as wheelspin builds. Off by default.

- Button prompts match each pad's own layout, including optional A/B swap for Nintendo controllers.

- No controller, no problem. FM4ever includes keyboard and mouse support with two ready-made key layouts, matching Forza Motorsport (2023)'s own defaults key for key, covering driving, menus, and the free cameras
- Steering and pedals ramp like a real input, not an on/off toggle, with speed-sensitive steering you
  can tune
- Mouse look in the free cameras (dealership, garage, Extreme Camera, photo mode) and optional mouse
  steering, if you'd rather skip the keyboard for driving
- On-screen prompts switch to keyboard keys automatically when you're using one, matching whichever
  layout you picked
- A dedicated KEYBOARD + MOUSE page for keyboard layout, speed-sensitive steering, mouse look, mouse
  sensitivity, and mouse steering
- Experimental wheel and pedal support with force feedback via any SDL-compatible setup (Logitech,
  Fanatec, Thrustmaster, and more), through FM4's own WHEEL LAYOUT page.

---

### Play Your Way

A new in-game **ENHANCEMENTS** menu brings key quality-of-life features to the game, allowing you to tailor your experience.

<img src="media/enhancements.png" alt="The ENHANCEMENTS menu: Infinite Money, Garage Limit, Unlock All Events, Photo Camera, Real Wheels, Extreme Camera, Opening Logo Sound, Skip Logos and Title, Mute Achievements" width="800">

- **Infinite Money** - cars and upgrades are free. Race winnings still count, so switching it off
  brings back your own balance
- **Garage Limit** - room for up to 2000 cars, up from the Xbox 360's 550
- **Unlock All Events** - enter any career event whatever your driver level, with rewards and
  progress as usual
- **Grid Size** - Larger grid sizes: set cars on track from 12 by default all the way up to 16 cars.
- **Extreme Camera** - see cars up close. Press Y in the dealership, the garage or your career home
  and fly around the car, or go inside and take pics of the interiors
- **Photo Camera** - set it to FREE and Photo Mode's camera goes anywhere: through cars and walls, and
  into a fully drawn cockpit
- **Real Wheels** - renders 3D wheels at speed rather than 2D cards, with per-object motion blur applied
- **Opening Logo Sound** - mute the Turn 10/Microsoft and Dolby opening logos' sound (yeah, that was
  necessary after listening to it 500 times while testing)
- **Skip Logos and Title** - skip the opening logos and title screen entirely and jump straight to mode select
- **Mute Achievements** - hide the achievement pop-up and its sound; achievements still unlock

And more:

- Unicorn cars are purchasable straight from the dealership
- Bye-bye, car tokens: gone from the dealership for good
- A brand-new, original homespace: The Photo Studio (Setup installs it as an optional extra)

  <img src="media/photo-studio.png" alt="The Photo Studio: a black studio with two long softboxes overhead, a white flat and a gray scrim around a low round plinth" width="600">

- New paint room environments: press LT in the paint shop to paint your car in any of eight rooms, like The Hangar,
  the TopGear Studio or The Photo Studio, instead of only The Spotlight. Your pick is saved.
- A proper on-screen keyboard for text entry, drawn in FM4's own style
- A new ACHIEVEMENTS page under My Profile, along with the achievement pop-up redrawn in FM4's style
- Automatic save backups every time you launch FM4ever

And even original game bug fixes:

- Fixed original paint stripes bug that plagued FM3/4 (whatever color stripes were on a car when you
  bought it would be stuck that way despite changing the paint color in the Paint Shop)
- Fixed an original bug where certain cars' speedometer needles, like the 2005 Ford GT's, sank into
  the gauge face at high speed
- Restored the beautiful mountains in Camino Viejo de Montserrat that were cut from FM3. The track shines again with the restored vistas.

<details>
<summary>Extreme Camera</summary>

<img src="media/extreme-camera.gif" alt="Flying the Extreme Camera around an Aston Martin Vanquish, into the interior" width="800">

</details>

<details>
<summary>Dynamic controller prompts</summary>

<img src="media/controller-prompts.gif" alt="The CONTROLLER LAYOUT page switching from an Xbox pad to a DualSense - the pad diagram and button prompts change to match" width="800">

</details>

<details>
<summary>Achievements page</summary>

<img src="media/achievements.png" alt="The ACHIEVEMENTS page under My Profile" width="800">

</details>

---

### Continue the action

Import your old Xbox 360 saves and pick up where you left off (this is like 95% of the reason I started this project).

## The Return of Car Packs

FM4 shipped sixteen DLC car packs back in the day. Remember the feeling of anticipation as you waited to see what cars would be announced?

I'm
bringing that back, in a way. If you own a Steam copy of **Forza Motorsport
(2023)**, FM4ever will be able to backport select cars into FM4, reading straight from your
own install (you don't even need to have unlocked those specific cars in it).

FM4ever launches with the **Mid-engine Madness** car pack, giving players the ability to import the following cars from Forza Motorsport (2023):

- 2015 Porsche Cayman GTS
- 2017 Acura NSX
- 2017 Alpine A110
- 2018 Lamborghini Huracán Performante
- 2020 Chevrolet Corvette Stingray
- 2021 Mercedes-AMG ONE
- 2023 Lotus Emira 

The plan is periodic "car packs" like this one, every month or so, giving players the ability to race and tune ever more new-to-FM4 cars.
See all the packs so far in [Car Packs](CAR-PACKS.md).

<img src="media/car-pack-1.png" alt="The Mid-engine Madness car pack: Porsche Cayman GTS, Acura NSX, Alpine A110, Lamborghini Huracán Performante, Chevrolet Corvette Stingray, Mercedes-AMG ONE and Lotus Emira" width="800">

## About the Game

<div align="center">

<table>
<tr><td><b>Original Title</b></td><td>Forza Motorsport 4</td></tr>
<tr><td><b>Original Platform</b></td><td>Xbox 360</td></tr>
<tr><td><b>Developer</b></td><td>Turn 10 Studios</td></tr>
<tr><td><b>Publisher</b></td><td>Microsoft Game Studios</td></tr>
<tr><td><b>Original Release</b></td><td>2011-10-11</td></tr>
</table>

</div>

## Requirements

- Your own copy of Forza Motorsport 4: **Discs 1 and 2, and the latest title update.** No Microsoft
  or Turn 10 assets are included with FM4ever; you gotta bring your own copy of the game, and FM4ever
  only reads it.
- 64-bit Windows 10 (version 1607 or later) or Windows 11.
- A 64-bit processor with SSE4.2: an Intel Core i3 / i5 / i7, AMD FX or Ryzen, or anything newer. Four cores as quick as the Steam Deck's or better should hold 720p60 fps.
- A graphics card with DirectX 12 and Shader Model 6.0: a GeForce GTX 750 Ti / 900 series, Radeon RX 400 series,
  Intel HD Graphics 500 series (6th-gen Core) or anything newer.
  - Older cards (GeForce GTX 600 / 700, Radeon HD 7000 and R7 / R9 200 / 300) should run on DirectX 12 but
    haven't been tested. 
  - GeForce 400 / 500, Radeon HD 6000 and older, and Intel HD Graphics 4000 / 4600 and older can't run FM4ever.
- DLSS needs a GeForce RTX card and your own copy of NVIDIA's DLSS DLL (Setup has an optional panel to help you
  install it - FM4ever doesn't ship NVIDIA's DLL itself, for licensing reasons); FSR runs on anything, no extra
  download needed. HDR needs an HDR display with Windows' "Use HDR" turned on.
- On Linux, a graphics card and driver with Vulkan 1.3 (a recent Mesa or NVIDIA driver). Steam Deck is
  supported out of the box, with its own STEAM DECK graphics preset tuned for its screen and performance.
  Frame generation isn't available on Linux yet.
- Everything else below is optional. A missing disc or pack just means those cars, tracks, or that
  part of FM4's own car list, aren't installed.

### Optional content

| Game | What you get |
|---|---|
| Forza Motorsport 4 DLC | The rest of FM4's car list and 2 bonus tracks |
| Forza Motorsport 3 | 93 cars and 4 tracks: New York Circuit, Le Mans Bugatti, Rally di Positano, Sidewinder Proving Grounds |
| Forza Horizon | 61 cars |
| Forza Horizon 2 (Xbox 360 version) | 15 cars |
| Forza Horizon 2 Presents Fast & Furious (Xbox 360 version) | 9 cars |
| Forza Motorsport (2005) | Tokyo Circuit |
| Forza Motorsport (2023) (Steam) | 2 car packs, 14 cars: Mid-engine Madness and Hypercar Royalty |

<details>
<summary>Every supported disc and pack</summary>

- **Forza Motorsport 4 DLC** (16 packs) - the rest of FM4's car list and 2
  bonus tracks, beyond what Discs 1 and 2 already give you:
  - Launch Track Pack
  - Limited Collector's Edition Pack
  - November Speed Pack
  - December IGN Pack
  - January Jalopnik Pack
  - Hyundai Veloster Bonus Pack
  - February American Le Mans Series Pack
  - March Pirelli Car Pack
  - April Alpinestars Car Pack
  - May TopGear Car Pack
  - Porsche Expansion Pack
  - Meguiar's Car Pack
  - 2013 SRT Viper Pack
  - July Car Pack
  - August Playseat Car Pack
  - September Pennzoil Car Pack
- **Forza Motorsport 3** - 93 ported cars and 4 returning tracks
  (New York Circuit, Le Mans Bugatti, Rally di Positano, Sidewinder Proving Grounds):
  - Disc 1 and Disc 2 (the Ultimate Collection's two discs are supported too - its Disc 2 already
    includes the Asian, European, American Car Packs and the Road Racing Track Pack)
  - Title Update 4
  - Disc 2's Asian, European, and American Car Packs, and the Road Racing Track Pack
  - The Pre-Order Car Pack and the Hyundai Car Pack
  - For 9 of them: the Exclusive Collector's Edition Pack, the Ultimate Collection Pack, and the
    Road & Track Pack
- **Forza Horizon** - 61 ported cars:
  - The disc and its title update
  - The October Car Pack, LCE: Day 1 DLC Pack, November Bondurant Car Pack, December IGN Car Pack,
    January Recaro Car Pack, Honda Challenge Car Pack, February Jalopnik Car Pack, March
    Meguiar's Car Pack, April TopGear Car Pack, and the 1000 Club Expansion Pack
- **Forza Horizon 2 (Xbox 360 version)** - 15 ported cars:
  - The disc only (the Xbox 360 release of Horizon 2 never got any DLC)
- **Forza Horizon 2 Presents Fast & Furious (Xbox 360 version)** - 9 ported cars:
  - The game itself 
- **Forza Motorsport (2005)** - Tokyo Circuit:
  - The disc only

</details>

**Storage space**

| Install | Needs | Approx. size |
|---|---|---|
| Base (FM4 only) | FM4 Discs 1 + 2 and the title update | ~12 GB |
| Full (all optional content) | the above, plus FM4's DLC and every other game and pack in [Optional content](#optional-content) | ~19 GB |

Plus room for the shader cache (grows with play) and staging space while installing (each content
pack is staged, then moved, on the same drive).

## How to Install

### Windows

1. Run the installer (`FM4ever-Setup.exe`). Keep the game closed while Setup runs.
2. **Install type.** Choose a **Normal** install (recommended: saves and packs go in your Windows user
   folder, so they survive updates and reinstalls) or a **Portable** one (everything stays in one
   folder, saves included).
3. **Required game files.** Add your FM4 Disc 1, Disc 2 and the Title Update: disc images (.iso or
   .zip), extracted folders, or the update file. US, European, Australian and Japanese discs are all
   supported, including Rev 1 (Game of the Year) and the Essentials Edition. You can also drop files,
   folders or a whole drive onto the window.
4. **User profile.** Required. Create a new profile, or bring over your Xbox 360 career. Your garage, liveries, credits and progress will be carried over (and your original save file isn't modified).
5. **Optional content.** Add any FM4 DLC you own, plus your other Forza games (see the
   [complete list](#optional-content)). Setup converts their cars and tracks for FM4ever. None of it is
   required, but it's highly recommended for the complete experience.
6. **Install.** Setup installs everything you added, and you're ready to race.

Additionally, Setup can turn on NVIDIA DLSS once you give it your own DLSS file, plus NVIDIA's frame generation files if you want frame generation (GeForce RTX 40 series or newer). Setup's sidebar also has **App options** (text size, optionally
check for new versions) and **Uninstall**.


### Linux

1. Run the AppImage; no package manager needed.
2. Choose a normal or portable install, and the AppImage installs itself there.
3. The same Setup steps as Windows follow: required game files, user profile, optional content, then
   install (steps 3-6 above).
4. Optionally, add FM4ever to your Steam library from Setup's **App options**, so it starts from Game
   Mode. On a Steam Deck, switch to desktop mode to do this.



## How you can contribute

I'm not just yeeting this into the wild. I plan to support it, fixing bugs and addressing player
feedback.

But to make this the ultimate FM4 experience, I could use your help:

- Report bugs
- Suggest improvements
- Contribute code through pull requests

Please read [CONTRIBUTING.md](CONTRIBUTING.md) first: it covers how to report issues, what a pull request can
and can't include, and what you agree to when you send one.

## Roadmap

- **Monthly car packs**: import new cars into FM4ever every month or so
- **More tracks**: more classic Forza tracks ported into FM4ever, beyond the five available at launch
- **A macOS version**

## Credits

- **Project Lead**
	- Exxistance

- **Code/Renderer/General Decompilation**
	- Monsieur Claude l'Opus de Fable

- **New Textures/art**
	- Exxistance
	
- **QA**
	- Exxistance
	- yuiikale007

- **Special Thanks**
	- BlackBirdOsaka's FM4 Disc 3 mod
	- The maintainer of OEMColorDB (oemcolordb.vercel.app), for the car paint database used to check paint names
	- See Third Party Notices for all the various open source software to which others have so graciously devoted their time and talent, without which this project would not be possible.

## License

FM4ever is free for noncommercial use and will never be sold. Code and docs are licensed
under the **[PolyForm Strict License 1.0.0](LICENSE.md)**: you may run and study the code for
noncommercial purposes, but distributing it or making changes or new works based on it isn't
licensed, and neither is any commercial use - only this project distributes builds and the
installer. NEVER PAY FOR THIS. NEVER DOWNLOAD IT FROM ANYWHERE BUT HERE.

This does not cover Forza Motorsport 4 itself (Microsoft/Turn 10) or the third-party components
listed in `THIRD-PARTY-NOTICES.txt`, each under its own license.

## Disclaimer

It goes without saying that this is an unofficial, fan-made project and is not affiliated with, endorsed by, or sponsored by
Microsoft, Turn 10 Studios, or Playground Games in any way, shape, or form. "Forza", "Forza Motorsport" and "Forza Horizon" are
trademarks of their respective owners.

## Changelog

<details>
<summary>Version history</summary>
<br>

**Version 0.8.0 (12/30/2026)**

*New*
- New car pack, Hypercar Royalty: the 2014 Porsche 918 Spyder, 2016 Lamborghini Centenario LP 770-4, 2018 McLaren Senna, 2019 Bugatti Divo, 2020 Koenigsegg Jesko, 2022 Gordon Murray Automotive T.50 and 2023 Aston Martin Valkyrie. Setup converts them from your Forza Motorsport (2023) install
- New driver view: cycling through the camera button will show a new cockpit view without the steering wheel, with the camera closer to the gauges (similar to FM2023). It also works in split screen and replays
- Tougher AI: AI DRIVER BEHAVIOR on the GAMEPLAY page adds TO THE END, HARDER and UNBEATABLE, for career and Quick Race. With TO THE END no AI driver is held back, HARDER makes every driver faster and their cars stronger, and UNBEATABLE also puts every driver at Pro level. ORIGINAL is the default
- Toast message added to the Mode Select section that a new FM4ever version is out (only for users who opted-in to check for updates in Setup)

*Improvements*
- MOTION BLUR now has four choices: OFF, RACES ONLY, REPLAYS ONLY and ON. OFF now also keeps the road sharp in races, and the blur no longer disappears while you look around with the mouse
- When a ported car or track can't be converted because one of your Forza Motorsport 4 files is missing or changed, Setup names the file and tells you how to put it back
- The dash display and shift lights now work in the three Ferrari 550 GTS race cars and the #008 Aston Martin DBR9

*Fixes*
- With CAR DETAIL above DEFAULT, a car with vinyls keeps its cockpit and its detailed model after a hit. Before, the cockpit went black
- The roll cages and other bare metal in the cockpits of the Forza Motorsport 3 cars are no longer too bright in tunnels and shade, and light car interiors no longer glow when seen from outside in races
- Racing wheels: force feedback no longer pulls the wheel the way you're steering at speed, it now pulls back toward the center. If you reversed the force in your wheel's own software, turn that off again
- Logitech G29: the throttle and clutch pedals are no longer swapped on Windows
- Linux and Steam Deck: custom liveries no longer lose some of their decals, and Setup now accepts NVIDIA's DLSS file
- Paint shop: racing stripes and lettering always follow the manufacturer color you pick. On some cars they could keep the wrong color or disappear
- Tokyo Circuit: the rear-view mirror shows the whole scene again. Setup offers to update the track
- A changed Forza Motorsport 4 car pack no longer stops the career races from getting your other new cars as opponents
- The driver now sits properly in the seat, seen from outside, on 13 Forza Motorsport 3 cars, including the Audi R8s, both Saleen S7Rs and the No. 25 and No. 35 Supras. Setup offers to update the cars
- Original game bugs on Forza Motorsport 4's own cars, fixed by Setup on your PC: exhaust tips, meshes, side markers and paint with upgrade bumpers on the Honda and Acura Integra Type R, Mazdaspeed Familia, Mazda MX-5 Miata '94, Mitsubishi FTO, Nissan Silvias, Skyline GT-R V-Spec '97 and 350GT, Infiniti G35, Suzuki SX4, and VW Golf GTI and Scirocco GT, the brakes of the VW Bora V6 and Golf R32, the interior colors of the Ferrari F50, 360 Modena and F355 Challenge and the Lamborghini Murcielago '05, the Bugatti Veyron's exhaust, and the Plymouth GTX's air filter
- Porsche Boxster S '03: the dent in the stock rear bumper's license plate recess is gone. Setup offers to update the car

**Version 0.7.9.1 (12/22/2026)**
- Races with 16 cars no longer crash the game while loading, as they could since 0.7.9 on Sidewinder Proving Grounds
- Forza Horizon's two Ford F-150 SVT Raptors, the Limited Collector's Edition and the Halo Edition, have their side steps back, and their rear wing upgrades are no longer missing parts. The Limited Collector's Edition no longer floats in its car select picture. Setup offers to update the cars
- Volkswagen Scirocco R Limited Collector's Edition: the panel behind the exhausts is back. Setup offers to update the car

**Version 0.7.9 (12/22/2026)**

*New*
- Five Forza Horizon Limited Collector's Edition cars are back as ported cars: the LCE Audi Sport quattro, Volkswagen Scirocco R, Ford F-150 SVT Raptor, Mitsubishi Lancer Evolution X GSR and Dodge Charger SRT. Setup converts them when it finds Forza Horizon's LCE car pack
- Racing wheels FM4ever doesn't know by name (MOZA and others) now work, with a standard layout you can change on the wheel pages. Pedals on their own USB cable join the wheel
- Setup's Optional content page has a tab for each game, plus an Extras tab for homespaces. Each tab shows what's installed and what's waiting

*Improvements*
- Rally di Positano: palm trees no longer pop in, blink or disappear in view, and Stage A's pre-race camera now opens on the town with a slow, steady shot
- Mercedes-AMG ONE: the rear wing and front louvres now move as in Forza Motorsport, and the wing rises as an air brake when braking hard at speed
- The steering wheel screens on the No. 23 XANAVI NISMO GT-R, the No. 25 and No. 35 Supras and the No. 4 Corvette C6.R now show their readouts. In 0.7.8 only the shift lights worked
- The KEY BINDINGS screen now blurs and darkens the page behind it, so the bindings are easy to read

*Fixes*
- Unlocking an achievement no longer makes the game hitch for a moment, as it could on the first strike in Top Gear Bowling
- Pressing A on an achievement in My Profile no longer crashes the game
- At INTERNAL RESOLUTION 4x, cars, bowling pins and the road around them no longer get large square shadows
- Logitech G29: the clutch pedal no longer works as the brake on Windows
- MULTISCREEN temporarily removed from My Profile > OPTIONS. If you turned it on before, it is ignored from now on, and the game no longer crashes when it closes itself
- Livery editor: at internal resolutions above 720p, the flashing highlight on a selected vinyl and a new vinyl's colors no longer show stripes, and the frame rate dips less with each flash
- The Forza Motorsport 3 Peugeot 908 and Audi Forza Ultimate R15 TDI now stay in R1 after you buy them, and copies you already own are re-rated once
- Photo mode: the focus reticle no longer flashes up on its own when START brings the HUD back
- The select sound on My Profile's MY STATS and OPPONENTS pages is no longer louder than on the other menus
- The 2011 Chevrolet Volt, and the 1994 Mazda MX-5 Miata with one of its upgrade rear bumpers, no longer lose their exhaust tip up close. This fix was listed for 0.7.8 but didn't take effect on these two cars
- The 2008 Toyota Yaris S's VIS Racing street rear bumper now has a proper exhaust tip
- Wheels now sit centered in their arches on the VW Golf R32, SEAT Leon Cupra R, Hyundai Tuscani Elisa, Scion tC, Suzuki Liana, Toyota Yaris S and Aston Martin DBS
- Backfire flames now come from the real exhaust pipes on the Acura NSX, Chevrolet Corvette Stingray, Lamborghini Huracan Performante, Lotus Emira, Mercedes-AMG ONE and Porsche Cayman GTS
- The 1968 Pontiac GTO Hardtop, 1986 Honda Civic Si, 1963 Volkswagen Type 2 De Luxe, 2012 Gumpert Apollo Enraged and the Fast & Furious 1970 Plymouth Hemi 'Cuda now meet walls and other cars at their actual body, instead of stopping short of it
- Fixes to paint, lamps and wipers: the matte white Lamborghini Huracan LP 610-4 and Gallardo Spyder Performante no longer glare in sunlight, and the Gallardo's brake lights are brighter. The Maserati MC12s' and Aston Martin DBR9's reversing lamps no longer blow out, the Porsche Cayenne Turbo S's indicator lamps no longer show inside the wheel arches, and the Nissan Skyline GT-R Mine's wipers are black. Setup offers to update the cars

**Version 0.7.8 (12/17/2026)**

*New*
- Rebind every key in My Profile > OPTIONS > KEYBOARD + MOUSE > KEY BINDINGS, for driving, menus and cameras, up to three keys each, the mouse's side buttons and wheel included. The on-screen button pictures follow your keys
- In a race, hold the right mouse button and move the mouse to look around the car. Thanks to Eggtooth for both ideas
- Setup can keep your DLC and ported cars and tracks on another drive, next to the game files or in a folder you pick (Install type > OPTIONAL CONTENT FOLDER). Your saves stay where they are
- Setup can download NVIDIA's DLSS and frame generation files from NVIDIA's GitHub with one button. Importing your own files still works. Thanks to CobraFerus for the idea
- In photo mode, START now cycles three views, the HUD hidden with the viewfinder reticle, everything hidden for a clean shot, then the HUD back

*Improvements*
- Setup names the Title Update file it needs (tu00000008_00000000) and where to find it, says which disc it found when it doesn't know a Forza Motorsport 4 disc, and warns when it's started from a different folder than your install
- Setup also takes the European / Australian disc's own final Title Update (tu00000009_00000000)
- The cars from Forza Horizon and Forza Horizon 2, the Fast & Furious cars too, now dent and scrape in crashes like Forza Motorsport 4's own cars
- The steering wheel and dash screens of the Forza Motorsport 3 race cars now work, shift lights included, on the Nissan R390 No. 23, the four Holden Commodore VEs, the Xanavi and Calsonic Nissan GT-Rs, the No. 25 and No. 35 Toyota Supras, the Corvette C6.R and the Porsche 911 GT3 Cup No. 55
- The bonnet camera on the Acura NSX '17, Porsche Cayman GTS '15, Mercedes-AMG ONE '21, Lotus Emira '23 and Chevrolet Corvette Stingray '20 now sits where Forza Motorsport 4 places it on its own cars

*Fixes*
- Pressing FOCUS in photo mode after a race could freeze the picture while the game kept running
- With DLSS or FSR on, skies, distant mountains and homespace backgrounds no longer sway slightly
- Logitech wheels (G29, G920, G923) no longer start with the pedals inverted or the brake and clutch swapped, and force feedback no longer drops out until restarted
- Setup no longer fails to update ported cars when another mod's pack is in the game's content folder, and it names any pack that would hide FM4ever's car names
- On discs with the Title Update built in (the later US and European discs and the Essentials Edition), the Wiesmann logo now updates too, and Setup's step for the manufacturer logos and career opponents no longer fails
- Exhaust tips went missing up close on the SEAT Leon Cupra '07 and ten more Forza Motorsport 4 cars with some rear bumpers, an original game bug. Setup fixes the cars on your PC
- Fixes to many ported cars, including the driver's hands clipping through the steering wheel, backfire flames from the wrong place, aftermarket rims on the 1965 MINI Cooper S and Abarth 595 esseesse, the Corvette Stingray '14's side skirt logo and the Jeep Willys MB's collision. Setup offers to update the cars

**Version 0.7.7 (12/14/2026)**

*New*
- Ported and DLC cars race as AI opponents in career events, alongside FM4's own cars. Setup picks them from the cars you have installed
- Quick Race can race as few as one opponent, the race settings row is now called NUMBER OF OPPONENTS (1 to 15)
- The Mitsubishi, Porsche and Wiesmann logos no longer sit on a white card, they now match the other makes, with white lettering and FM4's soft shadow
- The upgrade shop shows the Edo Competition and Hennessey logos on their parts, made from your own Forza Motorsport 3 or Forza Horizon files

*Improvements*
- Smoother 60 fps with VSYNC ON on 120 Hz and 60 Hz screens when the graphics card is busy
- Fewer first-time stutters with DLSS or FSR on the ported tracks, as more shaders are prepared before the race
- The pre-race STARTING GRID shows a scroll bar when the field has more cars than fit on the screen, and Page Up / Page Down scroll it and the pause menu's standings
- Smoother scrolling through the layouts of the ported tracks in track select
- Setup converts the ported Forza Horizon and Forza Motorsport 3 cars about a third faster
- In ENHANCEMENTS, PORTED TRACK RACES is now called PORTED TRACKS IN EVENT LIST

*Fixes*
- Taking a second Big Shot in the same session no longer fails to save
- A rare crash when a track loads in the background during a race or replay
- A crash when applying a tune with an event loaded, when DIAGNOSTIC LOG was set to FULL
- PRE-RACE VIGNETTE OFF now also removes the dark corners from the intro shots after START RACE
- Thin stripes in the dark fade beside the 3D view on ultrawide screens, and less banding in dark gradients with HDR off
- On the Steam Deck, PC GRAPHICS > PRESET now keeps the preset you picked
- Fixes to many ported cars, including aftermarket part colors and logos, bumper shadows left when a bumper is removed, red race tow hooks, reversing lamps, the Emira's and Huracán Performante's brake calipers, holes in the Corvette Stingray '14, and the in-car countdown shot on the Charger stock cars, Viper GTS-Rs and Peugeot 908 No. 8. Setup offers to update the cars

**Version 0.7.6 (12/12/2026)**

*New*
- Setup can restore one of your automatic save backups (Saves page, Restore a save). Your current save is backed up first, so a restore can be undone

*Improvements*
- The "Saving content" screen at every start shows its progress as a percentage inside the loading circle. The one-time car rating step after updating an older save is about two and a half times faster and carries on where it left off if the game is closed partway
- Smoother scrolling through the car makes with a large DLC collection, and a little faster profile loading. With a big garage, each step through the makes is about three times quicker
- With ASPECT RATIO on MATCH DISPLAY in a window, INTERNAL RESOLUTION scales with the window: a smaller window draws less, and never more than the chosen size at full screen

*Fixes*
- An occasional single-frame stutter at 60 fps with VSYNC ON on 60, 120, 180 and 240 Hz screens. On Linux, 60 fps on a 120 Hz screen also no longer shakes on camera pans
- Brief stutters every few minutes in races with a full grid (most noticeable at Tokyo)
- With a big garage, the game no longer freezes for about a second when a race ends
- With AA (MSAA) set to 2X, black bars covered the top and bottom of the menus and some menu panels were cut off
- The Alpine A110's Forza race front bumper gives its headlamps yellow covers, not red ones. Setup offers to update the car
**Version 0.7.5 (12/11/2026)**

*New*
- Use your own music. Choose a music folder in Setup and turn on CUSTOM MUSIC in the game's AUDIO options
- An in-game guide, as on the Xbox 360 (activated via the Xbox button, BACK + START, or F1). Play your music, adjust volume, view achievements, take screenshots and more
- Ported cars show the game they come from in the car lists
- A GRID row in Quick Race. Race any track with 12 to 16 cars
- Paint names. Every car's colors show their names under the swatches, the maker's own where known (report any errors that you may find!)

*Improvements*
- Better performance: multi-threading on Windows, and faster races with AA (MSAA) on
- True fractional scaling: 1080p and other screen sizes are drawn at their exact size, and DLSS and FSR scale straight to your display
- Smoother frame pacing when playing at 60 fps on 120 Hz displays with VSYNC on
- Sidewinder Proving Grounds' layouts use their Forza Motorsport 2 names, and Tokyo Circuit looks better with baked building shadows and softer shadow edges

*Fixes*
- The paint shop no longer gets stuck loading on the Fast & Furious 2015 Charger, Ghibli S, Road Runner and Hemi Barracuda, and they now take vinyls
- Much shorter wait after races on profiles with a big garage
- Shader stutter the first time you race a track, and music stutter while an event loads
- Collision boxes for Forza Horizon and other ported cars
- A crash while loading a race with CAR DETAIL above DEFAULT and a custom livery
- Setup recognizes more Title Updates and the LCE: Day1 DLC Pack
- Hot Lap has no lap limit again, as on the Xbox 360
- Race and menu music now starts on a different song each time, as on the Xbox 360
- Many ported cars fixes: in-car countdown view, cockpit gauges and markings, mirror shadows, the Abarth 595 esseesse's hands
- Chase cameras no longer jump up under the Sidewinder bridge and on Rally di Positano
- Other small fixes

**Version 0.7.3 (12/06/2026)**

*New*
- GAMEPLAY page in Options, inspired by Project Forza Plus 4: realistic fuel tanks and tire wear, more tire grip, quicker countersteer, half or double prize money, longer Event List and World Tour races, and an option to turn off level-up reward cars
- POWER UNITS option: show engine power in HP, PS or kW, whatever your units setting

*Improvements*
- Fewer pops and clicks in the sound (thanks to i2kiselev and barbo500 for their research into the causes)

*Fixes*
- Linux and Steam Deck: Forza Motorsport (2023) cars now have their own engine sounds
- Updates no longer stop with "The game code wasn't recompiled"
- Other small fixes

**Version 0.7.2 (12/04/2026)**
- Fixed FM4ever not starting on Linux and the Steam Deck

**Version 0.7.1 (12/04/2026)**
- Setup now accepts multiple versions of FM4 DLC
- New Language choice on Setup's User Profile page. Play in any of the game's 16 languages. New text unique to FM4ever remains untranslated for the time being

**Version 0.7.0 (12/03/2026)**
- Initial release

</details>
