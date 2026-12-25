# Qtnostr

![Qtnostr showing a feed of notes beside the selected note](screenshot.png)

Read and write Nostr notes from the keyboard. Qtnostr is a small Omarchy desktop app: one window, one timeline, no mouse required.

## What it does

- **Read** the notes from the people you follow, or the public timeline, with relays fetched in the background. The feed is on the left and the selected note is on the right; Enter reads it full screen.
- **Rich notes**: `http`/`https` links are clickable, image URLs (including NIP-92 `imeta` metadata) show inline previews, and video URLs show a preview card that starts playing only when asked. NIP-21 `nostr:` references (`nevent`, `note`, `npub`, `nprofile`, `naddr`) render as readable links (NIP-27), with inline preview cards for referenced notes fetched from relays. Web links with Open Graph metadata show a preview card with their title, description, site, and image. Inline `@npub` mentions resolve to the author's profile name, and `#hashtags` are clickable. Note text is escaped before links are added, so notes can never inject HTML.
- **Hashtags**: Clicking a `#hashtag` asks relays for notes with that tag (NIP-12 `#t` filter) and filters the feed to notes whose text or NIP-24 `t` tags contain it. `Esc` or `T` clears the hashtag filter.
- **User timelines**: Press `U` or click **User timeline** to fetch and show only the selected note author's notes from relays.
- **Replies**: Press `Shift+R` or click **Reply** to reply to the selected note. Replies carry NIP-10 `e` thread tags (`root`/`reply`), a `p` tag for the author, and any `p` tags from the note being replied to.
- **Profile metadata**: notes show the author's circular avatar (with an initial fallback), display name, NIP-05 handle badge, and short npub. Press `P` or click an avatar or name to open the author's profile card with the npub, bio, website, and join date. Profile metadata comes from kind 0 events and is cached locally.
- **Encrypted notes**: NIP-04 kind 4 direct messages and NIP-17/NIP-59 gift-wrapped kind 14/15 messages are decrypted for the current identity and shown with an **Encrypted** badge; unreadable messages show a locked notice. Only ciphertext is written to the cache.
- **Write** a note, publish it to your relays, and see the relay's `OK` or the rejection message in the window. A note that isn't accepted stays in the editor.
- **Identity**: generate a new key or import an `nsec`, `npub`, hex key, or `nprofile`. An `npub` gives a read-only identity. The secret key is stored only on this computer, in a file only you can read, and is never sent anywhere except as part of the signatures you publish.
- **Follow** authors from the selected note (NIP-02 contact list), and switch between your feed and the public timeline.
- **Relays**: manage the list in the window; Qtnostr reconnects with backoff and shows each relay's state.
- **Protocol**: NIP-01 events (including addressable event replacement), kind 0 profiles, kind 1 notes, kind 3 contact lists, NIP-04 encrypted DMs, NIP-17/NIP-44/NIP-59 private messages (send and receive), NIP-92 media metadata, NIP-19 `npub`/`nsec`/`note`/`nevent`/`nprofile`/`naddr`, NIP-21 `nostr:` references and NIP-27 inline mentions, NIP-10 reply threads, NIP-12 generic tag queries and NIP-24 tags, NIP-20 command results, NIP-25 reactions, NIP-09 deletion requests, NIP-18 reposts, NIP-14 subjects, NIP-36 content warnings, NIP-40 expiration, NIP-23 long-form notes, NIP-30 custom emoji, NIP-50 search, NIP-65 relay lists, NIP-42 relay authentication, NIP-11 relay information, NIP-49 encrypted key export/import, NIP-05 verification, and NIP-17 DM inbox relays. Signing is BIP-340 Schnorr over secp256k1, implemented in the app; symmetric encryption uses OpenSSL's AES-256-CBC and ChaCha20 with Qt's HMAC-SHA256. WebSockets run over Qt Network's `QSslSocket`, so QtWebSockets isn't needed either.
- **Omarchy**: follows the live theme, its `shell.toml` type scale, and language, including right-to-left layouts. The frameless monochrome window has a 2 px accent outline, a draggable header, and a bottom-right resize grip; the window and dialogs are keyboard-first.

## Build and install

```bash
bin/build
bin/test
cmake --install build --prefix ~/.local
```

Then start `qtnostr` or pick **Qtnostr** in the app launcher. The app needs Qt 6's base, declarative, SVG, Multimedia, and 5Compat GraphicalEffects modules plus OpenSSL; the tests also use Qt Test.

## Keyboard

| Key | Action |
| --- | --- |
| `Space` / `N` | Write a new note |
| `Up` / `Down` / `K` / `J` | Move through the notes |
| `Home` / `End` | Jump to the first or last note |
| `Return` | Read the selected note full screen, or go back |
| `F` | Follow or unfollow the author |
| `T` | Switch between your feed and the public timeline (also leaves a filter) |
| `U` | View the selected note's author timeline |
| `P` | Open the selected author's profile |
| `/` | Search notes on relays (NIP-50) |
| `M` | Send a private message to the selected author |
| `Shift+R` | Reply to the selected note |
| `C` | Copy the selected note's text |
| `R` | Manage relays |
| `I` | Identity and keys |
| `Ctrl+Return` | Publish the note from the editor |
| `Esc` | Close a dialog, dismiss an error, clear a filter, or leave full-screen reading |
| `?` | Show or hide the shortcuts |
| `Q` | Quit (asks first while a note is publishing) |

In the editor, drag the bottom-right corner of the compose box to give long notes more room (double-click the corner to reset its size). `Esc` or Cancel asks before discarding a draft; dismissing that question keeps the draft. The identity dialog asks before replacing or logging out of an identity, and the quit dialog warns while a note is still being published.

## Command line

Commands that touch identity, relays, or publishing need no display and can print JSON with `--json`. They exit 0 on success, or 1 with the error on stderr.

```bash
qtnostr identity show --json
qtnostr identity generate --json            # --force to replace an existing identity
qtnostr identity import nsec1… --json --force
qtnostr identity logout --force --json
qtnostr relays list --json
qtnostr relays add relay.example.com --json
qtnostr relays remove wss://relay.example.com --json
qtnostr post "Hello Nostr" --json
qtnostr skill install --json                 # ~/.agents/skills/qtnostr/SKILL.md
qtnostr --help
qtnostr --version
```

`qtnostr` with no arguments, or `qtnostr open`, starts the window. `--secret` adds the `nsec` to `identity show`/`generate`/`import` output only when asked for. `QTNOSTR_CONFIG_DIR` and `QTNOSTR_STATE_DIR` point the app or CLI at another config and state directory; `QTNOSTR_DEMO=1` shows sample notes in a temporary directory for screenshots and offline demos.

## Where it keeps things

- `~/.config/qtnostr/config.json` — relay addresses.
- `~/.local/share/qtnostr/identity.json` — your public key and, for a writable identity, the `nsec` in hex. It is created with mode `0600`.
- `~/.local/share/qtnostr/contacts.json` — cached contact lists.
- `~/.local/share/qtnostr/cache.json` — cached notes and profiles. Encrypted events stay encrypted on disk and are decrypted in memory when shown.

All saves are atomic (`QSaveFile`), and a failed save is reported in the window instead of silently losing the change.

## License

MIT. Qtnostr is built on the Omarchy app template and Qt's theme watcher by David Heinemeier Hansson. Its monochrome QML design and theme token pipeline follow [omarchy-task-manager](https://github.com/tcballard/omarchy-task-manager) by tcballard (MIT).
