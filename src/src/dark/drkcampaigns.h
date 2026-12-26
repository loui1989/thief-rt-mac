// drkcampaigns.h: what the content picker offers (the original campaign,
// with or without the configured mods, and the fan missions installed), for
// the Remastered menus' Campaign page.
#pragma once

#include <comtools.h>
#include <string>
#include <vector>

struct sDarkCampaign
{
   bool vanilla = false;      // (content=vanilla: the base retail resources only)
   std::string fmName;        // (empty: the original campaign)
   std::string gameDirectory; // (where it runs: another copy for a collection's other game)
   std::string name, description;
};

void DarkCampaignList(std::vector<sDarkCampaign>& out);
// Start it: a new copy of the game, with it; this one quits. (loadSave: and
// that saved game in it, straight away)
bool DarkCampaignLaunch(const sDarkCampaign& campaign, const char* loadSave = nullptr);

// Whose a saved game is (all campaigns' are in one folder): as written in it,
// or, in one from before that was, by the gamesys and mission it is of.
enum eDarkSaveOwner
{
   kSaveOwnerCurrent,   // this campaign's, or there is no telling
   kSaveOwnerOther,     // another's: owner
   kSaveOwnerMissing,   // another's, not installed here (any more): owner.fmName
};
F_DECLARE_INTERFACE(ITagFile);
eDarkSaveOwner DarkSaveOwner(ITagFile* file, sDarkCampaign& owner);
