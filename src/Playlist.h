/*
 *  M3U channel list: #EXTINF with tvg-id, tvg-name, tvg-logo, timeshift (archive days), group-title
 *  (groups split by ';') and the channel name after the comma, an optional #EXTGRP line; the next
 *  line is the stream URL. Channels are numbered by tvg-chno, else by order.
 */

#pragma once

#include <string>
#include <vector>

namespace notoco
{

struct Channel
{
  int uid = 0; // stable: a hash of the name
  int number = 0;
  std::string name;
  std::string tvgId;
  std::string tvgName;
  std::string logo;
  std::string url;
  int archiveDays = 0;
  std::vector<std::string> groups;

  bool operator==(const Channel& other) const
  {
    return uid == other.uid && number == other.number && name == other.name && tvgId == other.tvgId &&
           tvgName == other.tvgName && logo == other.logo && url == other.url && archiveDays == other.archiveDays &&
           groups == other.groups;
  }
};

bool LoadPlaylist(const std::string& path, std::vector<Channel>& channels);

} // namespace notoco
