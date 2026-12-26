// Collective Traffic Fabric - contract cases: who may change what, which
// liveness counts, and what survives a restart.
// Copyright 2026 Summon Software Labs.
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>
#include <thread>
#include <vector>

#include "contract/contract_world.hpp"
#include "ctf/history.hpp"
#include "ctf/persistence.hpp"

namespace {

using namespace ctf;
using ctf::test::LiveWorld;
using ctf::test::ScratchPath;

// The context of a session that has ended.
ServiceRequestContext ended_context(LiveWorld& world) {
  SessionBinding ended;
  CTF_CHECK_OK(world.service.open_session("ended", world.now, ended));
  CTF_CHECK_OK(world.service.close_session(ended.id, world.now));
  return ctf::test::context_of(ended, world.now);
}

}  // namespace

CTF_TEST("contract", "publishing_needs_a_session_the_coordinator_owns") {
  LiveWorld world;
  const ServiceRequestContext ended = ended_context(world);
  const ParticipantId participant = mint_identity();
  CTF_CHECK_CODE(world.service.publish_participant(ended, participant, mint_identity(), world.fabric.nodes.front(),
                                                   ParticipantState::kLive),
                 ErrorCode::kEnvelopeSessionUnknown);
  CTF_CHECK(!world.service.authority().peer_snapshot(participant).is_present());
}

CTF_TEST("contract", "a_heartbeat_never_creates_a_participant") {
  LiveWorld world;
  const ParticipantId participant = mint_identity();
  CTF_CHECK_CODE(world.service.heartbeat(world.context, participant, mint_identity()), ErrorCode::kStateNotLive);
  CTF_CHECK(!world.service.authority().peer_snapshot(participant).is_present());
}

CTF_TEST("contract", "a_heartbeat_does_not_turn_an_observation_into_authority") {
  LiveWorld world;
  const ParticipantId participant = mint_identity();
  const BootIncarnation boot = mint_identity();
  CTF_CHECK_OK(world.service.publish_participant(world.context, participant, boot, world.fabric.nodes.front(),
                                                 ParticipantState::kAdvertised));
  CTF_CHECK_CODE(world.service.heartbeat(world.context, participant, boot), ErrorCode::kStateNotLive);
  CTF_CHECK(!world.service.authority().peer_snapshot(participant).is_current(world.now));
}

CTF_TEST("contract", "a_lapsed_boot_cannot_publish_itself_again") {
  LiveWorld world;
  world.context.now_monotonic_ms = world.now + 600001;
  CTF_CHECK_CODE(world.service.publish_participant(world.context,
                                                   world.service.authority().peers_snapshot().front().participant,
                                                   world.service.authority().peers_snapshot().front().incarnation,
                                                   world.fabric.nodes.front(), ParticipantState::kLive),
                 ErrorCode::kEnvelopeIncarnationStale);
}

CTF_TEST("contract", "a_lapsed_boot_is_not_revived_by_a_heartbeat") {
  LiveWorld world;
  world.context.now_monotonic_ms = world.now + 600001;
  const PeerLiveness peer = world.service.authority().peers_snapshot().front();
  CTF_CHECK_CODE(world.service.heartbeat(world.context, peer.participant, peer.incarnation),
                 ErrorCode::kEnvelopeIncarnationStale);
}

CTF_TEST("contract", "a_refused_publication_is_reported") {
  LiveWorld world;
  const ParticipantId participant = mint_identity();
  const Status status = world.service.publish_participant(world.context, participant, mint_identity(),
                                                          world.fabric.nodes.front(), ParticipantState::kUnspecified);
  CTF_CHECK(!world.service.authority().peer_snapshot(participant).is_present());
  CTF_CHECK(!status.is_ok());
}

CTF_TEST("contract", "a_boot_that_states_no_node_keeps_its_node") {
  LiveWorld world;
  const PeerLiveness before = world.service.authority().peers_snapshot().front();
  CTF_CHECK_OK(world.service.publish_participant(world.context, before.participant, before.incarnation, NodeId{},
                                                 ParticipantState::kLive));
  CTF_CHECK_EQ(world.service.authority().peer_snapshot(before.participant).node, before.node);
}

CTF_TEST("contract", "a_registration_needs_the_boot_of_its_session") {
  LiveWorld world;
  ServiceRequestContext impostor = world.context;
  impostor.incarnation = mint_identity();
  RegistrationOutcome outcome;
  const CollectiveId id = mint_identity();
  CTF_CHECK_CODE(world.service.register_collective(
                     impostor, ctf::test::make_definition(id, CollectiveClass::kAllReduce, world.participants), outcome),
                 ErrorCode::kEnvelopeSessionMismatch);
  CTF_CHECK(!world.service.catalog().contains(id));
}

CTF_TEST("contract", "an_attempt_needs_a_current_session") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  AttemptOutcome outcome;
  CTF_CHECK_CODE(world.service.begin_attempt(ended_context(world), instance.id, instance.generation, mint_identity(),
                                             0, outcome),
                 ErrorCode::kEnvelopeSessionUnknown);
  CTF_CHECK_EQ(world.service.catalog().find(instance.id)->current_attempt, instance.attempt);
}

CTF_TEST("contract", "a_cancellation_needs_a_current_session") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  CollectiveState state = CollectiveState::kUnregistered;
  ReasonChain reasons;
  CTF_CHECK_CODE(world.service.cancel_collective(ended_context(world), instance.id, instance.generation,
                                                 instance.attempt, state, reasons),
                 ErrorCode::kEnvelopeSessionUnknown);
  CTF_CHECK_EQ(world.service.catalog().find(instance.id)->state, CollectiveState::kPlanning);
}

CTF_TEST("contract", "a_retirement_needs_a_current_session") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  CollectiveState state = CollectiveState::kUnregistered;
  ReasonChain reasons;
  CTF_CHECK_CODE(world.service.retire_collective(ended_context(world), instance.id, instance.generation,
                                                 instance.attempt, state, reasons),
                 ErrorCode::kEnvelopeSessionUnknown);
  CTF_CHECK_EQ(world.service.catalog().find(instance.id)->state, CollectiveState::kPlanning);
}

CTF_TEST("contract", "nothing_is_cancelled_after_the_last_write") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  CTF_CHECK_OK(world.service.stop(world.now));
  CollectiveState state = CollectiveState::kUnregistered;
  ReasonChain reasons;
  CTF_CHECK_CODE(world.service.cancel_collective(world.context, instance.id, instance.generation, instance.attempt,
                                                 state, reasons),
                 ErrorCode::kStateShuttingDown);
}

CTF_TEST("contract", "a_plan_needs_a_session") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  ServiceRequestContext anonymous;
  anonymous.now_monotonic_ms = world.now;
  DecisionRecord decision;
  CTF_CHECK_CODE(world.service.plan_flow_group(anonymous, world.ask(instance), decision),
                 ErrorCode::kEnvelopeSessionUnknown);
}

CTF_TEST("contract", "a_reused_generation_is_named_as_such") {
  LiveWorld world;
  CapacityEvidence capacity = world.service.authority().capacity_snapshot();
  EvidenceGeneration generation;
  ReasonChain reasons;
  CTF_CHECK_CODE(world.service.ingest_capacity(world.context, capacity, generation, reasons),
                 ErrorCode::kEnvelopeEpochStale);
  CongestionEvidence congestion = world.service.authority().congestion_snapshot();
  CTF_CHECK_CODE(world.service.ingest_congestion(world.context, congestion, generation, reasons),
                 ErrorCode::kEnvelopeEpochStale);
  TopologyEvidence topology = world.service.authority().topology_snapshot();
  CTF_CHECK_CODE(world.service.ingest_topology(world.context, topology, generation, reasons),
                 ErrorCode::kEnvelopeEpochStale);
}

CTF_TEST("contract", "a_restored_generation_cannot_be_installed_again") {
  AuthorityState authority;
  static_cast<void>(authority.begin_boot(CoordinatorEpoch{}));
  DurableAuthority durable;
  durable.policy_generation = mint_identity();
  durable.policy = TrafficPolicy::standard(durable.policy_generation);
  CTF_CHECK_OK(authority.restore_durable(durable, 1));
  CTF_CHECK_EQ(authority.install_policy(TrafficPolicy::standard(mint_identity())), InstallResult::kInstalled);
  CTF_CHECK_EQ(authority.install_policy(durable.policy), InstallResult::kRejectedOlderGeneration);
}

CTF_TEST("contract", "a_restore_advances_the_epoch") {
  AuthorityState authority;
  const CoordinatorEpoch before = authority.begin_boot(CoordinatorEpoch{});
  CTF_CHECK_OK(authority.restore_durable(DurableAuthority{}, 1));
  CTF_CHECK(!authority.epoch_is_current(before));
}

CTF_TEST("contract", "a_restore_replaces_the_state_as_a_whole") {
  AuthorityState authority;
  static_cast<void>(authority.begin_boot(CoordinatorEpoch{}));
  CTF_CHECK_EQ(authority.install_policy(TrafficPolicy::standard(mint_identity())), InstallResult::kInstalled);
  CTF_CHECK_OK(authority.restore_durable(DurableAuthority{}, 1));
  CTF_CHECK(authority.policy_generation().is_none());
}

CTF_TEST("contract", "a_topology_of_an_earlier_boot_does_not_stay_fresh") {
  DurableAuthority durable;
  durable.topology = ctf::test::make_fabric(11, 2, 2).topology;
  durable.topology_generation = durable.topology.generation;
  durable.topology.captured_monotonic_ms = 1000000000;
  AuthorityState authority;
  CTF_CHECK_OK(authority.restore_durable(durable, 1000));
  CTF_CHECK(authority.topology_snapshot().captured_monotonic_ms <= 1000);
}

CTF_TEST("contract", "an_observation_from_the_future_grows_old") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  world.observe(world.now + 1000000, 1000);
  CTF_CHECK_EQ(world.decide(instance).outcome, Outcome::kAdmitted);
  world.context.now_monotonic_ms = world.now + 10000;
  const DecisionRecord later = world.decide(instance);
  CTF_CHECK_EQ(later.outcome, Outcome::kRequiresReplan);
  CTF_CHECK_EQ(later.axis, AuthorityAxis::kCongestionEvidence);
}

CTF_TEST("contract", "a_change_made_before_persistence_was_configured_is_saved") {
  LiveWorld world;
  const ScratchPath file("early");
  const CollectiveInstance instance = world.collective();
  CTF_CHECK_OK(world.service.configure_persistence(file.path(), world.now));
  CTF_CHECK_OK(world.service.flush(world.now));
  SnapshotContents contents;
  CTF_CHECK_EQ(SnapshotStore(file.path()).load(contents), LoadDisposition::kLoaded);
  CTF_CHECK_EQ(contents.records.size(), 1u);
  CTF_CHECK_EQ(contents.records.front().definition.id, instance.id);
}

CTF_TEST("contract", "overlapping_writes_leave_the_newest_state") {
  LiveWorld world;
  const ScratchPath file("overlap");
  CTF_CHECK_OK(world.service.configure_persistence(file.path(), world.now));
  std::atomic<int> refused{0};
  std::vector<std::thread> writers;
  for (int writer = 0; writer < 6; ++writer) {
    writers.emplace_back([&world, &refused] {
      for (int round = 0; round < 25; ++round) {
        RegistrationOutcome outcome;
        const bool registered =
            world.service
                .register_collective(world.context,
                                     ctf::test::make_definition(mint_identity(), CollectiveClass::kAllReduce,
                                                                world.participants),
                                     outcome)
                .is_ok();
        if (!registered || !world.service.flush(world.now).is_ok()) ++refused;
      }
    });
  }
  for (std::thread& writer : writers) writer.join();
  CTF_CHECK_EQ(refused.load(), 0);
  SnapshotContents contents;
  CTF_CHECK_EQ(SnapshotStore(file.path()).load(contents), LoadDisposition::kLoaded);
  CTF_CHECK_EQ(contents.records.size(), 150u);
}

CTF_TEST("contract", "a_definition_no_snapshot_can_hold_is_refused") {
  LiveWorld world;
  const ScratchPath file("bound");
  CTF_CHECK_OK(world.service.configure_persistence(file.path(), world.now));
  const std::vector<ParticipantId> one(1, world.participants.front());
  RegistrationOutcome outcome;
  for (std::uint32_t index = 0; index < limits::kSnapshotCollectivesMax; ++index) {
    CTF_CHECK_OK(world.service.register_collective(
        world.context, ctf::test::make_definition(Identity(1, index), CollectiveClass::kAllReduce, one, "c"), outcome));
  }
  CTF_CHECK_CODE(world.service.register_collective(
                     world.context,
                     ctf::test::make_definition(Identity(2, 0), CollectiveClass::kAllReduce, one, "c"), outcome),
                 ErrorCode::kStateCapacityExceeded);
  CTF_CHECK_OK(world.service.flush(world.now));
}

CTF_TEST("contract", "a_snapshot_is_taken_between_changes") {
  LiveWorld world;
  // One definition in two forms.  A copy that mixes them was taken halfway.
  const CollectiveId id = mint_identity();
  const CollectiveDefinition first =
      ctf::test::make_definition(id, CollectiveClass::kAllReduce, world.participants, std::string(120, 'a'));
  const CollectiveDefinition second = ctf::test::make_definition(
      id, CollectiveClass::kAllGather, {world.participants.front()}, std::string(120, 'b'));
  std::atomic<bool> done{false};
  std::atomic<int> mixed{0};
  std::vector<std::thread> readers;
  for (int reader = 0; reader < 3; ++reader) {
    readers.emplace_back([&world, &done, &mixed, &first, &second] {
      while (!done.load()) {
        for (const CollectiveRecord& record : world.service.snapshot_contents(world.now).records) {
          const CollectiveDefinition& expected =
              record.definition.collective_class == first.collective_class ? first : second;
          if (record.definition.label != expected.label ||
              record.definition.participants != expected.participants) {
            ++mixed;
          }
        }
      }
    });
  }
  for (int round = 0; round < 100000; ++round) {
    RegistrationOutcome outcome;
    static_cast<void>(world.service.register_collective(world.context, round % 2 == 0 ? first : second, outcome));
  }
  done.store(true);
  for (std::thread& reader : readers) reader.join();
  CTF_CHECK_EQ(mixed.load(), 0);
}

CTF_TEST("contract", "a_refusal_is_counted_once") {
  LiveWorld world;
  TrafficPolicy policy = TrafficPolicy::standard(mint_identity());
  for (CollectiveClassPolicy& entry : policy.collective_policies) {
    if (entry.collective_class == CollectiveClass::kScan) entry.traffic_class = TrafficClass::kUnclassified;
  }
  ReasonChain reasons;
  PolicyGeneration generation;
  CTF_CHECK_OK(world.service.install_policy(world.context, policy, generation, reasons));
  CTF_CHECK_EQ(world.decide(world.collective(CollectiveClass::kScan)).outcome, Outcome::kUnknownSemantics);
  CTF_CHECK_EQ(world.service.counters().rejections, 1u);
}

CTF_TEST("contract", "every_answer_is_counted_as_a_decision") {
  LiveWorld world;
  CollectiveInstance instance = world.collective();
  instance.attempt = mint_identity();
  CTF_CHECK_EQ(world.decide(instance).outcome, Outcome::kRejectedStale);
  CTF_CHECK_EQ(world.service.counters().decisions, 1u);
}

CTF_TEST("contract", "a_refusal_can_be_explained_by_its_correlation") {
  LiveWorld world;
  CollectiveInstance instance = world.collective();
  instance.attempt = mint_identity();
  world.context.correlation = 77;
  CTF_CHECK_EQ(world.decide(instance).outcome, Outcome::kRejectedStale);
  DecisionRecord found;
  std::string text;
  CTF_CHECK(world.service.explain_correlation(77, found, text));
  CTF_CHECK_EQ(found.instance.attempt, instance.attempt);
}

CTF_TEST("contract", "a_decision_carries_the_sequence_it_is_retained_under") {
  LiveWorld world;
  const DecisionRecord decision = world.decide(world.collective());
  DecisionRecord retained;
  CTF_CHECK_EQ(world.service.history().get(decision.decision_sequence.value(), retained), HistoryStatus::kOk);
  CTF_CHECK_EQ(retained.flow_group, decision.flow_group);
}

CTF_TEST("contract", "attempts_that_ended_leave_room_for_new_ones") {
  LiveWorld world;
  CollectiveInstance instance = world.collective();
  for (std::uint32_t index = 0; index <= limits::kTokenBucketsMax; ++index) {
    CTF_CHECK_EQ(world.decide(instance).outcome, Outcome::kAdmitted);
    instance.attempt = mint_identity();
    AttemptOutcome attempt;
    CTF_CHECK_OK(world.service.begin_attempt(world.context, instance.id, instance.generation, instance.attempt, 0,
                                             attempt));
  }
}

CTF_TEST("contract", "a_superseded_attempt_never_returns") {
  LiveWorld world;
  const CollectiveInstance first = world.collective();
  AttemptOutcome attempt;
  CTF_CHECK_OK(world.service.begin_attempt(world.context, first.id, first.generation, mint_identity(), 0, attempt));
  CTF_CHECK_CODE(world.service.begin_attempt(world.context, first.id, first.generation, first.attempt, 0, attempt),
                 ErrorCode::kStateAttemptRegression);
  CTF_CHECK_EQ(world.decide(first).outcome, Outcome::kRejectedStale);
}

CTF_TEST("contract", "a_draining_collective_gets_no_new_authority") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  CTF_CHECK_OK(world.service.catalog().set_state(instance.id, CollectiveState::kDraining, world.now));
  const DecisionRecord decision = world.decide(instance);
  CTF_CHECK_EQ(decision.outcome, Outcome::kRejectedStale);
  CTF_CHECK_EQ(decision.axis, AuthorityAxis::kLifecycle);
  CTF_CHECK_EQ(world.service.catalog().find(instance.id)->state, CollectiveState::kDraining);
}

CTF_TEST("contract", "the_order_of_the_participants_makes_no_new_definition") {
  CollectiveCatalog catalog;
  CollectiveDefinition definition;
  definition.id = mint_identity();
  definition.collective_class = CollectiveClass::kAllReduce;
  definition.participants = {Identity(1, 1), Identity(2, 2), Identity(3, 3)};
  CTF_CHECK_EQ(catalog.register_definition(definition, 1).result, RegistrationResult::kRegistered);
  std::reverse(definition.participants.begin(), definition.participants.end());
  CTF_CHECK_EQ(catalog.register_definition(definition, 2).result, RegistrationResult::kUnchanged);
}

CTF_TEST("contract", "a_new_generation_forgets_the_declared_volume") {
  LiveWorld world;
  const CollectiveInstance instance = world.collective();
  AttemptOutcome attempt;
  CTF_CHECK_OK(world.service.begin_attempt(world.context, instance.id, instance.generation, mint_identity(), 4096,
                                           attempt));
  RegistrationOutcome outcome;
  CTF_CHECK_OK(world.service.register_collective(
      world.context, ctf::test::make_definition(instance.id, CollectiveClass::kAllGather, world.participants), outcome));
  CTF_CHECK_EQ(world.service.catalog().find(instance.id)->attempt_transfer_bytes, 0u);
}

CTF_TEST("contract", "a_page_without_a_limit_ends_with_the_catalog") {
  LiveWorld world;
  static_cast<void>(world.collective());
  static_cast<void>(world.collective());
  CTF_CHECK_EQ(world.service.catalog().ids(1, std::numeric_limits<std::size_t>::max()).size(), 1u);
}

CTF_TEST("contract", "a_retained_decision_keeps_its_correlation") {
  DecisionHistory history(4);
  for (std::uint64_t index = 1; index <= 5; ++index) {
    history.bind_correlation(100 + index, history.record(DecisionRecord{}));
  }
  DecisionRecord found;
  for (std::uint64_t index = 2; index <= 5; ++index) {
    CTF_CHECK_EQ(history.find_correlation(100 + index, found), HistoryStatus::kOk);
    CTF_CHECK_EQ(found.decision_sequence.value(), index);
  }
  CTF_CHECK_EQ(history.find_correlation(101, found), HistoryStatus::kEvicted);
}

CTF_TEST_MAIN()
