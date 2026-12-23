# kickwii-project
Unofficial Kick.com client for the Nintendo Wii (homebrew). Browse live streams, categories and channels, watch live streams, play a channel's recent VODs and popular clips, and use live chat (read anonymously, or write when signed in) directly from the Wii with a Kick-style interface. Active channel polls appear at the top of the live chat (read-only); you pick an option with the D-Pad and open a QR code with A to vote on kick.com from your phone — the Wii does not vote. Installs as a Wii Menu channel (WAD) or a Homebrew Channel app. Since v1.4 it has a new 16:9 interface and runs on Wii, vWii (Wii U) and Wii mini (IOS58); see below.

## What's new in v1.8

Channel points and Daily Rewards on live streams, and a clearer split between the two sign-ins. The Homebrew Channel app still lives in `apps/KickWii/`; the WAD (Title ID `KCKW`) replaces the earlier channel.

- **Web login stays the default.** The QR code or link you open in any phone or PC browser is still the main sign-in.
- **Optional TV Account ("Cuenta TV").** A separate QR code you scan with the official Kick mobile app (the link does not open in a browser). It is only needed for the points features below; with it the app uses your account benefits.
- **Channel points balance.** With the TV Account linked, live streams show your points balance in that channel.
- **Claim Daily Rewards by hand.** When a reward is ready, a button appears and you claim it with the pointer or A. It is never claimed automatically.
- **Small fixes.** New texts are translated into all 11 languages.
- Version 1.8 in `meta.xml` and on screen.

## What's new in v1.7

A second way to sign in, plus a few login and chat fixes. The Homebrew Channel app still lives in `apps/KickWii/`; the WAD (Title ID `KCKW`) replaces the earlier channel.

- **Two ways to sign in.** The official web login (a QR code or link you open in any phone or PC browser) is still the main one, and there is now also **Vincular cuenta**: a QR code you scan with the Kick mobile app, the same way Kick's TV app links an account. Either way the app uses your account benefits (subscriber-only VODs are marked SUB).
- **D-Pad on the login screens.** You can move between the buttons and press A without the pointer.
- **No more freezes while linking.** The link check now runs in the background, so buttons keep responding while the app waits for you to approve it on your phone.
- **Cleaner chat reconnect.** Going back to a live stream no longer shows a bogus "Chat Kick: HTTP 0" error when the old connection is closed on purpose.
- **Smaller fixes.** Clearer text after signing out, and more space between the buttons on the login screen. The new texts are translated into all 11 languages.
- Version 1.7 in `meta.xml` and on screen.

## What's new in v1.6

Live-updating events, smoother playback, VOD chat replay, a fast emote keyboard and reliable exit.

- **"Eventos" strip keeps up with Kick.** Before, the strip only showed the *Special Events* category (usually the same two events) and was loaded once per session. Now it shows every Kick event that is live right now and has a limited run (an end date up to 45 days away: tours, tournaments, marathons; game-server roleplay events without an end do not count), biggest audience first, plus the next upcoming events (next 30 days). Each live card is one stream: the organiser's, or the clear leader when the organiser is not live. Events that already ended are skipped, huge events (100K+ viewers) show in any language. If there are no live events, or Kick does not answer, the strip shows Kick's featured live streams instead, so it is never stale. It refreshes every 5 minutes on Home, when you come back to Home (after a minute), and 30 s after a failure; a failed refresh keeps the previous cards.
- **Less stutter while watching.** The network, demux/audio and video threads used to run at a higher priority than the main thread, so each segment download (TLS) and demux froze the picture for tens or hundreds of milliseconds. They now run below it (main, then video decoding, then demux/audio, then network). In a 4-minute Dolphin test of a live 360p stream: frames shown with a visible hitch 61 -> 1, late frames 33 -> 0, main-loop stalls over 50 ms 55 -> 0.
- **Moving the pointer over the video no longer drops the FPS.** The player used to repaint the whole interface (info card, chat, control band, full canvas conversion) on every pointer move. The pointer is now a separate layer: only the small rectangles under the old and new arrow are updated. Dolphin, live 360p stream, frames shown per 10 s with the pointer moving: 90 (about 9 fps) before, 288 (about 29 fps) now; with the pointer still: 296 in both.
- **Chat replay on VODs.** Recent videos now show the original live chat in the chat panel, synced to the playback position: it follows seeks (including the 1/2 = -10 s/+10 s keys) and pauses, with the usual badges, colours and emotes. Messages are fetched from Kick in small windows just ahead of playback, so memory stays bounded. If a VOD has no saved chat, the panel says so (in all 11 languages). Clips stay without chat.
- **Much faster emote keyboard.** Each picker cell used to download the full-size emote (often an animated GIF of 100 KB to over 1 MB) one after another while the video threads took priority. It now downloads Kick's small 56-px image first (about 1.5 KB), and for emotes that only have a full-size version just the first 64 KB (the first GIF frame); the visible page loads first, the next page is prefetched, the connections are opened as soon as you open the keyboard, and decoded emotes are kept in memory and on SD/USB for the next session.
- **Big animated chat emotes show again.** Emotes over 384 KB used to appear as `:name:` text; now their first frame is shown.
- **Exiting is reliable.** Exiting (HOME Menu > Wii Menu, the power/reset buttons or Settings) now stops everything in order: image downloads, the catalogue loader, chat, the player threads and audio, then the network stack and the SD card, each with a time limit, before returning to the Homebrew Channel (or to the Wii Menu from the WAD channel). Before, a thread stuck in a download or a second exit started by the watchdog could leave a black screen.
- Missing translations for "Special events", "Participating channels" and "Remind me" added in all 11 languages.
- Version 1.6 in `meta.xml` and on screen.

## What's new in v1.5

Home-screen events, a visible pointer in the player, favorites on SD/USB/NAND and a WAD that saves to the Wii's internal memory. The Homebrew Channel app lives in `apps/KickWii/`; the WAD (Title ID `KCKW`) replaces the v1.4 channel.

- **"Eventos" strip on Home.** One strip titled *Eventos*, right under Categories, shows only Kick's **special events**: the featured event plus the *Special Events* category from Kick's events page. It is hidden completely when there are none (or when the API fails). Each card is one specific stream or channel with the streamer's name, and follows the look of kick.com/events: **live** cards have a wide image (about 2.2:1) with a green viewer-count pill, the bold event name, a divider, "+N participating channels" avatars and tag chips; **upcoming** cards show the poster with a date tag (for example "18-19 dic"), the title, description, streamer avatar, name and verified check, chips and a "Remind me" button. Live events come first, then upcoming ones, in the same row. The image is the event's own one, then the channel banner, then the stream thumbnail, then a placeholder. Works in 16:9 and 4:3, with the Wii Remote pointer and the D-Pad.
- **Pointer visible in the player.** The Wii Remote pointer was not drawn over the video, chat and control band in the player (the buttons reacted to hover, but no cursor was shown). It is now drawn on top in KickWii green, and it hides after a few seconds without movement.
- **Favorites on SD, USB or internal memory.** Favorites are saved to the SD card, or to a USB drive when there is no SD (SD has priority).
- **WAD saves to the Wii's internal memory (NAND).** With no SD card and no USB drive (Wii mini), the channel keeps its settings, session and favorites in the Wii's internal memory, so the only USB port can be used for the network adapter.
- The "In N d" countdown on upcoming events rounds to the nearest day.
- Version 1.5 in `meta.xml` and on screen. The Homebrew Channel icon is new.

> The WAD still shows the v1.4 picture in the Wii Menu; only the app inside is v1.5. The Wii Remote pointer on the new Eventos strip was tested in Dolphin only, not on a real console.

## What's new in v1.4

New 16:9 interface, vWii / Wii mini compatibility and network handling. The Homebrew Channel app lives in `apps/KickWii/` (zip only, no WAD for v1.4).

> **Not tested on real hardware yet:** the Wii U GamePad (VC inject), the USB LAN adapter on a Wii mini, and the vWii register handling (console detection and 16:9 output). These were only exercised in Dolphin, so please report what you see on a real console.

- **New interface (16:9).** A pill-shaped top bar (search, Home, Categories, Live, Following), a featured channel at the top, a row of categories under the live channels, strips of live channels per main category (their thumbnails load on demand), a search screen with a side keyboard that follows the interface language, and a player with an overlay: a slim info strip and a bottom control band (pause, volume, progress bar, button hints). Everything can be done with the Wii Remote pointer or with the D-Pad; the buttons do the same actions as before. A loading/seeking indicator shows while a stream or VOD opens or seeks.
- **Pointer edge scrolling (Home and Following).** Pointing at the bottom or top edge of the screen scrolls one row about every 0.4 s. If the Wii Remote loses the pointer while leaving through the top or bottom edge, the scroll keeps going (up to 8 s, or until you press a button). Leaving through a corner or diagonally does not scroll. Fast exits are handled too.
- **VOD and clip seek bar.** Click or drag the progress bar to seek anywhere in the video (a time bubble shows the target), or press **1 / 2** to go back/forward **10 s**. Very long VODs (more than 2048 segments) are supported.
- **vWii (Wii U) and Wii mini compatibility.** The app detects the console (Wii, vWii or Wii mini). On vWii the picture is set to 16:9 and restored on exit. **Needs IOS58**, which is part of System Menu 4.3 and is also present on the vWii and on the Wii mini; the Homebrew Channel starts the app on IOS58 (`meta.xml` now says so and asks for AHB access). Wii mini users: IOS58 must be present, so do not replace it with a regular Wii IOS. On the Wii mini there is no SD slot, so settings, session and log are saved on **USB**; the network works only with a **USB LAN adapter** enabled once with *Ethernet Enabler* (the app adds no driver of its own; without a network it says so).
- **Wii U GamePad (VC inject only).** Through libwiidrc by FIX94 (MIT, see `LICENSE-libwiidrc`) the GamePad buttons and left stick work, but only when the app runs as a Wii VC inject; in a normal vWii Homebrew Channel launch the GamePad does not deliver buttons (it only mirrors the TV).
- **No-network handling.** If the network is not up, the intro waits at most **20 seconds in total** and then continues. A failed network start is remembered for 15 s. A **persistent notice** stays on the home screen (it is not a short toast) until you press Refresh or the network comes up; on the Wii mini it explains the USB LAN adapter. While the notice is shown, the "network error" toast is suppressed; the error text stays on the page.
- **Translations.** The new texts are translated into all 11 interface languages (English, Spanish, French, German, Italian, Dutch, Portuguese (Brazil), Japanese, Simplified and Traditional Chinese, Korean), including the CJK glyphs they need. Long labels were fixed: the search keyboard's bottom keys are sized by label width (German and French used to cut off the Search key), and the Twitch top bar now fits in every language (the French *Connexion* button used to cover *Chercher*).
- Removed the "Unofficial · v1.3" text from the bottom bar and intro (it stays in Settings → About).
- Version 1.4 in `meta.xml` and on screen. The companion server mentions were already removed from the repository on `main`.

## What's new in v1.3

Performance and stability release, plus a fix for channel VODs.

- **Channel VODs work again:** Kick stopped returning a playable `source` in `api/v2/channels/<slug>/videos`. KickWii now lists VODs from `web.kick.com/api/v1/channels/<id>/videos` and asks `web.kick.com/api/v1/stream/<id>/playback` for the HLS master (360p, or 160p). VODs that still have no playable URL are shown **greyed out** with a "no disponible" badge (the badge no longer overlaps the duration in 4:3); pressing A on one shows "Este VOD no se puede reproducir." and nothing breaks.
- **Smoother video (30 fps first):** the player reads each variant's `FRAME-RATE` and prefers 30 fps over 60 fps at the same height (360p30 beats 360p60).
- **Lighter decoding:** the H.264 deblocking (loop) filter is skipped from 240p up (360p/270p) and restored on 160p.
- **Chat:** alerts run at a lower thread priority; polls/alerts pause while the chat column is hidden; animated emotes freeze while the video is struggling (not during the first seconds or right after closing a QR) and resume when it recovers.
- Version 1.3 in `meta.xml` and the on-screen version.

## What's new in v1.2

- **Clips:** on a channel page, open **Clips** to browse that channel's most popular clips (periods: 24 hours, 7 days, 30 days, or all time). The list is paged with + / −. A on a card plays it immediately. Kick plays a clip from the recorded broadcast at 360p (or 160p); a clip that only exists in 1080p is shown greyed out as unplayable ("solo 1080p"). B returns to the clips list.
- **Channel VODs:** the channel page has a **Videos recientes** row of up to four recent videos (thumbnail, title, duration and how long ago it was published), laid out like TwichWii. A on a card starts that VOD. B returns to the channel page. Playback uses the same 360p/160p path as clips; an unplayable VOD is marked unavailable.
- **Polls:** while you watch a live stream with the chat column visible, an active Kick poll (when Kick exposes it) is shown at the top of the chat, using at most the upper third of the screen. Up to four options are listed, with a `v 1/5` (or ▼) indicator when there are more; you can scroll. The hint **Tocá A para votar** appears under the overlay. D-Pad selects an option; A opens a QR code so you can finish the vote on kick.com from your phone. The overlay hides itself when the poll ends. Clips and VODs have no chat or poll.
- **Watching clips or VODs:** + shows a toast ("Los clips no tienen chat." / "Los VODs no tienen chat.") and does not open the chat or poll view. Follow, Subscribe and write-in-chat are hidden and ignored. A toggles the on-screen bar; Left/Right change volume; B goes back.

## License

This project is licensed under the [GNU General Public License v3.0](LICENSE).

FFmpeg and the other vendored libraries keep their own licenses; see `wii-client/licenses/`. The Wii U GamePad code is libwiidrc by FIX94 (MIT), see `LICENSE-libwiidrc`. FFmpeg is licensed under the GNU Lesser General Public License v2.1.

Intro music: Claude Debussy, *Clair de lune* (piano: Laurens Goedhart, 2011), public domain, via [Wikimedia Commons](https://commons.wikimedia.org/wiki/File:Clair_de_lune_(Claude_Debussy)_Suite_bergamasque.ogg).

## Languages

The interface is available in 11 languages: English, Spanish (Español), French (Français), German (Deutsch), Italian (Italiano), Dutch (Nederlands), Portuguese – Brazil (Português), Japanese (日本語), Simplified Chinese (简体中文), Traditional Chinese (繁體中文) and Korean (한국어).

- The language is picked automatically from the Wii system language (Japanese, English, German, French, Spanish, Italian, Dutch, Simplified Chinese, Traditional Chinese and Korean map directly; any other console language falls back to English). Portuguese can be chosen manually.
- It can be changed at any time in **Settings → Interface language**; each language is listed under its own name. The choice is saved on the SD card (or USB) in `idioma-interfaz.txt`. The stream language filter (`idioma.txt`) is separate.
- The on-screen keyboard follows the interface language: ñ only on the Spanish layout, and an áé accent key for Spanish, French, German, Italian, Dutch and Portuguese.
- All strings live in one table (`wii-client/source/i18n_table.c`, generated by `wii-client/tools/i18n/gen.py`); translations were written without native review, so corrections are welcome.

### CJK font

The built-in UI font only covers Latin characters, so Japanese, Chinese and Korean use a small bitmap subset of **Noto Sans CJK** (Copyright Google / Adobe, licensed under the [SIL Open Font License 1.1](wii-client/licenses/NotoSansCJK-OFL-1.1.txt)), generated by `wii-client/tools/i18n/gen_cjk.py` and stored zlib-compressed. The glyphs for the app's own strings are unpacked only while a CJK language is active. A shared fallback of about 7,500 common characters covers Kick stream titles, channel names and chat in any interface language; anything still missing is drawn as a hollow box.
