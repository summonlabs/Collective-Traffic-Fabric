// Collective Traffic Fabric - a running coordinator service for the contract
// suites: one session, the standard policy, a SYNTHETIC fabric and one live
// participant per node.  A case starts from it and breaks exactly one promise.
// Copyright 2026 Summon Software Labs.
#ifndef CTF_TESTS_CONTRACT_WORLD_HPP
#define CTF_TESTS_CONTRACT_WORLD_HPP

#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

#include "ctf/service.hpp"
#include "support/synthetic.hpp"
#include "support/temp_path.hpp"
#include "support/test_framework.hpp"

namespace ctf::test {

[[nodiscard]] inline ServiceConfig patient_config() {
  ServiceConfig config;
  config.participant_ttl_ms = 600000;
  return config;
}

[[nodiscard]] inline ServiceRequestContext context_of(const SessionBinding& session, std::uint64_t now) {
  ServiceRequestContext context;
  context.session = session.id;
  context.incarnation = session.incarnation;
  context.epoch = session.epoch;
  context.now_monotonic_ms = now;
  return context;
}

struct LiveWorld {
  explicit LiveWorld(const ServiceConfig& config = patient_config())
      : service(config), fabric(make_fabric(7001, 2, 2)) {
    CTF_CHECK_OK(service.start(now));
    CTF_CHECK_OK(service.open_session("contract", now, session));
    context = context_of(session, now);
    ReasonChain reasons;
    PolicyGeneration policy_generation;
    CTF_CHECK_OK(service.install_policy(context, TrafficPolicy::standard(mint_identity()), policy_generation, reasons));
    fabric.topology.captured_monotonic_ms = now;
    TopologyGeneration topology_generation;
    CTF_CHECK_OK(service.ingest_topology(context, fabric.topology, topology_generation, reasons));
    observe(now, 1000);
    for (const NodeId& node : fabric.nodes) {
      participants.push_back(mint_identity());
      incarnations.push_back(mint_identity());
      CTF_CHECK_OK(service.publish_participant(context, participants.back(), incarnations.back(), node,
                                               ParticipantState::kLive));
    }
    canonicalize_participants(participants);
  }

  void observe(std::uint64_t captured, std::uint32_t utilization_bps) {
    ReasonChain reasons;
    EvidenceGeneration generation;
    CapacityEvidence capacity = make_capacity(fabric.topology, 1, utilization_bps);
    capacity.generation = mint_identity();
    capacity.captured_monotonic_ms = captured;
    CTF_CHECK_OK(service.ingest_capacity(context, capacity, generation, reasons));
    CongestionEvidence congestion = make_congestion(fabric.topology, 2, utilization_bps);
    congestion.generation = mint_identity();
    congestion.captured_monotonic_ms = captured;
    CTF_CHECK_OK(service.ingest_congestion(context, congestion, generation, reasons));
  }

  CollectiveInstance collective(CollectiveClass collective_class = CollectiveClass::kAllReduce) {
    CollectiveInstance instance;
    instance.id = mint_identity();
    instance.attempt = mint_identity();
    RegistrationOutcome registration;
    CTF_CHECK_OK(service.register_collective(
        context, make_definition(instance.id, collective_class, participants), registration));
    instance.generation = registration.generation;
    AttemptOutcome attempt;
    CTF_CHECK_OK(service.begin_attempt(context, instance.id, instance.generation, instance.attempt, 0, attempt));
    return instance;
  }

  [[nodiscard]] DecisionRequest ask(const CollectiveInstance& instance) const {
    DecisionRequest request;
    request.instance = instance;
    request.has_flow_group_plan = true;
    request.plan = make_ring_plan(instance, participants, 1u << 10);
    return request;
  }

  DecisionRecord decide(const CollectiveInstance& instance) {
    DecisionRecord decision;
    CTF_CHECK_OK(service.plan_flow_group(context, ask(instance), decision));
    return decision;
  }

  std::uint64_t now = 1000;
  CoordinatorService service;
  RackFabric fabric;
  SessionBinding session;
  ServiceRequestContext context;
  std::vector<ParticipantId> participants;
  std::vector<BootIncarnation> incarnations;  // in the order of fabric.nodes
};

// A path of its own that is empty before and after the case.
class ScratchPath {
 public:
  explicit ScratchPath(const char* tag) : path_(unique_temp_path("ctf-contract-", tag)) { clear(); }
  ~ScratchPath() { clear(); }
  ScratchPath(const ScratchPath&) = delete;
  ScratchPath& operator=(const ScratchPath&) = delete;
  [[nodiscard]] const std::string& path() const noexcept { return path_; }

 private:
  void clear() const {
    std::error_code ignored;
    std::filesystem::remove_all(path_, ignored);
    std::filesystem::remove(path_ + ".tmp", ignored);
  }
  std::string path_;
};

}  // namespace ctf::test

#endif  // CTF_TESTS_CONTRACT_WORLD_HPP
