#include "thesis/stats.hpp"

#include <mockturtle/views/topo_view.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iomanip>
#include <ostream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <vector>

namespace thesis {
namespace {

struct BenchNodeInfo {
  std::string op;
  std::vector<std::string> fanins;
  bool counts_for_cost = false;
};

std::string trim(std::string s) {
  auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
  s.erase(s.begin(), std::find_if(s.begin(), s.end(), not_space));
  s.erase(std::find_if(s.rbegin(), s.rend(), not_space).base(), s.end());
  return s;
}

bool starts_with(std::string const& s, std::string const& prefix) {
  return s.rfind(prefix, 0) == 0;
}

BenchNodeInfo parse_rhs(std::string const& rhs) {
  BenchNodeInfo info;
  auto open = rhs.find('(');
  auto close = rhs.rfind(')');

  if (starts_with(rhs, "LUT ")) {
    info.op = "LUT";
    info.counts_for_cost = true;
    auto fanin_open = rhs.find('(', 4);
    auto fanin_close = rhs.rfind(')');
    if (fanin_open == std::string::npos || fanin_close == std::string::npos || fanin_close <= fanin_open) {
      throw std::runtime_error("Malformed LUT line in BENCH");
    }
    auto args = rhs.substr(fanin_open + 1, fanin_close - fanin_open - 1);
    size_t start = 0;
    while (start < args.size()) {
      auto comma = args.find(',', start);
      auto token = trim(args.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
      if (!token.empty()) {
        info.fanins.push_back(token);
      }
      if (comma == std::string::npos) break;
      start = comma + 1;
    }
    return info;
  }

  if (open == std::string::npos || close == std::string::npos || close <= open) {
    info.op = "ASSIGN";
    info.counts_for_cost = false;
    auto token = trim(rhs);
    if (!token.empty()) {
      info.fanins.push_back(token);
    }
    return info;
  }

  info.op = trim(rhs.substr(0, open));
  auto args = rhs.substr(open + 1, close - open - 1);
  size_t start = 0;
  while (start < args.size()) {
    auto comma = args.find(',', start);
    auto token = trim(args.substr(start, comma == std::string::npos ? std::string::npos : comma - start));
    if (!token.empty()) {
      info.fanins.push_back(token);
    }
    if (comma == std::string::npos) break;
    start = comma + 1;
  }

  info.counts_for_cost = !(info.op == "NOT" || info.op == "BUF" || info.op == "BUFF");
  return info;
}

}  // namespace

BenchFileStats analyze_bench_file(std::string const& path) {
  std::ifstream in(path);
  if (!in) {
    throw std::runtime_error("Failed to open BENCH for analysis: " + path);
  }

  std::unordered_map<std::string, BenchNodeInfo> nodes;
  std::vector<std::string> outputs;
  std::string line;

  while (std::getline(in, line)) {
    auto comment = line.find('#');
    if (comment != std::string::npos) {
      line = line.substr(0, comment);
    }
    line = trim(line);
    if (line.empty()) {
      continue;
    }
    if (starts_with(line, "INPUT(") || starts_with(line, "INPUT (")) {
      continue;
    }
    if (starts_with(line, "OUTPUT(") || starts_with(line, "OUTPUT (")) {
      auto open = line.find('(');
      auto close = line.rfind(')');
      if (open != std::string::npos && close != std::string::npos && close > open) {
        outputs.push_back(trim(line.substr(open + 1, close - open - 1)));
      }
      continue;
    }

    auto eq = line.find('=');
    if (eq == std::string::npos) {
      continue;
    }

    auto lhs = trim(line.substr(0, eq));
    auto rhs = trim(line.substr(eq + 1));
    nodes[lhs] = parse_rhs(rhs);
  }

  BenchFileStats stats;
  for (auto const& [_, node] : nodes) {
    if (node.counts_for_cost) {
      ++stats.raw_cost;
    }
  }

  std::unordered_set<std::string> live;
  std::vector<std::string> stack(outputs.begin(), outputs.end());
  while (!stack.empty()) {
    auto name = stack.back();
    stack.pop_back();
    if (!live.insert(name).second) {
      continue;
    }
    auto it = nodes.find(name);
    if (it == nodes.end()) {
      continue;
    }
    for (auto const& fanin : it->second.fanins) {
      stack.push_back(fanin);
    }
  }

  for (auto const& [name, node] : nodes) {
    if (node.counts_for_cost && live.count(name)) {
      ++stats.live_cost;
    }
  }
  stats.dangling_cost = stats.raw_cost - stats.live_cost;
  return stats;
}

CircuitStats compute_stats(mockturtle::klut_network const& ntk) {
  CircuitStats stats;
  stats.pis = ntk.num_pis();
  stats.pos = ntk.num_pos();
  stats.size = ntk.size();

  mockturtle::topo_view topo{ntk};
  std::unordered_map<mockturtle::klut_network::node, uint32_t> depth_by_node;
  depth_by_node.reserve(ntk.size());

  topo.foreach_node([&](auto node) {
    if (topo.is_constant(node) || topo.is_pi(node)) {
      depth_by_node[node] = 0;
      return;
    }

    uint32_t node_depth = 0;
    uint32_t fanin_count = 0;
    topo.foreach_fanin(node, [&](auto const& fanin) {
      ++fanin_count;
      node_depth = std::max(node_depth, depth_by_node.at(topo.get_node(fanin)) + 1);
    });
    depth_by_node[node] = node_depth;
    stats.depth = std::max(stats.depth, node_depth);
    stats.max_fanin = std::max(stats.max_fanin, fanin_count);
    if (fanin_count > 1) {
      ++stats.cost;
    }
  });

  topo.foreach_po([&](auto const& po) {
    stats.depth = std::max(stats.depth, depth_by_node.at(topo.get_node(po)));
  });

  return stats;
}

void print_bench_file_stats(std::ostream& os, std::string const& label, BenchFileStats const& stats) {
  os << label << ":\n";
  os << "  Raw cost:   " << stats.raw_cost << "\n";
  os << "  Live cost:  " << stats.live_cost << "\n";
  os << "  Dangling:   " << stats.dangling_cost << "\n";
}

void print_stats(std::ostream& os, std::string const& label, CircuitStats const& stats) {
  os << label << ":\n";
  os << "  PIs:        " << stats.pis << "\n";
  os << "  POs:        " << stats.pos << "\n";
  os << "  Cost:       " << stats.cost << "\n";
  os << "  Nodes:      " << stats.size << "\n";
  os << "  Depth:      " << stats.depth << "\n";
  os << "  Max fanin:  " << stats.max_fanin << "\n";
}

void print_delta(std::ostream& os, CircuitStats const& before, CircuitStats const& after) {
  auto print_metric = [&](char const* name, uint32_t lhs, uint32_t rhs) {
    int64_t diff = static_cast<int64_t>(rhs) - static_cast<int64_t>(lhs);
    os << "  " << std::left << std::setw(10) << name
       << " " << lhs << " -> " << rhs
       << "  (" << (diff >= 0 ? "+" : "") << diff << ")";
    if (lhs != 0) {
      double pct = 100.0 * static_cast<double>(diff) / static_cast<double>(lhs);
      os << "  [" << std::fixed << std::setprecision(1) << pct << "%]";
    }
    os << "\n";
  };

  os << "Delta:\n";
  print_metric("cost", before.cost, after.cost);
  print_metric("nodes", before.size, after.size);
  print_metric("depth", before.depth, after.depth);
}

}  // namespace thesis
