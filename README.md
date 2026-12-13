# DOSBox Digital OST Wrapper

A small `winmm.dll` proxy for 32-bit DOSBox on Windows. It listens to the MIDI music that a DOS game sends to the sound device, recognizes which song is being played, and plays a high-quality digital recording of that song instead (`.ogg`, `.mp3`, `.wav` or `.flac`), while the original MIDI synthesizer stays silent.

The purpose of this wrapper is to let you play **Descent** with the *"Descent OST - Industrial Metal Remix"* soundtrack, including the Steam and GOG versions of the game, which run inside DOSBox.

> ⚠️ **Current status: ALPHA.** It was built and tested for Descent (Descent 1) only. The source is published as it is, so anyone can adapt it to another game.

To learn how a music package is made (capturing the song hashes from the log, writing `tracks.ini` and building the `.ost` file) read `docs/MANUAL.md`.

---

# DOSBox Digital OST Wrapper: Manual

This manual explains the basics of how a music package is made: how the song hashes are captured from the log, how `tracks.ini` is written, and how the `.ost` file (for example `descentr.ost`) is assembled. The examples are from Descent 1, the only game this project was built and tested for.

The package must be made with audio files you own. This project does not include any soundtrack.

## Requirements and compatibility

This version of the wrapper is a **32-bit (x86) `winmm.dll`, compiled for 32-bit DOSBox on Windows**. It was tested with DOSBox 0.74-3. A 32-bit DLL can only be loaded by a 32-bit program, so it will not work with a 64-bit DOSBox. `make.bat` builds the 32-bit version.

DOSBox must be set to use the Windows MIDI device, and the game must be set to General MIDI (MPU-401, port 330). Windows is the only supported system.

## 1. The idea

DOS games such as Descent play music by sending MIDI events to the sound device. The wrapper (`winmm.dll`) sits between DOSBox and Windows, receives those events, works out which song they belong to, and plays a digital recording of that song instead.

The wrapper never receives the song itself, only the events. To recognize a song it computes a **fingerprint** (a hash) of its first events. Every song starts with the same events every time, so every song has its own fixed hash. A music package is simply a table that says "hash X means play file Y".

## 2. How a hash is calculated

Only two kinds of events count: **Program Change** (instrument change, status `0xC0`) and **Note On with velocity above 0** (status `0x90`). Everything else is ignored for the hash.

For each counted event, two bytes go into a 32-bit FNV-1a hash: the status byte (which includes the MIDI channel, for example `0x92`) and the first data byte (the program number or the note number). This is the code from `midi_core.c`:

```c
current_hash = 2166136261u;            /* start value (FNV offset basis) */

/* for every counted event: */
current_hash ^= status;  current_hash *= 16777619u;
current_hash ^= data1;   current_hash *= 16777619u;
```

The full fingerprint is the hash after **24 events**. A **prefix** hash is the same hash after fewer events (4, 6, 8 and so on). Because the hash is built step by step, the prefix hashes are free: they are just the value of the same hash at an earlier moment.

## 3. Capturing the hashes from the log

You do not write the hashes by hand. The wrapper prints them in `dosbox_midi.log`, which is created next to `winmm.dll`.

1. Put `winmm.dll` in the DOSBox folder. A music package is not needed for this step: hashes are logged even when no package exists.
2. Optional: create an empty file named `no_audio.flag` next to `winmm.dll`. It disables the digital audio while the MIDI is still intercepted and logged. Delete it when the package is ready.
3. Start the game and play each song once. Note which song you heard (menu, briefing, level 1, level 2, and so on), in order.
4. Close DOSBox and open `dosbox_midi.log`.

**The log is recreated every time DOSBox starts.** Copy it somewhere safe (or rename it) before you start another session, or you lose it.

For every song you will see lines like these (real lines from a Descent session):

```
[   8.128] [PREFIX] events=20 hash=0xEB846678 at +2439 ms
[   8.128] [PREFIX] events=22 hash=0x71F28897 at +2439 ms
[   8.362] [TRACK DETECTED] Hash: 0x58E44AF7 (24th event: 0x90 0x1C)
```

* `[TRACK DETECTED] Hash: 0x...` is the **full 24-event hash** of the song that just started. This is the one you need for every song.
* `[PREFIX] events=N hash=0x... at +X ms` is the hash after N events and how many milliseconds after the first event it was reached. These are optional (see section 5).
* Once a package is loaded and a song has already been recognized early, the full hash appears as `[HASH24] Full fingerprint: 0x...` instead of `[TRACK DETECTED] Hash:`. It means the same thing.
* `[OST] No mapping for hash 0x...` means the package is loaded but the song is not in `tracks.ini` yet.

Match each full hash to the song you were hearing at that time, using the time stamps at the start of each line and your notes. If the same song produces the same hash twice, you can be sure the capture is right: play it a second time to confirm. A song that is recognized with the same hash every session is fully reliable.

Songs with fewer than 24 note and instrument events are never completed, so they cannot be identified by the full hash.

## 4. Writing `tracks.ini`

Each line maps one hash to one audio file:

```
0xHASH[@N] = path | loop | volume | stop | vol
```

| Field | Meaning | Default |
|---|---|---|
| `path` | Audio file inside the package. The only required field. | |
| `loop` | `1` repeat, `0` play once. | 1 |
| `volume` | `0.0` to `1.0`. | 1.0 |
| `stop` | `1`: the game's "stop music" command stops the track. `0`: ignore it and let the track play to its end. | 1 |
| `vol` | `1`: follow the game's music volume slider. `0`: keep the volume the track started with. | 1 |
| `@N` | Identify after N events instead of 24 (section 5). | 24 |

Lines starting with `#` or `;` are comments. A new detected song replaces the one that is playing, except when it is the same track that is already playing: then nothing is restarted.

Examples from the Descent file in this repository:

```
0x58E44AF7 = music/descent.ogg | 1 | 0.85
0x127087FF = music/briefing.ogg | 1 | 0.85
0xC8EEB63A = music/endlevel.ogg | 0 | 0.85 | 0 | 0
0x05907BA0 = music/game02.ogg | 1 | 0.85 | 0
```

* The main menu and the briefing loop and obey the game's stop command (the defaults).
* The level end jingle (`endlevel`) plays once (`loop=0`), ignores the stop command (`stop=0`) and ignores volume changes (`vol=0`), so it always plays whole.
* The level songs use `stop=0`. Descent sometimes restarts a level's MIDI in the middle of a level; with `stop=0` the digital track keeps playing instead of being cut. If the game later sends the same song again, the wrapper sees that it is already playing and leaves it alone.

## 5. Faster recognition with `@N`

Waiting for 24 events takes between a fraction of a second and a few seconds, depending on the song. In Descent, some songs needed 7 seconds. To start the music earlier, add a second line for the same song with a prefix hash:

```
0x2DA68280@4 = music/game05.ogg | 1 | 0.85 | 0
0x073CB472   = music/game05.ogg | 1 | 0.85 | 0
```

* Take the hash from the `[PREFIX] events=N` line of that song. In Descent, 4 events were enough to tell apart the 25 songs that have an `@4` line.
* **Keep the full 24-event line as well.** If an early match turns out to be wrong, the full hash corrects it.
* A prefix must be unique: it must not equal the prefix of any other song, or the wrong song would start. Compare the prefix of every song you have before you use it. If two songs share the same first events, use a larger N for them, or use no `@N` at all.
* Repeat the same flags (`loop`, `volume`, `stop`, `vol`) on both lines.

## 6. Assembling the `.ost` package

An `.ost` file is an ordinary **zip file with the extension renamed to `.ost`**. Inside it you need:

```
descentr.ost   (a zip)
  tracks.ini
  readme.txt
  descent.ogg
  briefing.ogg
  endlevel.ogg
  endgame.ogg
  game01.ogg
  ...
  game22.ogg
```

1. Convert your audio to the files you want to use. Ogg Vorbis (`.ogg`) is the format this project was tested with. The code also tries to open `.wav`, `.flac` and `.mp3` through miniaudio, but those were not tested.
2. Create a folder `music` and put the audio files in it.
3. Put `tracks.ini` and the `musics files` at the **root** of a zip file.
4. Rename the zip from `.zip` to `.ost`.
5. Copy it to `DOSBox\music\descentr.ost`.

**The name of the package must match the program name.** The wrapper reads it from the DOSBox window title (the `Program:` part) and logs it as `[GAME] Detected program: '...'`. For Descent Registered that is `descentr`, so the package is `descentr.ost`. Another program name needs another package name.

A plain folder works too, which is convenient while you are building the package: `DOSBox\music\descentr\tracks.ini` plus the audio files at the paths written in the file. No zip is needed.

## 7. Checking that it works

Start the game with the package in place and open `dosbox_midi.log`. For each song you should see:

```
[OST] Loaded package: .../music/descentr.ost (27 tracks)
[TRACK DETECTED] Early match after 4 events, hash 0x...
[AUDIO] Playing 'music/game05.ogg' (loop=1, volume=0.85, ...)
```

If something is wrong:

* `No .ost package found for game '...'`: the package name does not match the program name, or it is not in `DOSBox\music\`.
* `No mapping for hash 0x...`: the song is not in `tracks.ini`. Add the hash.
* `Early match '...' corrected to '...'`: a prefix line is not unique. Remove or change that `@N` line.
* Silence and no `[AUDIO] Playing` line: check that the path in `tracks.ini` exists inside the package.
* `no_audio.flag` left in the folder: the log says `Audio disabled`. Delete the file.
* Music volume: the wrapper follows the in-game music slider (the slider changes 7 or more MIDI channels at once). Per song, `vol=0` ignores the slider.

If DOSBox crashes, `dosbox_crash.log` appears next to `winmm.dll`. Send it together with `dosbox_midi.log` when you report a problem.

## 8. Other games

Only Descent 1 was built and tested. Most of the wrapper is not specific to it (the MIDI interception, the hash fingerprint, the package format), but some rules came from how Descent behaves: how it signals "stop" and how it sends the volume slider. A different game may need changes in `midi_core.c`. The source is published so that you can adapt it.


---

## 📥 Complete Addon Download

The complete, ready-to-use music package (including the fully configured `.ost` file and high-quality soundtrack remixes) is not hosted directly in this source repository due to file size constraints. 

You can find the official download links for the full addon pack directly in the description of our **YouTube Playlist**:

▶️ **Watch the Preview & Download the Addon Pack on YouTube: ** *(https://www.youtube.com/watch?v=QxOrhPRmh_4&list=PLoz5jEj4cjnZKCWurkopljx7Cm2_hubyU
)*

> **Note:** Make sure to check the video/playlist description for the latest mirrored download links and installation showcases.

## 👥 Credits and License

[MIT License](LICENSE). The third-party libraries listed above retain their respective licenses.

This project was made possible thanks to the collaboration and contributions of the following team members:

* **Aless (MaulSmoke)** – Project Management and Code Review.
* **Gemini** – Development of the Alpha version.
* **Claude Code** – Final version development and optimization.

### 📚 Third-Party Libraries
Special thanks to the authors of the following single-file libraries utilized in this project:
* **miniaudio.h** (v0.11.26) – Used for high-quality audio playback.
* **miniz.h/.c** (v3.1.2) – Used for reading the `.ost` (ZIP) packages.
* **stb_vorbis.c** (v1.25) – Used for Ogg Vorbis decoding.
