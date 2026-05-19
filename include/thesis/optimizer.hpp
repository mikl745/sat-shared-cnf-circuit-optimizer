#pragma once

#include "thesis/cli_args.hpp"

#include <mockturtle/networks/klut.hpp>

namespace thesis {

mockturtle::klut_network optimize(mockturtle::klut_network const& input, Options const& opts);

}  // namespace thesis
