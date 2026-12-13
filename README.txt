================================================================================
 DOSBox Digital OST Wrapper
================================================================================

Version: 0.1.9-alpha

What is it?
-----------
A small "winmm.dll" proxy for 32-bit DOSBox on Windows. It listens to the MIDI
music that a DOS game sends to the sound device, recognizes which song is being
played, and plays a high quality digital recording of that song instead
(.ogg, .mp3, .wav or .flac), while the original MIDI synthesizer stays silent.

The purpose of this wrapper is to let you play Descent with the
"Descent OST - Industrial Metal Remix" soundtrack, including the Steam and GOG
versions of the game, which run inside DOSBox.

Current status: ALPHA. It was built and tested for Descent (Descent 1) only.
The source is published as it is, so anyone can adapt it to another game.

To learn how a music package is made (capturing the song hashes from the log,
writing tracks.ini and building the .ost file) read docs/MANUAL.md.


How it works
------------
1. DOSBox loads this winmm.dll instead of the Windows one. Everything that is
   not MIDI (timers, joystick, wave audio, MCI) is passed on untouched to the
   original Windows winmm.dll, which is loaded from the system folder.
2. The wrapper exposes a virtual MIDI device. The game sends its music to it.
3. Each song is identified by a "fingerprint": a hash of its first note and
   instrument-change events. Descent's 26 songs are mapped in tracks.ini.
4. The matching audio file is read from a music package (.ost, which is just a
   renamed .zip file) straight into memory and streamed to your sound card.
5. The in-game music volume slider is followed, and the game's own start/stop
   commands are respected (this can be changed per track, see below).


Requirements
------------
- Windows with a 32-bit (x86) DOSBox. Tested with DOSBox 0.74-3.
- Descent configured for MIDI / General MIDI (MPU-401, port 330).
- A music package with the Industrial Metal Remix audio files (not included).


Installation
------------
1. Copy this wrapper's winmm.dll into the DOSBox folder. Nothing has to be
   copied from Windows: the wrapper uses the real winmm.dll of your own
   Windows installation.
2. Create a folder named "music" inside the DOSBox folder and put your package
   in it. The package is named after the program DOSBox reports in its window
   title (for Descent Registered that is descentr.exe), so the file is:

       DOSBox\music\descentr.ost

3. The .ost file is a normal .zip renamed to .ost. At its root it contains the
   tracks.ini file and the audio files listed in it.
4. Start the game normally. A session log named dosbox_midi.log is written next
   to winmm.dll; it shows the detected game, loaded package and every song.

If no package is found the wrapper does nothing and the game is silent only
because the MIDI synthesizer is muted: remove winmm.dll to get the normal MIDI
sound back.

An open folder also works instead of a .ost file:
       DOSBox\music\descentr\tracks.ini  (plus the audio files)


tracks.ini format
-----------------
One song per line:

    0xHASH[@N] = path | loop | volume | stop | vol

    path    Audio file inside the package. This is the only required field.
    loop    1 = repeat, 0 = play once.                                (default 1)
    volume  0.0 to 1.0.                                               (default 1.0)
    stop    1 = the game's "stop music" command stops the track,
            0 = ignore it and play the track to its end.              (default 1)
    vol     1 = follow the game's volume slider and fades,
            0 = keep the volume the track started with.               (default 1)
    @N      Optional. Identify the song after N events instead of 24, so the
            music starts sooner. Keep the full 24-event line as well: it
            checks and corrects an early match.

Lines starting with # or ; are comments. A newly detected song replaces the one that
is playing, unless it is the same track that is already playing: then nothing
is restarted. The hashes of every song are printed in
dosbox_midi.log ("[TRACK DETECTED]" and "[PREFIX]" lines).


Troubleshooting
---------------
- dosbox_midi.log: session log (every line starts with the seconds since start).
- dosbox_crash.log: written only if DOSBox crashes while the wrapper is loaded.
  Please send it together with dosbox_midi.log when reporting a problem.
- no_audio.flag: create an empty file with this name next to winmm.dll to
  disable the digital audio (the MIDI is still intercepted and logged). Useful
  to find out whether a problem comes from the audio or from the wrapper.
- Windows Defender / SmartScreen / antivirus may flag any file called winmm.dll
  that sits next to a program, because that is also how some malware works.
  The source code is available; check the SHA-256 of the file you downloaded.


Building from source
--------------------
Requires Microsoft Visual C++ (Build Tools 2017 or newer). Just run make.bat:
it finds Visual C++ by itself and builds a 32-bit winmm.dll.

Third-party single-file libraries are NOT included in this repository. Download
them and place them in a folder named third_party:
    miniaudio.h   (v0.11.26)  - audio playback        https://github.com/mackron/miniaudio
    miniz.h/.c    (v3.1.2)    - reading the .ost (zip)  https://github.com/richgel999/miniz
    stb_vorbis.c  (v1.25)     - Ogg Vorbis decoding     https://github.com/nothings/stb


Known limitations
-----------------
- Descent only, Windows x86 only (Linux/Steam Deck and macOS are not supported).
- Songs are identified after a few MIDI events, so a track starts slightly
  after the original MIDI would. Per-track "@N" entries reduce this delay.
- The track is cut abruptly when the game switches music (no fade yet).
- Songs with fewer than 24 note/instrument events are not recognized yet.


License
-------
MIT License. See the LICENSE file. The third-party libraries listed above keep
their own licenses.


Credits
-------
Aless (MaulSmoke) - project management and code review
Gemini            - alpha version
Claude Code       - final version
