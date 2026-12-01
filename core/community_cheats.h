// Portions Copyright 2026 The Hollycast Authors
#pragma once

#include "cheats.h"

#include <string>
#include <vector>

struct GameIdentity
{
	std::string romName;
	std::string title;
	std::string gameId;
	std::string region;
	std::string version;
	std::string system;
	u32 ramSize = 0;
	std::string fingerprint;
	std::string fingerprintAlgo;
	std::string discNumber;
	std::string releaseDate;
};

struct CommunityCheatEntry
{
	GameIdentity identity;
	std::string title;
	std::string id;
	std::vector<Cheat> operations;
	bool testedWorking = false;
	std::vector<GameIdentity> testedReleases;
};

struct CommunityCheatSelection
{
	std::string title;
	std::vector<Cheat> operations;
};

struct CommunityCodeNote
{
	std::string id;
	GameIdentity identity;
	u32 address = 0;
	std::string text;
};

bool communityCheatFits(const std::vector<Cheat>& operations, u32 ramSize);
bool communityCheatUsesGlobalControls(const std::vector<Cheat>& operations);
// An empty operation list means the displayed group cannot be submitted.
std::vector<CommunityCheatSelection> communityCheatSelections(const std::vector<Cheat>& cheats, u32 ramSize);
bool identityMatchesExact(const GameIdentity& a, const GameIdentity& b);
bool identityMatchesGame(const GameIdentity& a, const GameIdentity& b);
bool cheatWorksOnRelease(const CommunityCheatEntry& entry, const GameIdentity& game);
bool cheatIsForGame(const CommunityCheatEntry& entry, const GameIdentity& game);
std::string serializeReleaseDetails(const GameIdentity& game);
bool parseCommunityCatalog(const std::string& json, std::vector<CommunityCheatEntry>& out, std::string& error,
		std::vector<CommunityCodeNote>* notes = nullptr);
// Returns an empty string if the note cannot be published in the catalog.
std::string serializeCommunityNote(const CommunityCodeNote& note);
// Returns an empty string if the entry cannot be represented in the v1 format.
std::string serializeCommunityCheat(const CommunityCheatEntry& entry);
std::string serializeCheatSubmission(const CommunityCheatEntry& entry, bool userTested);
