# SlamVision for PS Vita (unofficial port)

An unofficial PS Vita port of the **SlamVision** website, a set of 24/7 retro
wrestling channels with a cable-style guide:

**https://ring-channel-tv.emergent.host**

The website, its name, its channel line-up and its schedule are the work of
the site's creator. This port is not affiliated with or endorsed by them; it
is a free viewer that asks the site what is on and plays it on a Vita. If you
like it, visit the site.

**To the site's creator:** if you would like anything changed, credited
differently or taken down, contact sycorange (same name on GitHub, Reddit and
Discord) and it will be done.

The app holds no video. Like the website, it plays files hosted on the
Internet Archive, and what is available there can change at any time.

## What you need

- A PS Vita with HENkaku or Ensō (the app uses taiHEN).
- Wi-Fi.
- About 60 MB free on the memory card for the app's own files.

Tested on one console only: a PS Vita 2000 on firmware 3.65 Ensō. Other
models, other firmware versions and the PS TV are untested.

## Install

1. Download `SlamVision.vpk` from the `release` folder of this repository,
   copy it to the Vita and install it with VitaShell.
2. Start SlamVision from its bubble. It tunes to the channel you last watched.

## Controls

| Button | What it does |
|---|---|
| UP or R | Next channel |
| DOWN or L | Previous channel |
| SELECT | Open or close the guide |
| In the guide: UP/DOWN, LEFT/RIGHT, L/R | Move by channel, by time, by page |
| In the guide: CROSS | Tune to the highlighted channel |
| SQUARE | Picture size: Fit, Stretch, Zoom |
| TRIANGLE | Show the info banner |
| CROSS on a message screen | Try again |
| START | Quit (the PS button is locked while the app runs) |

## Good to know

- **Quit with START. The PS button is off while the app runs.** It is locked
  the same way VitaShell locks it during a USB connection, and pressing it shows
  the Vita's "not available" mark. The reason: for the 1080p channels the app
  changes how the Vita's video decoder is called, and puts that back when you
  quit with START. Closing the app from the home screen would skip that step
  and other video apps could then crash until the Vita is restarted. The same
  can still happen if the app itself crashes; restarting the Vita clears it.
- **Changing channel takes about 7 to 20 seconds.** Most of that is the
  Internet Archive's servers. Coming back to a channel you watched recently is
  quicker.
- **1080p channels** play in a special mode that was only tried on the console
  named above. On other firmware the app checks first and, if it does not
  recognise the system, skips those shows instead of risking a crash.
- **Some shows will be missing.** When a file has been removed from the
  Internet Archive the app says so and tunes in again when the next show starts.
- **Being a few seconds off the site's schedule is normal.** The app joins
  each show slightly ahead of the clock so the picture starts sooner.

## Files the app keeps

All in `ux0:data/SlamVision/`:

- `log.txt`: what happened in the last session. Useful when reporting a problem.
- `index/`: the index of the eight most recent videos (up to about 55 MB), so
  returning to them is faster. Safe to delete.
- `servers.txt`, `last_channel.txt`, `picture_mode.txt`: small settings files.
- Create an empty `verbose.txt` there for much more detailed logging.

## Building from source

Needs VitaSDK with the vita2d, curl, OpenSSL, zstd and taiHEN packages.

    cmake -S . -B build
    cmake --build build

The tests in `tests/` run on a PC with gcc, for example:

    gcc -I src tests/test_hd_logic.c src/hd_logic.c -o th -lm && ./th
    gcc -I src tests/test_bars.c src/bars.c -o tb && ./tb
    gcc -I src tests/test_mp4index.c src/mp4index.c -o tx && ./tx

The download test needs any file of about 24 MB, here called `big.bin`:

    python3 tests/range_server.py 8765 big.bin &
    gcc -I src tests/test_stream.c src/stream.c src/api.c src/net.c src/cJSON.c -o ts -lcurl -lssl -lcrypto -lpthread
    ./ts big.bin

`tools/` holds the scripts that draw the artwork.

## Credits and licences

- The SlamVision website: its creator, at the address above.
- This port: sycorange. Its code is under the MIT licence (see `LICENSE`).
- Libraries, fonts and certificate data from other projects are listed in
  `THIRD-PARTY-NOTICES.md`.
