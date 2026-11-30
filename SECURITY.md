# Security

MMOD reads and changes other programs' memory and loads a helper DLL into games, so security
problems in it matter. If you find one (for example a way for another program or user to use
MMOD's helper or its local agent connection, or a crash from a crafted project, trainer or
`.mmodptr` file), please **report it privately** through GitHub's
[private vulnerability reporting](../../security/advisories/new) instead of opening an issue.

Include what's affected (MMOD version, Windows version), how to reproduce it, and what it lets
someone do. You'll get an answer as soon as possible, and a fix in a release before details are
made public.

Things that aren't security problems in MMOD:

- Antivirus programs flagging MMOD or exported trainers: they detect what such tools do (reading
  and writing game memory, loading a helper into a game). See the README.
- MMOD changing a game's memory, which is what it's for. It only does that when you (or an agent
  you approved) ask it to.
