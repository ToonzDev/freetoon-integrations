# Bordspellen

Dammen, schaken, vier op een rij en reversi for FreeToon, on Toon 1 and Toon 2.

You can play:

- against Toon, at three levels;
- with two players taking turns on the same screen;
- against another Toon in the same network;
- online through the relay server, against anyone who picks the same room.

On the server you can also be matched with a random opponent, join a waiting player from the list, or play along on your phone with a QR code.

This is a C/LVGL port of the Bordspellen QML app (1.7.1). Games are exchanged in the same format, so it plays against the QML app, the web page and the same server.

## What it does

- A hint button and taking back a move (only against Toon or two players on one screen).
- A time limit per move, shown as a ring around the turn disc.
- Resigning, a rematch, and replaying a finished game move by move.
- Moves are animated. The opponent's move is shown for a moment before it is played.
- The tile shows the current game and its score. In a network game it says "Jouw beurt!" as soon as the opponent has moved, also while the app is closed.

## Files

| File | What it is |
|---|---|
| `bg_engine.c` | Rules and computer players of the four games. A one-to-one port of the QML app's JavaScript engines: every side replays the move list with its own engine, so the rules must not drift. |
| `bg_net.c` | The exchanged game (protocol 2), the merge rule shared with the server and the web page, and a small HTTP client (`https://` goes through curl). |
| `bg_app.c` | The app logic: game control, the computer player in a worker thread, the clock, network play and matchmaking. A port of `GameController.qml` and `BoardgamesApp.qml`. |
| `screen_boardgames.c` | The screens (`boardgames_ui.so`): game pages, the game menu, settings and the dialogs. |
| `boardgames_daemon.c` | The tile (`freetoon-app-boardgames`). |
| `pieces/` | Chess pieces at 64 px, and in `pieces/<size>/` scaled beforehand to each size the screens use (`tools/scale_pieces.py`, Pillow). |

The settings and games live in `/mnt/data/tsc/boardgames.userSettings.json`. That is the QML app's own file, so a Toon that ran the QML app keeps its player id, name, scores and running games.

In play against another Toon, each Toon publishes its game as `/qmf/www/boardgames-<game>.json`, which lighttpd on port 80 serves.

## Building and testing

```sh
make TARGET=toon2 && make TARGET=toon1        # binaries + plugins
make test                                     # engines (chess perft, self-play) and network, under ASan
make test SERVER=http://127.0.0.1:18643/      # also a game through a local boardgames_server.py
make sim && make sim1                         # plugin for toonui-sim / toonui-sim1 (into /tmp)
```

In the simulator, run `SIM_PLUGIN=/tmp/boardgames_ui.sim.so BG_DIR=<this folder> BG_SETTINGS=<file> toonui-sim plugin out.ppm [x,y taps]`. Set `BG_SIM_PAGE=menu` or `BG_SIM_PAGE=settings` to start on that page.
