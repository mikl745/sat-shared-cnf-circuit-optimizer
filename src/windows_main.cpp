#include "thesis/bench_io.hpp"
#include "thesis/window_catalog.hpp"

#include <fstream>
#include <iostream>
#include <optional>
#include <string>
#include <string_view>

namespace {

struct CliOptions {
  std::string in_path;
  std::optional<std::string> out_path;
  thesis::WindowCatalogOptions catalog;
};

std::string usage() {
  return "thesis_windows --in <input.bench> [--out <output.json>]\n"
         "  [--cut_size N] [--cut_limit N] [--fanin_limit N]\n"
         "  [--only_inputs N] [--only_outputs N] [--exact_cost N] [--max_cost N]\n";
}

bool is_flag(std::string_view arg, std::string_view flag) { return arg == flag; }

bool parse_int(char** argv, int argc, int& i, std::string_view flag, int& dst, std::string& error) {
  if (i + 1 >= argc) {
    error = "Missing value for " + std::string(flag);
    return false;
  }
  try {
    dst = std::stoi(argv[++i]);
  } catch (...) {
    error = "Invalid integer for " + std::string(flag);
    return false;
  }
  return true;
}

bool parse_args(int argc, char** argv, CliOptions& opts, std::string& error) {
  for (int i = 1; i < argc; ++i) {
    std::string_view arg(argv[i]);
    if (is_flag(arg, "--help") || is_flag(arg, "-h")) {
      error = usage();
      return false;
    }
    if (is_flag(arg, "--in")) {
      if (i + 1 >= argc) {
        error = "Missing value for --in";
        return false;
      }
      opts.in_path = argv[++i];
      continue;
    }
    if (is_flag(arg, "--out")) {
      if (i + 1 >= argc) {
        error = "Missing value for --out";
        return false;
      }
      opts.out_path = std::string(argv[++i]);
      continue;
    }
    if (is_flag(arg, "--cut_size")) {
      if (!parse_int(argv, argc, i, "--cut_size", opts.catalog.cut_size, error)) return false;
      continue;
    }
    if (is_flag(arg, "--cut_limit")) {
      if (!parse_int(argv, argc, i, "--cut_limit", opts.catalog.cut_limit, error)) return false;
      continue;
    }
    if (is_flag(arg, "--fanin_limit")) {
      if (!parse_int(argv, argc, i, "--fanin_limit", opts.catalog.fanin_limit, error)) return false;
      continue;
    }
    if (is_flag(arg, "--only_inputs")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--only_inputs", value, error)) return false;
      opts.catalog.only_inputs = value;
      continue;
    }
    if (is_flag(arg, "--only_outputs")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--only_outputs", value, error)) return false;
      opts.catalog.only_outputs = value;
      continue;
    }
    if (is_flag(arg, "--exact_cost")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--exact_cost", value, error)) return false;
      opts.catalog.exact_cost = value;
      continue;
    }
    if (is_flag(arg, "--max_cost")) {
      int value = 0;
      if (!parse_int(argv, argc, i, "--max_cost", value, error)) return false;
      opts.catalog.max_cost = value;
      continue;
    }

    error = "Unknown arg: " + std::string(arg) + "\n\n" + usage();
    return false;
  }

  if (opts.in_path.empty()) {
    error = "Flag --in is required.\n\n" + usage();
    return false;
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  CliOptions opts;
  std::string error;
  if (!parse_args(argc, argv, opts, error)) {
    std::cerr << error << "\n";
    return 1;
  }

  auto ntk = thesis::read_bench(opts.in_path);
  auto groups = thesis::build_window_catalog(ntk, opts.catalog);
  auto json = thesis::window_catalog_to_json(groups);

  if (opts.out_path.has_value()) {
    std::ofstream os(*opts.out_path);
    if (!os) {
      std::cerr << "Failed to open output file: " << *opts.out_path << "\n";
      return 1;
    }
    os << json;
  } else {
    std::cout << json;
  }

  return 0;
}
