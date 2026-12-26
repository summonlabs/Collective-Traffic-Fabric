// Collective Traffic Fabric - contract cases over real loopback connections.
// Copyright 2026 Summon Software Labs.
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#include "ctf/coordinator.hpp"
#include "ctf/protocol.hpp"
#include "ctf/transport.hpp"
#include "support/client_session.hpp"
#include "support/synthetic.hpp"
#include "support/test_framework.hpp"

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace {

using namespace ctf;
using ctf::test::ClientSession;

std::uint64_t now_ms() { return transport::monotonic_now_ms(); }

struct Served {
  Served() {
    CTF_CHECK_OK(server.start(now_ms()));
    CTF_CHECK_OK(client.connect("127.0.0.1", server.port(), "contract", now_ms()));
  }
  ~Served() {
    client.close();
    static_cast<void>(server.stop(now_ms()));
  }
  CoordinatorServer server;
  ClientSession client;
};

CollectiveDefinition some_definition(std::size_t members = 2) {
  std::vector<ParticipantId> participants;
  for (std::size_t index = 0; index < members; ++index) participants.push_back(mint_identity());
  return ctf::test::make_definition(mint_identity(), CollectiveClass::kAllReduce, participants);
}

}  // namespace

CTF_TEST("contract", "a_served_port_is_refused_to_a_second_coordinator") {
  Served first;
  CoordinatorConfig config;
  config.transport.port = first.server.port();
  CoordinatorServer second(config);
  const Status started = second.start(now_ms());
  if (started.is_ok()) static_cast<void>(second.stop(now_ms()));
  CTF_CHECK_CODE(started, ErrorCode::kTransportBindFailed);
}

#if defined(_WIN32)
CTF_TEST("contract", "a_session_that_ended_keeps_no_worker") {
  Served served;
  DWORD before = 0;
  CTF_CHECK(::GetProcessHandleCount(::GetCurrentProcess(), &before) != FALSE);
  for (int cycle = 0; cycle < 200; ++cycle) {
    ClientSession transient;
    CTF_CHECK_OK(transient.connect("127.0.0.1", served.server.port(), "transient", now_ms()));
    transient.close();
    while (served.server.session_count() > 1) std::this_thread::yield();
  }
  DWORD after = 0;
  CTF_CHECK(::GetProcessHandleCount(::GetCurrentProcess(), &after) != FALSE);
  CTF_CHECK_MSG(after < before + 100, std::to_string(before) + " -> " + std::to_string(after));
}
#endif

CTF_TEST("contract", "an_answer_no_frame_can_carry_is_still_an_answer") {
  Served served;
  const CollectiveDefinition definition = some_definition(145);
  protocol::RegisterAckPayload registered;
  CTF_CHECK_OK(served.client.register_collective(definition, registered));
  CollectiveInstance instance;
  instance.id = definition.id;
  instance.generation = registered.generation;
  instance.attempt = mint_identity();
  protocol::AttemptAckPayload attempt;
  CTF_CHECK_OK(served.client.begin_attempt(instance.id, instance.generation, instance.attempt, 0, attempt));
  DecisionRequest request;
  request.instance = instance;
  request.has_flow_group_plan = true;
  request.plan = ctf::test::make_full_mesh_plan(instance, definition.participants, 1);
  DecisionRecord decision;
  CTF_CHECK_CODE(served.client.plan_flow_group(request, decision), ErrorCode::kFrameLengthOutOfRange);
}

CTF_TEST("contract", "no_new_work_begins_after_a_shutdown_request") {
  Served served;
  ClientSession other;
  CTF_CHECK_OK(other.connect("127.0.0.1", served.server.port(), "other", now_ms()));
  CTF_CHECK_OK(served.client.shutdown_coordinator());
  while (!served.server.shutdown_requested()) std::this_thread::yield();
  protocol::RegisterAckPayload registered;
  CTF_CHECK_CODE(other.register_collective(some_definition(), registered), ErrorCode::kStateShuttingDown);
}

CTF_TEST("contract", "a_restarted_coordinator_was_not_asked_to_stop") {
  CoordinatorServer server;
  CTF_CHECK_OK(server.start(now_ms()));
  {
    ClientSession client;
    CTF_CHECK_OK(client.connect("127.0.0.1", server.port(), "contract", now_ms()));
    CTF_CHECK_OK(client.shutdown_coordinator());
    while (!server.shutdown_requested()) std::this_thread::yield();
    client.close();
  }
  CTF_CHECK_OK(server.stop(now_ms()));
  CTF_CHECK_OK(server.start(now_ms()));
  const bool asked = server.shutdown_requested();
  CTF_CHECK_OK(server.stop(now_ms()));
  CTF_CHECK(!asked);
}

CTF_TEST("contract", "a_registration_reports_its_own_sequence") {
  Served served;
  protocol::RegisterAckPayload first;
  protocol::RegisterAckPayload second;
  CTF_CHECK_OK(served.client.register_collective(some_definition(), first));
  CTF_CHECK_OK(served.client.register_collective(some_definition(), second));
  CTF_CHECK(first.registration_sequence < second.registration_sequence);
}

CTF_TEST("contract", "an_observation_is_not_acknowledged_as_authority") {
  Served served;
  protocol::HeartbeatPayload heartbeat;
  heartbeat.participant = mint_identity();
  heartbeat.incarnation = mint_identity();
  heartbeat.node = mint_identity();
  heartbeat.state = ParticipantState::kSuspect;
  std::vector<std::uint8_t> body;
  CTF_CHECK_OK(protocol::encode_heartbeat(heartbeat, body));
  protocol::MessageKind kind = protocol::MessageKind::kInvalid;
  std::vector<std::uint8_t> answer;
  CTF_CHECK_OK(served.client.request(protocol::MessageKind::kHeartbeat, body, kind, answer));
  protocol::HeartbeatAckPayload ack;
  CTF_CHECK_OK(protocol::decode_heartbeat_ack(answer, ack));
  CTF_CHECK_EQ(ack.state, ParticipantState::kSuspect);
  CTF_CHECK(!ack.reasons.contains("heartbeat_accepted"));
}

CTF_TEST_MAIN()
