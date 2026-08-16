/*
 * Copyright 2023 The ChampSim Contributors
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

#include "ptw.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <fmt/chrono.h>
#include <fmt/core.h>

#include "champsim.h"
#include "deadlock.h"
#include "instruction.h"
#include "ptw_builder.h"
#include "util/bits.h"
#include "util/span.h"
#include "vmem.h"

// ═══════════════════════════════════════════════════════════════════
//  Sri: Definitions of the global TLB stats registry.
//  These are written by the DTLB / STLB cache modules at end_phase
//  (you must add a small hook to cache.cc — see notes below).
// ═══════════════════════════════════════════════════════════════════
namespace sri_tlb_stats {
  uint64_t dtlb_hits   = 0;
  uint64_t dtlb_misses = 0;
  uint64_t stlb_hits   = 0;
  uint64_t stlb_misses = 0;
}

PageTableWalker::PageTableWalker(champsim::ptw_builder b)
    : champsim::operable(b.m_clock_period), upper_levels(b.m_uls), lower_level(b.m_ll), NAME(b.m_name),
      MSHR_SIZE(b.m_mshr_size.value_or(std::lround(b.m_mshr_factor * std::floor(std::size(upper_levels))))),
      MAX_READ(b.m_max_tag_check.value_or(champsim::bandwidth::maximum_type{b.scaled_by_ul_size(b.m_bandwidth_factor)})),
      MAX_FILL(b.m_max_fill.value_or(champsim::bandwidth::maximum_type{b.scaled_by_ul_size(b.m_bandwidth_factor)})),
      HIT_LATENCY(b.m_clock_period * b.m_latency), vmem(b.m_vmem), CR3_addr(b.m_vmem->get_pte_pa(b.m_cpu, champsim::page_number{}, b.m_vmem->pt_levels).first)
{
  std::vector<decltype(b.m_pscl)::value_type> local_pscl_dims{};
  std::remove_copy_if(std::begin(b.m_pscl), std::end(b.m_pscl), std::back_inserter(local_pscl_dims), [](auto x) { return std::get<0>(x) == 0; });
  std::sort(std::begin(local_pscl_dims), std::end(local_pscl_dims), std::greater{});

  for (auto [level, sets, ways] : local_pscl_dims) {
    pscl.emplace_back(sets, ways, pscl_indexer{b.m_vmem->shamt(level)}, pscl_indexer{b.m_vmem->shamt(level)});
  }
}

PageTableWalker::mshr_type::mshr_type(const request_type& req, std::size_t level)
    : address(req.address), v_address(req.v_address), instr_depend_on_me(req.instr_depend_on_me), pf_metadata(req.pf_metadata), cpu(req.cpu),
      translation_level(level)
{
  asid[0] = req.asid[0];
  asid[1] = req.asid[1];
}

auto PageTableWalker::handle_read(const request_type& handle_pkt, channel_type* ul) -> std::optional<mshr_type>
{
  // ═══════════════════════════════════════════════════════════════════
  //  PIM MODE: STLB miss → flat PIM_LATENCY cycles, no PSCL, no caches
  // ═══════════════════════════════════════════════════════════════════
  if constexpr (MODE == ptw_mode::PIM) {

    mshr_type fwd_mshr{handle_pkt, 0};
    fwd_mshr.v_address = handle_pkt.address;
    if (handle_pkt.response_requested) {
      fwd_mshr.to_return = {&ul->returned};
    }

    uint64_t vkey = handle_pkt.v_address.to<uint64_t>();
    if (walk_start_times.find(vkey) == walk_start_times.end())
      walk_start_times[vkey] = current_time.time_since_epoch() / clock_period;

    auto [ppage, penalty] = vmem->va_to_pa(
        handle_pkt.cpu,
        champsim::page_number{handle_pkt.v_address});

    fwd_mshr.translation_level = 0;
    fwd_mshr.data = champsim::waitable<champsim::address>{
        champsim::address{ppage},
        current_time + clock_period * (warmup ? 0 : PIM_LATENCY)};

    completed.push_back(fwd_mshr);
    pim_invocations++;

    if constexpr (champsim::debug_print) {
      fmt::print("[{}] PIM walk v_address: {} ppage: {} cycle: {} latency: {}\n",
                 NAME, handle_pkt.v_address, ppage,
                 current_time.time_since_epoch() / clock_period, PIM_LATENCY);
    }

    mshr_type dummy = fwd_mshr;
    dummy.translation_level = 999;
    return dummy;
  }

  // ═══════════════════════════════════════════════════════════════════
  //  BASELINE MODE: normal PSCL + cache-hierarchy walk
  // ═══════════════════════════════════════════════════════════════════
  pscl_entry walk_init = {handle_pkt.v_address, CR3_addr, std::size(pscl)};
  std::vector<std::optional<pscl_entry>> pscl_hits;
  std::transform(std::begin(pscl), std::end(pscl), std::back_inserter(pscl_hits),
                 [walk_init](auto& x) { return x.check_hit(walk_init); });
  walk_init = std::accumulate(std::begin(pscl_hits), std::end(pscl_hits),
                              std::optional<pscl_entry>(walk_init),
                              [](auto x, auto& y) { return y.value_or(*x); }).value();

  for (std::size_t i = 0; i < pscl_hits.size() && i < 4; i++) {
    if (pscl_hits[i].has_value()) pscl_hit_count[i]++;
    else                          pscl_miss_count[i]++;
  }

  champsim::address_slice walk_offset{
      champsim::dynamic_extent{champsim::data::bits{LOG2_PAGE_SIZE},
                               champsim::data::bits{champsim::lg2(pte_entry::byte_multiple)}},
      vmem->get_offset(handle_pkt.address, walk_init.level)};

  mshr_type fwd_mshr{handle_pkt, walk_init.level};
  fwd_mshr.address = champsim::address{
      champsim::splice(champsim::page_number{walk_init.ptw_addr},
                       champsim::page_offset{walk_offset})};
  fwd_mshr.v_address = handle_pkt.address;
  if (handle_pkt.response_requested) {
    fwd_mshr.to_return = {&ul->returned};
  }

  uint64_t vkey = handle_pkt.v_address.to<uint64_t>();
  if (walk_start_times.find(vkey) == walk_start_times.end())
    walk_start_times[vkey] = current_time.time_since_epoch() / clock_period;

  fwd_mshr.sent_cycle = current_time.time_since_epoch() / clock_period;

  return step_translation(fwd_mshr);
}

auto PageTableWalker::handle_fill(const mshr_type& fill_mshr) -> std::optional<mshr_type>
{
  const auto pscl_idx = std::size(pscl) - fill_mshr.translation_level;
  pscl.at(pscl_idx).fill({fill_mshr.v_address, *fill_mshr.data, fill_mshr.translation_level - 1});

  mshr_type fwd_mshr = fill_mshr;
  fwd_mshr.address = *fill_mshr.data;
  fwd_mshr.translation_level = fill_mshr.translation_level - 1;

  if (!warmup && fill_mshr.sent_cycle > 0) {
    uint64_t now = current_time.time_since_epoch() / clock_period;
    pimr_total_latency += (now - fill_mshr.sent_cycle);
    pimr_fetch_count++;
  }
  fwd_mshr.sent_cycle = current_time.time_since_epoch() / clock_period;

  return step_translation(fwd_mshr);
}

auto PageTableWalker::step_translation(const mshr_type& source) -> std::optional<mshr_type>
{
  request_type packet;
  packet.address = source.address;
  packet.v_address = source.v_address;
  packet.pf_metadata = source.pf_metadata;
  packet.cpu = source.cpu;
  packet.asid[0] = source.asid[0];
  packet.asid[1] = source.asid[1];
  packet.is_translated = true;
  packet.type = access_type::TRANSLATION;

  bool success = lower_level->add_rq(packet);
  if (success) {
    return source;
  }

  return std::nullopt;
}

long PageTableWalker::operate()
{
  long progress{0};

  auto is_ready = [time = current_time](const auto& pkt) {
    return pkt.data.is_ready_at(time);
  };
  std::for_each(std::cbegin(lower_level->returned), std::cend(lower_level->returned), [this](const auto& pkt) { this->finish_packet(pkt); });
  progress += std::distance(std::cbegin(lower_level->returned), std::cend(lower_level->returned));
  lower_level->returned.clear();

  std::vector<mshr_type> next_steps{};

  champsim::bandwidth fill_bw{MAX_FILL};
  auto [complete_begin, complete_end] = champsim::get_span_p(std::cbegin(completed), std::cend(completed), fill_bw, is_ready);
  std::for_each(complete_begin, complete_end, [](auto& mshr_entry) {
    for (auto ret : mshr_entry.to_return) {
      ret->emplace_back(mshr_entry.v_address, mshr_entry.v_address, *mshr_entry.data, mshr_entry.pf_metadata, mshr_entry.instr_depend_on_me);
    }
  });

  std::for_each(complete_begin, complete_end, [this](const auto& e) {
    uint64_t key = e.v_address.template to<uint64_t>();
    auto it = walk_start_times.find(key);
    if (it != walk_start_times.end()) {
      total_walk_latency += current_time.time_since_epoch() / clock_period - it->second;
      total_walks++;
      walk_start_times.erase(it);
    }
  });

  fill_bw.consume(std::distance(complete_begin, complete_end));
  completed.erase(complete_begin, complete_end);

  auto [mshr_begin, mshr_end] = champsim::get_span_p(std::cbegin(finished), std::cend(finished), fill_bw, is_ready);
  std::tie(mshr_begin, mshr_end) = champsim::get_span_p(mshr_begin, mshr_end, [&next_steps, this](const auto& pkt) {
    auto result = this->handle_fill(pkt);
    if (result.has_value()) {
      next_steps.emplace_back(*result);
    }
    return result.has_value();
  });
  fill_bw.consume(std::distance(mshr_begin, mshr_end));
  finished.erase(mshr_begin, mshr_end);

  champsim::bandwidth tag_bw{MAX_READ};
  for (auto* ul : upper_levels) {
    auto [rq_begin, rq_end] = champsim::get_span_p(std::cbegin(ul->RQ), std::cend(ul->RQ), tag_bw, [&next_steps, ul, this](const auto& pkt) {
      auto result = this->handle_read(pkt, ul);
      if (result.has_value()) {
        // PIM-completed walks use the 999 sentinel — skip MSHR insertion
        if (result->translation_level != 999) {
          next_steps.emplace_back(*result);
        }
      }
      return result.has_value();
    });
    tag_bw.consume(std::distance(rq_begin, rq_end));
    ul->RQ.erase(rq_begin, rq_end);
  }

  MSHR.insert(std::cend(MSHR), std::begin(next_steps), std::end(next_steps));
  progress += fill_bw.amount_consumed() + tag_bw.amount_consumed();

  return progress;
}

void PageTableWalker::finish_packet(const response_type& packet)
{
  auto finish_step = [this](auto mshr_entry) {
    auto [ppage, penalty] = this->vmem->get_pte_pa(mshr_entry.cpu, champsim::page_number{mshr_entry.v_address}, mshr_entry.translation_level);

    if (!this->warmup && mshr_entry.sent_cycle > 0) {
      uint64_t now = this->current_time.time_since_epoch() / this->clock_period;
      this->pimr_total_latency += (now - mshr_entry.sent_cycle);
      this->pimr_fetch_count++;
    }

    return champsim::waitable{ppage, this->current_time + penalty + (this->warmup ? champsim::chrono::clock::duration{} : HIT_LATENCY)};
  };

  auto finish_last_step = [this](auto mshr_entry) {
    auto [ppage, penalty] = this->vmem->va_to_pa(mshr_entry.cpu, champsim::page_number{mshr_entry.v_address});

    if (!this->warmup && mshr_entry.sent_cycle > 0) {
      uint64_t now = this->current_time.time_since_epoch() / this->clock_period;
      this->pimr_total_latency += (now - mshr_entry.sent_cycle);
      this->pimr_fetch_count++;
    }

    return champsim::waitable{champsim::address{ppage}, this->current_time + penalty + (this->warmup ? champsim::chrono::clock::duration{} : HIT_LATENCY)};
  };

  auto matches_addr = [block = champsim::block_number{packet.address}](auto x) {
    return champsim::block_number{x.address} == block;
  };
  auto is_last_step = [](auto x) {
    return x.translation_level > 0;
  };
  auto last_finished = std::partition(std::begin(MSHR), std::end(MSHR), matches_addr);

  std::for_each(std::begin(MSHR), last_finished, [is_last_step, finish_step, finish_last_step](auto& mshr_entry) {
    mshr_entry.data = is_last_step(mshr_entry) ? finish_step(mshr_entry) : finish_last_step(mshr_entry);
  });

  std::partition_copy(std::begin(MSHR), last_finished, std::back_inserter(finished), std::back_inserter(completed), is_last_step);
  MSHR.erase(std::begin(MSHR), last_finished);
}

void PageTableWalker::begin_phase()
{
  for (auto* ul : upper_levels) {
    channel_type::stats_type ul_new_roi_stats;
    channel_type::stats_type ul_new_sim_stats;
    ul->roi_stats = ul_new_roi_stats;
    ul->sim_stats = ul_new_sim_stats;
  }

  pimr_fetch_count = 0;  pimr_total_latency = 0;
  total_walks = 0;       total_walk_latency = 0;
  pim_invocations = 0;
  walk_start_times.clear();
  for (int i = 0; i < 4; i++) { pscl_hit_count[i] = 0; pscl_miss_count[i] = 0; }

  // Sri: reset global TLB stats at start of each phase
  sri_tlb_stats::dtlb_hits   = 0;
  sri_tlb_stats::dtlb_misses = 0;
  sri_tlb_stats::stlb_hits   = 0;
  sri_tlb_stats::stlb_misses = 0;
}

void PageTableWalker::print_stats()
{
  const char* mode      = (MODE == ptw_mode::PIM) ? "PIM" : "BASELINE";
  const char* names[4]  = {"PSCL5", "PSCL4", "PSCL3", "PSCL2"};

  // ─── Pull TLB stats from the global registry ───
  uint64_t dtlb_hits   = sri_tlb_stats::dtlb_hits;
  uint64_t dtlb_misses = sri_tlb_stats::dtlb_misses;
  uint64_t stlb_hits   = sri_tlb_stats::stlb_hits;
  uint64_t stlb_misses = sri_tlb_stats::stlb_misses;
  uint64_t dtlb_total  = dtlb_hits + dtlb_misses;

  // ─── Latency components ───
  uint64_t lat_dtlb_hit  = DTLB_LATENCY;                          // hit DTLB
  uint64_t lat_stlb_hit  = DTLB_LATENCY + STLB_LATENCY;            // miss DTLB → hit STLB
  uint64_t lat_stlb_miss = DTLB_LATENCY + STLB_LATENCY + PIM_LATENCY; // miss STLB → PIM

  // ─── Weighted average translation latency per memory access ───
  double total_cycles = (double)dtlb_hits   * (double)lat_dtlb_hit
                      + (double)stlb_hits   * (double)lat_stlb_hit
                      + (double)stlb_misses * (double)lat_stlb_miss;
  double avg_translation = dtlb_total > 0 ? total_cycles / (double)dtlb_total : 0.0;

  // PTW's own measured walk latency (PIM should report ~120)
  double avg_walk = total_walks > 0
                    ? (double)total_walk_latency / (double)total_walks
                    : 0.0;

  fmt::print("\n[{}] ╔══════════════════════════════════════════════════════╗\n", NAME);
  fmt::print("[{}] ║  PTW STATS [{:^8s}]                                ║\n", NAME, mode);
  fmt::print("[{}] ╚══════════════════════════════════════════════════════╝\n", NAME);
  fmt::print("[{}]\n", NAME);

  // ═══════════════════════════════════════════════════════════════
  //  HEADLINE: weighted average translation latency
  // ═══════════════════════════════════════════════════════════════
  fmt::print("[{}]  ┌──────────────────────────────────────────────────────┐\n", NAME);
  fmt::print("[{}]  │  AVG TRANSLATION LATENCY / ACCESS : {:>12.4f}     │\n",
             NAME, avg_translation);
  fmt::print("[{}]  └──────────────────────────────────────────────────────┘\n", NAME);
  fmt::print("[{}]\n", NAME);

  // ═══════════════════════════════════════════════════════════════
  //  Latency breakdown
  // ═══════════════════════════════════════════════════════════════
  fmt::print("[{}]  Per-access latency components:\n", NAME);
  fmt::print("[{}]    DTLB hit         : {:>3} cycles (DTLB)\n",
             NAME, lat_dtlb_hit);
  fmt::print("[{}]    DTLB miss/STLB hit: {:>3} cycles (DTLB + STLB)\n",
             NAME, lat_stlb_hit);
  fmt::print("[{}]    STLB miss → PIM  : {:>3} cycles (DTLB + STLB + PIM={})\n",
             NAME, lat_stlb_miss, PIM_LATENCY);
  fmt::print("[{}]\n", NAME);

  // ═══════════════════════════════════════════════════════════════
  //  Access counts (from global TLB registry)
  // ═══════════════════════════════════════════════════════════════
  fmt::print("[{}]  Access distribution:\n", NAME);
  if (dtlb_total > 0) {
    fmt::print("[{}]    DTLB hits        : {:>12} ({:5.2f}%)\n",
               NAME, dtlb_hits, 100.0 * dtlb_hits / dtlb_total);
    fmt::print("[{}]    STLB hits        : {:>12} ({:5.2f}%)\n",
               NAME, stlb_hits, 100.0 * stlb_hits / dtlb_total);
    fmt::print("[{}]    STLB misses      : {:>12} ({:5.2f}%)\n",
               NAME, stlb_misses, 100.0 * stlb_misses / dtlb_total);
    fmt::print("[{}]    Total accesses   : {:>12}\n", NAME, dtlb_total);
  } else {
    fmt::print("[{}]    (TLB stats not yet plumbed - see notes)\n", NAME);
  }
  fmt::print("[{}]\n", NAME);

  // ═══════════════════════════════════════════════════════════════
  //  PTW internal stats (PIM walk latency, PSCL etc.)
  // ═══════════════════════════════════════════════════════════════
  fmt::print("[{}]  PTW measured walk latency: {:.2f} cycles\n", NAME, avg_walk);
  fmt::print("[{}]  Total PTW walks          : {}\n", NAME, total_walks);

  if constexpr (MODE == ptw_mode::PIM) {
    fmt::print("[{}]  PIM invocations          : {}\n", NAME, pim_invocations);
  }

  fmt::print("[{}]\n", NAME);
  fmt::print("[{}]  {:<8s} {:>10s} {:>10s} {:>10s} {:>10s}\n",
             NAME, "LEVEL", "HITS", "MISSES", "TOTAL", "HIT_RATE");
  fmt::print("[{}]  {}\n", NAME, std::string(54, '-'));
  for (int i = 0; i < 4; i++) {
    uint64_t tot = pscl_hit_count[i] + pscl_miss_count[i];
    double   hr  = tot > 0 ? 100.0 * (double)pscl_hit_count[i] / (double)tot : 0.0;
    fmt::print("[{}]  {:<8s} {:>10} {:>10} {:>10} {:>9.2f}%\n",
               NAME, names[i], pscl_hit_count[i], pscl_miss_count[i], tot, hr);
  }
  fmt::print("[{}]\n", NAME);
}

void PageTableWalker::end_phase(unsigned /*cpu*/)
{
  if (!warmup) print_stats();
}

void PageTableWalker::print_deadlock()
{
  champsim::range_print_deadlock(MSHR, NAME + "_MSHR", "address: {} v_address: {} translation_level: {}", [](const auto& entry) {
    return std::tuple{entry.address, entry.v_address, entry.translation_level};
  });
}