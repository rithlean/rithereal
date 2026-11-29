// SPDX-License-Identifier: Apache-2.0
// rith: command-line front end. The commands live in src/cli/ (library rith_cli).
#include <iostream>
#include <string>
#include <vector>

#include "rith/cli.hpp"

int main(int argc, char** argv) {
  return rith::cli::main(std::vector<std::string>(argv + 1, argv + argc), std::cout, std::cerr);
}
