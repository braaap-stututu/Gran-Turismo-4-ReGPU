#pragma once

// Discord's status ("Rich Presence", gt4.ini discord_status): what the player is doing, shown under their name in
// Discord. Talks to the Discord app on this PC over its local pipe (\\.\pipe\discord-ipc-N); nothing goes over the
// network from here, and nothing happens when Discord isn't running. The game's side: gt4_presence_step in
// src/game/runtime/telemetry.c (a race, once a second) and the events Event() records (menus, projects).

#include <string>

// Called by Event() with each event it records (any thread).
void PresenceNote(const char* tag, const char* text);

// Co-op's Join button (any thread). The party shown with the status: id (empty: none), players in it and its room,
// and the secret a friend's game gets when they press Join (a join code); none once it's full.
void PresenceParty(const std::string& id, int size, int max, const std::string& joinSecret);
// Joining by Discord on: registers this game for Discord to start (for a friend without it running) and listens for
// Join presses. Once, with co-op on.
void PresenceAllowJoin();
// The secret of a session this player pressed Join for in Discord, once (then false until another).
bool PresenceTakeJoin(std::string& secret);
