<!-- TEMPLATE for every release. Fill in each {{...}}, delete what doesn't apply. publish_release.sh refuses notes with a {{ left in them. -->
<div align="center">
<img src="https://raw.githubusercontent.com/screambl00dyg0re/eoh-pc-releases/main/pictures/banner.jpg" alt="Eyes of Heaven, unofficial PC port" width="100%">

# {{HEADLINE, a few words}}

{{ONE OR TWO SENTENCES: what this version is about and why you'd want it}}
</div>

> [!TIP]
> **Updating?** Extract the zip over your old folder. Your saves and settings stay. {{Can it play online with the last version?}}

## Which file do I download?

**`EyesOfHeaven-PC-{{TAG}}-Windows-x64.zip`**. That's the only one you need to play. The others are source code and checksums.

## What's new

{{2 to 5 BIG THINGS, each a short bold name and one or two sentences. One picture if there's something to see: put it in pictures/releases/ with the version in its name, so old releases keep theirs.}}

<details>
<summary><b>Everything that changed</b></summary>

**Online**
- {{...}}

**Launcher and menu**
- {{...}}

**Game and graphics**
- {{...}}

**Fixes**
- {{...}}

</details>

## Please test this

- {{What needs trying in THIS version, most important first}}

## Known problems

- {{Only what's still true in THIS version}}

<details>
<summary><b>First time here? Start with this</b></summary>

1. You need your own dump of the European PS4 game, **CUSA04909, version 01.00** (no update), as an extracted folder with `eboot.bin`, `data`, `sce_sys` and `sce_module` in it. A `.pkg` file won't work.
2. Download the zip above and extract the whole folder somewhere normal, like `C:\Games\EyesOfHeaven`.
3. Open **`Eyes of Heaven.exe`**. If Windows says "Windows protected your PC", click **More info**, then **Run anyway** (the program isn't digitally signed).
4. Drop your game folder on the window, and click **Play**. For online play, click **Online** in the launcher.

More help is on the [main page](https://github.com/screambl00dyg0re/eoh-pc-releases#readme).

</details>

<details>
<summary><b>Source code, licences and checksums</b></summary>

No game files are included. The only things in here from the game are its logo and its promotional picture in the launcher, which belong to its owners. The port is free software (GNU GPL v2 or later): its source code is the `-source.zip`, and the source of the bundled GPL/LGPL libraries is the `-third-party-sources.zip`. Checksums are in `SHA256SUMS.txt`. Credits are in `README.txt`, licences in the `licenses` folder.

</details>

---

**Something went wrong?** Click **Report a problem** in the launcher's Settings and post the zip as a [bug report](https://github.com/screambl00dyg0re/eoh-pc-releases/issues/new/choose). Even "it worked fine for 2 hours" helps.

I hope this brings someone, somewhere, a little bit of joy in this world. Thanks for visiting.
