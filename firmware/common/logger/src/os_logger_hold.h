#pragma once

// Rows taken before the first UTC anchor of a boot wait here (decision record
// 0005). The first anchor dates them with the same arithmetic as later rows,
// in capture order, and a reset drops them, so no undated row is ever stored.
// Pure C++23 over caller memory, so host tests compile it as is. The logger
// keeps one ring in PSRAM and only the main task touches it.

#include "os_logger_sample_clock.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <numeric_sample.h>
#include <parquet_writer.h>
#include <span>

namespace oslogger::hold {

// Bytes a field takes in a held record. Int32 and Float hold four bytes of
// the sample slot, Int64 eight. The GEOMETRY slot holds the packed point
// (telemetry::pack_point_e7), eight bytes.
[[nodiscard]] constexpr std::uint8_t width(telemetry::PhysicalType type) {
  switch (type) {
  case telemetry::PhysicalType::Int32:
  case telemetry::PhysicalType::Float:
    return 4;
  case telemetry::PhysicalType::Int64:
  case telemetry::PhysicalType::ByteArray:
    return 8;
  }
  return 8;
}

// The clock of a held row, its four members packed with no padding.
inline constexpr std::size_t kClockBytes =
    3 * sizeof(std::int64_t) + sizeof(std::int32_t);

// One record is a label slot byte, the clock of the row, the validity bits and
// the field values at their widths.
struct Layout {
  std::array<std::uint8_t, telemetry::kMaxColumns> width{};
  std::size_t fields = 0;
  std::size_t valid_bytes = 0;
  std::size_t record_bytes = 0;
};

[[nodiscard]] constexpr Layout
layout(std::span<const telemetry::PhysicalType> types) {
  Layout l{};
  l.fields = std::min(types.size(), telemetry::kMaxColumns);
  l.valid_bytes = (l.fields + 7) / 8;
  l.record_bytes = 1 + kClockBytes + l.valid_bytes;
  for (std::size_t i = 0; i < l.fields; ++i) {
    l.width[i] = width(types[i]);
    l.record_bytes += l.width[i];
  }
  return l;
}

// What collect() does with a new row (decision record 0005). Skip stores
// nothing, before setup is done. Hold queues it undated, before the first
// anchor or while earlier rows still wait, so rows keep capture order. Store
// sends it to the worker dated.
enum class [[nodiscard]] Admit : std::uint8_t { Skip, Hold, Store };
[[nodiscard]] constexpr Admit admit(bool recording, bool anchored,
                                    bool holding) {
  if (!recording)
    return Admit::Skip;
  return anchored && !holding ? Admit::Store : Admit::Hold;
}

// The clock a held row is dated from. Decision record 0005 dates every row
// taken before the first anchor of a boot from that anchor, even when the
// drain waits for storage while a later anchor replaces it.
struct Anchor {
  std::int32_t generation = 0; // 0 while there is no anchor
  std::int32_t source = 0;
  std::int64_t mono_us = 0;
  std::int64_t utc_ns = 0;
  bool operator==(const Anchor &) const = default;
};
[[nodiscard]] constexpr Anchor pin_first(const Anchor &pinned,
                                         const Anchor &current) {
  return pinned.generation ? pinned : current;
}

// Rows the ring holds, the smaller of `hours` of samples and what fits in
// `max_bytes`.
[[nodiscard]] constexpr std::size_t capacity(const Layout &l,
                                             std::uint32_t hours,
                                             std::uint32_t sample_ms,
                                             std::size_t max_bytes) {
  if (!sample_ms || !l.record_bytes)
    return 0;
  const std::size_t by_time =
      static_cast<std::size_t>(std::uint64_t{hours} * 3'600'000U / sample_ms);
  return std::min(by_time, max_bytes / l.record_bytes);
}

// A first in, first out ring of packed rows. Full means the oldest row drops.
// Rows keep their own file labels (location, deployment and typed sensor
// serial) through a few label slots. A row whose labels match no slot takes a
// free one, and when every slot is in use the oldest rows drop until one frees.
// A slot keeps the labels only, never a whole Sample (#260). `Labels` is a
// value type with
//   static Labels of(const Sample &);   the labels of a row
//   bool same(const Sample &) const;     the file split rule
//   void apply(Sample &) const;          writes them into a row
template <typename Sample, typename Labels, std::size_t Slots = 4> class Ring {
  static_assert(Slots > 0 && Slots <= 255);

public:
  Ring(const Layout &shape, std::span<std::byte> storage)
      : layout_(shape), storage_(storage),
        capacity_(shape.record_bytes ? storage.size() / shape.record_bytes
                                     : 0) {}

  void push(const Sample &sample) {
    if (!capacity_) {
      ++dropped_;
      return;
    }
    if (count_ == capacity_)
      drop_front();
    const std::uint8_t slot = slot_for(sample);
    std::byte *record = at((head_ + count_) % capacity_);
    record[0] = static_cast<std::byte>(slot);
    std::byte *valid = write_clock(record + 1, sample.clock);
    std::memset(valid, 0, layout_.valid_bytes);
    std::byte *value = valid + layout_.valid_bytes;
    for (std::size_t i = 0; i < layout_.fields; ++i) {
      if (sample.valid[i])
        valid[i / 8] |= static_cast<std::byte>(1U << (i % 8));
      // The slot keeps the value in its low bytes, see NumericSample::set.
      std::memcpy(value, &sample.data[i], layout_.width[i]);
      value += layout_.width[i];
    }
    ++slots_[slot].refs;
    ++count_;
  }

  // Writes the oldest row into `out` in place, clock and labels included, and
  // clears every other field, so `out` holds nothing of the row it held before.
  // False when empty.
  [[nodiscard]] bool front(Sample &out) const {
    if (!count_)
      return false;
    const std::byte *record = at(head_);
    slots_[static_cast<std::uint8_t>(record[0])].labels.apply(out);
    const std::byte *valid = read_clock(record + 1, out.clock);
    const std::byte *value = valid + layout_.valid_bytes;
    for (std::size_t i = 0; i < layout_.fields; ++i) {
      out.valid[i] = (static_cast<std::uint8_t>(valid[i / 8]) >> (i % 8)) & 1U;
      // A narrow field fills the low bytes of a zeroed slot.
      out.data[i] = 0;
      std::memcpy(&out.data[i], value, layout_.width[i]);
      value += layout_.width[i];
    }
    for (std::size_t i = layout_.fields; i < out.data.size(); ++i) {
      out.data[i] = 0;
      out.valid[i] = 0;
    }
    return true;
  }

  // Removes the oldest row once it reached the worker. Not a drop.
  void pop() {
    if (count_)
      remove_front();
  }

  [[nodiscard]] std::size_t size() const { return count_; }
  [[nodiscard]] std::size_t capacity() const { return capacity_; }
  [[nodiscard]] bool full() const { return capacity_ && count_ == capacity_; }
  [[nodiscard]] std::uint32_t dropped() const { return dropped_; }

private:
  struct Slot {
    Labels labels{};
    std::size_t refs = 0;
  };

  // Both return the byte behind the clock.
  static std::byte *write_clock(std::byte *to, const SampleClock &clock) {
    const auto put = [&to](const auto &value) {
      std::memcpy(to, &value, sizeof(value));
      to += sizeof(value);
    };
    put(clock.mono_us);
    put(clock.anchor_mono_us);
    put(clock.anchor_utc_us);
    put(clock.epoch);
    return to;
  }
  static const std::byte *read_clock(const std::byte *from,
                                     SampleClock &clock) {
    const auto take = [&from](auto &value) {
      std::memcpy(&value, from, sizeof(value));
      from += sizeof(value);
    };
    take(clock.mono_us);
    take(clock.anchor_mono_us);
    take(clock.anchor_utc_us);
    take(clock.epoch);
    return from;
  }

  std::byte *at(std::size_t index) {
    return storage_.data() + index * layout_.record_bytes;
  }
  const std::byte *at(std::size_t index) const {
    return storage_.data() + index * layout_.record_bytes;
  }

  void remove_front() {
    --slots_[static_cast<std::uint8_t>(at(head_)[0])].refs;
    head_ = (head_ + 1) % capacity_;
    --count_;
  }
  void drop_front() {
    remove_front();
    ++dropped_;
  }

  std::uint8_t slot_for(const Sample &sample) {
    const auto index = [this](auto it) {
      return static_cast<std::uint8_t>(it - slots_.begin());
    };
    const auto match =
        std::find_if(slots_.begin(), slots_.end(), [&](const Slot &slot) {
          return slot.refs && slot.labels.same(sample);
        });
    if (match != slots_.end())
      return index(match);
    for (;;) {
      const auto free =
          std::find_if(slots_.begin(), slots_.end(),
                       [](const Slot &slot) { return !slot.refs; });
      if (free != slots_.end()) {
        free->labels = Labels::of(sample);
        return index(free);
      }
      // Every slot holds rows, so the ring is not empty.
      drop_front();
    }
  }

  Layout layout_;
  std::span<std::byte> storage_;
  std::size_t capacity_ = 0;
  std::size_t head_ = 0;
  std::size_t count_ = 0;
  std::uint32_t dropped_ = 0;
  std::array<Slot, Slots> slots_{};
};

} // namespace oslogger::hold
