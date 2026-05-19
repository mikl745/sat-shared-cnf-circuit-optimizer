#pragma once

#include <kitty/dynamic_truth_table.hpp>
#include <mockturtle/networks/klut.hpp>

#include <vector>

namespace thesis {

std::vector<kitty::dynamic_truth_table> compute_output_truth_tables(
    mockturtle::klut_network const& ntk);

bool equivalent_sat(mockturtle::klut_network const& lhs, mockturtle::klut_network const& rhs);

}  // namespace thesis
