#include "ramulator_wrapper.h"

#ifdef USE_RAMULATOR

#include <cstdio>
#include <fmt/core.h>
#include <stdexcept>

#include "src/Config.h"
#include "src/DDR4.h"
#include "src/Memory.h"
#include "src/MemoryFactory.h"
#include "src/Request.h"

#include "instruction.h"

using ramulator::Config;
using ramulator::DDR4;
using ramulator::MemoryBase;
using ramulator::MemoryFactory;
using ramulator::Request;

// ============================================================================
// Constructor / Destructor
// ============================================================================

RamulatorWrapper::RamulatorWrapper(champsim::chrono::picoseconds clock_period,
                                   const std::string& ramulator_config_path,
                                   std::vector<channel_type*>&& ul)
    : champsim::operable(clock_period), upper_levels(std::move(ul))
{
  Config configs(ramulator_config_path.c_str());
  configs.set_core_num(1);

  const std::string dram_type = configs["standard"];
  if (dram_type != "DDR4") {
    fmt::print("[RamulatorWrapper] WARNING: config {} is not DDR4\n", dram_type);
  }
  mem_base = MemoryFactory<DDR4>::create(configs, /*cacheline=*/64);

  fmt::print("[RamulatorWrapper] Loaded: {}\n", ramulator_config_path);
}

RamulatorWrapper::~RamulatorWrapper()
{
  delete mem_base;
  mem_base = nullptr;
}

// ============================================================================
// Phase hooks
// ============================================================================

void RamulatorWrapper::initialize() {}

void RamulatorWrapper::begin_phase()
{
  // Do NOT reset counters here.
  // ChampSim calls begin_phase() at the start of BOTH warmup and simulation
  // phases. Resetting on every begin_phase wipes accumulated stats and can
  // produce a final "Total reads accepted: 0" if ordering is unfavorable.
  // We let counters accumulate across the entire run; the final print_stats
  // shows total DRAM activity over warmup + sim, which is what you want for
  // verification.
}

void RamulatorWrapper::end_phase(unsigned /*cpu*/)
{
  print_stats();
}

// ============================================================================
// Per-cycle tick: drives Ramulator forward one cycle
// ============================================================================

long RamulatorWrapper::operate()
{
  mem_base->tick();
  ramulator_tick_count++;
  return 1;
}

// ============================================================================
// Read enqueue: called by MEMORY_CONTROLLER's add_rq path
// ============================================================================

bool RamulatorWrapper::try_enqueue_read(const request_type& pkt,
                                        channel_type* return_ch)
{
  uint64_t addr = pkt.address.template to<uint64_t>();

  // Insert into inflight FIRST. Ramulator can fire the completion callback
  // synchronously inside send(), so the inflight entry MUST be visible
  // before send() runs — otherwise on_ramulator_read_complete cannot find it.
  InflightEntry entry;
  entry.pkt = pkt;
  entry.return_ch = return_ch;
  entry.issue_cycle = ramulator_tick_count;
  entry.is_read = true;
  auto inserted_it = inflight.insert({addr, entry});

  // Increment counter BEFORE send() for the same reason: a synchronous
  // callback would otherwise see total_reads not yet incremented.
  total_reads++;

  Request req(
      static_cast<long>(addr),
      Request::Type::READ,
      [this](Request& r) { this->on_ramulator_read_complete(r); },
      static_cast<int>(pkt.cpu));

  bool accepted = mem_base->send(req);

  if (!accepted) {
    // Roll back both the inflight insertion and the counter increment.
    inflight.erase(inserted_it);
    total_reads--;
    reads_rejected++;
    return false;
  }

  return true;
}

// ============================================================================
// Write enqueue: fire-and-forget (no response needed)
// ============================================================================

bool RamulatorWrapper::try_enqueue_write(const request_type& pkt)
{
  uint64_t addr = pkt.address.template to<uint64_t>();

  // Increment BEFORE send() for symmetry with reads.
  total_writes++;

  Request req(
      static_cast<long>(addr),
      Request::Type::WRITE,
      [](Request&) {},
      static_cast<int>(pkt.cpu));

  bool accepted = mem_base->send(req);
  if (!accepted) {
    total_writes--;
    writes_rejected++;
    return false;
  }

  return true;
}

// ============================================================================
// Read completion callback: invoked by Ramulator when a read finishes
// ============================================================================

void RamulatorWrapper::on_ramulator_read_complete(Request& req)
{
  uint64_t addr = static_cast<uint64_t>(req.addr);
  auto range = inflight.equal_range(addr);
  if (range.first == range.second) {
    // No matching inflight entry — could be a stray write callback or
    // a duplicate completion. Safely ignore.
    return;
  }

  // Pop the oldest inflight read for this address (FIFO ordering for
  // multiple outstanding requests to the same line).
  auto it = range.first;
  InflightEntry entry = it->second;
  inflight.erase(it);

  uint64_t latency = ramulator_tick_count - entry.issue_cycle;
  total_read_latency_cycles += latency;

  // Forward the response back to the upper-level cache (LLC).
  response_type resp{
      entry.pkt.address,
      entry.pkt.v_address,
      entry.pkt.data,
      entry.pkt.pf_metadata,
      entry.pkt.instr_depend_on_me};
  entry.return_ch->returned.push_back(resp);
}

// ============================================================================
// Statistics output
// ============================================================================

void RamulatorWrapper::print_stats()
{
  fmt::print("\n");
  fmt::print("╔══════════════════════════════════════════════════════╗\n");
  fmt::print("║    Ramulator DRAM Statistics (DDR4)                  ║\n");
  fmt::print("╚══════════════════════════════════════════════════════╝\n");
  fmt::print("  Total reads accepted  : {}\n", total_reads);
  fmt::print("  Total writes accepted : {}\n", total_writes);
  fmt::print("  Reads rejected (full) : {}\n", reads_rejected);
  fmt::print("  Writes rejected (full): {}\n", writes_rejected);
  if (total_reads > 0) {
    fmt::print("  Average read latency  : {:.2f} cycles\n",
               (double)total_read_latency_cycles / (double)total_reads);
  }
  fmt::print("  Ramulator tick count  : {}\n", ramulator_tick_count);
  fmt::print("  Inflight at end       : {}\n", inflight.size());
  fmt::print("\n");
}

// ============================================================================
// Deadlock diagnostic: invoked by ChampSim when forward progress stalls
// ============================================================================

void RamulatorWrapper::print_deadlock()
{
  fmt::print("[RamulatorWrapper] inflight requests: {}\n", inflight.size());
  int cap = 0;
  for (const auto& [addr, entry] : inflight) {
    fmt::print("  addr: 0x{:x} issued: {}\n", addr, entry.issue_cycle);
    if (++cap >= 20) break;
  }
}

#else // !USE_RAMULATOR

// ============================================================================
// Stub implementations when Ramulator is disabled at compile time
// ============================================================================

RamulatorWrapper::RamulatorWrapper(champsim::chrono::picoseconds clock_period,
                                   const std::string&,
                                   std::vector<channel_type*>&& ul)
    : champsim::operable(clock_period), upper_levels(std::move(ul)) {}

RamulatorWrapper::~RamulatorWrapper() {}
void RamulatorWrapper::initialize() {}
void RamulatorWrapper::begin_phase() {}
void RamulatorWrapper::end_phase(unsigned) {}
long RamulatorWrapper::operate() { return 0; }
void RamulatorWrapper::print_stats() {}
void RamulatorWrapper::print_deadlock() {}
bool RamulatorWrapper::try_enqueue_read(const request_type&, channel_type*) { return false; }
bool RamulatorWrapper::try_enqueue_write(const request_type&) { return false; }
void RamulatorWrapper::on_ramulator_read_complete(ramulator::Request&) {}

#endif