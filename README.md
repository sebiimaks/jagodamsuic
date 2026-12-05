# :blueberries: Jagoda

Jagoda is a **music player and music collection organizer** for **audiophiles and music collectors**, written in **C++ using the Qt framework** and GStreamer.
It is based on [Strawberry](https://github.com/strawberrymusicplayer/strawberry), which was forked from *Clementine* in 2018, with a compact main window: a navigation rail, a warm palette, separate collections and a playing bar that shows the audio format.

---

## :globe_with_meridians: Resources

- **Source code and issues:** https://github.com/sebiimaks/jagodamsuic
- **Strawberry, which Jagoda is based on:**
  - Website: https://www.strawberrymusicplayer.org
  - Wiki: https://wiki.strawberrymusicplayer.org
  - GitHub: https://github.com/strawberrymusicplayer/strawberry
  - Translations: https://crowdin.com/project/strawberrymusicplayer

---

## :warning: Opening an Issue

Before creating a new issue:

1. **Search existing issues** to avoid duplicates. If one already exists, comment there with any additional information.
2. Check whether the problem also happens in Strawberry. Problems that do should also be reported to [Strawberry](https://github.com/strawberrymusicplayer/strawberry).

---

## :moneybag: Sponsoring

Jagoda is **free software released under the GPL**, based on Strawberry by Jonas Kvinge.
If you enjoy using it, please consider **supporting the development of Strawberry** through sponsorship or donation.

**Sponsorship options:**
1. [Patreon](https://www.patreon.com/jonaskvinge)
2. [GitHub](https://github.com/sponsors/jonaski)
3. [Ko-fi](https://ko-fi.com/jonaskvinge)
4. [PayPal](https://paypal.me/jonaskvinge)

Supporting open-source developers helps ensure continued maintenance and improvements.

---

## :white_check_mark: Features

- Play and organize your music collection
- Support for WAV, FLAC, Ogg FLAC, WavPack, Ogg Vorbis, Opus, Ogg Speex, MPC, TrueAudio, AIFF, MP4/AAC, ALAC, MP3, ASF, Monkey’s Audio, and DSD (DSF/DSDIFF)
- Bit-perfect playback on Linux
- MPRIS2 / D-Bus remote control on Linux
- Native desktop notifications
- Advanced playlist management
- Smart and dynamic playlists
- Audio analyzer, equalizer, moodbar, and waveform seek bar
- Volume normalization with ReplayGain and EBU R128 loudness analysis
- Editing tags, and fetching missing tags via acoustic fingerprinting using [AcoustID](https://acoustid.org/) and [MusicBrainz](https://musicbrainz.org/)
- Album cover art from: [Last.fm](https://www.last.fm/), [MusicBrainz](https://musicbrainz.org/), [Discogs](https://www.discogs.com/), [Deezer](https://www.deezer.com/), [Tidal](https://www.tidal.com/), [Qobuz](https://www.qobuz.com/), [Spotify](https://www.spotify.com/)
- Lyrics from: [Genius](https://genius.com/), [lyrics.ovh](https://lyrics.ovh/), [songlyrics](https://www.songlyrics.com/), [azlyrics](https://www.azlyrics.com/), [elyrics](https://www.elyrics.net/), [letras](https://www.letras.mus.br) and [lrclib.net](https://lrclib.net/)
- Audio format conversion (transcoding) to MP3, AAC, FLAC, Ogg Vorbis, Opus, Speex, WavPack, and ASF
- Music transfer to USB, MTP and iPod devices
- Scrobbling to [Last.fm](https://www.last.fm/), [ListenBrainz](https://listenbrainz.org/), and Subsonic
- Global keyboard shortcuts (Linux, macOS, and Windows)
- Discord Rich Presence
- Audio CD playback
- Internet radio from [Radio Paradise](https://radioparadise.com/), [SomaFM](https://somafm.com/), [Radio Browser](https://www.radio-browser.info/), and custom streams
- Streaming from Subsonic-compatible servers
- Unofficial Tidal, Spotify, and Qobuz integration

---

:white_check_mark: Tested on **Linux**, **OpenBSD**, **FreeBSD**, **macOS**, and **Windows**.

> **Note:** macOS and Windows releases are currently **available to sponsors only**.
> A monthly sponsorship via [Patreon](https://www.patreon.com/jonaskvinge) grants direct access to new releases.

---

## :gear: Requirements

To build Jagoda from source, you’ll need:

**Dependencies:**
- [CMake 3.25 or higher](https://cmake.org/)
- C/C++ compiler ([GCC](https://gcc.gnu.org/), [Clang](https://clang.llvm.org/), or [MSVC](https://visualstudio.microsoft.com/vs/features/cplusplus/))
- [pkg-config](https://www.freedesktop.org/wiki/Software/pkg-config/) or [pkgconf](https://github.com/pkgconf/pkgconf)
- [GLib](https://developer.gnome.org/glib/)
- [OpenSSL](https://www.openssl.org/)
- [Qt 6.4 or higher](https://www.qt.io/) (Core, Concurrent, Gui, Widgets, Network, SQL, D-Bus)
- [SQLite 3.9 or higher](https://www.sqlite.org)
- [ALSA (Linux only)](https://www.alsa-project.org/)
- [GStreamer](https://gstreamer.freedesktop.org/)
- [TagLib 1.12 or higher](https://www.taglib.org/)
- [ICU](https://unicode-org.github.io/icu/)
- [uchardet](https://www.freedesktop.org/wiki/Software/uchardet/)
- [KDSingleApplication 1.1.0 or higher](https://github.com/KDAB/KDSingleApplication)

**Dependencies for optional features:**
- Fingerprinting & tagging: [Chromaprint](https://acoustid.org/chromaprint)
- Fast Spectrum Moodbar: [FFTW3](http://www.fftw.org/)
- PulseAudio integration: [PulseAudio](https://www.freedesktop.org/wiki/Software/PulseAudio/)
- Audio CD support: [libcdio](https://www.gnu.org/software/libcdio/)
- MTP devices: [libmtp](http://libmtp.sourceforge.net/)
- iPod Classic: [libgpod](http://www.gtkpod.org/libgpod/)
- EBU R128 normalization: [libebur128](https://github.com/jiixyj/libebur128)
- Secure password storage using libsecret on Linux/BSD: [libsecret](https://gnome.pages.gitlab.gnome.org/libsecret/)
- Pretty OSD on Wayland: [LayerShellQt 6](https://invent.kde.org/plasma/layer-shell-qt) and [Wayland](https://wayland.freedesktop.org/) (requires Qt 6.5 or higher)

Also install GStreamer plugins **base**, **good**, and optionally **bad**, **ugly** and **libav** for full codec support.

---

## :wrench: Build from Source

**Get the code:**

    git clone --recursive https://github.com/sebiimaks/jagodamsuic

**Build and install:**

    cd jagodamsuic
    cmake -S . -B build
    cmake --build build --parallel $(nproc)
    sudo cmake --install build

The program is installed as `jagoda`, and on macOS it's `Jagoda.app`.

When Jagoda starts for the first time, it moves Strawberry's settings, collection and caches to its own folders, so an existing Strawberry setup carries over, and Strawberry starts empty afterwards.
Quit Strawberry before starting the move. If a transfer cannot finish, Jagoda closes and retries it on the next start, keeping the migration state until all files and settings have been transferred.
Passwords saved in the keyring aren't moved, so services that use them need logging into again.

In **Settings → Appearance → Background image**, choose a built-in background or a custom image and enable **Show album cover while playing** to use album artwork during playback. Pausing keeps the cover visible; stopping playback or playing a track without artwork restores your chosen background.
