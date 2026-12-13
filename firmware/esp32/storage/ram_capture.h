#pragma once

#include <string.h>

#include "pcap_format.h"
#include "pcap_record.h"

namespace airrounds {
namespace storage {

// A fixed RAM buffer that stages one sealed PCAP for a Flipper-destination round. The board builds
// the capture inline on the UART task, then serves it over capture_read; no heap and no file I/O.
// It is a capture sink for the pcap_record.h framing: enqueue() appends and folds the CRC-32,
// drainOne() reports the synchronous write complete. Capacity MUST hold the build's largest
// capture, so a valid round never overflows it.
template <size_t Capacity> class RamCapture {
public:
    EnqueueStatus enqueue(const uint8_t* bytes, size_t count) {
        if (overflow_ || size_ + count > Capacity) {
            overflow_ = true;
            return EnqueueStatus::invalid;
        }
        memcpy(buffer_ + size_, bytes, count);
        crc_.update(bytes, count);
        size_ += count;
        pending_ = true;
        return EnqueueStatus::queued;
    }

    WriteStatus drainOne() {
        if (!pending_) {
            return WriteStatus::no_progress;
        }
        pending_ = false;
        return WriteStatus::complete;
    }

    const uint8_t* data() const { return buffer_; }
    size_t size() const { return size_; }
    uint32_t crc() const { return crc_.value(); }
    bool overflow() const { return overflow_; }

    void reset() {
        size_ = 0;
        pending_ = false;
        overflow_ = false;
        crc_ = pcap::Crc32{};
    }

private:
    uint8_t buffer_[Capacity]{};
    size_t size_ = 0;
    bool pending_ = false;
    bool overflow_ = false;
    pcap::Crc32 crc_;
};

// A read cursor over a staged RamCapture buffer, so pcap::validate can re-read the finished bytes.
class RamReadFile {
public:
    RamReadFile(const uint8_t* data, size_t size) : data_(data), size_(size) {}

    long read(uint8_t* out, size_t size) {
        const size_t remaining = size_ - position_;
        const size_t count = size < remaining ? size : remaining;
        memcpy(out, data_ + position_, count);
        position_ += count;
        return static_cast<long>(count);
    }

private:
    const uint8_t* data_;
    size_t size_;
    size_t position_ = 0;
};

// Builds the sealed PCAP for the records into buf, gating frame types like the SD writer. Returns
// true and sets seal {size, crc} when the buffer holds a valid PCAP; returns false on a rejected
// frame set, an overflow, or a failed self-validate, leaving no capture to serve.
template <size_t Capacity>
bool buildRamCapture(RamCapture<Capacity>& buf, const RecordSource& records, uint8_t allowedTypes,
                     detail::Seal& seal) {
    buf.reset();
    if (!detail::recordsAllowed(records, allowedTypes) || !detail::enqueueRecords(buf, records) ||
        buf.overflow()) {
        return false;
    }
    seal = {buf.size(), buf.crc()};
    RamReadFile reader(buf.data(), buf.size());
    return pcap::validate(reader, seal.size, seal.crc);
}

} // namespace storage
} // namespace airrounds
