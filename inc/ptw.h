/*
 *    Copyright 2023 The ChampSim Contributors
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 * http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#ifndef PTW_H
#define PTW_H

#include <array>
#include <cstdint>
#include <deque>
#include <limits>
#include <optional>
#include <string>
#include <unordered_map>

#include "address.h"
#include "bandwidth.h"
#include "channel.h"
#include "operable.h"
#include "ptw_builder.h"
#include "util/lru_table.h"
#include "waitable.h"

// ═══════════════════════════════════════════════════════════════════
//  Sri: Global TLB stats registry.
//  The DTLB and STLB CACHE modules will write their hit/miss counts
//  to these globals at end-of-phase, and the PTW reads them in
//  print_stats() to compute the weighted average translation latency.
// ═══════════════════════════════════════════════════════════════════
namespace sri_tlb_stats {
  extern uint64_t dtlb_hits;
  extern uint64_t dtlb_misses;
  extern uint64_t stlb_hits;
  extern uint64_t stlb_misses;
}

class VirtualMemory;
class PageTableWalker : public champsim::operable
{
  struct pscl_entry {
    champsim::address vaddr;
    champsim::address ptw_addr;
    std::size_t level;
  };

  struct pscl_indexer {
    champsim::data::bits shamt;
    auto operator()(const pscl_entry& entry) const { return entry.vaddr.slice_upper(shamt); }
  };

  using pscl_type = champsim::lru_table<pscl_entry, pscl_indexer, pscl_indexer>;
  using channel_type = champsim::channel;
  using request_type = typename channel_type::request_type;
  using response_type = typename channel_type::response_type;

  struct mshr_type {
    champsim::address address{};
    champsim::address v_address{};
    champsim::waitable<champsim::address> data{};

    std::vector<uint64_t> instr_depend_on_me{};
    std::vector<std::deque<response_type>*> to_return{};

    uint32_t pf_metadata = 0;
    uint32_t cpu = std::numeric_limits<uint32_t>::max();
    uint8_t asid[2] = {std::numeric_limits<uint8_t>::max(), std::numeric_limits<uint8_t>::max()};

    std::size_t translation_level = 0;

    uint64_t sent_cycle = 0;

    mshr_type(const request_type& req, std::size_t level);
  };

  std::deque<mshr_type> MSHR;
  std::deque<mshr_type> finished;
  std::deque<mshr_type> completed;

  std::unordered_map<uint64_t, uint64_t> walk_start_times;

  std::vector<channel_type*> upper_levels;
  channel_type* lower_level;

  std::optional<mshr_type> handle_read(const request_type& pkt, channel_type* ul);
  std::optional<mshr_type> handle_fill(const mshr_type& fill_mshr);
  std::optional<mshr_type> step_translation(const mshr_type& source);

  void finish_packet(const response_type& packet);

public:
  const std::string NAME;
  const uint32_t MSHR_SIZE;
  champsim::bandwidth::maximum_type MAX_READ, MAX_FILL;
  const champsim::chrono::clock::duration HIT_LATENCY;

  std::vector<pscl_type> pscl;
  VirtualMemory* vmem;

  const champsim::address CR3_addr;

  // ─────────────────────────────────────────────────────────────────
  //  MODE SWITCH (Sri) — FINAL MODEL
  //
  //  BASELINE : walk proceeds through PSCL + cache hierarchy
  //  PIM      : every STLB miss → flat PIM_LATENCY (no PSCL/caches)
  //
  //  WEIGHTED-AVERAGE TRANSLATION LATENCY (computed in print_stats):
  //    avg = (DTLB_hits   × DTLB_LATENCY
  //         + STLB_hits   × (DTLB_LATENCY + STLB_LATENCY)
  //         + STLB_misses × (DTLB_LATENCY + STLB_LATENCY + PIM_LATENCY))
  //         / DTLB_total_accesses
  // ─────────────────────────────────────────────────────────────────
  enum class ptw_mode { BASELINE, PIM };
  static constexpr ptw_mode MODE         = ptw_mode::PIM;
  static constexpr uint64_t PIM_LATENCY  = 120;
  static constexpr uint64_t DTLB_LATENCY = 1;
  static constexpr uint64_t STLB_LATENCY = 8;

  // ── Walk latency stats ──
  uint64_t total_walks         = 0;
  uint64_t total_walk_latency  = 0;

  // ── PSCL Hit/Miss Counters ──
  uint64_t pscl_hit_count[4]   = {0, 0, 0, 0};
  uint64_t pscl_miss_count[4]  = {0, 0, 0, 0};

  // ── Per-level fetch latency (PimR, baseline only) ──
  uint64_t pimr_fetch_count    = 0;
  uint64_t pimr_total_latency  = 0;

  // ── PIM-mode counters ──
  uint64_t pim_invocations     = 0;

  explicit PageTableWalker(champsim::ptw_builder builder);

  long operate() final;

  void begin_phase() final;
  void print_deadlock() final;

  void print_stats();
  void end_phase(unsigned cpu) final;
};

#endif