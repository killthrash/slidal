# Slidal Feature Checklist

Unimplemented features from the parity audit (vs official TIDAL desktop) and community
wish-list (r/TIdaL + third-party ecosystem). Check off as you ship.

Priority legend: 
- [P0] core parity gap.
- [P1] expected desktop feature.
- [P2] polish.
- [EXC] differentiator: the official client lacks it or refuses to ship it.

## Radio, Mixes & Personalization

- [X] [P0] Track radio: "Go to track radio" opens the radio/mix page (`tracks/{id}/relationships/radio` returns the TRACK_MIX playlist; tracks without a generated mix fall back to the artist's mix)
- [X] [P0] Artist radio: radio action on artist page opens the mix page (`artists/{id}/relationships/radio` returns the ARTIST_MIX playlist)
- [=] [P0] Autoplay: keep playing similar tracks when queue ends (radio rels can seed); official has a settings toggle (implementation TBD)
- [X] [P0] My Mix + New Arrivals/Discovery: one "Custom Mixes" shelf on Home, discovery/new-release mixes first, then My Mix 1..8 (`userDailyMixes/me`, `userDiscoveryMixes/me`, `userNewReleaseMixes/me` → playlists, open via `m:{id}` radio page; shelf title hardcoded, no server-side string exists)
- [X] [EXC] True/smart shuffle: official shuffle repeats the same 3–4 songs; community asks yearly (seeded random + artist-gap interleave with feasible-gap fallback ladder, best-of-3 freshness scoring against session history; also fixes #3 shuffle button always playing track #1)
- [ ] [P2] New-release notifications for followed artists (no API endpoint; feed-based only)

## Playback & Audio

- [x] [P0] Loudness normalization toggle + adjustable LUFS target
- [X] [EXC] ReplayGain-style per-track gain (up AND down; official only turns tracks down): shipped with normalization — Tidal's track/album replayGain plus target offset (-24..-10 LUFS slider) applies gain both directions, sample-peak clip guard for boosts, render-time per-sample gain in the engine. Album mode default (preserves intra-album dynamics), track mode for uniform loudness.
- [ ] [P0] Output device picker in-app (slidal auto-follows default; official lists devices by name)
- [ ] [P0] Exclusive Mode (WASAPI exclusive) + Force Volume
- [ ] [EXC] Per-track clean sample-rate switching between tracks in exclusive mode (official's is broken)
- [ ] [EXC] Built-in EQ (parametric, even basic): the oldest standing community audio request; official never shipped one
- [ ] [EXC] Crossfade with slider 0–12s + a real OFF toggle (official ships it but users can't reliably disable it)
- [ ] [EXC] Sleep timer (official added it ~2025, mobile-first only)
- [X] [EXC] Perceptual/logarithmic volume curve ("too loud at 1% on Windows" complaints): dB curve, −60 dB floor, 0.6 dB/step via `perceptual_volume()` in PlayerController. Stored value stays linear 0–100, curve applies only at the engine boundary, audio and video engines both. Official client is linear, which is why the complaint exists.
- [ ] [EXC] Queue reorder: drag & drop in queue panel (official: clunky drag; slidal: remove-only)
- [ ] [P0] Playlist track reorder: needs drag & drop infra in Slint lists (no DnD anywhere in ui/ today)
- [ ] [P0] Mini player / compact mode: resizable floating player with art, transport, seek, lyrics (possibly something to skip, never ever saw someone use this for more than 5 minutes)
- [X] [EXC] Better-than-official shuffle algorithm (see True/smart shuffle above; same work)

## Context Menus (item-by-item)

- [X] [P0] Track context menu: "Go to track radio" item
- [ ] [P0] Track context menu: "Add to My Collection" (favorite); menu has no favorite on album/artist/search/feed rows
- [ ] [P1] Track context menu: plain "Play" item
- [X] [P1] Artist page: Radio button next to Play/Shuffle
- [ ] [P1] Album/artist card context menus (right-click / "…" on cards: share, favorite, radio family)

## Pages & Content

- [ ] [P0] Credits on album/track pages (`/credits/{id}` exists; official shows static credits since 2025)
- [ ] [EXC] Clickable/interactive credits (official removed them in 2025; restore them)
- [ ] [P1] Artist discography: Compilations / "Appears on" grouping (official has 4 discography tabs, slidal 2)
- [ ] [P1] Artist page videos section
- [ ] [P1] Search filter tabs (tracks/albums/artists/playlists/videos)
- [X] [P1] Search history / recent searches (`searchHistoryEntries` API incl. DELETE)
- [ ] [P2] Home: dedicated For You / Editorial sections, My Activity / history row

## Playlist & Library Tools

- [ ] [EXC] Playlist dedupe: bulk "remove duplicates" action (official never detects duplicates; slidal already warns on add, extend it)
- [ ] [EXC] Bulk multi-select in playlists/collection (select N tracks → remove/add-to-playlist/move-to-folder)
- [ ] [EXC] Playlist export to m3u / CSV / JSON (official has import only)
- [ ] [EXC] Smart/rule-based playlists (API `playlistGenerations` hints at server-side generation)
- [ ] [EXC] Genre/mood filters in Collection; favorite-vs-collection organization (official: "a huge pile")
- [ ] [EXC] Exact-match search mode / remix exclusion (official search fails exact names, yearly complaints)
- [ ] [EXC] Local listening stats page + per-track play counts (slidal keeps a 50-entry history already; official: none)

## Keyboard Shortcuts (official set; none exist in slidal today)

- [ ] [P0] Space = play/pause
- [ ] [P0] Ctrl+Left/Right = prev/next track
- [ ] [P0] Ctrl+Up/Down = volume
- [ ] [P0] Shift+Ctrl+Left/Right = seek ±10 s
- [ ] [P0] Ctrl+S = shuffle · Ctrl+R = repeat
- [ ] [P0] Ctrl+F = focus search · Ctrl+H = home · Ctrl+P = settings
- [ ] [P1] Backspace / Shift+Backspace = back/forward
- [ ] [P1] Ctrl+L = logout
- [ ] [EXC] Configurable GLOBAL (OS-level) hotkeys: third-party clients ship them; official refuses

## System Integration & App Shell

- [ ] [P0] Tidal Connect casting: hardest item, research `userPlaybackStates` activePlayer/availablePlayers first
- [ ] [P0] Deep link handling: open tidal.com/browse/... and tidal:// links from browser; parse argv in main.cpp
- [X] [P1] Single-instance guard
- [X] [P1] Remember window size/position
- [ ] [P1] Tray icon + close-to-tray (official's option regressed away in 2024)
- [ ] [EXC] Always-on-top toggle (official has only a random bug that does it)
- [ ] [P1] Startup toggle ("open after login")
- [ ] [P1] Check for updates (Ctrl+U in official)
- [X] [P1] Clear cache UI (cover cache dir exists, no purge)
- [ ] [P1] App logs / diagnostics surface (official: Help → Troubleshooting → email logs)
- [ ] [EXC] Last.fm / ListenBrainz scrobbling: official's is widely reported broken; slidal's would work
- [ ] [EXC] Toast/notification settings (official desktop notifications are unstoppable)

## Settings Page (sections official has, slidal lacks)

- [ ] [P1] Language selection
- [X] [P1] Autoplay toggle (lands with Autoplay feature)
- [ ] [P1] Normalization toggle + output device section (land with their features)
- [ ] [P2] Theme editor (5 themes exist; tidal-hifi and SONE both ship editors)
- [ ] [P2] Reduce-motion user toggle (`Theme.reduce-motion` flag exists, no UI; stub; Slint 1.19 may solve it automatically)

## Explicitly Out of Scope (correct to skip: do not implement)

- Offline downloads on desktop: official desktop has none ("never has"); API pipeline exists but mobile-only parity
- Dolby Atmos playback: not on official desktop; badge-only is correct
- Local file playback: official doesn't support it either
- Sleep timer parity note: moved up as an exceed feature instead
- Discord Rich Presence: [Music Presence](https://github.com/ungive/discord-music-presence) (3.6k★) already does this. It reads the Windows media session (SMTC) that slidal publishes, so it works with no Tidal API calls and no Discord pipe client in our codebase. Decision made 2026-11-14 after evaluating native RPC; see README for the user-facing note.

## Backlog (revisit later, not now)

- My Video Mix [P0]: probed and shelved on 2026-11-13. Video mixes don't behave like audio mixes: `playlists/{id}/relationships/items` 404s on them; items live only at v1 `mixes/{id}/items` (one page, videos as `items[].item`). The shelf itself comes from v1 `pages/videos`, module type `MIX_LIST`, title "Custom mixes" (server-side string), 8 `VIDEO_DAILY_MIX` entries with ready image URLs. `userRecommendationBlocks` is a blocklist, not a feed. Ship shape: parse the MIX_LIST module, keep audio mix cards kind `Mix`, add a v2→v1 items fallback in `RadioController` (video rows already play through the player's video path).

