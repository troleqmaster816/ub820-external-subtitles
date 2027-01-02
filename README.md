# UB820 Helper

**UB820 Helper** is an unofficial mod for the **Panasonic DP-UB820** and **DP-UB824** Ultra HD Blu-ray
players. It adds features they don't have and gives you more control over how you watch your discs.
Helper runs from a USB stick and leaves the firmware untouched. After a full restart, the player is back
to stock until you start Helper again.

[Downloads and release notes](https://github.com/troleqmaster816/ub820-external-subtitles/releases)
· [Set it up](#set-it-up) · [Update](#update-an-existing-stick) · [Subtitles](#pick-a-subtitle-file)
· [External Audio](source/features/audio/README.md) · [Questions](#questions-and-fixes)

<p align="center">
  <img src="docs/images/subtitle-on-film.png" alt="A two-line subtitle drawn by UB820 Helper in the Soft Grey look over a film">
</p>

## What you can do

- **Bring your own subtitles.** Pick a text file during a Blu-ray, Ultra HD Blu-ray or DVD.
  On Blu-ray and Ultra HD Blu-ray you can also use image subtitles (`.sup`).
- **Find subtitles online.** Search OpenSubtitles by the disc's title, choose a result and save it to the USB stick.
- **Choose a soundtrack from the stick.** On Blu-ray and Ultra HD Blu-ray, [External Audio](#play-a-soundtrack)
  lets you swap the disc's sound for a file of your own.
- **Make subtitles easy to read.** Choose a look, add your own fonts and adjust the timing as you watch.
  Helper remembers which file goes with each disc.
- **Send files from your phone or computer** over your home network with [SFTP](#send-files-over-your-home-network).
- **Change the player's settings.** Choose a disc region, try dark menus or turn off automatic shutdown.
  See [Player options](#player-options) for the full list.

| | |
| --- | --- |
| <img src="source/features/audio/images/tracks.png" width="480" alt="Choose a track in External Audio, with an English dub and a commentary available"> | <img src="docs/images/subtitle-configurator.png" width="480" alt="Subtitle Configurator with Cinema Box selected and a sample over the film"> |
| Pick a soundtrack in **External Audio** | Try a look in the **Subtitle Configurator** |

## What you need

| | |
| --- | --- |
| **Player** | Panasonic DP-UB820 or DP-UB824. The DP-UB420, DP-UB424 and DP-UB9000 are unsupported. |
| **Firmware** | 1.82 or 1.85. If you're on 1.84, update to 1.85 first. |
| **USB stick** | One stick formatted as **FAT32** or **exFAT**. Use exFAT for files of 4 GiB or more. |

Helper has been tested on hardware running firmware 1.82. I'd welcome
[reports from owners using 1.85 or a revision A player](https://github.com/troleqmaster816/ub820-external-subtitles/issues).

## Set it up

1. Extract the Helper ZIP from [Releases](https://github.com/troleqmaster816/ub820-external-subtitles/releases)
   to the root of the stick. You should see `LOADER.MKV` next to the `sub` folder.
2. Copy your subtitle or audio files to the root of the stick or a folder such as `Movies`.
3. Start with the player fully off. If Quick Start is on, unplug the player for a few seconds after shutdown.
4. Insert the stick, switch the player on and open **USB > Video**. Play `LOADER.MKV` **once**.
   The player says it cannot play the file. Close the message. This is expected.
5. Start the film. Press **INTERNET** for subtitles, or **OPTION** for **External Audio**.

Leave the stick in while Helper runs. **Don't play `LOADER.MKV` again while Helper is running.**
Quick Start can keep it running through standby. With the default settings, the **Netflix button**
opens the Helper menu. If you're unsure whether Helper is running, shut down and unplug the player
for a few seconds before starting over.

To use the player without Helper, fully restart it and leave `LOADER.MKV` alone.

### Update an existing stick

1. Shut the player down and unplug it. Back up the stick on your computer.
2. From the new ZIP, copy `sub/engage` and `sub/helper-fonts/` into the existing `sub` folder,
   replacing the old program and bundled fonts. Keep your other files, including `sub/modules.cfg`
   and your saved choices.
3. Put the stick back in, start the player and play `LOADER.MKV` once as above.

If you had **Blu-ray region** set to **Auto**, Helper now uses **Player default**. DVD region still has **Auto**.

If you still use a settings file from 0.3 and want to see **CPU optimization**, set `enabled=1`
under `[cpu]` in `sub/modules.cfg`.

## Open UB820 Helper

- Press the **Netflix button** on the home screen, in a menu or during a film. Press it again to close.
- Or press **OPTION** and choose **UB820 Helper**.
- For player settings, you can also use **Setup > Player Settings > System > UB820 Helper**.

**INTERNET** opens **External Subtitles**. **RETURN** goes back one step. To get the internet portal
back, set `internet_key=internet` under `[remote]` in `sub/modules.cfg` and fully restart the player.

### No Netflix or INTERNET button?

You can use **9** to open or close Helper and **0** for External Subtitles. These shortcuts are off by
default. The Netflix and INTERNET buttons keep their own settings.

> [!WARNING]
> **You may lose 9 and 0 when entering a PIN or choosing a disc, title or chapter by number.**
> With external subtitles enabled, 0 can be unavailable even when the subtitle list can't open.

To opt in, set `alternative_key_mapping=1` under `[remote]` in `sub/modules.cfg` before starting Helper.
In the Subtitle Configurator, **0** still previews and **1–8** still choose looks.

To get the numbers back, fully restart the player and leave Helper off. Quick Start standby may keep
Helper running, so unplug the player for a few seconds after shutdown if needed. Set
`alternative_key_mapping=0` on the stick before starting Helper again.

## Play a soundtrack

**External Audio** replaces the disc's sound with a soundtrack from your USB stick, while the picture still
comes from the disc. You can use it for a dub from another edition, a commentary or a different mix.

1. Copy the soundtrack to your Helper stick. One made for the same cut of the film works best.
2. Start the film, press **OPTION** and choose **External Audio**.
3. Highlight the file and press **OK**. If it has several tracks, choose one.

The new track takes over as soon as it's ready. If it doesn't line up with the picture, press **GREEN** on
the External Audio settings page to adjust **Sync**. **RED** switches between your soundtrack and the disc.
Helper remembers your choice for each disc.

External Audio is experimental. It works with compatible 2D Blu-ray and Ultra HD Blu-ray titles, but not
with DVDs. The [External Audio guide](source/features/audio/README.md) covers formats, timing, Dolby Atmos
and DTS:X, and what to do if something goes wrong.

## Pick a subtitle file

Press **INTERNET**, or choose **OPTION > External Subtitles**. Highlight a file and press **OK**.
The subtitles start at the current point in the film. A dot marks the file in use.

Use `.srt` files, or `.txt` files in SRT or TMPlayer format. For Blu-ray and Ultra HD Blu-ray
you can also pick `.sup` files (PGS).

| Button | What it does |
| --- | --- |
| RED | Turns subtitles on or off. The disc's own subtitles are not affected. |
| GREEN | Text brightness. ◀▶ change it by 1 %, ▲▼ by 10 %, OK keeps it, RETURN cancels. The film keeps playing. |
| YELLOW | Switches between **Folders** and **All subtitles**. The combined list searches up to three folders deep. If it finds more than 64 subtitle files, Helper switches back to **Folders**. |
| BLUE | Lists folders first or files first. |

You can still pause, skip or fast-forward with the list open.

### Find subtitles online

Downloads are limited to 1 MiB by the USB writer.
Choose the downloaded file from the subtitle list to use it. If the title is missing or incorrect, press
**GREEN** on the language or results page to edit it with the on-screen remote-control keyboard.
The keyboard follows `opensubtitles_language` in `sub/modules.cfg` (default `en`): English,
Swedish, Finnish, Norwegian, Danish, German, French, Spanish, Portuguese, Italian, Dutch and Polish
layouts are available. Other languages use the English layout.

Searching requires an OpenSubtitles API key and an internet connection. OpenSubtitles requires one
developer API key per application and does not allow apps to ask users to create their own. The
project API key is included in builds by setting `OPENSUBTITLES_API_KEY` in the build environment;
it is not configured on the USB stick. Treat the distributed Helper as containing a public
client-side key: it can be extracted from the binary. Requests use the player's libcurl/OpenSSL
runtime with certificate and hostname verification enabled. To use your OpenSubtitles account for
downloads, optionally set both `opensubtitles_username=...` and `opensubtitles_password=...` in `[external_subtitles]`. This can
provide a higher account download allowance than anonymous access, subject to your account's own
quota. Credentials are plain text on the USB stick and are not logged; keep the stick private.
Leave both blank to download anonymously (5 downloads per IP per 24 hours by default).
Search results are capped at 32 entries; use Up/Down to scroll the list.
Before an OpenSubtitles request, the add-on checks that the player's clock is in a supported range and
attempts to synchronize it with NTP if needed. If TLS reports a certificate date error, it makes one
synchronization attempt and retries the request once. This sets the player's shared system clock.

**Disc memory** keeps the file and timing for up to 200 discs. If a disc has no saved choice, Helper
tries `sub/sub.srt` if it exists. If a remembered file has moved, pick it again.

### On a DVD

Start the film or episode before pressing **OK** on a file. You can browse in a DVD menu, but you may
see **Selection is available during playback**. Only text subtitles work on a DVD, even though a `.sup`
file may appear in the list.

The choice is **per disc**, so on a DVD with several episodes, pick the right file as each episode
starts. On some DVDs the elapsed time starts over partway through a title. A single subtitle file for
the whole title can then go out of sync.

### Timing and letters

On a Blu-ray, open **OPTION > Subtitle Settings**. On a DVD, open **OPTION > UB820 Helper** during
the film. **Character Code** is available for text files that need it.

- **Synchronization** moves subtitles up to 5 minutes earlier or later. Use **◀ ▶** for 0.05 seconds
  and **▲ ▼** for 1 second. **RED** lines up the last line with what you just heard, **BLUE** the next
  line. **YELLOW** restores the file's timing. Press **OK** to save.
- **Character Code** changes how Helper reads the letters. Helper recognises most files on its own.
  If it asks **Which line looks right?**, choose the line that reads correctly and press **OK**.
  Helper remembers the answer for that file.

| | |
| --- | --- |
| <img src="docs/images/synchronization.png" width="480" alt="Synchronization window at the top of the screen, subtitles 1.25 s earlier"> | <img src="docs/images/which-line-looks-right.png" width="480" alt="Which line looks right? question with two readings of the same French line"> |
| **Synchronization** during a film | **Which line looks right?** |

<details>
<summary>Character sets Helper reads</summary>

Unicode (UTF-8, UTF-16 and UTF-32), Central European (Windows-1250 and ISO-8859-2), Western (Windows-1252 and
ISO-8859-15), Cyrillic (Windows-1251, ISO-8859-5 and KOI8-R), Greek (Windows-1253 and ISO-8859-7), Turkish
(Windows-1254 and ISO-8859-9), Baltic (Windows-1257 and ISO-8859-13), Hebrew (Windows-1255), Arabic (Windows-1256)
and Simplified Chinese (GB2312).

</details>

## Make subtitles look your way

During a film, open **OPTION > UB820 Helper > Subtitle Configurator**. On a Blu-ray you can also
open it from **Subtitle Settings**. Move between looks to see each one over your film before you keep it.

<p align="center">
  <img src="docs/images/subtitle-configurator.png" width="720" alt="Eight looks in the Subtitle Configurator, with Cinema Box shown over the film">
</p>

- On **Looks**, choose Classic, Soft Grey, Clean, Bold Edge, Cinema Box, Yellow, Large & Clear and **Your style**.
  Press **OK** on a look to use it.
- **Adjust** lets you change Font, Size, Brightness, Edge, Colour and Height.
- **Details** gives you finer control over the text, outline, shadow, box and layout.
- **Applies to** lets you use one style everywhere or separate ones for SDR, HDR and Dolby Vision.

| | |
| --- | --- |
| <img src="docs/images/look-classic.png" width="480" alt="Classic, white subtitles with a black edge"> | <img src="docs/images/look-soft-grey.png" width="480" alt="Soft Grey, warm grey text with a soft edge"> |
| Classic | Soft Grey |
| <img src="docs/images/look-cinema-box.png" width="480" alt="Cinema Box with white text on a dark box"> | <img src="docs/images/look-large-clear.png" width="480" alt="Large and Clear with large bold text on a dark box"> |
| Cinema Box | Large & Clear |

Helper saves your look on the stick. Image subtitles (`.sup`) keep their own appearance.

### Add a font

Copy individual `.ttf` or `.otf` files directly into `sub/fonts/`. Create the folder if needed.
Leave `sub/helper-fonts/` for the three fonts that come with Helper.

During a film with external text subtitles, open **Subtitle Configurator > Adjust > Font** and scroll to
**On your USB stick (sub/fonts)**. If you send a font over SFTP, reopen the list. Wait for
**Checking fonts...** to finish. A greyed-out entry tells you why the font can't be used.

Helper offers up to 16 of your fonts, up to 16 MiB each and 32 MiB in total. Web fonts and font
collections won't work.

### Move or dim the disc's own subtitles

On a Blu-ray or Ultra HD Blu-ray, turn external subtitles off and open **OPTION > Subtitle Settings**.
Adjust **Position** or **Luminance** there. Helper remembers **one pair of settings for all Blu-rays
and Ultra HD Blu-rays**. Changing them on one disc changes them for the next one too. Your external
subtitle look is separate.

## Player options

Open **UB820 Helper** and scroll down for more rows. Some rows depend on your player or what's playing.
For the Subtitle Configurator, use **OPTION** or the **Netflix button**.

| Row | What it does | Default |
| --- | --- | --- |
| **Blu-ray region** | Choose **A**, **B**, **C** or **A+B+C** for the next disc. If a disc refuses **A+B+C**, try its own region. | Player default |
| **DVD region** | Choose **Auto**, **No region check** or a region from 1 to 8. The drive may still refuse some encrypted DVDs from another region. | Player default |
| **PAL DVD** | On North American models, try this for PAL DVDs. Your TV needs to accept 50 Hz. Takes effect with the next disc. | Off |
| **Unlock disc controls** | Try this if a disc blocks skipping warnings, opening menus or changing tracks. Takes effect with the next disc. | Off |
| **Netflix button** | Open Helper, open Netflix or do nothing. | UB820 Helper |
| **Auto power-off** | Choose **Off** to keep the player on when idle. | On |
| **CPU optimization** | Let two background tasks rest until they have work. | Off |
| **SFTP** | Send files to the stick from a phone or computer. | Off |
| **Dark menus** | Darken the OPTION menu and Player Settings. Close the menu and reopen it to see the change. In Setup, leave Player Settings completely first. | Off |
| **Helper log** / **Save log to USB** | Read recent messages or save a copy on the stick. | |

When **External Audio** takes the place of **Sound Settings**, you'll find **Sound Settings** under
**OPTION > Operation Menu**.

## Send files over your home network

SFTP lets you change files on the stick without taking it out of the player. **Use it only on a trusted
home network.** Anyone with the login details can change or delete your files.

1. Connect the player and your phone or computer to the same network.
2. Open **UB820 Helper > SFTP**, choose **SFTP** and switch it **On**.
3. Choose **SFTP** in your file transfer app. Enter the **Address**, **Login** and **Password** shown
   on the TV. Use port **22** unless the address shows another port. SFTP works even with Helper's SSH option off.
4. Send your files. Let transfers finish, disconnect the app and turn **SFTP** off when you're done.
   If you leave it on and the setting is saved, it starts again with Helper.

Keep the details on the TV and any backups of the stick private. **New password** changes the password
for future connections.
If the page says **Read-only for now**, you can browse and download, but uploads and changes are off.
Some Helper files are hidden or protected. To replace or delete a soundtrack you've played, return to
**HOME** first. Just pressing **STOP** or switching to disc sound can leave the file in use.

## Questions and fixes

**Helper doesn't start.** Check that `LOADER.MKV` and the `sub` folder are side by side at the root of
one FAT32 or exFAT stick. Fully restart the player before trying [the setup steps](#set-it-up) again.

**My subtitles aren't listed.** For files more than three folders deep, press **YELLOW** to switch
from **All subtitles** to **Folders** and browse to the file.

- In either view, Helper checks up to **16 `.txt` files per folder**, including ordinary text files.
  Split them into smaller folders if you have more.
- Keep subtitles out of `sub/fonts/` and `sub/helper-fonts/`. Helper skips both folders and any file
  or folder whose name starts with a dot.
- Convert MicroDVD, ASS/SSA and VobSub (`.sub` with `.idx`) to `.srt`. Text subtitles can be up to 4 MiB.

**The letters are wrong or the timing is off.** See [Timing and letters](#timing-and-letters).
If you see **Some characters cannot be shown**, try another font. Hebrew and Arabic text is shown left to right.

**SKIP still doesn't work.** Some clips have no further skip point. Try fast forward or **TOP MENU**.
Some disc menus also ignore remote commands even with **Unlock disc controls** on.

**The list says “USB busy”.** Give Helper a moment to finish using the stick, then choose the file again.

**A change says “Applied for now (not saved)”.** Helper couldn't save the change. Check the stick and choose
the setting again to keep it.

**Helper reports a USB error or an interrupted write.** It stops saving to the stick until you fully restart the
player. Start Helper again after the restart and repeat your last change.

**Something froze.** After a full restart, leave Helper off to use the player as usual. If you can
reproduce the problem with Helper, choose **Save log to USB** and check `sub/ub820_submenu.log` for
personal details before attaching it to a [new issue](https://github.com/troleqmaster816/ub820-external-subtitles/issues).
Include your player model, firmware version, disc and what you were doing.

## Advanced

<details>
<summary>Settings file</summary>

[`sub/modules.cfg`](USB-CONTENTS/sub/modules.cfg) sets the starting values. Fully restart the player after
editing it. Choices saved from the menus in `sub/ub820_menu.cfg` take priority over those values.

</details>

<details>
<summary>What Helper keeps on the stick</summary>

| File | What it is |
| --- | --- |
| `LOADER.MKV` | starts Helper |
| `sub/engage` | Helper itself |
| `sub/modules.cfg` | the settings file |
| `sub/helper-fonts/` | the three fonts that come with Helper, with their licences |
| `sub/sub.srt` | subtitles for discs you have not set up yet (optional) |
| `sub/ub820_menu.cfg` | choices made in Helper's menus |
| `sub/ub820_subtitles.cfg` | the file and timing each disc remembers |
| `sub/ub820_encodings.cfg` | the character set chosen for each file |
| `sub/ub820_audio.cfg` | external soundtracks and their settings |
| `sub/subtitle_style.cfg`, `sub/subtitle_style.yours.cfg` | subtitle looks and your custom style |
| `sub/fonts/` | your own fonts |
| `sub/ub820_sftp.cfg` | private SFTP details. Never share this file. |
| `sub/ub820_submenu.log`, `sub/ub820_submenu.prev.log` | logs, when saved |
| `licenses/` | licences of the software in the ZIP. Helper runs without this folder. |

</details>

<details>
<summary>Logs</summary>

Choose **Save log to USB** on the UB820 Helper page whenever you need a log. To save it all the time, set
`save=always` under `[log]` in `modules.cfg`. The previous session's log is kept as `sub/ub820_submenu.prev.log`.
Set `diagnostics=1` to also record crashes and the player's own messages.

</details>

<details>
<summary>SSH</summary>

For file transfers, use [SFTP](#send-files-over-your-home-network). Enable SSH only if you need a
shell on the player and you're on a trusted network.

1. In `sub/modules.cfg`, set `enabled=1` under `[ssh]`. Leave `autostart=0` for manual use.
2. Put your **public** key in `sub/authorized_keys` on the stick. Keep the private key on your computer.
3. Fully restart the player, start Helper and choose **UB820 Helper > Start SSH**.
4. On your computer, replace `PLAYER_IP` with the address shown on the TV. The default SSH port is **2222**.

```sh
ssh -p 2222 root@PLAYER_IP
```

Choose **Stop SSH** when you're done. See the [SSH documentation](source/tools/ssh/README.md)
for diagnostic startup and other options.

</details>

## Source and licence

See [CONTRIBUTING.md](CONTRIBUTING.md) for building Helper from source.

UB820 Helper is [MIT-licensed](LICENSE). Bundled components keep their own licences.
See [SSH tools and BusyBox](source/tools/ssh/README.md), the [CPU kernel component](source/features/cpu/kernel/README.md)
and [licences for the libraries and fonts](source/licenses/README.md).

UB820 Helper is not affiliated with Panasonic.
