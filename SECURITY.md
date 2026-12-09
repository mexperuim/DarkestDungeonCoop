# Security

DD Co-op runs network code inside every player's game: it accepts connections from other players
(directly, or through Steam's relay) and reads the messages they send. A bug there could let another
player crash your game or worse, so security reports are taken seriously.

## Reporting a vulnerability

**Please do not open a public issue.** Use GitHub's private reporting instead: the repository's
**Security** tab → **Report a vulnerability**. Include the mod version (the panel's title bar or
`CHANGELOG.md`), what an attacker can do, and how to reproduce it. Please leave real IP addresses,
Steam ids and names out of logs (the panel's bug report masks them).

You will get an answer within a week. Fixes go out as a new release; the report is credited if you
want it to be.

## Supported versions

Only the latest release is supported: every player in a game must run the same version anyway.

## What is in scope

- anything a remote player or a stranger on the network can do to your game or PC through the mod;
- the join password / invite codes being guessable, bypassable or leaked;
- the mod's logs or bug reports exposing personal data.

Cheating inside a co-op game you joined (a player changing their own game) is not a security issue.
