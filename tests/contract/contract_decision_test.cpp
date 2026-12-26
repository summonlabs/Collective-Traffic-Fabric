// Collective Traffic Fabric - contract cases: what a decision is based on, what
// it is bound to, and how much traffic it releases.
// Copyright 2026 Summon Software Labs.
#include <algorithm>
#include <cstdint>
#include <memory>
#include <vector>

#include "ctf/admission.hpp"
#include "ctf/engine.hpp"
#include "ctf/flow_group.hpp"
#include "ctf/traffic.hpp"
#include "support/synthetic.hpp"
#include "support/test_framework.hpp"

namespace {

using namespace ctf;
using ctf::test::SyntheticWorld;

struct Question {
  explicit Question(SyntheticWorld& world, CollectiveClass collective_class = CollectiveClass::kAllReduce)
      : definition(ctf::test::make_definition(mint_identity(), collective_class, world.participants)) {
    definition.generation = mint_identity();
    CollectiveInstance instance;
    instance.id = definition.id;
    instance.generation = definition.generation;
    instance.attempt = mint_identity();
    request = ctf::test::make_request(instance, world.snapshot,
                                      ctf::test::make_ring_plan(instance, definition.participants, 1u << 20));
  }
  CollectiveDefinition definition;
  DecisionRequest request;
};

// A decision that releases the stated volume at the stated pace.
DecisionRecord paced(std::uint64_t bytes, std::uint64_t rate, std::uint64_t burst) {
  DecisionRecord decision;
  decision.instance.id = mint_identity();
  decision.outcome = Outcome::kAdmitted;
  decision.flow_group = mint_identity();
  decision.flow_group_constructed = true;
  decision.group.total_logical_bytes = bytes;
  decision.pacing.mode = PacingMode::kTokenBucket;
  decision.pacing.admitted_bandwidth_bps = rate;
  decision.pacing.burst_bytes = burst;
  return decision;
}

}  // namespace

CTF_TEST("contract", "a_fabric_without_free_capacity_admits_nothing") {
  SyntheticWorld world(301);
  for (LinkCapacity& entry : world.capacity.links) entry.available_bps = 0;
  world.rebuild();
  const Question question(world);
  const DecisionRecord decision = evaluate(world.snapshot, question.request, question.definition);
  CTF_CHECK_EQ(decision.outcome, Outcome::kRejectedCapacity);
  CTF_CHECK_EQ(decision.axis, AuthorityAxis::kCapacityEvidence);
}

CTF_TEST("contract", "capacities_add_up_without_wrapping") {
  SyntheticWorld world(303);
  for (LinkCapacity& entry : world.capacity.links) entry.available_bps = entry.provisioned_bps = 1ull << 63;
  world.rebuild();
  const Question question(world);
  const PacingComputation pacing = compute_pacing(
      world.snapshot, question.definition, *world.policy.find_class(TrafficClass::kBulkData),
      *world.policy.find_collective(CollectiveClass::kAllReduce), PacingMode::kTokenBucket);
  CTF_CHECK(pacing.available_bps >= (1ull << 63));
}

CTF_TEST("contract", "a_stale_topology_is_reported_before_a_stale_observation") {
  SyntheticWorld world(305);
  Question question(world);
  question.request.observed_topology_generation = mint_identity();
  question.request.observed_capacity_generation = mint_identity();
  const DecisionRecord decision = evaluate(world.snapshot, question.request, question.definition);
  CTF_CHECK_EQ(decision.outcome, Outcome::kRejectedStale);
  CTF_CHECK_EQ(decision.axis, AuthorityAxis::kTopologyGeneration);
}

CTF_TEST("contract", "an_observation_that_was_not_used_is_not_bound") {
  SyntheticWorld world(307);
  world.congestion.captured_monotonic_ms = 10000;
  world.rebuild(10000);  // the capacity observation is now older than its bound
  const Question question(world);
  const DecisionRecord decision = evaluate(world.snapshot, question.request, question.definition);
  CTF_CHECK_EQ(decision.outcome, Outcome::kAdmitted);
  CTF_CHECK(!decision.capacity_evidence_used);
  CTF_CHECK(decision.capacity_generation.is_none());
  CTF_CHECK_EQ(decision.congestion_generation, world.congestion.generation);
}

CTF_TEST("contract", "an_unknown_class_reports_unknown_semantics") {
  SyntheticWorld world(309);
  for (const CollectiveClass unknown : {CollectiveClass::kUnknown, CollectiveClass::kUnknownVendor}) {
    const Question question(world, unknown);
    const DecisionRecord decision = evaluate(world.snapshot, question.request, question.definition);
    CTF_CHECK_EQ(decision.outcome, Outcome::kUnknownSemantics);
    CTF_CHECK_EQ(decision.axis, AuthorityAxis::kSemantics);
  }
}

CTF_TEST("contract", "a_volume_that_cannot_be_counted_is_refused") {
  SyntheticWorld world(311);
  Question question(world);
  for (FlowEdge& edge : question.request.plan.edges) edge.logical_bytes = 1ull << 63;
  FlowGroup group;
  CTF_CHECK(!construct_flow_group(question.request.plan, question.definition.participants, group).is_ok());
}

CTF_TEST("contract", "equal_plans_have_the_same_identity") {
  SyntheticWorld world(313);
  const Question question(world);
  FlowGroupPlan again = question.request.plan;
  again.instance.attempt_sequence = Sequence(9);
  CTF_CHECK(again == question.request.plan);
  CTF_CHECK_EQ(canonical_flow_group_id(again), canonical_flow_group_id(question.request.plan));
}

CTF_TEST("contract", "a_policy_that_states_no_age_uses_the_age_of_the_coordinator") {
  SyntheticWorld world(315);
  for (CollectiveClassPolicy& entry : world.policy.collective_policies) entry.freshness_requirement_ms = 0;
  world.rebuild(500);
  const Question question(world);
  CTF_CHECK_EQ(evaluate(world.snapshot, question.request, question.definition).outcome, Outcome::kAdmitted);
}

CTF_TEST("contract", "a_policy_states_each_collective_class_once") {
  TrafficPolicy policy = TrafficPolicy::standard(mint_identity());
  CollectiveClassPolicy second = *policy.find_collective(CollectiveClass::kAllReduce);
  second.traffic_class = TrafficClass::kIsolated;
  policy.collective_policies.pop_back();
  policy.collective_policies.push_back(second);
  CTF_CHECK_CODE(policy.validate(), ErrorCode::kDecodeDuplicateEntry);
}

CTF_TEST("contract", "a_huge_volume_waits_for_a_long_time") {
  TokenBucketState state;
  state.rate_bps = 1000;
  state.initialized = true;
  CTF_CHECK_EQ(TokenBucket::delay_until_available_ms(state, 1ull << 60), 1ull << 60);
}

CTF_TEST("contract", "a_slow_rate_holds_however_often_it_is_asked") {
  TokenBucketState state;
  CTF_CHECK_OK(TokenBucket::try_consume(state, 1000, 1000, 500, 1000));
  for (std::uint64_t now = 1001; now <= 2000; ++now) CTF_CHECK_OK(TokenBucket::refill(state, now, 500, 1000));
  CTF_CHECK_EQ(state.tokens, 500u);
}

CTF_TEST("contract", "an_inspection_agrees_with_the_admission") {
  AdmissionController admission;
  const DecisionRecord large = paced(1000, 1000, 10);
  CTF_CHECK_EQ(admission.admit(large, 1000).outcome, AdmissionOutcome::kGranted);
  CTF_CHECK_EQ(admission.peek(large, 2000).outcome, AdmissionOutcome::kGranted);
  CTF_CHECK_EQ(admission.admit(large, 2000).outcome, AdmissionOutcome::kGranted);
}

CTF_TEST("contract", "an_inspection_reports_a_rate_of_zero") {
  AdmissionController admission;
  const DecisionRecord stopped = paced(1000, 0, 0);
  CTF_CHECK_EQ(admission.admit(stopped, 1000).outcome, AdmissionOutcome::kRateLimited);
  CTF_CHECK_EQ(admission.peek(stopped, 1000).outcome, AdmissionOutcome::kRateLimited);
}

CTF_TEST_MAIN()
