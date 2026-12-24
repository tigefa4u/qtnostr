---
name: qtnostr
description: Read and write Nostr with Qtnostr from the command line. Use for identity, relay, or publishing tasks with the qtnostr CLI.
---

# Qtnostr

Qtnostr is a keyboard-first Nostr client for Omarchy. Its commands need no display and print JSON when given `--json`. They exit 0 on success and 1 with an error on stderr.

## Identity

- `qtnostr identity show --json` prints `pubkey`, `npub`, `displayName`, `readOnly`, and `canPublish`. Add `--secret` only when you really need the `nsec`.
- `qtnostr identity generate --json` creates a new identity. It refuses to replace an existing one without `--force`.
- `qtnostr identity import <nsec|npub|hex> --json --force` imports an existing key. Importing an `npub` makes a read-only identity.
- `qtnostr identity logout --force` removes the identity from this computer after confirming `--force`.

Back up an `nsec` before replacing or logging out; Qtnostr cannot recover it.

## Relays

- `qtnostr relays list --json` lists configured relays and their connection state.
- `qtnostr relays add <url> --json` adds a relay; a bare host name becomes `wss://`.
- `qtnostr relays remove <url> --json` removes a relay.

## Publishing

- `qtnostr post "text" --json` connects to the relays, publishes a kind 1 note, waits for an `OK`, and prints the event `id` and NIP-19 `note` id. It needs a writable identity and at least one reachable relay.

## Environment

- `QTNOSTR_CONFIG_DIR` and `QTNOSTR_STATE_DIR` point the CLI at another config and state directory. Never print or share a state directory containing `identity.json`; it holds the secret key.

## Install this skill

`qtnostr skill install` writes this file to `~/.agents/skills/qtnostr/SKILL.md`.
