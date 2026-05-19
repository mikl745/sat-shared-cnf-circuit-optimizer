#pragma once

#include <optional>
#include <string_view>
#include <string>

namespace thesis {

struct Options {
  std::string in_bench_path;
  std::string out_bench_path;

  int cut_size = 5;
  int cut_limit = 25;
  int fanin_limit = 10000;
  int max_subckt_size = 9;
  int time_limit_sec = 15;
  int global_time_limit_sec = 0;
  int passes = 1;
  std::string window_selection = "legacy";
  int max_windows_per_pass = 0;
  bool skip_whole_network = false;
  std::optional<int> only_window_inputs;
  std::optional<int> only_window_cost;
  std::optional<int> only_window_outputs;
  bool inplace = false;
  bool validate = true;
  bool verbose = false;
};

struct ParseResult {
  bool ok = false;
  std::string error;
  Options opts;
};

ParseResult parse_args(int argc, char** argv);
std::string usage();
bool apply_profile(Options& opts, std::string_view profile, std::string& error);

}  // namespace thesis
