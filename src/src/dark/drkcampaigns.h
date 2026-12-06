// drkcampaigns.h: what the content picker offers (the original campaign,
// with or without the configured mods, and the fan missions installed), for
// the Remastered menus' Campaign page.
#pragma once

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
// Start it: a new copy of the game, with it; this one quits.
bool DarkCampaignLaunch(const sDarkCampaign& campaign);
