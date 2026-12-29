# External Audio

> [!IMPORTANT]
> **External Audio is experimental.** The disc, the soundtrack, the player and your TV or receiver all
> have to work together, and there are far more combinations than one person can test. Please bear with me
> if something doesn’t play as it should. If you run into a problem,
> [open an issue](https://github.com/troleqmaster816/ub820-external-subtitles/issues) and I’ll look into it.

If your Blu-ray is missing the English dub, you can use one from another edition. UB820 Helper plays
the soundtrack from your USB stick while the picture comes from the disc. A commentary or audio description
track works too. Choose a complete mix, as the file replaces the disc sound.

[Get the timing right](#get-the-timing-right) · [Original or PCM](#original-or-pcm) ·
[File formats](#file-formats) · [Questions and fixes](#questions-and-fixes) ·
[Audio specifications](#audio-specifications)

## Play a soundtrack

1. Copy your audio file anywhere on your Helper stick. Here the file is `Northbound.mka` in a folder
   called `audio`. Use a soundtrack from the same cut of the film if you can.
2. With Helper running, start the film on a **Blu-ray or Ultra HD Blu-ray**. Press **OPTION**, choose
   **External Audio** and press **OK**.
3. Highlight the file and press **OK**. If **Choose a track** opens, pick the one you want and press
   **OK** again. A single track starts without asking.
4. Let the film play while Helper finds your place. Once you hear the new track, press **OPTION** to close
   the menu.

| | |
| --- | --- |
| <img src="images/files.png" width="480" alt="All files with Northbound.mka highlighted in the audio folder"> | <img src="images/tracks.png" width="480" alt="Choose a track offers an English dub, a TrueHD soundtrack and a commentary"> |
| Press **YELLOW** to switch between **All files** and **Folders**. | Use **▲ ▼** to choose a track, or **RETURN** to cancel. |

Open **External Audio** again to see what’s playing. Choose **Track** to hear another track in the same
file, or **File** to go back to the list. **Track** appears only for files with more than one audio track.

<p align="center">
  <img src="images/settings.png" width="640" alt="Northbound.mka playing the six-channel English dub with Sync set to 120 ms later and Level at +2.0 dB">
</p>

## Go back to the disc

Press **RED** in **External Audio** to go back to the disc sound. Press **RED** again to bring back your
last external track with its settings.

The **AUDIO** button on the remote cycles through the disc tracks. You can use it during playback to
leave the external track. To choose a language in the disc’s own menu, turn external audio off first.
While the external track plays, the disc’s choice won’t take over.

Helper remembers the file and track for this edition of the disc and keeps each track’s adjustments on
the stick. Leave external audio on and Helper will try that track again next time. Switch back to the disc with
**RED** or **AUDIO** and the disc sound stays on next time, too.

To clear the saved choices, select **Forget this disc**, then **Forget**. This switches back to the disc
and leaves your audio files alone.

## Get the timing right

Look for a door slamming or someone clapping. Check the timing near the start of the film and again
a few chapters later.

- **Always out by the same amount?** Press **GREEN** on the External Audio settings page to open **Sync**.
- **Right at first, then slowly drifting apart?** Check [Film speed](#film-speed).
- **Suddenly wrong after one scene?** You may have [a different cut](#a-different-cut).

### Sync

It can take a little while to hear each adjustment, so **Sync** works best for fine-tuning.

If you **hear the slam before the door shuts**, move the sound **later** with **►**. If you **see the door
shut first**, move the sound **earlier** with **◄**.

| Button | What it does |
| --- | --- |
| **◄ / ►** | 10 ms earlier / later per press |
| **▼ / ▲** | 1 second earlier / later |
| **YELLOW** | Reset to **As in file**. Press **OK** to apply. |
| **OK** | Apply the change and leave the bar open so you can listen |
| **RETURN** | Drop an unapplied change |

For example, if **120 ms later** is still a little early, press **►** three times for **150 ms later**,
then **OK**. Let the film play until **Applying...** clears, then check the timing again.
Press **OK** again to close the bar. You can move the sound by up to ten minutes either way.

### Film speed

Choose the frame rate of the version **the soundtrack came from**. For example, if your dub came from a
25 fps DVD and the Blu-ray shows **Same (23.976 fps)**, choose **From 25 fps**. Helper slows the dub to
match the film. Check **Sync** again afterwards.

<p align="center">
  <img src="images/film-speed.png" width="640" alt="Film speed for a 23.976 fps disc with From 24 fps and From 25 fps available">
</p>

Leave **Film speed** at **Same** if the two versions run at the same speed. The setting appears when
Helper knows the film runs at 23.976, 24 or 25 fps.

A speed change needs **PCM**. Once you change speed, **Pitch** appears. With **Film pitch**, voices and
music go lower as the sound slows down, or higher as it speeds up. This can undo the higher pitch of a
film sped up for TV. Choose **Keep pitch** to change speed without changing the pitch, for instance if
a narrator recorded at 25 fps now sounds too deep.

## Original or PCM

The first time you pick a Dolby or DTS track, Helper starts it in **Original**. You can change
**Output** while the track is playing. Helper remembers that choice for the track on this disc.

Leave **Output** on **Original** to keep Dolby Atmos or DTS:X where present. You can still adjust
**Sync**. Your player settings and sound system determine what you hear.

**PCM** lets Helper adjust the volume, change the speed or correct timing at several points in the film.
PCM supports up to 7.1 channels, but you lose the Atmos or DTS:X height effects. For a track such as
FLAC, Helper already uses PCM.

Changing **Level** or **Film speed** sets this track to **PCM** for good. Choose **Original** again to
get Atmos or DTS:X back.

<p align="center">
  <img src="images/switch-to-pcm.png" width="640" alt="Switch to PCM warning for an Atmos track, with Keep original selected">
</p>

### Level

If the soundtrack is too quiet or too loud, choose **Level**. If asked, choose **Switch to PCM**, then open
**Level** again. Use **◄ ►** in steps of 0.5 dB, from −12 to +12 dB. For a quiet dub, try **+2.0 dB** to
start. Press **OK** to listen, then **OK** again to close. **YELLOW** followed by **OK** resets it to **0 dB**.

### When your TV or receiver can’t play a track

Not all equipment accepts every Dolby format. If the player reports that yours can’t take a Dolby TrueHD
track, or a Dolby Digital Plus track of the kind found in web files, Helper converts it to PCM. **Output**
then shows **PCM (auto)**. Your choice stays **Original**, so the original format returns when you connect
equipment that takes it.

If you hear nothing from the **optical** output, choose **Output > PCM**. The player can’t tell Helper that
you’re listening through it.

If your TV takes only stereo PCM, Helper mixes surround down to two channels in a way that keeps the volume
closer to the disc’s. **Output** then shows **2 channels**. You can still adjust [Level](#level).

## A different cut

If the disc has an extra scene, the easiest fix is a soundtrack made for that edition. For a short
difference you can tell Helper exactly where the timing changes.

Suppose the disc has an extra two seconds of picture at the 20-minute mark. The dub matches until then,
but every sound after that comes two seconds early. Save this plain text file as `Northbound.mka.sync`
next to `Northbound.mka` on the stick. Keep the `.mka` in the name.

```text
ub820-sync 1
at 0:20:00.000 offset +2.000
```

At 20 minutes **on the disc**, Helper plays two seconds of silence, then continues the dub. If the
extra two seconds were in the audio file instead, use `-2.000` to skip them. Each line gives the
**total** offset from that point on. To go back to the original timing at 45 minutes, add
`at 0:45:00.000 offset +0.000`.

Save as UTF-8 without a BOM. Keep the signs, spaces and three decimal places as shown. Leave no blank lines.
Pick the file again. Changes partway through the film need **PCM**, so Helper switches to it by itself.
Just check that **Sync file** is **Use**. Set **Sync** to **As in file** if you don’t want an extra adjustment throughout.

## File formats

The list goes by the file extension. What plays depends on the audio inside, including its sample rate and
channel layout.

| Sound or file type | Extensions |
| --- | --- |
| Dolby Digital, Dolby Digital Plus, Dolby TrueHD | `.ac3`, `.eac3`, `.ec3`, `.thd`, `.truehd` |
| DTS and DTS-HD | `.dts`, `.dtshd`, `.dtsma`, `.dtshr` |
| PCM and FLAC | `.wav`, `.w64`, `.aif`, `.aiff`, `.flac` |
| MP3, MP2 and AAC | `.mp3`, `.mp2`, `.mpa`, `.aac` (ADTS), `.loas`, `.latm` (LOAS) |
| Ogg Vorbis and Opus | `.ogg`, `.oga`, `.opus` |
| Matroska, WebM and MP4, including files with video | `.mka`, `.mkv`, `.webm`, `.m4a`, `.m4b`, `.mp4`, `.mov` |

A container such as `.mka` can hold several of these tracks. Helper also plays Apple Lossless (ALAC),
for example in an `.m4a`. Use unencrypted files with **up to 16 audio tracks**. For raw TrueHD, use a
`.thd` or `.truehd` file without an interleaved AC-3 track.

Files with other endings don’t appear in the list. Put the soundtrack from an `.m2ts` or `.ts` file into an
`.mka`. Convert `.wv`, `.ape`, `.wma` or `.mlp` to FLAC. Renaming a file won’t convert it.
A `.dtshd` file from DTS’s own encoder can play about 20 ms late. If you notice it, move [Sync](#sync) 20 ms earlier.

Use one Helper stick, formatted as FAT32 or exFAT. Choose exFAT for files of 4 GiB or more.

Helper keeps the next few seconds of sound in memory, so you shouldn’t hear it if the stick is briefly slow
to respond. With heavy tracks, such as DTS-HD or TrueHD at high bitrates, it holds less.

### Starting halfway through a film

If you often resume a film or skip chapters, use an **audio-only Matroska file (`.mka`) with Cues**.
Cues are the file’s seek index. They tell Helper where to start reading for a given time in the film.

Say you select a raw TrueHD file (`.thd`) an hour into a film. Helper has to scan from the start of
the file to find the one-hour mark. The further into the film you are, the longer you may wait.
The same goes for raw Dolby Digital (`.ac3`), Dolby Digital Plus (`.eac3`, `.ec3`), DTS or DTS-HD (`.dts`),
MP3, MP2 and AAC (`.aac`).

The sound you were hearing goes on until the new track is ready: the disc or your previous track.
If your previous track is silent after a skip, you hear nothing until the new one starts. While
Helper finds your place, **External Audio** shows a percentage. The new track then starts by itself.
If your previous track is playing and you’d rather stay with it, press **YELLOW** for **Keep previous track**
while the percentage shows.

Helper goes on scanning while you watch, in **Original** and in **PCM**. If you skip past the point it
has reached, you may hear silence until it catches up.

Long AAC files in `.loas` or `.latm` can take a while too, but show no percentage.
PCM in WAV or Wave64, FLAC, Ogg (including Opus), MP4 and M4A usually let Helper jump close to
the right spot without reading everything up to it.

You can put an existing track into an `.mka` without re-encoding it. For example, if you have FFmpeg,
run this in the folder containing your raw TrueHD file, replacing the names with your own.

```sh
ffmpeg -fflags +genpts -f truehd -i Northbound.thd -map 0:a:0 -c:a copy Northbound.mka
```

This copies the original TrueHD audio, including Atmos if present, and writes a seek index.
If you use another tool, make sure it writes **Cues for the audio track**. Renaming a file won’t add
an index.

If the index is missing or stops partway through the file, jumps can still be slow.

## Questions and fixes

**Where is External Audio?** Start the main film and reopen **OPTION**. The tile is available on
compatible 2D Blu-ray and Ultra HD Blu-ray titles. It’s unavailable for 3D titles and USB video playback.
If you’re looking for **Sound Settings** while the tile is there, check **OPTION > Operation Menu**.

**Does External Audio work with DVDs?** No. There are no plans to add External Audio to DVD playback.

**Where is my file?** In **All files**, press **YELLOW** to browse by folder. With more than 64 audio
files, Helper switches to folders. Try a short filename in a folder near the top of the stick.

**Nothing happens after I pick a file or change a setting.** If the film is paused, the page shows
**Paused. Press PLAY to apply.** Helper makes the change once the film is running, so press **PLAY** after
fast-forwarding too. If **Choose a track** is open, make a choice or press **RETURN**.

**The sound went quiet.** A short silence at the change itself is normal. While **Preparing...** or
**Applying...** is on screen, you usually still hear the disc or your previous track. If a track stops by itself,
Helper starts it once more and shows **Restarting external audio...**. If that doesn’t help, the disc sound
comes back. If you never hear the new track at all, see
[When your TV or receiver can’t play a track](#when-your-tv-or-receiver-cant-play-a-track).

**No sound after a chapter jump?** Let the film play for a moment. If this happens mainly when you
skip a long way ahead, see [Starting halfway through a film](#starting-halfway-through-a-film).

**The file won’t play, or the disc sound came back.** Open **External Audio** and check the message.
If your previous track can go on, it does.

| Message | What to try |
| --- | --- |
| **External audio stopped. The disc’s audio plays.** | Pick the file once more. If it keeps happening and the file contains video, copy just the audio tracks into an `.mka`, or try a faster stick. |
| **The player can’t keep up with this file.** | Try a faster stick or a lighter track, such as Dolby Digital instead of TrueHD. If the file contains video, copy just the audio tracks into an `.mka`. |
| **Audio is stuck. Skipping a chapter may free it.** | Skip to the next chapter. |
| **Cannot read the file.** | If you replaced the audio file or edited its `.sync` file, select the audio file again and check your settings. Otherwise, check the file on your computer and copy it to the stick again. |
| **USB connection lost. Pick the file again.** | Pick the file again. If it keeps happening, try another stick. |
| **This format is not supported.** | Try another track or convert the audio to a common format such as 48 kHz stereo FLAC. |
| **External audio ended** | The film may already be past the end of the track. Check its length and try an earlier chapter. A cut-off file can end early too. |
| **Sync file: line … is wrong** | Correct the indicated line, or choose **Sync file > Ignore** to play without it. Helper remembers that choice for the unchanged file and sync file. |

## Audio specifications

### Original output

These are the main combinations to look for when choosing a Dolby or DTS track. They apply to the track
inside a container as well as to a separate audio file. The channel count describes the mix. What
reaches your speakers also depends on the player’s digital audio settings and your receiver.
Some programs write three front channels and one surround as 3/1, and two of each as 2/2.

| Format | Sample rate | Channel layouts and variants |
| --- | --- | --- |
| Dolby Digital (AC-3) | 48 kHz | Mono, 1.1, stereo, 2.1, 3.0 and 3.1 (three front, or two front and one surround), 4.0 and 4.1 (three front and one surround, or two front and two surround), 5.0 and 5.1. Up to 640 kb/s. |
| Dolby Digital Plus (E-AC-3) | 48 kHz | Mono, stereo, 5.0 and 5.1. Also 7.1 with a 5.1 base and a dependent stream, and Dolby Atmos in DD+ (JOC). |
| Dolby TrueHD | 48 or 96 kHz | Mono, stereo, 5.1 and 7.1, including compatible Atmos tracks. A separate `.thd` or `.truehd` must contain TrueHD alone. |
| DTS | 48 kHz, or 96 kHz for DTS 96/24 | Mono, stereo, 2.1, 3.0 and 3.1 (three front), 4.0 (three front and one surround, or two front and two surround), 4.1 (three front, one surround), 5.0 and 5.1. Also DTS-ES with an extra rear centre channel. |
| DTS-HD High Resolution Audio | 48 kHz | 5.1, 6.1 and 7.1 with a DTS core, including 7.1 stored as XXCH alone. |
| DTS-HD Master Audio | 48 or 96 kHz | 16-bit or 24-bit with a DTS core. Mono, stereo (also Lt/Rt), 2.1, 3.0 (three front, or two front and one surround), 3.1 (three front), 4.0 and 4.1 (three front and one surround, or two front and two surround), 5.0, 5.1, 6.1 and 7.1, including compatible DTS:X tracks. 5.1 at 96 kHz can have a DTS 96/24 core. 6.1 can have a DTS-ES or an ordinary 5.1 core. |

If a Dolby or DTS track uses another layout or sample rate, such as 44.1 kHz, Helper plays it as **PCM** by
itself, from a container such as `.mka` or from a separate file. **Output** then shows **PCM (auto)**.
Two kinds of DTS-HD Master Audio play this way too: 6.1 without the data for mixing the rear centre into 5.1,
and tracks whose DTS core has an unusual frame length.

Dolby Digital, Dolby Digital Plus and DTS files joined from several parts can go from stereo to 5.1, for example,
and stay in **Original**. If the sample rate changes, or DTS changes to DTS-HD, **Original** stops at the join.
Start the track before that point and choose **Output > PCM**.

A recording can have a gap where the signal dropped out. In an `.mka` or `.mkv`, Dolby Digital, Dolby Digital
Plus and DTS fall silent there and carry on in time with the film. A file made with FFmpeg can still stop at
the gap. Make it again from the original recording with MKVToolNix, or choose **PCM** before the gap.
TrueHD with a gap needs **PCM**.

Don’t stretch a track in MKVToolNix to match the film. In **Original** it can play with many small gaps.
Leave the track as it was and set [Film speed](#film-speed) instead.

If a TrueHD track stops at the same scene change every time, go back to a point **before the scene**.
Start the track there, then choose **Output > PCM** while it’s playing. Tracks assembled from
different cuts can have a break in their timing at the join. Cues help with seeking but can’t repair
that break. If the track is in a container such as `.mka` and you start after that scene, Helper plays it
as **PCM** by itself. To get **Original** back, go to a point before the scene and choose
**Output > Original** again. A separate `.thd` file won’t start after that scene, so start it before.

### PCM output

| Source | What Helper can use |
| --- | --- |
| WAV and Sony Wave64 | Little-endian PCM, including WAV files over 4 GB (RF64). For playback at the original rate and depth, use 16-bit or 24-bit PCM at 48 or 96 kHz (mono, stereo, 5.1 or 7.1) or 192 kHz (stereo). Other supported inputs include 44.1 kHz, 8-bit, 32-bit integer, and 32-bit or 64-bit float. |
| AIFF | 16-bit, 24-bit or 32-bit integer PCM. |
| Lossless compression | FLAC and Apple Lossless (ALAC). |
| Lossy compression | MP3, MP2, AAC (including ADTS and LOAS/LATM), Vorbis and Opus. |
| Dolby and DTS decoded to PCM | Use this for **Level**, **Film speed** or a change of offset partway through the film. Helper also uses it for tracks that can’t play in **Original**. Atmos and DTS:X object information is lost. |

For tracks Helper decodes to PCM, the input range is **8–192 kHz** and **1–8 channels**, depending on
the codec. Multichannel files need a recognised speaker layout. Helper uses 24-bit PCM and places
the sound in mono, stereo, 5.1 or 7.1. Unused channels stay silent. A single surround channel plays from both
surround speakers. A joined file keeps the channel count of its first part, so one that starts in stereo stays stereo.

Some 5.1 and 7.1 PCM tracks in WAV, Wave64 or Matroska files don’t name their speakers. Helper then uses the usual
order: front left, front right, centre, LFE and the surrounds, with the back pair before the side pair in 7.1.
PCM with 3, 4, 5 or 7 channels has to name them. If it doesn’t, save it again as WAV or FLAC with the
speakers assigned.

| Input sample rate | PCM sample rate after decoding |
| --- | --- |
| Up to and including 48 kHz | 48 kHz |
| Above 48 kHz, below 176.4 kHz | 96 kHz |
| 176.4–192 kHz | 192 kHz for stereo, 96 kHz for other layouts |
