#pragma once

#include <mockturtle/networks/klut.hpp>

#include <string>

namespace thesis {

mockturtle::klut_network read_bench(std::string const& path);
void write_bench(mockturtle::klut_network const& ntk, std::string const& path);

}  // namespace thesis
