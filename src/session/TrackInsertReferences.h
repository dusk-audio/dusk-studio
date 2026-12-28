#pragma once

#include <string>

namespace duskstudio
{
struct Track;

std::string trackAudioUnitId (const Track& track);
void setTrackAudioUnitId (Track& track, const std::string& identifier);
std::string trackSoundfontPath (const Track& track);
void setTrackSoundfontPath (Track& track, const std::string& path);
}
