# Eyes of Heaven PC port: how to play online (beta)

Singles and Doubles, up to 4 players, rollback netcode, 30 or 60 FPS. It's a beta, so things can
still break. If they do, tell me (see the bottom of this page).

## What you need

Your own copy of the European PS4 game, **CUSA04909, version 01.00** (no update), as an extracted
folder with these four in it: `eboot.bin`, `data`, `sce_sys` and `sce_module`. A `.pkg` file won't work.

Get everyone on the newest version of the port. A controller is best, and a cable beats Wi-Fi.

## Setting it up (once)

1. Extract the zip into a new folder, like `C:\Games\EyesOfHeaven`.
2. Open **`Eyes of Heaven.exe`**. If Windows says "Windows protected your PC", click **More info**,
   then **Run anyway** (the program isn't signed).
3. Drop **your game folder** on the window. It checks everything for you.
4. Pick how the game should look, and type **the name other players will see**: 3 to 16 letters or
   numbers, `-` and `_` are fine too.
5. Click **Play Online**. If Windows asks about the firewall, click **Allow**.

## Playing

- In the game: **Online battle > Player Match**, then **Singles** or **Doubles**.
- **Host Match** makes a room. **Quick Match** and **Custom Match** join one.
- **Friends:** press **F1** (or R3 + L2 on a controller), then **Game > Friends**. To play with one,
  make a room and use **Invite a Friend**.
- **30 or 60 FPS:** if one player is on 30, the whole room plays at 30, so nobody gets an edge. Don't
  want that? Turn on **60 FPS players only** in the same menu.
- If your router blocks a direct connection, the match goes through our relay server by itself.
  Nothing to set up.
- **Play** in the launcher is offline. For online, always start with **Online**.

## If something goes wrong

The game tells you in the top right corner what happened and what to do:

| It says | Do this |
|---|---|
| Another player probably uses this name already | Pick another: in the launcher's **Settings**, **Change** next to **Online name**. |
| The online server didn't answer | Check your internet and restart the game. If it still says so, the server may be down. Try later. |
| This version of the PC port is too old, or Different port version | Everyone needs the newest beta. Download it and try again. |
| Couldn't connect to (player) | Try again, or play someone else. It says whose side the problem is on. |
| Lost the online server | Just wait. It reconnects by itself and says "Back online". |

If a fight loses its connection for about 10 seconds, the game ends it with its own lost-connection
screen. That's the game, not a crash. Go back to the menu and play again.

## Reporting a problem

Click **Report a problem** in the launcher's Settings, the sooner the better (it keeps the logs of your last five
starts). It saves one zip on your Desktop. No game files and no passwords are in it, and
your Windows user name is removed. Post it as a bug report:
https://github.com/screambl00dyg0re/eoh-pc-releases/issues/new/choose

Tell me what happened, what you were doing, wired or Wi-Fi, and roughly where you are. Even "it worked
fine for 2 hours" helps. Have fun!
