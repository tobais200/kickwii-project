# kickwii-project
Unofficial Kick.com client for the Nintendo Wii (homebrew). Browse live streams, categories and channels, watch live streams, play a channel's recent VODs and popular clips, and use live chat (read anonymously, or write when signed in) directly from the Wii with a Kick-style interface. Active channel polls appear at the top of the live chat (read-only); you pick an option with the D-Pad and open a QR code with A to vote on kick.com from your phone — the Wii does not vote. Installs as a Wii Menu channel (WAD) or a Homebrew Channel app.

## What's new in v1.3

Performance and stability release, plus a fix for channel VODs.

- **Channel VODs work again:** Kick stopped returning a playable `source` in `api/v2/channels/<slug>/videos`. KickWii now lists VODs from `web.kick.com/api/v1/channels/<id>/videos` and asks `web.kick.com/api/v1/stream/<id>/playback` for the HLS master (360p, or 160p). VODs that still have no playable URL are shown **greyed out** with a "no disponible" badge (the badge no longer overlaps the duration in 4:3); pressing A on one shows "Este VOD no se puede reproducir." and nothing breaks.
- **Smoother video (30 fps first):** the player reads each variant's `FRAME-RATE` and prefers 30 fps over 60 fps at the same height (360p30 beats 360p60). In companion **proxy** mode the server also offers a 160p fallback (`variants=1`, backward compatible), and the direct-mode master can be requested with `master=1`.
- **Lighter decoding:** the H.264 deblocking (loop) filter is skipped from 240p up (360p/270p) and restored on 160p.
- **Chat:** alerts run at a lower thread priority; polls/alerts pause while the chat column is hidden; animated emotes freeze while the video is struggling (not during the first seconds or right after closing a QR) and resume when it recovers.
- **Companion server (optional):** transcoder now outputs Baseline profile, level 3.0, no B-frames; `ffmpeg` children are cleaned up on SIGTERM as well as Ctrl+C; a single `Cache-Control` header; the playback-variant cache is now keyed by channel *and* height.
- **Classic Wii cursor:** the on-screen pointer is now the familiar white Wii hand (with the light-blue player-1 outline) instead of the green arrow. Same size and pointing tip in 4:3 and 16:9.
- Version 1.3 in `meta.xml` and the on-screen version.

## What's new in v1.2

- **Clips:** on a channel page, open **Clips** to browse that channel's most popular clips (periods: 24 hours, 7 days, 30 days, or all time). The list is paged with + / −. A on a card plays it immediately. Kick plays a clip from the recorded broadcast at 360p (or 160p); a clip that only exists in 1080p is shown greyed out as unplayable ("solo 1080p"). B returns to the clips list.
- **Channel VODs:** the channel page has a **Videos recientes** row of up to four recent videos (thumbnail, title, duration and how long ago it was published), laid out like TwichWii. A on a card starts that VOD. B returns to the channel page. Playback uses the same 360p/160p path as clips; an unplayable VOD is marked unavailable.
- **Polls:** while you watch a live stream with the chat column visible, an active Kick poll (when Kick exposes it) is shown at the top of the chat, using at most the upper third of the screen. Up to four options are listed, with a `v 1/5` (or ▼) indicator when there are more; you can scroll. The hint **Tocá A para votar** appears under the overlay. D-Pad selects an option; A opens a QR code so you can finish the vote on kick.com from your phone. The overlay hides itself when the poll ends. Clips and VODs have no chat or poll.
- **Watching clips or VODs:** + shows a toast ("Los clips no tienen chat." / "Los VODs no tienen chat.") and does not open the chat or poll view. Follow, Subscribe and write-in-chat are hidden and ignored. A toggles the on-screen bar; Left/Right change volume; B goes back.

## License

This project is licensed under the [GNU General Public License v3.0](LICENSE).

FFmpeg and the other vendored libraries keep their own licenses; see `wii-client/licenses/`. FFmpeg is licensed under the GNU Lesser General Public License v2.1.

Intro music: Claude Debussy, *Clair de lune* (piano: Laurens Goedhart, 2011), public domain, via [Wikimedia Commons](https://commons.wikimedia.org/wiki/File:Clair_de_lune_(Claude_Debussy)_Suite_bergamasque.ogg).

## Languages

The interface is available in 11 languages: English, Spanish (Español), French (Français), German (Deutsch), Italian (Italiano), Dutch (Nederlands), Portuguese – Brazil (Português), Japanese (日本語), Simplified Chinese (简体中文), Traditional Chinese (繁體中文) and Korean (한국어).

- The language is picked automatically from the Wii system language (Japanese, English, German, French, Spanish, Italian, Dutch, Simplified Chinese, Traditional Chinese and Korean map directly; any other console language falls back to English). Portuguese can be chosen manually.
- It can be changed at any time in **Settings → Interface language**; each language is listed under its own name. The choice is saved on the SD card (or USB) in `idioma-interfaz.txt`. The stream language filter (`idioma.txt`) is separate.
- The on-screen keyboard follows the interface language: ñ only on the Spanish layout, and an áé accent key for Spanish, French, German, Italian, Dutch and Portuguese.
- All strings live in one table (`wii-client/source/i18n_table.c`, generated by `wii-client/tools/i18n/gen.py`); translations were written without native review, so corrections are welcome.

### CJK font

The built-in UI font only covers Latin characters, so Japanese, Chinese and Korean use a small bitmap subset of **Noto Sans CJK** (Copyright Google / Adobe, licensed under the [SIL Open Font License 1.1](wii-client/licenses/NotoSansCJK-OFL-1.1.txt)), generated by `wii-client/tools/i18n/gen_cjk.py` and stored zlib-compressed. The glyphs for the app's own strings are unpacked only while a CJK language is active. A shared fallback of about 7,500 common characters covers Kick stream titles, channel names and chat in any interface language; anything still missing is drawn as a hollow box.
