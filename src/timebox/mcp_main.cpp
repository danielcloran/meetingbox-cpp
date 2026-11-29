#include "timebox/host.hpp"
#include "timebox/mcp.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

int main() {
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);

  int stream_port = 7391;
  if (const char *env = std::getenv("TIMEBOX_STREAM_PORT"))
    stream_port = std::atoi(env);

  TimeboxHost host;
  host.start(true, true, stream_port);
  std::cerr << "timebox_mcp: stdio JSON-RPC, " << TimeboxHost::kCapacity
            << " slots, stream port " << host.stream_port() << "\n";

  std::string line;
  while (std::getline(std::cin, line)) {
    const std::string response = handle_mcp_message(host, line);
    if (!response.empty()) {
      std::cout << response << '\n';
      std::cout.flush();
    }
  }
  host.shutdown();
  return 0;
}
