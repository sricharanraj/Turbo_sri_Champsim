#ifndef RAMULATOR_WRAPPER_H
#define RAMULATOR_WRAPPER_H

#include <cstdint>
#include <deque>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace ramulator {
class Config;
class MemoryBase;
struct Request;
} // namespace ramulator

#include "address.h"
#include "channel.h"
#include "chrono.h"
#include "operable.h"

class RamulatorWrapper : public champsim::operable
{
public:
  using channel_type = champsim::channel;
  using request_type = typename channel_type::request_type;
  using response_type = typename channel_type::response_type;

  RamulatorWrapper(champsim::chrono::picoseconds clock_period,
                   const std::string& ramulator_config_path,
                   std::vector<channel_type*>&& ul);

  ~RamulatorWrapper();

  void initialize() final;
  long operate() final;
  void begin_phase() final;
  void end_phase(unsigned cpu) final;
  void print_deadlock() final;

  void print_stats();

  // Called by MEMORY_CONTROLLER::add_rq and add_wq
  bool try_enqueue_read(const request_type& pkt, channel_type* return_ch);
  bool try_enqueue_write(const request_type& pkt);

private:
  std::vector<channel_type*> upper_levels;

#ifdef USE_RAMULATOR
  ramulator::MemoryBase* mem_base = nullptr;
#else
  void* mem_base = nullptr;
#endif

  uint64_t ramulator_tick_count = 0;

  struct InflightEntry {
    request_type pkt;
    channel_type* return_ch;
    uint64_t issue_cycle;
    bool is_read;
  };
  std::unordered_multimap<uint64_t, InflightEntry> inflight;

  uint64_t total_reads = 0;
  uint64_t total_writes = 0;
  uint64_t total_read_latency_cycles = 0;
  uint64_t reads_rejected = 0;
  uint64_t writes_rejected = 0;

  void on_ramulator_read_complete(ramulator::Request& req);
};

#endif