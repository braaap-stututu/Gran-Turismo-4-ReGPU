#pragma once

// Discord's status ("Rich Presence", gt4.ini discord_status): what the player is doing, shown under their name in
// Discord. Talks to the Discord app on this PC over its local pipe (\\.\pipe\discord-ipc-N); nothing goes over the
// network from here, and nothing happens when Discord isn't running. The game's side: gt4_presence_step in
// src/game/runtime/telemetry.c (a race, once a second) and the events Event() records (menus, projects).

// Called by Event() with each event it records (any thread).
void PresenceNote(const char* tag, const char* text);
