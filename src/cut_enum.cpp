#include "thesis/cut_enum.hpp"

#include <mockturtle/algorithms/cut_enumeration.hpp>

#include <algorithm>
#include <iostream>

namespace thesis {

CutsByNode enumerate_cuts(mockturtle::klut_network const& ntk, int cut_size, int cut_limit,
                          int fanin_limit) {
  mockturtle::cut_enumeration_params params;
  params.cut_size = cut_size;
  params.cut_limit = std::min(cut_limit, 25);
  params.fanin_limit = fanin_limit;

  if (cut_limit > 25) {
    std::cout << "Warning: requested --cut_limit=" << cut_limit
              << ", but current mockturtle cut_enumeration supports at most 25 in this mode. "
              << "Using 25.\n";
  }

  auto const cuts = mockturtle::cut_enumeration(ntk, params);

  CutsByNode result;
  ntk.foreach_node([&](auto node) {
    if (ntk.is_constant(node) || ntk.is_pi(node)) {
      return;
    }

    auto const index = ntk.node_to_index(node);
    std::vector<Cut> node_cuts;
    for (auto const& cut_ptr : cuts.cuts(index)) {
      Cut leaves;
      leaves.reserve(cut_ptr->size());
      for (auto const leaf_index : *cut_ptr) {
        leaves.push_back(ntk.make_signal(ntk.index_to_node(leaf_index)));
      }
      node_cuts.push_back(std::move(leaves));
    }
    result.emplace(node, std::move(node_cuts));
  });

  return result;
}

}  // namespace thesis
