#include "thesis/cli_args.hpp"

#include <filesystem>
#include <sstream>
#include <string_view>

namespace thesis {
namespace {

bool is_flag(std::string_view arg, std::string_view flag) { return arg == flag; }

std::string default_output_path(std::string const& input_path) {
  auto path = std::filesystem::path(input_path);
  auto parent = path.parent_path();
  auto stem = path.stem().string();
  auto ext = path.extension().string();
  if (ext.empty()) {
    ext = ".bench";
  }
  auto out = parent / (stem + ".opt" + ext);
  return out.string();
}

}  // namespace

std::string usage() {
  std::ostringstream os;
  os << "thesis_opt --in <input.bench> --out <output.bench>\n"
     << "  [--profile easy|medium|hard]\n"
     << "  [--cut_size N] [--cut_limit N] [--fanin_limit N]\n"
     << "  [--max_subckt_size N] [--time_limit_sec N] [--global_time_limit_sec N] [--passes N]\n"
     << "  [--window_selection legacy|score] [--max_windows_per_pass N] [--skip_whole_network 0|1]\n"
     << "  [--only_window_inputs N] [--only_window_cost N] [--only_window_outputs N]\n"
     << "  [--validate 0|1] [--verbose 0|1]\n";
  return os.str();
}

bool apply_profile(Options& opts, std::string_view profile, std::string& error) {
  if (profile == "easy") {
    opts.cut_size = 5;
    opts.cut_limit = 25;
    opts.fanin_limit = 10000;
    opts.max_subckt_size = 12;
    opts.time_limit_sec = 1;
    opts.global_time_limit_sec = 10;
    opts.passes = 1;
    opts.window_selection = "legacy";
    opts.max_windows_per_pass = 0;
    return true;
  }
  if (profile == "medium") {
    opts.cut_size = 5;
    opts.cut_limit = 25;
    opts.fanin_limit = 10000;
    opts.max_subckt_size = 16;
    opts.time_limit_sec = 3;
    opts.global_time_limit_sec = 30;
    opts.passes = 1;
    opts.window_selection = "legacy";
    opts.max_windows_per_pass = 0;
    return true;
  }
  if (profile == "hard") {
    opts.cut_size = 5;
    opts.cut_limit = 25;
    opts.fanin_limit = 10000;
    opts.max_subckt_size = 16;
    opts.time_limit_sec = 5;
    opts.global_time_limit_sec = 300;
    opts.passes = 2;
    opts.window_selection = "legacy";
    opts.max_windows_per_pass = 0;
    return true;
  }

  error = "Unknown --profile value (use easy|medium|hard)";
  return false;
}

ParseResult parse_args(int argc, char** argv) {
  ParseResult result;
  Options opts;

  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);

    auto take_next = [&](std::string_view name) -> std::optional<std::string_view> {
      if (i + 1 >= argc) {
        result.ok = false;
        result.error = std::string("Missing value for ") + std::string(name);
        return std::nullopt;
      }
      return std::string_view(argv[++i]);
    };

    auto parse_int = [&](std::string_view name, int& dst) -> bool {
      auto value = take_next(name);
      if (!value) {
        return false;
      }
      try {
        dst = std::stoi(std::string(*value));
      } catch (...) {
        result.ok = false;
        result.error = std::string("Invalid integer for ") + std::string(name);
        return false;
      }
      return true;
    };

    if (is_flag(arg, "--help") || is_flag(arg, "-h")) {
      result.ok = false;
      result.error = usage();
      return result;
    }
    if (is_flag(arg, "--in")) {
      auto value = take_next("--in");
      if (!value) return result;
      opts.in_bench_path = std::string(*value);
      continue;
    }
    if (is_flag(arg, "--profile")) {
      auto value = take_next("--profile");
      if (!value) return result;
      if (!apply_profile(opts, *value, result.error)) {
        result.ok = false;
        return result;
      }
      continue;
    }
    if (is_flag(arg, "--out")) {
      auto value = take_next("--out");
      if (!value) return result;
      opts.out_bench_path = std::string(*value);
      continue;
    }
    if (is_flag(arg, "--cut_size")) {
      if (!parse_int("--cut_size", opts.cut_size)) return result;
      continue;
    }
    if (is_flag(arg, "--cut_limit")) {
      if (!parse_int("--cut_limit", opts.cut_limit)) return result;
      continue;
    }
    if (is_flag(arg, "--fanin_limit")) {
      if (!parse_int("--fanin_limit", opts.fanin_limit)) return result;
      continue;
    }
    if (is_flag(arg, "--max_subckt_size")) {
      if (!parse_int("--max_subckt_size", opts.max_subckt_size)) return result;
      continue;
    }
    if (is_flag(arg, "--time_limit_sec")) {
      if (!parse_int("--time_limit_sec", opts.time_limit_sec)) return result;
      continue;
    }
    if (is_flag(arg, "--global_time_limit_sec")) {
      if (!parse_int("--global_time_limit_sec", opts.global_time_limit_sec)) return result;
      continue;
    }
    if (is_flag(arg, "--passes")) {
      if (!parse_int("--passes", opts.passes)) return result;
      continue;
    }
    if (is_flag(arg, "--window_selection")) {
      auto value = take_next("--window_selection");
      if (!value) return result;
      opts.window_selection = std::string(*value);
      if (opts.window_selection != "legacy" && opts.window_selection != "score") {
        result.ok = false;
        result.error = "Unknown --window_selection value (use legacy|score)";
        return result;
      }
      continue;
    }
    if (is_flag(arg, "--max_windows_per_pass")) {
      if (!parse_int("--max_windows_per_pass", opts.max_windows_per_pass)) return result;
      continue;
    }
    if (is_flag(arg, "--skip_whole_network")) {
      int value = 0;
      if (!parse_int("--skip_whole_network", value)) return result;
      opts.skip_whole_network = (value != 0);
      continue;
    }
    if (is_flag(arg, "--only_window_inputs")) {
      int value = 0;
      if (!parse_int("--only_window_inputs", value)) return result;
      opts.only_window_inputs = value;
      continue;
    }
    if (is_flag(arg, "--only_window_cost")) {
      int value = 0;
      if (!parse_int("--only_window_cost", value)) return result;
      opts.only_window_cost = value;
      continue;
    }
    if (is_flag(arg, "--only_window_outputs")) {
      int value = 0;
      if (!parse_int("--only_window_outputs", value)) return result;
      opts.only_window_outputs = value;
      continue;
    }
    if (is_flag(arg, "--inplace")) {
      int value = 0;
      if (!parse_int("--inplace", value)) return result;
      opts.inplace = (value != 0);
      continue;
    }
    if (is_flag(arg, "--validate")) {
      int value = 1;
      if (!parse_int("--validate", value)) return result;
      opts.validate = (value != 0);
      continue;
    }
    if (is_flag(arg, "--verbose")) {
      int value = 1;
      if (!parse_int("--verbose", value)) return result;
      opts.verbose = (value != 0);
      continue;
    }

    result.ok = false;
    result.error = std::string("Unknown arg: ") + std::string(arg) + "\n\n" + usage();
    return result;
  }

  if (opts.in_bench_path.empty()) {
    result.ok = false;
    result.error = "Flag --in is required.\n\n" + usage();
    return result;
  }

  if (opts.inplace) {
    result.ok = false;
    result.error = "--inplace is disabled to protect benchmark inputs. Use --out or omit it for *.opt.bench.";
    return result;
  } else if (opts.out_bench_path.empty()) {
    opts.out_bench_path = default_output_path(opts.in_bench_path);
  }

  auto const input_abs = std::filesystem::absolute(opts.in_bench_path).lexically_normal();
  auto const output_abs = std::filesystem::absolute(opts.out_bench_path).lexically_normal();
  if (input_abs == output_abs) {
    result.ok = false;
    result.error = "Input and output paths must be different.";
    return result;
  }

  result.ok = true;
  result.opts = std::move(opts);
  return result;
}

}  // namespace thesis
