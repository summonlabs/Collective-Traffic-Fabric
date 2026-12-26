// Collective Traffic Fabric - contract cases: a snapshot that cannot be read is
// not a snapshot that is not there.
// Copyright 2026 Summon Software Labs.
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "contract/contract_world.hpp"
#include "ctf/coordinator.hpp"
#include "ctf/persistence.hpp"
#include "ctf/transport.hpp"

namespace {

using namespace ctf;
using ctf::test::ScratchPath;

std::string bytes_of(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  std::ostringstream buffer;
  buffer << in.rdbuf();
  return buffer.str();
}

CoordinatorConfig config_for(const std::string& path) {
  CoordinatorConfig config;
  config.snapshot_path = path;
  return config;
}

}  // namespace

CTF_TEST("contract", "a_snapshot_that_cannot_be_opened_is_not_missing") {
  const ScratchPath file("unreadable");
  std::filesystem::create_directory(file.path());  // exists, and cannot be read as a file
  SnapshotStore store(file.path());
  SnapshotContents contents;
  std::string diagnostic;
  CTF_CHECK_EQ(store.load(contents, &diagnostic), LoadDisposition::kRejectedIo);
  CTF_CHECK(store.exists());
}

CTF_TEST("contract", "a_coordinator_does_not_start_over_a_snapshot_it_cannot_read") {
  const ScratchPath file("held");
  std::filesystem::create_directory(file.path());
  CoordinatorServer server(config_for(file.path()));
  const Status started = server.start(transport::monotonic_now_ms());
  if (started.is_ok()) static_cast<void>(server.stop(transport::monotonic_now_ms()));
  CTF_CHECK_CODE(started, ErrorCode::kPersistenceReadFailed);
}

CTF_TEST("contract", "a_snapshot_of_a_newer_version_stays_as_it_is") {
  const ScratchPath file("newer");
  CTF_CHECK_OK(SnapshotStore(file.path()).save(SnapshotContents{}, 1));
  std::string bytes = bytes_of(file.path());
  bytes[4] = 2;  // the format version of the envelope
  {
    std::ofstream out(file.path(), std::ios::binary | std::ios::trunc);
    out << bytes;
  }
  CoordinatorServer server(config_for(file.path()));
  const Status started = server.start(transport::monotonic_now_ms());
  if (started.is_ok()) {
    // What a coordinator that started anyway does at its first change.
    SessionBinding session;
    const std::uint64_t now = transport::monotonic_now_ms();
    static_cast<void>(server.service().open_session("first", now, session));
    RegistrationOutcome outcome;
    static_cast<void>(server.service().register_collective(
        ctf::test::context_of(session, now),
        ctf::test::make_definition(mint_identity(), CollectiveClass::kAllReduce, {mint_identity()}), outcome));
    static_cast<void>(server.stop(now));
  }
  CTF_CHECK(bytes_of(file.path()) == bytes);
  CTF_CHECK_CODE(started, ErrorCode::kPersistenceVersionUnsupported);
}

CTF_TEST_MAIN()
