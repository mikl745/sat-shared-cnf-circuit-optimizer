#pragma once

#include <mockturtle/networks/klut.hpp>

#include <optional>
#include <string>
#include <vector>

namespace thesis {

struct WindowBoundarySignal {
  uint32_t node_index = 0;
  bool inverted = false;
};

struct WindowRecord {
  std::vector<WindowBoundarySignal> inputs;
  std::vector<uint32_t> gates;
  std::vector<WindowBoundarySignal> outputs;
  int cost = 0;
  std::vector<std::string> output_patterns;
};

struct WindowGroup {
  int num_inputs = 0;
  int num_outputs = 0;
  std::vector<WindowRecord> windows;
};

struct WindowCatalogOptions {
  int cut_size = 6;
  int cut_limit = 25;
  int fanin_limit = 10000;
  std::optional<int> only_inputs;
  std::optional<int> only_outputs;
  std::optional<int> exact_cost;
  std::optional<int> max_cost;
};

mockturtle::klut_network prepare_window_catalog_network(mockturtle::klut_network const& input);

std::vector<WindowGroup> build_window_catalog_prepared(
    mockturtle::klut_network const& prepared, WindowCatalogOptions const& opts = {});

std::vector<WindowGroup> build_window_catalog(mockturtle::klut_network const& input,
                                             WindowCatalogOptions const& opts = {});

std::string window_catalog_to_json(std::vector<WindowGroup> const& groups);

}  // namespace thesis
