#include "thesis/window_replace.hpp"

#include <kitty/constructors.hpp>
#include <mockturtle/views/topo_view.hpp>

#include <functional>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace thesis {
namespace {

struct BoundarySignal {
  mockturtle::klut_network::node node{};
  bool inverted = false;
};

struct WindowSubcircuit {
  std::vector<BoundarySignal> inputs;
  std::vector<mockturtle::klut_network::node> gates;
  std::vector<BoundarySignal> outputs;
};

mockturtle::klut_network::signal create_explicit_not(mockturtle::klut_network& ntk,
                                                     mockturtle::klut_network::signal input) {
  kitty::dynamic_truth_table tt(1);
  kitty::create_nth_var(tt, 0);
  tt = ~tt;
  return ntk.create_node({input}, tt);
}

std::vector<mockturtle::klut_network::signal> materialize_replacement(
    mockturtle::klut_network& ntk, SmallSynthResult const& replacement,
    std::vector<mockturtle::klut_network::signal> const& cut_inputs) {
  std::unordered_map<mockturtle::klut_network::node, mockturtle::klut_network::signal> node_map;
  node_map[replacement.ntk.get_constant(false)] = ntk.get_constant(false);
  node_map[replacement.ntk.get_constant(true)] = ntk.get_constant(true);

  int pi_index = 0;
  replacement.ntk.foreach_pi([&](auto const& pi) {
    node_map[replacement.ntk.get_node(pi)] = cut_inputs.at(pi_index++);
  });

  replacement.ntk.foreach_node([&](auto node) {
    if (replacement.ntk.is_constant(node) || replacement.ntk.is_pi(node)) {
      return;
    }

    std::vector<mockturtle::klut_network::signal> children;
    children.reserve(replacement.ntk.fanin_size(node));
    replacement.ntk.foreach_fanin(node, [&](auto const& fanin) {
      auto child = node_map.at(replacement.ntk.get_node(fanin));
      if (replacement.ntk.is_complemented(fanin)) {
        child = create_explicit_not(ntk, child);
      }
      children.push_back(child);
    });

    node_map[node] = ntk.create_node(children, replacement.ntk.node_function(node));
  });

  std::vector<mockturtle::klut_network::signal> mapped_outputs;
  mapped_outputs.reserve(replacement.outputs.size());
  for (auto const& output : replacement.outputs) {
    auto mapped = node_map.at(replacement.ntk.get_node(output));
    if (replacement.ntk.is_complemented(output)) {
      mapped = create_explicit_not(ntk, mapped);
    }
    mapped_outputs.push_back(mapped);
  }
  return mapped_outputs;
}

WindowSubcircuit to_subcircuit(mockturtle::klut_network const& ntk, WindowRecord const& window) {
  WindowSubcircuit sc;
  sc.inputs.reserve(window.inputs.size());
  for (auto const& input : window.inputs) {
    sc.inputs.push_back({ntk.index_to_node(input.node_index), input.inverted});
  }
  sc.gates.reserve(window.gates.size());
  for (auto gate_index : window.gates) {
    sc.gates.push_back(ntk.index_to_node(gate_index));
  }
  sc.outputs.reserve(window.outputs.size());
  for (auto const& output : window.outputs) {
    sc.outputs.push_back({ntk.index_to_node(output.node_index), output.inverted});
  }
  return sc;
}

}  // namespace

std::optional<mockturtle::klut_network> apply_window_replacement(
    mockturtle::klut_network const& ntk, WindowRecord const& window,
    SmallSynthResult const& replacement) {
  auto subcircuit = to_subcircuit(ntk, window);
  if (subcircuit.outputs.size() != replacement.outputs.size()) {
    return std::nullopt;
  }

  mockturtle::topo_view topo{ntk};
  mockturtle::klut_network rebuilt;

  std::unordered_map<mockturtle::klut_network::node, mockturtle::klut_network::signal> old_to_new;
  old_to_new.reserve(topo.size());
  old_to_new[topo.get_node(topo.get_constant(false))] = rebuilt.get_constant(false);
  old_to_new[topo.get_node(topo.get_constant(true))] = rebuilt.get_constant(true);

  topo.foreach_pi([&](auto const& pi) {
    auto mapped = rebuilt.create_pi();
    old_to_new[topo.get_node(pi)] = mapped;
  });

  std::unordered_set<mockturtle::klut_network::node> boundary_outputs;
  boundary_outputs.reserve(subcircuit.outputs.size());
  for (auto const& output : subcircuit.outputs) {
    boundary_outputs.insert(output.node);
  }
  std::unordered_set<mockturtle::klut_network::node> subcircuit_nodes(subcircuit.gates.begin(),
                                                                      subcircuit.gates.end());

  bool replacement_inserted = false;
  std::function<std::optional<mockturtle::klut_network::signal>(mockturtle::klut_network::signal const&)>
      map_signal;
  std::function<std::optional<mockturtle::klut_network::signal>(mockturtle::klut_network::node const&)>
      map_node;

  auto try_insert_replacement = [&]() -> bool {
    if (replacement_inserted) {
      return true;
    }

    std::vector<mockturtle::klut_network::signal> cut_inputs;
    cut_inputs.reserve(subcircuit.inputs.size());
    for (auto const& input : subcircuit.inputs) {
      auto mapped = map_node(input.node);
      if (!mapped.has_value()) {
        return false;
      }
      auto cut_input = *mapped;
      if (input.inverted) {
        cut_input = create_explicit_not(rebuilt, cut_input);
      }
      cut_inputs.push_back(cut_input);
    }

    auto mapped_outputs = materialize_replacement(rebuilt, replacement, cut_inputs);
    if (mapped_outputs.size() != subcircuit.outputs.size()) {
      return false;
    }

    for (size_t i = 0; i < subcircuit.outputs.size(); ++i) {
      auto signal = mapped_outputs[i];
      if (subcircuit.outputs[i].inverted) {
        signal = create_explicit_not(rebuilt, signal);
      }
      old_to_new[subcircuit.outputs[i].node] = signal;
    }
    replacement_inserted = true;
    return true;
  };

  map_node = [&](auto const& node) -> std::optional<mockturtle::klut_network::signal> {
    auto it = old_to_new.find(node);
    if (it != old_to_new.end()) {
      return it->second;
    }
    if (boundary_outputs.count(node) != 0) {
      if (!try_insert_replacement()) {
        return std::nullopt;
      }
      auto replaced = old_to_new.find(node);
      if (replaced == old_to_new.end()) {
        return std::nullopt;
      }
      return replaced->second;
    }
    if (subcircuit_nodes.count(node) != 0) {
      return std::nullopt;
    }

    std::vector<mockturtle::klut_network::signal> children;
    children.reserve(topo.fanin_size(node));
    topo.foreach_fanin(node, [&](auto const& fanin) {
      auto mapped = map_signal(fanin);
      if (!mapped.has_value()) {
        children.clear();
        return;
      }
      children.push_back(*mapped);
    });
    if (children.size() != topo.fanin_size(node)) {
      return std::nullopt;
    }

    auto created = rebuilt.create_node(children, topo.node_function(node));
    old_to_new[node] = created;
    return created;
  };

  map_signal = [&](auto const& signal) -> std::optional<mockturtle::klut_network::signal> {
    auto mapped = map_node(topo.get_node(signal));
    if (!mapped.has_value()) {
      return std::nullopt;
    }
    auto result = *mapped;
    if (topo.is_complemented(signal)) {
      result = create_explicit_not(rebuilt, result);
    }
    return result;
  };

  try {
    topo.foreach_po([&](auto const& po) {
      auto mapped = map_signal(po);
      if (!mapped.has_value()) {
        throw std::runtime_error("window replacement output mapping failed");
      }
      rebuilt.create_po(*mapped);
    });
  } catch (...) {
    return std::nullopt;
  }

  return rebuilt;
}

}  // namespace thesis
