// Collective Traffic Fabric - contract cases for ctfctl: its exit code reports
// the outcome, and what a coordinator it serves acknowledged is durable.
// Copyright 2026 Summon Software Labs.
#include <cstdint>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

#include "contract/contract_world.hpp"
#include "ctf/coordinator.hpp"
#include "ctf/persistence.hpp"
#include "ctf/protocol.hpp"
#include "ctf/transport.hpp"
#include "support/client_session.hpp"
#include "support/process_helper.hpp"
#include "support/run_program.hpp"

#if defined(CTF_TEST_TOOL_PATH)

namespace {

using namespace ctf;
using ctf::test::ClientSession;
using ctf::test::ScratchPath;

std::uint64_t now_ms() { return transport::monotonic_now_ms(); }

struct ToolRun {
  int exit_code = -1;
  std::string output;
  std::string errors;
};

ToolRun tool(const std::vector<std::string>& arguments) {
  ToolRun run;
  CTF_CHECK(ctf::test::run_program(CTF_TEST_TOOL_PATH, arguments, run.exit_code, run.output, run.errors));
  return run;
}

// The rest of the line that starts with the stated word.
std::string field(const std::string& text, const std::string& name) {
  const std::size_t start = text.find(name + " ");
  if (start == std::string::npos) return std::string();
  const std::size_t from = start + name.size() + 1;
  return text.substr(from, text.find('\n', from) - from);
}

void connect_when_served(ClientSession& client, std::uint16_t port) {
  while (!client.connect("127.0.0.1", port, "contract", now_ms()).is_ok()) std::this_thread::yield();
}

struct Registered {
  explicit Registered(CoordinatorServer& server) : port(std::to_string(server.port())) {
    ClientSession client;
    CTF_CHECK_OK(client.connect("127.0.0.1", server.port(), "contract", now_ms()));
    protocol::RegisterAckPayload ack;
    definition = ctf::test::make_definition(mint_identity(), CollectiveClass::kAllReduce,
                                            {mint_identity(), mint_identity()});
    CTF_CHECK_OK(client.register_collective(definition, ack));
    definition.generation = ack.generation;
    protocol::AttemptAckPayload attempt;
    CTF_CHECK_OK(client.begin_attempt(definition.id, definition.generation, mint_identity(), 0, attempt));
    client.close();
  }
  std::string port;
  CollectiveDefinition definition;
};

}  // namespace

CTF_TEST("contract", "a_refused_attempt_is_not_reported_as_accepted") {
  CoordinatorServer server;
  CTF_CHECK_OK(server.start(now_ms()));
  const Registered world(server);
  const ToolRun run = tool({"begin-attempt", "--port", world.port, "--collective", world.definition.id.to_string(),
                            "--generation", mint_identity().to_string()});
  CTF_CHECK_OK(server.stop(now_ms()));
  CTF_CHECK_MSG(run.output.find("attempt_generation_stale") != std::string::npos, run.output);
  CTF_CHECK_EQ(run.exit_code, 1);
}

CTF_TEST("contract", "a_correlation_names_one_request_only") {
  CoordinatorServer server;
  CTF_CHECK_OK(server.start(now_ms()));
  const Registered world(server);
  const std::vector<std::string> plan = {"plan", "--port", world.port, "--collective",
                                         world.definition.id.to_string(), "--generation",
                                         world.definition.generation.to_string(), "--attempt",
                                         mint_identity().to_string(), "--pattern", "chain", "--participant",
                                         world.definition.participants[0].to_string(), "--participant",
                                         world.definition.participants[1].to_string()};
  const std::string first = field(tool(plan).output, "correlation");
  const std::string second = field(tool(plan).output, "correlation");
  CTF_CHECK_OK(server.stop(now_ms()));
  CTF_CHECK(!first.empty() && !second.empty());
  CTF_CHECK_MSG(first != second, first);
}

CTF_TEST("contract", "an_acknowledged_registration_survives_a_crash") {
  const ScratchPath file("crash");
  std::uint16_t port = 0;
  CTF_CHECK_OK(transport::reserve_ephemeral_port(port));
  ctf::test::ChildProcess coordinator;
  CTF_CHECK_OK(ctf::test::spawn_process(
      {CTF_TEST_TOOL_PATH, "serve", "--port", std::to_string(port), "--snapshot", file.path()}, true, coordinator));
  ClientSession client;
  connect_when_served(client, port);
  const CollectiveDefinition definition =
      ctf::test::make_definition(mint_identity(), CollectiveClass::kAllReduce, {mint_identity()});
  protocol::RegisterAckPayload ack;
  const Status registered = client.register_collective(definition, ack);
  CTF_CHECK_OK(ctf::test::kill_process(coordinator));
  int exit_code = 0;
  CTF_CHECK_OK(ctf::test::wait_process(coordinator, exit_code));
  CTF_CHECK_OK(registered);
  SnapshotContents contents;
  CTF_CHECK_EQ(SnapshotStore(file.path()).load(contents), LoadDisposition::kLoaded);
  CTF_CHECK_EQ(contents.records.size(), 1u);
  CTF_CHECK_EQ(contents.records.front().definition.id, definition.id);
}

CTF_TEST("contract", "a_rejected_snapshot_is_reported_to_the_operator") {
  const ScratchPath file("damaged");
  {
    std::ofstream out(file.path(), std::ios::binary);
    out << std::string(200, 'x');
  }
  std::uint16_t port = 0;
  CTF_CHECK_OK(transport::reserve_ephemeral_port(port));
  ToolRun run;
  std::thread serving([&run, &file, port] {
    static_cast<void>(ctf::test::run_program(CTF_TEST_TOOL_PATH,
                                             {"serve", "--port", std::to_string(port), "--snapshot", file.path()},
                                             run.exit_code, run.output, run.errors));
  });
  ClientSession client;
  connect_when_served(client, port);
  const Status asked = client.shutdown_coordinator();
  serving.join();
  CTF_CHECK_OK(asked);
  CTF_CHECK_EQ(run.exit_code, 0);
  CTF_CHECK_MSG(run.errors.find("rejected_corrupt") != std::string::npos, run.errors);
}

#else

CTF_TEST("contract", "the_tool_is_not_part_of_this_build") {}

#endif

CTF_TEST_MAIN()
