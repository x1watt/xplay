#pragma once

#include <string>
#include <vector>

struct FavoriteItem {
  std::string path;
  std::string label;
};

struct FavoriteList {
  std::string name;
  std::vector<FavoriteItem> items;
};

const size_t kMaxFavoriteLists = 9;

std::string favorites_file_path();

class FavoritesStore {
 public:
  FavoritesStore();
  explicit FavoritesStore(std::string file_path);
  void load();
  const std::vector<FavoriteList>& lists() const { return lists_; }
  bool add_list(const std::string& name, std::string& error);
  bool add_item(size_t list_index, const std::string& path, const std::string& label,
                std::string& error);
  const std::string& path() const { return file_path_; }

 private:
  void write_file() const;
  std::string file_path_;
  std::vector<FavoriteList> lists_;
};
