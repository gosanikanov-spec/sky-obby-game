# Sky Obby

A multiplayer 3D obstacle course ("obby") written in C++ with [raylib](https://www.raylib.com/).
Jump across floating platforms above a lava sea, dodge spinning bars and wrecking balls,
push crates, ride conveyor belts and race your friends to the golden finish.

![Sky Obby icon](icon/skyobby-icon-1024.png)

## Features

- A big hi-tech lobby hall where you start (glowing floor, hologram, lit portals, a roof with
  light panels and a band of windows looking out over the lava), with a portal to
  each of three levels:
  - **Easy**: wide platforms, small gaps and slow obstacles (5 stages)
  - **Medium**: stepping stones, moving platforms, kill bricks, a spinning sweeper, a
    wrecking-ball bridge, a bounce pad with falling tiles, a crate wall and a backwards
    conveyor belt (8 stages)
  - **Hard**: tiny stones and long jumps, fast movers, a spinner between narrow beams,
    falling tiles, a pendulum gauntlet, a fast conveyor and tiny stones to the finish
    (7 stages)
  - **Open World**: a huge landscape of rolling hills, forests and lava rivers built for
    speed. Slopes speed you up, crests launch you, landing smoothly along a downslope
    adds speed (chain them for combos) while hard flat landings cost it, diving (Ctrl or
    E) drops you fast, and glowing orbs give a burst of speed
  - **Golf**: three holes on a floating island. Aim with A/D, hold Space for power and let
    go to swing, Q switches between driver and putter (the putter is picked on the green).
    The ball flies, bounces and rolls, slower in the rough; the lava costs a stroke
  - **Ski**: a downhill run through slalom gates and over jumps. A/D carve, S snowplows,
    W skates, Space jumps; a missed gate adds 2 seconds. Best time and ghost are saved
- Ten minigames, on the lobby's back row, each with a saved best score:
  - **Lava Rise**: climb a spiral tower while the lava rises faster and faster
  - **Falling Floor**: three floors of tiles that drop once you step on them; survive
  - **Sweeper**: jump the spinning bars, which speed up, with a second joining later
  - **Sky Dive**: jump from 300 m, steer through rings and land on the bullseye
  - **Target Throw**: ten throws at a target that moves further away each time
  - **Bounce Climb**: bounce pad to pad up a spiral into the sky; how high can you get?
  - **Meteor Shower**: meteors rain down on an open arena, faster and faster. Red circles
    show where they land; a near miss throws you, a direct hit ends it
  - **Coin Rush**: a minute to grab as many coins as you can over the floor and platforms
  - **Color Floor**: a colour is called; when the bar runs out every other tile drops
  - **Basketball**: a two-minute game, 1 on 1 against the CPU, 3 on 3 with two CPU
    teammates against three CPU players (press T on the court to switch), or 1 on 1
    online against the first other player on the court. With the ball: dribble with
    WASD, hold Space (or the left mouse button) to rise for a jumper and let go when the shot
    meter reaches the line in the green band, press Space driving at the rim to dunk (two
    hands, a tomahawk or a windmill), and E or Q to pass to the teammate you face (a ring
    shows who). Pass to a teammate cutting to the rim and it becomes an alley-oop. When a
    teammate has it, E calls for the ball. On defence: Space jumps to contest or block,
    E or a click reaches for a steal; defenders in the lane can pick off passes. After a
    basket the other team takes the ball at the top of the key; after a defensive
    rebound or a steal it has to be taken back past the arc. 24-second shot clock, threes
    from past the arc, and three makes in a row puts you on fire
- **Creative**: a block-building mode on a floating island. Mouse to look, left click to
  break, right click to place, 1-0 or the wheel to pick from ten blocks (grass, dirt,
  stone, planks, log, bricks, sand, leaves, glass, lamp), F or a double tap of Space to
  fly (Space up, Ctrl down), V for third person. Your build is saved. Online, everyone
  on the server builds together on one shared island, and players who join later get
  everything built so far
- Skydiving: on long fast falls the player arches belly-down with arms spread, or dives
  head-first when diving
- Snappy obby-style movement, flings, and a character that falls apart when you die
- A realistic human player model, bent at its joints every frame to walk, run, jump and
  tumble, with procedural skin, T-shirt, jeans, sneakers, hair and a face; it breaks
  apart at the joints when you die
- A molten lava sea with drifting cooled plates and glowing cracks, embers rising from it,
  glowing smoke over it and its orange light on everything above
- Craggy rock spires and floating islands, swaying grass, weathered stone, a sky with
  drifting clouds, and a smoking volcano on the horizon
- Volumetric light shafts through the haze
- Physically based lighting, soft sun shadows, ambient occlusion, bloom, sun rays and
  procedural materials
- Graphics quality setting (Low, Medium, High) in the Esc menu for slower computers
- Synthesized sound: footsteps, jumps, landings, the bounce pad, deaths, lava splashes,
  checkpoint chimes, a finish fanfare, and rumbling lava and wind
- Your personal best is saved, and a glowing ghost replays your best run so you can race
  it; each checkpoint shows how far ahead or behind it you are
- Multiplayer for up to 12 players, a list of games on your network, server names and an
  admin panel for the host
- Optional internet hosting (UPnP / NAT-PMP port mapping) and Discord status with Join
- Runs on macOS, Windows and Linux

## Controls

| Key | Action |
|---|---|
| WASD | Move |
| Space | Jump (hold to keep jumping) |
| Right mouse | Look around |
| Shift | Shift lock |
| Scroll | Zoom |
| R | Reset to checkpoint |
| G | Show or hide the best-run ghost |
| L | Back to the lobby |
| Ctrl or E | Dive (open world, in the air) |
| Esc | Menu: settings, online, Discord, admin |

## Playing together

Open the menu with Esc, go to **Online** and click **Host a game**. Players on the same
network see your game listed and can join it with one click. For players elsewhere, turn on
**Let players join over the internet**, or forward UDP port 7777 on your router.

From a terminal:

```
obby host [name]                      host and play
obby join <address> [name]            join a game
obby server [internet] [--name "My server"]   run only the server
```

The player connecting from the same computer as the server is its admin and can kick, ban,
bring players, announce messages and lock the server.

## Building

All platforms need a C++17 compiler and raylib 6.2.

**macOS**: build the app (it fetches and builds raylib 6.2 the first time; run it again
after `git pull` to update):

```
xcode-select --install                       # once, if the command line tools are missing
./packaging/macos/make-app.sh --install      # builds Sky Obby.app and copies it to /Applications
```

**Arch Linux**: use the PKGBUILD in [`packaging/arch`](packaging/arch):

```
cd packaging/arch
makepkg -si
```

**Linux** (other distributions): build raylib 6.2 from source, then

```
g++ -std=c++17 -O2 main.cpp -o obby -I<raylib>/src <raylib>/src/libraylib.a -lGL -lm -lpthread -ldl -lrt -lX11
```

**Windows**: download `SkyObby-<version>.exe` from the [releases](../../releases) (one file, no
install), or cross-compile with MinGW-w64 and raylib built for Windows:

```
x86_64-w64-mingw32-g++ -std=c++17 -O2 main.cpp platform_win.cpp -o SkyObby.exe -I<raylib>/src \
  <raylib-win>/libraylib.a -lopengl32 -lgdi32 -lwinmm -lws2_32 -liphlpapi \
  -static -static-libgcc -static-libstdc++ -mwindows
```

## Files

| File | What it does |
|---|---|
| `main.cpp` | The game: level, physics, character, rendering, menu |
| `body_mesh.h` | The player's body mesh |
| `sound.h` | Sound effects and ambience, synthesized at startup |
| `voxel.h` | Creative mode's blocks: storage, meshing, aiming, saving |
| `net.h` | Multiplayer: server, client, game list, admin commands |
| `portmap.h` | Opens a router port for internet play (UPnP / NAT-PMP) |
| `discord.h` | Discord status and Join, through Discord's local connection |
| `platform.h`, `adapter.h`, `platform_win.cpp` | Differences between macOS, Windows and Linux |
| `icon/` | App icon sources |

## License

All rights reserved. The source is shared for viewing and building only; no permission is
given to copy, modify or redistribute it.
