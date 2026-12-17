#include "os_logger_hold.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {
using telemetry::PhysicalType;
namespace hold = oslogger::hold;

constexpr std::size_t kCols = 6;
struct Labels {
  int cell = 0;
  bool operator==(const Labels &) const = default;
};
struct Sample : opensensor::NumericSample<kCols> {
  Labels location{};
  int deployment = 0;
};
// What a slot keeps, the labels only (#260).
struct RowLabels {
  Labels location{};
  int deployment = 0;
  static RowLabels of(const Sample &s) {
    return {.location = s.location, .deployment = s.deployment};
  }
  bool same(const Sample &s) const {
    return location == s.location && deployment == s.deployment;
  }
  void apply(Sample &s) const {
    s.location = location;
    s.deployment = deployment;
  }
};
using Ring = hold::Ring<Sample, RowLabels, 4>;

constexpr std::array<PhysicalType, 5> kTypes = {
    PhysicalType::Int64, PhysicalType::Int32, PhysicalType::Float,
    PhysicalType::ByteArray, PhysicalType::Int32};

Sample sample(std::int64_t seq, int cell = 1) {
  Sample s{};
  s.counter(0, seq);
  s.integer(1, static_cast<std::int32_t>(-seq));
  s.number(2, static_cast<float>(seq) + 0.25F);
  s.counter(3, 0x7fff'0000'1234'5678LL + seq); // packed geometry point
  // field 4 stays null
  s.location.cell = cell;
  s.deployment = cell * 10;
  return s;
}

struct Fixture {
  hold::Layout layout = hold::layout(kTypes);
  std::vector<std::byte> bytes;
  Ring ring;
  explicit Fixture(std::size_t rows)
      : bytes(rows * hold::layout(kTypes).record_bytes),
        ring(layout, std::span<std::byte>(bytes)) {}
};

void layout_widths() {
  constexpr auto l = hold::layout(kTypes);
  static_assert(l.fields == 5);
  static_assert(l.valid_bytes == 1);
  // label byte + validity byte + 8 + 4 + 4 + 8 + 4
  static_assert(l.record_bytes == 1 + 1 + 28);
}

void round_trip_all_widths() {
  Fixture f(4);
  const auto in = sample(-123456789012LL);
  f.ring.push(in);
  Sample out{};
  assert(f.ring.front(out));
  for (std::size_t i = 0; i < kCols; ++i) {
    assert(out.valid[i] == in.valid[i]);
    assert(out.data[i] == in.data[i]);
  }
  assert(!out.valid[4] && out.data[4] == 0);
  assert(out.location == in.location && out.deployment == in.deployment);
  f.ring.pop();
  assert(f.ring.size() == 0 && !f.ring.front(out));
}

// front() fills the caller's row in place. Nothing of the row it held
// before survives, not a field past the layout, a validity flag or the high
// bytes of a narrow field, so a reused scratch row equals a fresh one.
void front_overwrites_a_reused_row() {
  Fixture f(4);
  const auto in = sample(-7, 3);
  f.ring.push(in);
  Sample fresh{};
  assert(f.ring.front(fresh));
  Sample reused{};
  reused.data.fill(-1);
  reused.valid.fill(1);
  reused.location.cell = 99;
  reused.deployment = 99;
  assert(f.ring.front(reused));
  assert(reused.data == fresh.data && reused.valid == fresh.valid);
  assert(reused.location == in.location && reused.deployment == in.deployment);
  // The Int32 and Float fields kept their low bytes and nothing above them.
  assert(reused.data[1] == in.data[1] && reused.data[2] == in.data[2]);
  // Past the layout and the null field read as null zero.
  assert(!reused.valid[4] && reused.data[4] == 0);
  assert(!reused.valid[5] && reused.data[5] == 0);
}

void full_ring_drops_oldest_and_counts() {
  Fixture f(3);
  for (int i = 0; i < 5; ++i)
    f.ring.push(sample(i));
  assert(f.ring.full() && f.ring.size() == 3);
  assert(f.ring.dropped() == 2);
  Sample out{};
  for (int i = 2; i < 5; ++i) {
    assert(f.ring.front(out));
    assert(out.data[0] == i);
    f.ring.pop();
  }
  assert(f.ring.size() == 0);
  // Pop is not a drop.
  assert(f.ring.dropped() == 2);
}

void labels_follow_each_row() {
  Fixture f(16);
  // Five distinct labels with four slots: the rows of the oldest label go.
  f.ring.push(sample(0, 1));
  f.ring.push(sample(1, 1));
  f.ring.push(sample(2, 2));
  f.ring.push(sample(3, 3));
  f.ring.push(sample(4, 4));
  f.ring.push(sample(5, 2)); // label 2 again, no new slot
  f.ring.push(sample(6, 5)); // fifth label, evicts rows 0 and 1
  assert(f.ring.dropped() == 2);
  const std::array<std::pair<int, int>, 5> expect = {
      {{2, 2}, {3, 3}, {4, 4}, {5, 2}, {6, 5}}};
  Sample out{};
  for (const auto &[seq, cell] : expect) {
    assert(f.ring.front(out));
    assert(out.data[0] == seq);
    assert(out.location.cell == cell && out.deployment == cell * 10);
    f.ring.pop();
  }
}

void capacity_respects_both_bounds() {
  // CoreS3 widths: 28 Int64, 43 Int32, 11 Float, 1 ByteArray.
  std::vector<PhysicalType> cores3;
  cores3.insert(cores3.end(), 28, PhysicalType::Int64);
  cores3.insert(cores3.end(), 43, PhysicalType::Int32);
  cores3.insert(cores3.end(), 11, PhysicalType::Float);
  cores3.push_back(PhysicalType::ByteArray);
  const auto l = hold::layout(cores3);
  assert(l.record_bytes == 1 + 11 + 28 * 8 + 54 * 4 + 8);
  // 24 h at 10 s is 8640 rows and fits 4 MiB.
  assert(hold::capacity(l, 24, 10000, 4096U * 1024U) == 8640);
  // Memory bound wins below it.
  assert(hold::capacity(l, 24, 10000, 1024U * 1024U) ==
         1024U * 1024U / l.record_bytes);
  assert(hold::capacity(l, 0, 10000, 4096U * 1024U) == 0);
}

void drain_keeps_order_across_partial_enqueues() {
  Fixture f(8);
  for (int i = 0; i < 6; ++i)
    f.ring.push(sample(i));
  // A queue that takes two rows per pass. Pop only after a successful send.
  std::vector<std::int64_t> sent;
  Sample out{};
  for (int pass = 0; f.ring.size(); ++pass) {
    int room = 2;
    while (f.ring.front(out)) {
      if (room-- == 0)
        break;
      sent.push_back(out.data[0]);
      f.ring.pop();
    }
    // New rows join behind the held ones during the drain.
    if (pass == 0)
      f.ring.push(sample(100));
  }
  const std::vector<std::int64_t> expect = {0, 1, 2, 3, 4, 5, 100};
  assert(sent == expect);
  assert(f.ring.dropped() == 0);
}

void zero_capacity_counts_every_row() {
  std::vector<std::byte> none;
  Ring ring(hold::layout(kTypes), std::span<std::byte>(none));
  ring.push(sample(1));
  assert(ring.size() == 0 && ring.dropped() == 1);
}
// Decision record 0005. Nothing is stored before setup, even with an anchor.
// Without an anchor, or while earlier rows still wait, a row is held, so the
// held rows reach the worker before any later one.
void admit_follows_setup_anchor_and_queue() {
  using enum hold::Admit;
  static_assert(hold::admit(false, true, false) == Skip);
  static_assert(hold::admit(false, false, false) == Skip);
  static_assert(hold::admit(false, true, true) == Skip);
  static_assert(hold::admit(true, false, false) == Hold);
  static_assert(hold::admit(true, true, true) == Hold);
  static_assert(hold::admit(true, false, true) == Hold);
  static_assert(hold::admit(true, true, false) == Store);
}

// Decision record 0005 dates every row taken before the first anchor of a
// boot from that anchor. The drain may wait for storage while a later anchor
// replaces it, so the block keeps the first one it sees.
void first_anchor_stays_pinned() {
  constexpr hold::Anchor none{};
  constexpr hold::Anchor first{
      .generation = 1, .source = 2, .mono_us = 10, .utc_ns = 20};
  constexpr hold::Anchor later{
      .generation = 2, .source = 3, .mono_us = 30, .utc_ns = 40};
  static_assert(hold::pin_first(none, none) == none);
  static_assert(hold::pin_first(none, first) == first);
  static_assert(hold::pin_first(first, later) == first);
}
} // namespace

int main() {
  layout_widths();
  round_trip_all_widths();
  front_overwrites_a_reused_row();
  full_ring_drops_oldest_and_counts();
  labels_follow_each_row();
  capacity_respects_both_bounds();
  drain_keeps_order_across_partial_enqueues();
  zero_capacity_counts_every_row();
  admit_follows_setup_anchor_and_queue();
  first_anchor_stays_pinned();
  std::puts("hold ok");
}
