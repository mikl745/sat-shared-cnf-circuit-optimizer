#pragma once

#include <mockturtle/networks/klut.hpp>

#include <unordered_map>
#include <vector>

namespace thesis {

using Cut = std::vector<mockturtle::klut_network::signal>;
using CutsByNode = std::unordered_map<mockturtle::klut_network::node, std::vector<Cut>>;

CutsByNode enumerate_cuts(mockturtle::klut_network const& ntk, int cut_size, int cut_limit,
                          int fanin_limit);

}  // namespace thesis
