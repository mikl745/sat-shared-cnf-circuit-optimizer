#include "thesis/normalize.hpp"

#include <kitty/constructors.hpp>
#include <mockturtle/traits.hpp>
#include <mockturtle/views/topo_view.hpp>

#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace thesis {
namespace {

struct normalized_ref {
  mockturtle::klut_network::signal signal{};
  bool inverted{false};
};

template <typename NtkSrc, typename NtkDest>
void copy_signal_name_if_present(NtkSrc const& src, typename NtkSrc::signal const& source_signal,
                                 NtkDest& dest, typename NtkDest::signal const& dest_signal) {
  if constexpr (mockturtle::has_has_name_v<NtkSrc> && mockturtle::has_get_name_v<NtkSrc> &&
                mockturtle::has_set_name_v<NtkDest>) {
    if (src.has_name(source_signal)) {
      dest.set_name(dest_signal, src.get_name(source_signal));
    }
  }
}

template <typename NtkSrc, typename NtkDest>
void copy_output_name_if_present(NtkSrc const& src, uint32_t index, NtkDest& dest) {
  if constexpr (mockturtle::has_has_output_name_v<NtkSrc> &&
                mockturtle::has_get_output_name_v<NtkSrc> &&
                mockturtle::has_set_output_name_v<NtkDest>) {
    if (src.has_output_name(index)) {
      dest.set_output_name(index, src.get_output_name(index));
    }
  }
}

}  // namespace

mockturtle::klut_network remove_not_gates(mockturtle::klut_network const& ntk) {
  mockturtle::topo_view topo{ntk};
  mockturtle::klut_network normalized;
  std::unordered_set<mockturtle::klut_network::node> po_nodes;
  topo.foreach_po([&](auto const& po) { po_nodes.insert(topo.get_node(po)); });

  std::unordered_map<mockturtle::klut_network::node, normalized_ref> old_to_new;
  old_to_new.reserve(topo.size());
  old_to_new[topo.get_node(topo.get_constant(false))] = {normalized.get_constant(false), false};
  old_to_new[topo.get_node(topo.get_constant(true))] = {normalized.get_constant(true), false};

  topo.foreach_pi([&](auto const& pi) {
    auto signal = normalized.create_pi();
    old_to_new[topo.get_node(pi)] = {signal, false};
    copy_signal_name_if_present(topo, pi, normalized, signal);
  });

  topo.foreach_node([&](auto node) {
    if (topo.is_constant(node) || topo.is_pi(node)) {
      return;
    }

    auto func = topo.node_function(node);
    std::vector<mockturtle::klut_network::signal> children;
    children.reserve(topo.fanin_size(node));
    topo.foreach_fanin(node, [&](auto const& fanin, auto index) {
      auto mapped = old_to_new.at(topo.get_node(fanin));
      if (topo.is_complemented(fanin)) {
        mapped.inverted = !mapped.inverted;
      }
      if (mapped.inverted) {
        kitty::flip_inplace(func, static_cast<uint8_t>(index));
        mapped.inverted = false;
      }
      children.push_back(mapped.signal);
    });

    normalized_ref mapped{normalized.get_constant(false), false};
    if (children.empty()) {
      mapped.signal = kitty::is_const0(topo.node_function(node)) ? normalized.get_constant(false)
                                                                 : normalized.get_constant(true);
    } else if (children.size() == 1u) {
      kitty::dynamic_truth_table var_tt(1);
      kitty::create_nth_var(var_tt, 0);
      if (func == var_tt) {
        mapped.signal = children[0];
      } else if (func == ~var_tt) {
        if (po_nodes.count(node) != 0) {
          mapped.signal = normalized.create_not(children[0]);
        } else {
          mapped.signal = children[0];
          mapped.inverted = true;
        }
      } else if (kitty::is_const0(func)) {
        mapped.signal = normalized.get_constant(false);
      } else {
        mapped.signal = normalized.get_constant(true);
      }
    } else {
      mapped.signal = normalized.create_node(children, func);
    }

    old_to_new[node] = mapped;
    copy_signal_name_if_present(topo, topo.make_signal(node), normalized, mapped.signal);
  });

  uint32_t output_index = 0;
  topo.foreach_po([&](auto const& po) {
    auto mapped = old_to_new.at(topo.get_node(po));
    if (topo.is_complemented(po)) {
      mapped.inverted = !mapped.inverted;
    }
    auto output_signal = mapped.signal;
    if (mapped.inverted) {
      output_signal = normalized.create_not(output_signal);
    }
    normalized.create_po(output_signal);
    copy_output_name_if_present(topo, output_index, normalized);
    ++output_index;
  });

  return normalized;
}

mockturtle::klut_network normalize_network(mockturtle::klut_network const& ntk) {
  return remove_not_gates(ntk);
}

}  // namespace thesis
