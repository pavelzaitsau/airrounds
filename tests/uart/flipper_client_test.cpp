// The checks below must run in every build, including one with NDEBUG.
#undef NDEBUG
#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

#include "../../flipper/ui_state.h"
#include "firmware_version.h"
#include "uart_protocol.h"

namespace {
using airrounds::flipper::BoardCard;
using airrounds::flipper::Link;
using airrounds::flipper::Request;
using airrounds::flipper::SelfTestRun;
using airrounds::flipper::SessionClient;
using namespace airrounds::uart;

constexpr airrounds::session::Target target{{2, 0, 0, 0, 0, 1}, 6};
constexpr uint64_t boot = 0x123456789abcdef0ULL;

class Visit final : public VisitBackend {
public:
    uint64_t nowUs() const override { return clockUs; }
    VisitStart start(const airrounds::session::Target& selected, const VisitBudget&) override {
        assert(airrounds::session::validTarget(selected));
        ++starts;
        done = false;
        outcome = Outcome::none;
        return VisitStart::listening;
    }
    bool observationDone() const override { return done; }
    bool stopReception() override {
        ++stops;
        return true;
    }
    void selectDestination(uint8_t value) override { dest = value; }
    void beginSave(const CaptureId&) override {
        // A Flipper-destination round stages the capture; the outcome stays none until the pull is
        // acked. A board round keeps the original no-op, so each test drives its own outcome.
        if (dest == airrounds::uart::captureDestFlipper && flipperCapture && !pcap.empty()) {
            staged = true;
        }
    }
    Outcome saveResult() const override { return outcome; }
    bool supportsJournal() const override { return journalSupported; }
    JournalState journalState() const override { return journal; }
    bool supportsFlipperCapture() const override { return flipperCapture; }
    bool captureStaged() const override { return staged; }
    uint32_t stagedCaptureSize() const override { return static_cast<uint32_t>(pcap.size()); }
    uint32_t stagedCaptureCrc() const override { return crc; }
    size_t readStagedCapture(uint32_t offset, uint8_t* out, size_t max) const override {
        if (offset >= pcap.size()) {
            return 0;
        }
        const size_t remaining = pcap.size() - offset;
        const size_t count = remaining < max ? remaining : max;
        std::memcpy(out, pcap.data() + offset, count);
        return count;
    }
    bool supportsSelfTest() const override { return selfTest; }
    bool cardMounted() override { return mounted; }
    SelfTest runSelfTest() override { return selfTestResult; }
    void dropStagedCapture() override { staged = false; }
    void ackCapture(bool ok) override {
        staged = false;
        outcome = ok ? Outcome::saved : Outcome::storage_error;
    }

    // Stage a minimal valid little-endian pcap: 24-byte header, one 4-byte record. The CRC matches
    // the bytes the board would seal, so a faithful pull verifies and a corrupted one does not.
    // payload sets the record length; the default 4 bytes fit one 64-byte chunk, and a longer
    // payload spreads the capture over several chunks with a short last one.
    void stageValidPcap(uint8_t payload = 4) {
        const uint8_t header[] = {0xd4, 0xc3, 0xb2,    0xa1, 0x02, 0x00, 0x04,    0x00, 0x00, 0x00,
                                  0x00, 0x00, 0x00,    0x00, 0x00, 0x00, 0x00,    0x09, 0x00, 0x00,
                                  0x69, 0x00, 0x00,    0x00, 0x00, 0x00, 0x00,    0x00, 0x00, 0x00,
                                  0x00, 0x00, payload, 0x00, 0x00, 0x00, payload, 0x00, 0x00, 0x00};
        pcap.assign(header, header + sizeof(header));
        for (uint8_t index = 0; index < payload; ++index) {
            pcap.push_back(static_cast<uint8_t>(0xde + index));
        }
        airrounds::storage::pcap::Crc32 checksum;
        checksum.update(pcap.data(), pcap.size());
        crc = checksum.value();
    }

    bool journalSupported = false;
    bool flipperCapture = false;
    bool selfTest = false;
    bool mounted = true;
    uint64_t clockUs = 0;
    SelfTest selfTestResult;
    JournalState journal = JournalState::none;
    uint8_t dest = airrounds::uart::captureDestBoard;
    bool staged = false;
    std::vector<uint8_t> pcap;
    uint32_t crc = 0;

    unsigned starts = 0;
    unsigned stops = 0;
    bool done = false;
    Outcome outcome = Outcome::none;
};

class TestScan final : public ScanBackend {
public:
    TestScan() {
        const char* names[]{"Studio", "", "Loft"};
        for (size_t index = 0; index < sizeof(names) / sizeof(names[0]); ++index) {
            const airrounds::session::Target entry{{2, 0, 0, 0, 1, static_cast<uint8_t>(index + 1)},
                                                   static_cast<uint8_t>(index + 1)};
            const bool added = list.add(entry, reinterpret_cast<const uint8_t*>(names[index]),
                                        strlen(names[index]));
            assert(added);
        }
    }
    void startScan() override {
        state = ScanState::running;
        ++starts;
    }
    void pollScan() override {}
    void stopScan() override {
        state = cleanupFails ? ScanState::error : ScanState::idle;
        ++stops;
    }
    ScanState scanState() const override { return state; }
    const ScanList& scanList() const override { return list; }
    // The board reads the state through the backend, which static analysis cannot follow.
    void set(ScanState next) { state = next; }

    ScanState state = ScanState::idle;
    bool cleanupFails = false;
    ScanList list;
    unsigned starts = 0;
    unsigned stops = 0;
};

// Replace one part of a reply line. The part must be there, or the check proves nothing.
std::string tamper(std::string line, const std::string& from, const std::string& to) {
    const auto at = line.find(from);
    if (at == std::string::npos) {
        std::cerr << "No [" << from << "] in " << line;
        std::abort();
    }
    return line.replace(at, from.size(), to);
}

class Loopback {
public:
    explicit Loopback(ScanBackend* scan = nullptr)
        : client(write, this, 0x42, &storage), board(visit, boot, scan), scanning(scan != nullptr) {
    }

    // The board that answers. A test can swap in a restarted board.
    std::string deliver() { return deliverTo(target != nullptr ? *target : board); }

    std::string deliverTo(Protocol& receiver) {
        std::string reply;
        for (char byte : outbound) {
            char line[Protocol::replyCapacity];
            if (receiver.receive({static_cast<uint8_t>(byte), now}, line)) {
                reply += line;
            }
        }
        outbound.clear();
        return reply;
    }

    void receive(const std::string& reply) {
        for (char byte : reply) {
            client.receive({static_cast<uint8_t>(byte), now});
        }
    }

    void handshake(bool rounds = true) {
        client.poll(now);
        assert(outbound.find(" hello\n") != std::string::npos);
        auto hello = deliver();
        if (!rounds) {
            hello.replace(hello.size() - 3, 2, "01");
        }
        receive("ROM: reset" + hello);
        assert(client.link() != Link::ready);
        client.poll(now);
        // A bit-7 board reads the firmware for the journal, and a bit-6 board reads its card,
        // before the modes read.
        while (outbound.find(" firmware\n") != std::string::npos ||
               outbound.find(" card\n") != std::string::npos) {
            receive(deliver());
            assert(client.link() != Link::ready);
            client.poll(now);
        }
        // A bit-5 board answers a modes read after hello, before the first status poll.
        if (scanning && rounds) {
            assert(outbound.find(" modes\n") != std::string::npos);
            receive(deliver());
            assert(client.link() != Link::ready);
            client.poll(now);
        }
        const char* request = scanning && rounds                 ? " round_status_mode\n"
                              : visit.journalSupported && rounds ? " round_status_log\n"
                              : rounds                           ? " round_status\n"
                                                                 : " status\n";
        assert(outbound.find(request) != std::string::npos);
        receive(deliver());
        assert(client.link() == Link::ready);
    }

    static void write(void* context, const char* bytes, size_t size) {
        auto& link = *static_cast<Loopback*>(context);
        assert(link.outbound.empty());
        link.outbound.assign(bytes, size);
    }

    Visit visit;
    Storage storage;
    SessionClient client;
    Protocol board;
    Protocol* target = nullptr;
    bool scanning;
    uint32_t now = 0;
    std::string outbound;
};

using airrounds::flipper::BoardFirmware;

void firmwareIsReadOnDemand() {
    Loopback link;
    link.handshake();
    // No read goes out until the app asks, so the status polls keep their order.
    assert(link.client.boardFirmware() == BoardFirmware::none);
    link.client.poll(link.now += 350);
    assert(link.outbound.find(" firmware") == std::string::npos);
    link.receive(link.deliver());

    link.client.requestFirmware();
    assert(link.client.boardFirmware() == BoardFirmware::reading);
    link.client.poll(link.now += 350);
    assert(link.outbound.find(" 00000000 firmware\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.boardFirmware() == BoardFirmware::known);
    assert(std::string(link.client.firmware()) == airrounds::firmwareVersion);
    assert(link.client.link() == Link::ready);
    assert(link.client.pending() == Request::none);

    // The next poll reads the status again, not the version.
    link.client.poll(link.now += 350);
    assert(link.outbound.find(" round_status") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.boardFirmware() == BoardFirmware::known);
}

void olderBoardHasNoFirmwareRead() {
    Loopback link;
    link.handshake();
    link.client.requestFirmware();
    link.client.poll(link.now += 350);
    // An older board rejects the unknown read with bad_request and keeps the link.
    auto reply = tamper(link.deliver(), " ok ", " bad_request ");
    reply = tamper(reply, " firmware " + std::string(airrounds::firmwareVersion), "");
    link.receive(reply);
    assert(link.client.boardFirmware() == BoardFirmware::unknown);
    assert(link.client.firmware()[0] == '\0');
    assert(link.client.link() == Link::ready);
    assert(link.client.pending() == Request::none);
    link.client.poll(link.now += 350);
    assert(link.outbound.find(" round_status") != std::string::npos);
}

void firmwareIsReadAgainAfterALostLink() {
    Loopback link;
    link.handshake();
    link.client.requestFirmware();
    link.client.poll(link.now += 350);
    link.receive(link.deliver());
    assert(link.client.boardFirmware() == BoardFirmware::known);
    // A lost link drops the version, and the client reads it again after the next hello.
    link.client.transportLost(link.now);
    assert(link.client.boardFirmware() == BoardFirmware::reading);
    link.client.poll(link.now += 300);
    assert(link.outbound.find(" hello\n") != std::string::npos);
    link.receive(link.deliver());
    link.client.poll(link.now);
    assert(link.outbound.find(" firmware\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.boardFirmware() == BoardFirmware::known);
}

// A firmware read that gets no usable reply reports Unknown and gives way to the status read.
void firmwareReadGivesWay(Loopback& link) {
    link.client.poll(link.now += 900);
    assert(link.client.boardFirmware() == BoardFirmware::unknown);
    assert(link.client.link() == Link::ready);
    assert(link.client.pending() == Request::none);
    link.client.poll(link.now);
    assert(link.outbound.find(" round_status") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.link() == Link::ready);
    // The read does not repeat in this boot.
    link.client.poll(link.now += 350);
    assert(link.outbound.find(" firmware") == std::string::npos);
}

void badFirmwareReplyKeepsTheLink() {
    const char* versions[]{" firmware 0.2-rc1", " firmware 1234567890123456"};
    for (const char* bad : versions) {
        Loopback link;
        link.handshake();
        link.client.requestFirmware();
        link.client.poll(link.now += 350);
        const std::string expected = " firmware " + std::string(airrounds::firmwareVersion);
        link.receive(tamper(link.deliver(), expected, bad));
        assert(link.client.pending() == Request::firmware);
        firmwareReadGivesWay(link);
    }
}

void missingFirmwareReplyKeepsTheLink() {
    Loopback link;
    link.handshake();
    link.client.requestFirmware();
    link.client.poll(link.now += 350);
    link.outbound.clear();
    firmwareReadGivesWay(link);
}

void stopAndSave() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    link.receive(link.deliver());
    assert(link.client.state() == State::running);
    assert(link.client.stop(link.client.visitId(), link.now));
    link.receive(link.deliver());
    assert(link.client.state() == State::finalizing);
    assert(link.client.outcome() == Outcome::none);
    assert(!link.client.stop(link.client.visitId(), link.now));
    link.visit.outcome = Outcome::saved;
    link.board.poll();
    link.now += 500;
    link.client.poll(link.now);
    link.receive(link.deliver());
    assert(link.client.state() == State::stopped);
    assert(link.client.outcome() == Outcome::saved);
    assert(link.visit.starts == 1 && link.visit.stops == 1);
}

void lostStartAndResume() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    const auto lateStart = link.deliver();
    link.now += 1001;
    link.client.poll(link.now);
    assert(link.client.link() == Link::lost);
    assert(link.outbound.empty());
    link.visit.done = true;
    link.visit.outcome = Outcome::not_observed;
    link.board.poll();
    link.now += 1000;
    link.client.poll(link.now);
    link.receive(lateStart);
    assert(link.client.link() == Link::lost);
    link.receive(link.deliver());
    link.client.poll(link.now);
    link.receive(link.deliver());
    assert(link.client.link() == Link::ready);
    assert(link.client.state() == State::complete);
    assert(link.client.outcome() == Outcome::not_observed);
    assert(link.visit.starts == 1);
}

void newCommandAfterDroppedWrite() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    const auto dropped = link.outbound;
    link.outbound.clear();
    link.now += 950;
    link.client.poll(link.now);
    link.now += 500;
    link.handshake();
    assert(link.visit.starts == 0);
    const bool started2 = link.client.start(target, link.now);
    assert(started2);
    assert(link.outbound != dropped);
    assert(link.outbound.find(" 0000000000000002 00000001 round ") != std::string::npos);
    link.receive(link.deliver());
    assert(link.visit.starts == 1);
}

void stopKeepsTheSelectedVisit() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    link.receive(link.deliver());
    const auto selected = link.client.visitId();
    link.visit.done = true;
    link.visit.outcome = Outcome::not_observed;
    link.board.poll();

    // The board starts another visit while the earlier Stop press is held.
    link.outbound = "@01 123456789abcdef0 0000000000000002 00000002 start 020000000001 06\n";
    assert(link.deliver().find("00000002 running none") != std::string::npos);
    link.client.refresh(link.now);
    link.client.poll(link.now);
    link.receive(link.deliver());
    assert(link.client.canStop());
    assert(!link.client.stop(selected, link.now));
    assert(!link.client.stop({boot + 1, 2}, link.now));
    assert(link.outbound.empty());
    assert(link.client.stop(link.client.visitId(), link.now));
    link.receive(link.deliver());
    assert(link.visit.stops == 2);
}

void commandRejectionStaysVisible() {
    Loopback link;
    link.handshake();
    link.outbound = "@01 123456789abcdef0 0000000000000001 00000001 start 020000000001 06\n";
    assert(link.deliver().find("00000001 running none") != std::string::npos);
    const airrounds::session::Target changed{{2, 0, 0, 0, 0, 2}, 6};
    const bool started = link.client.start(changed, link.now);
    assert(started);
    const auto rejected = link.deliver();
    assert(rejected.find(" conflict ") != std::string::npos);
    link.receive(rejected);
    link.client.poll(link.now);
    link.receive(link.deliver());
    assert(link.client.state() == State::running);
    assert(link.client.rejected() == Request::start);
    link.client.refresh(link.now);
    link.client.poll(link.now);
    link.receive(link.deliver());
    assert(link.client.rejected() == Request::none);
    assert(link.visit.starts == 1);
}

void freshStatusAfterReturn() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    link.receive(link.deliver());
    link.now += 500;
    link.client.poll(link.now);
    const auto oldStatus = link.deliver();
    link.visit.done = true;
    link.visit.outcome = Outcome::storage_error;
    link.board.poll();
    link.client.refresh(link.now);
    link.client.poll(link.now);
    link.receive(oldStatus);
    assert(link.client.link() != Link::ready);
    link.receive(link.deliver());
    assert(link.client.link() == Link::ready);
    assert(link.client.state() == State::error);
    assert(link.client.outcome() == Outcome::storage_error);

    // Reopen the app with a fresh nonce while the same board stays powered.
    link.client = SessionClient(Loopback::write, &link, 0x90);
    link.handshake();
    assert(link.client.state() == State::error);
    assert(link.client.outcome() == Outcome::storage_error);
}

void noMutationWithoutCompatibleStatus() {
    Loopback link;
    link.client.poll(link.now);
    auto hello = link.deliver();
    hello.replace(1, 2, "02");
    link.receive(hello);
    assert(link.client.link() == Link::incompatible);
    const bool started = link.client.start(target, link.now);
    assert(!started);
    assert(!link.client.stop(link.client.visitId(), link.now));
    link.now += 400;
    link.client.poll(link.now);
    hello = link.deliver();
    hello.replace(hello.size() - 3, 2, "00");
    link.receive(hello);
    assert(link.client.link() == Link::incompatible);
    assert(link.outbound.empty());
}

void loseStopReplyDuringSave() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    link.receive(link.deliver());
    assert(link.client.stop(link.client.visitId(), link.now));
    const auto lateStop = link.deliver();
    link.now += 950;
    link.receive(lateStop);
    assert(link.client.link() == Link::lost);
    assert(!link.client.stop(link.client.visitId(), link.now));
    link.visit.outcome = Outcome::saved;
    link.board.poll();
    link.now += 500;
    link.handshake();
    assert(link.client.state() == State::stopped);
    assert(link.client.outcome() == Outcome::saved);
    assert(link.visit.stops == 1);
}
void roundStopWhileSavingAndReconnect() {
    Loopback link;
    link.handshake();
    airrounds::session::Profile profile;
    const bool invalidStarted = link.client.start(profile, link.now);
    assert(!invalidStarted);
    const bool valid = profile.add(target) && profile.add({{2, 0, 0, 0, 0, 2}, 6}) &&
                       profile.add({{2, 0, 0, 0, 0, 3}, 11});
    assert(valid);
    const bool started = link.client.start(profile, link.now);
    assert(started);
    const auto start = link.deliver();
    link.receive(start);
    assert(link.client.round().profile.matches(profile));
    assert(link.client.round().next() == 0);

    link.visit.done = true;
    link.board.poll();
    link.now += 500;
    link.client.poll(link.now);
    link.receive(start);
    assert(link.client.state() == State::running);
    const auto status = link.deliver();
    auto inconsistent = status;
    inconsistent[inconsistent.size() - 2] = '2';
    link.receive(inconsistent);
    assert(link.client.state() == State::running);
    link.receive(status);
    assert(link.client.state() == State::finalizing);
    assert(link.client.stop(link.client.visitId(), link.now));
    const auto lostStop = link.deliver();
    assert(lostStop.find("finalizing none") != std::string::npos);
    link.visit.outcome = Outcome::saved;
    link.board.poll();
    assert(link.visit.starts == 1 && link.visit.stops == 1);

    link.client = SessionClient(Loopback::write, &link, 0x90);
    link.handshake();
    assert(link.client.state() == State::stopped);
    assert(link.client.round().profile.matches(profile));
    airrounds::flipper::RunReport report;
    report.id = link.client.visitId();
    report.state = link.client.state();
    report.outcome = link.client.outcome();
    report.round = link.client.round();
    assert(airrounds::flipper::savedPoints(report) == 1);
    const auto last = airrounds::flipper::pointOutcome(report, 2);
    assert(std::string(airrounds::flipper::pointResult(last, report.state)) == "Stopped");
}

void singlePointKeepsItsAddressAfterReopenAndStop() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    assert(link.outbound.find(" round ") != std::string::npos);
    link.receive(link.deliver());
    link.client = SessionClient(Loopback::write, &link, 0x90);
    link.handshake();
    assert(link.client.round().profile.size() == 1);
    assert(link.client.stop(link.client.visitId(), link.now));
    assert(link.outbound.find(" round_stop\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.round().profile.size() == 1);
    assert(airrounds::session::sameAddress(link.client.round().profile[0], target));
}

airrounds::session::Profile twoPointProfile() {
    airrounds::session::Profile profile;
    const bool valid = profile.add(target) && profile.add({{2, 0, 0, 0, 0, 2}, 11});
    assert(valid);
    return profile;
}

void roundRepliesKeepTheRequestedProfile() {
    using airrounds::flipper::Request;
    Loopback link;
    link.handshake();
    const auto profile = twoPointProfile();
    const bool started = link.client.start(profile, link.now);
    assert(started);
    const auto start = link.deliver();
    auto changed = start;
    changed.replace(changed.find("0200000000020b0"), 15, "0200000000040b0");
    link.receive(changed);
    assert(link.client.pending() == Request::start);
    link.receive(start);
    assert(link.client.round().profile.matches(profile));

    link.now += 500;
    link.client.poll(link.now);
    const auto status = link.deliver();
    changed = status;
    changed.replace(changed.find("0200000000020b0"), 15, "020000000002010");
    link.receive(changed);
    assert(link.client.pending() == Request::status);
    assert(link.client.round().profile.matches(profile));
    link.receive(status);
    assert(link.client.pending() == Request::none);
}

void roundRepliesKeepFinishedResults() {
    using airrounds::flipper::Request;
    Loopback link;
    link.handshake();
    const bool started = link.client.start(twoPointProfile(), link.now);
    assert(started);
    link.receive(link.deliver());
    link.visit.done = true;
    link.visit.outcome = Outcome::saved;
    link.board.poll();

    link.now += 500;
    link.client.poll(link.now);
    link.receive(link.deliver());
    assert(link.client.round().results[0] == Outcome::saved);
    link.now += 500;
    link.client.poll(link.now);
    const auto status = link.deliver();
    auto changed = status;
    changed.replace(changed.find("020000000001062"), 15, "020000000001061");
    link.receive(changed);
    assert(link.client.pending() == Request::status);
    assert(link.client.round().results[0] == Outcome::saved);
    link.receive(status);

    link.visit.outcome = Outcome::not_observed;
    assert(link.client.stop(link.client.visitId(), link.now));
    link.receive(link.deliver());
    assert(link.client.state() == State::stopped);
    link.now += 500;
    link.client.poll(link.now);
    const auto stopped = link.deliver();
    auto wrongState = stopped;
    wrongState.replace(wrongState.find(" stopped saved "), 15, " complete saved ");
    link.receive(wrongState);
    assert(link.client.pending() == Request::status);
    assert(link.client.state() == State::stopped);
    link.receive(stopped);
    assert(link.client.pending() == Request::none);
}

void nextRoundCanUseAnotherProfile() {
    Loopback link;
    link.handshake();
    auto profile = twoPointProfile();
    const bool started = link.client.start(profile, link.now);
    assert(started);
    link.receive(link.deliver());

    link.visit.outcome = Outcome::not_observed;
    assert(link.client.stop(link.client.visitId(), link.now));
    link.receive(link.deliver());
    assert(link.client.state() == State::stopped);

    profile.removeLast();
    const bool valid = profile.add({{2, 0, 0, 0, 0, 3}, 1});
    assert(valid);
    const bool restarted = link.client.start(profile, link.now);
    assert(restarted);
    link.receive(link.deliver());
    assert(link.client.state() == State::running);
    assert(link.client.visitId().matches({boot, 2}));
    assert(link.client.round().profile.matches(profile));
}

void oldFirmwareKeepsSingleVisit() {
    Loopback link;
    link.handshake(false);
    assert(!link.client.supportsRounds());
    airrounds::session::Profile profile;
    const bool valid = profile.add(target) && profile.add({{2, 0, 0, 0, 0, 2}, 11});
    assert(valid);
    const bool invalidStarted = link.client.start(profile, link.now);
    assert(!invalidStarted);
    assert(link.outbound.empty());
    const bool started = link.client.start(target, link.now);
    assert(started);
    assert(link.outbound.find(" start ") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.state() == State::running);
}
void journalFailureKeepsTheCaptureResult() {
    Loopback link;
    link.visit.journalSupported = true;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    link.receive(link.deliver());
    link.visit.done = true;
    link.visit.outcome = Outcome::saved;
    link.visit.journal = JournalState::failed;
    link.board.poll();
    link.now += 500;
    link.client.poll(link.now);
    const auto status = link.deliver();
    assert(status.find(" journal failed aps ") != std::string::npos);
    link.receive(status);
    assert(link.client.state() == State::complete && link.client.outcome() == Outcome::saved);
    assert(link.client.journalState() == JournalState::failed);

    link.outbound = "@01 123456789abcdef0 80000000000001aa 00000000 round_status\n";
    const auto legacy = link.deliver();
    assert(legacy.find(" journal ") == std::string::npos);
    Reply parsed;
    const bool decoded = readReply(legacy.c_str(), parsed);
    assert(decoded && parsed.outcome == Outcome::saved && !parsed.hasJournal);
}

void wrongBootDropsTheLink() {
    Loopback link;
    link.handshake();
    // The board restarts while Flipper still holds the old boot ID.
    Visit restartedVisit;
    Protocol restarted(restartedVisit, boot + 1);
    const bool started = link.client.start(target, link.now);
    assert(started);
    const auto reply = link.deliverTo(restarted);
    assert(reply.find(" wrong_boot ") != std::string::npos);
    link.receive(reply);
    assert(link.client.link() == Link::lost);
    assert(link.client.pending() == Request::none);
    assert(link.client.rejected() == Request::none);
    assert(restartedVisit.starts == 0 && link.visit.starts == 0);
    // Flipper says hello again after the reconnect delay, not at once.
    link.client.poll(link.now + 299);
    assert(link.outbound.empty());
    link.client.poll(link.now + 300);
    assert(link.outbound.find(" hello\n") != std::string::npos);
}

void lastSessionIdBlocksStart() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    link.receive(link.deliver());
    link.visit.done = true;
    link.visit.outcome = Outcome::saved;
    link.board.poll();
    link.now += 350;
    link.client.poll(link.now);
    const auto status = link.deliver();
    assert(status.find(" 00000001 complete saved ") != std::string::npos);
    link.receive(status);
    assert(link.client.state() == State::complete && link.client.canStart());

    // A board at the last session ID cannot number another session.
    link.now += 350;
    link.client.poll(link.now);
    link.receive(tamper(link.deliver(), " 00000001 complete", " ffffffff complete"));
    assert(link.client.visitId().matches({boot, UINT32_MAX}));
    assert(link.client.link() == Link::ready && !link.client.canStart());
    const bool started2 = link.client.start(target, link.now);
    assert(!started2);
    assert(link.outbound.empty());
}

// Poll until the client sends a request, then return the board's reply.
std::string exchange(Loopback& link) {
    for (unsigned turn = 0; turn < 10 && link.outbound.empty(); ++turn) {
        link.now += 50;
        link.client.poll(link.now);
    }
    assert(!link.outbound.empty());
    return link.deliver();
}

// Start a scan and check what Flipper refuses while it runs. Returns the scan ID.
std::string beginScan(Loopback& link, const TestScan& scanner) {
    assert(link.client.supportsScan() && link.client.supportsRoundDetail());
    assert(link.client.scanState() == ScanState::idle);
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    assert(link.outbound.find(" 00000000 scan\n") != std::string::npos);
    const auto scanId = link.outbound.substr(21, 16);
    assert(link.client.scanState() == ScanState::running);
    const bool startedDuringScan = link.client.start(target, link.now);
    assert(!link.client.canStart() && !startedDuringScan);
    const bool scannedAgain = link.client.scan(link.now);
    assert(!scannedAgain);
    link.receive(link.deliver());
    assert(scanner.starts == 1 && link.client.pending() == Request::none);
    return scanId;
}

// The board has no rows while it listens. Flipper asks again after the poll interval.
void readFirstRow(Loopback& link, TestScan& scanner, const std::string& scanId) {
    link.client.poll(link.now);
    assert(link.outbound.find(" scan_read " + scanId + " 00\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.scanState() == ScanState::running);
    link.client.poll(link.now + 349);
    assert(link.outbound.empty());
    link.now += 350;
    link.client.poll(link.now);
    assert(link.outbound.find(" scan_read " + scanId + " 00\n") != std::string::npos);
    scanner.set(ScanState::complete);
    link.receive(link.deliver());
    assert(link.client.scanResults().size() == 1);
    assert(link.client.scanState() == ScanState::running);
}

// Later rows follow at once.
void readLaterRows(Loopback& link, const std::string& scanId) {
    link.client.poll(link.now);
    assert(link.outbound.find(" scan_read " + scanId + " 01\n") != std::string::npos);
    link.receive(link.deliver());
    link.client.poll(link.now);
    assert(link.outbound.find(" scan_read " + scanId + " 02\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.scanState() == ScanState::complete);
}

void rowsMatchTheBoard(const SessionClient& client, const TestScan& scanner) {
    const auto& rows = client.scanResults();
    assert(rows.size() == 3);
    for (size_t index = 0; index < rows.size(); ++index) {
        assert(airrounds::session::sameAddress(rows[index].target, scanner.list[index].target));
        assert(rows[index].target.channel == index + 1);
        assert(rows[index].nameSize == scanner.list[index].nameSize);
        assert(memcmp(rows[index].name, scanner.list[index].name, rows[index].nameSize) == 0);
    }
}

void scanReadsEveryRow() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const auto scanId = beginScan(link, scanner);
    readFirstRow(link, scanner, scanId);
    readLaterRows(link, scanId);
    rowsMatchTheBoard(link.client, scanner);
    assert(link.client.canStart(5) && !link.client.canStart(6));
    link.client.poll(link.now);
    assert(link.outbound.find(" round_status_mode\n") != std::string::npos);
    link.receive(link.deliver());

    // A new scan clears the earlier rows.
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    assert(link.client.scanResults().size() == 0);
    link.receive(link.deliver());
    assert(scanner.starts == 2);
}

void emptyScanCompletes() {
    TestScan scanner;
    scanner.list.clear();
    Loopback link(&scanner);
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    link.receive(link.deliver());
    scanner.state = ScanState::complete;
    link.receive(exchange(link));
    assert(link.client.scanState() == ScanState::complete);
    assert(link.client.scanResults().size() == 0);
}

// Run a scan to its first row and return the reply that carries it.
std::string firstScanRow(Loopback& link, TestScan& scanner) {
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    link.receive(link.deliver());
    scanner.state = ScanState::complete;
    return exchange(link);
}

void scanRowsMustArriveInOrder() {
    {
        TestScan scanner;
        Loopback link(&scanner);
        const auto row = firstScanRow(link, scanner);
        link.receive(tamper(row, " complete 03 00 ", " complete 03 01 "));
        assert(link.client.scanState() == ScanState::error);
        assert(link.client.scanResults().size() == 0);
        assert(link.client.pending() == Request::none);
        assert(link.client.canStart());
        link.client.poll(link.now);
        assert(link.outbound.find(" round_status_mode\n") != std::string::npos);
    }
    {
        // The row count must not change during one scan.
        TestScan scanner;
        Loopback link(&scanner);
        link.receive(firstScanRow(link, scanner));
        assert(link.client.scanResults().size() == 1);
        link.receive(tamper(exchange(link), " complete 03 01 ", " complete 04 01 "));
        assert(link.client.scanState() == ScanState::error);
    }
    {
        // A board that falls back to running after it reported rows has lost them.
        TestScan scanner;
        Loopback link(&scanner);
        link.receive(firstScanRow(link, scanner));
        scanner.state = ScanState::running;
        link.receive(exchange(link));
        assert(link.client.scanState() == ScanState::error);
    }
    {
        TestScan scanner;
        Loopback link(&scanner);
        link.handshake();
        const bool scanned = link.client.scan(link.now);
        assert(scanned);
        link.receive(link.deliver());
        scanner.state = ScanState::idle;
        link.receive(exchange(link));
        assert(link.client.scanState() == ScanState::error);
    }
}

void scanRepliesMustMatchTheRequest() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    const auto accepted = link.deliver();
    // A read reply cannot confirm the scan command.
    link.receive(tamper(accepted, " 3b\n", " 3b scan running 00 00\n"));
    assert(link.client.pending() == Request::scan);
    link.receive(tamper(accepted, " 3b\n", " 3b aps\n"));
    assert(link.client.pending() == Request::scan);
    link.receive(accepted);
    assert(link.client.pending() == Request::none);
    assert(link.client.scanState() == ScanState::running);

    link.client.poll(link.now);
    const auto row = link.deliver();
    assert(row.find(" scan running 00 00\n") != std::string::npos);
    link.receive(tamper(row, " scan running 00 00\n", "\n"));
    assert(link.client.pending() == Request::scan_read);
    link.receive(row);
    assert(link.client.pending() == Request::none);
}

void scanRejectionIsAnError() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    link.receive(link.deliver());
    assert(link.client.state() == State::running);
    const bool scanned = link.client.scan(link.now);
    assert(!scanned);
    link.visit.done = true;
    link.board.poll();
    link.receive(exchange(link));
    assert(link.client.state() == State::finalizing);
    const bool scanned2 = link.client.scan(link.now);
    assert(!scanned2);
    link.visit.outcome = Outcome::saved;
    link.board.poll();
    link.receive(exchange(link));
    assert(link.client.state() == State::complete);

    // Another client starts a session after this read. The rejection ends the scan.
    link.outbound = "@01 123456789abcdef0 0000000000000005 00000002 round 020000000001 06\n";
    assert(link.deliver().find(" ok ") != std::string::npos);
    const bool scanned3 = link.client.scan(link.now);
    assert(scanned3);
    const auto rejected = link.deliver();
    assert(rejected.find(" stale_request ") != std::string::npos);
    link.receive(rejected);
    assert(link.client.scanState() == ScanState::error);
    assert(link.client.pending() == Request::none);
    assert(scanner.starts == 0);
}

void noScanWithoutBoardSupport() {
    Loopback link;
    link.handshake();
    assert(!link.client.supportsScan() && !link.client.supportsRoundDetail());
    const bool scanned = link.client.scan(link.now);
    assert(!scanned);
    assert(link.outbound.empty());
    assert(link.client.scanState() == ScanState::idle);
    assert(!link.client.cancelScan(link.now));
    assert(link.client.canStart(3) && !link.client.canStart(4));

    TestScan scanner;
    Loopback unready(&scanner);
    const bool scanned2 = unready.client.scan(unready.now);
    assert(!scanned2);
    assert(unready.outbound.empty());
}

void cancelBeforeScanReply() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    assert(!link.client.cancelScan(link.now));
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    const auto accepted = link.deliver();
    // Stop must wait for the scan ID that the reply confirms.
    assert(link.client.cancelScan(link.now));
    assert(link.outbound.empty());
    assert(link.client.cancelScan(link.now));
    link.receive(accepted);
    assert(link.client.scanState() == ScanState::running);
    link.client.poll(link.now);
    assert(link.outbound.find(" scan_stop ") != std::string::npos);
    assert(link.client.pending() == Request::scan_stop);
    // Another cancel while Stop is on the wire sends nothing new.
    const auto stop = link.outbound;
    assert(link.client.cancelScan(link.now));
    assert(link.outbound == stop);
    link.receive(link.deliver());
    assert(scanner.stops == 1 && scanner.state == ScanState::idle);
    assert(link.client.scanState() == ScanState::idle);
    assert(link.client.pending() == Request::none);
    link.client.poll(link.now);
    assert(link.outbound.find(" round_status_mode\n") != std::string::npos);
}

void cancelDuringScanRead() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    const auto scanId = link.outbound.substr(21, 16);
    link.receive(link.deliver());
    scanner.state = ScanState::complete;
    link.client.poll(link.now);
    assert(link.client.pending() == Request::scan_read);
    const auto row = link.deliver();
    // Stop replaces the read at once. The late row no longer counts.
    assert(link.client.cancelScan(link.now));
    assert(link.outbound.find(" scan_stop " + scanId + "\n") != std::string::npos);
    link.receive(row);
    assert(link.client.pending() == Request::scan_stop);
    assert(link.client.scanResults().size() == 0);
    link.receive(link.deliver());
    assert(link.client.scanState() == ScanState::idle);
    assert(link.client.scanResults().size() == 0);
}

void cancelAfterScanReply() {
    TestScan scanner;
    scanner.cleanupFails = true;
    Loopback link(&scanner);
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    const auto scanId = link.outbound.substr(21, 16);
    link.receive(link.deliver());
    assert(link.client.cancelScan(link.now));
    assert(link.outbound.find(" 00000000 scan_stop " + scanId + "\n") != std::string::npos);
    const auto failed = link.deliver();
    assert(failed.find(" radio_error ") != std::string::npos);
    link.receive(failed);
    assert(link.client.scanState() == ScanState::error);
    assert(!link.client.cancelScan(link.now));
    assert(link.client.canStart());
}

void lostLinkEndsTheScan() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    link.receive(link.deliver());
    link.client.poll(link.now);
    link.deliver();
    link.now += 900;
    link.client.poll(link.now);
    assert(link.client.link() == Link::lost);
    assert(link.client.scanState() == ScanState::error);
    assert(!link.client.cancelScan(link.now));
}

// Poll until the client sends a status read, then return the board's reply.
std::string statusReply(Loopback& link) {
    link.now += 350;
    link.client.poll(link.now);
    assert(link.outbound.find(" 8") != std::string::npos);
    return link.deliver();
}

// Reopen the app on the same board. Its first status reply is tampered, so no earlier round can
// mask the check. The real reply then completes the handshake.
void reopenIgnores(Loopback& link, const std::string& from, const std::string& to) {
    link.client = SessionClient(Loopback::write, &link, 0x90);
    link.client.poll(link.now);
    link.receive(link.deliver());
    if (link.scanning) {
        // A bit-5 board answers a modes read after the new hello, before the status read.
        link.client.poll(link.now);
        link.receive(link.deliver());
    }
    link.client.poll(link.now);
    const auto reply = link.deliver();
    link.receive(tamper(reply, from, to));
    assert(link.client.pending() == Request::status && link.client.link() != Link::ready);
    link.receive(reply);
    assert(link.client.link() == Link::ready);
}

// A tampered status reply must leave the request open. The real reply then completes it.
void ignoresTamperedStatus(Loopback& link, const std::string& from, const std::string& to) {
    const auto reply = statusReply(link);
    link.receive(tamper(reply, from, to));
    assert(link.client.pending() == Request::status);
    link.receive(reply);
    assert(link.client.pending() == Request::none);
}

void secondScanStartsOver() {
    TestScan scanner;
    Loopback link(&scanner);
    const auto row = firstScanRow(link, scanner);
    link.receive(row);
    link.receive(exchange(link));
    link.receive(exchange(link));
    assert(link.client.scanState() == ScanState::complete && link.client.scanResults().size() == 3);
    link.client.poll(link.now);
    link.receive(link.deliver());

    // The next scan finds two rows. It must not expect the earlier count.
    scanner.list.clear();
    for (uint8_t index = 1; index <= 2; ++index) {
        const airrounds::session::Target entry{{2, 0, 0, 0, 2, index}, 6};
        const bool added = scanner.list.add(entry, nullptr, 0);
        assert(added);
    }
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    link.receive(link.deliver());
    scanner.set(ScanState::running);
    link.receive(exchange(link));
    assert(link.client.scanState() == ScanState::running);
    scanner.set(ScanState::complete);
    link.receive(exchange(link));
    link.receive(exchange(link));
    assert(link.client.scanState() == ScanState::complete && link.client.scanResults().size() == 2);
}

void scanRowsNeedDistinctAddresses() {
    TestScan scanner;
    Loopback link(&scanner);
    link.receive(firstScanRow(link, scanner));
    link.receive(tamper(exchange(link), " 020000000102 02 ", " 020000000101 02 "));
    assert(link.client.scanState() == ScanState::error);
}

void scanStopUsesAnIdAboveOtherClients() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    link.receive(link.deliver());
    // Another client sends a mutation during the scan.
    link.outbound = "@01 123456789abcdef0 0000000000000050 00000009 stop\n";
    assert(link.deliver().find(" unknown_session ") != std::string::npos);
    link.receive(exchange(link));
    assert(link.client.cancelScan(link.now));
    assert(link.outbound.find(" 0000000000000051 00000000 scan_stop ") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.scanState() == ScanState::idle);
}

void failedScanDropsTheCancel() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    // Another client starts a round. Flipper has not read it yet, so the board refuses the scan.
    link.outbound = "@01 123456789abcdef0 0000000000000050 00000001 round 020000000009 06\n";
    assert(link.deliver().find(" ok ") != std::string::npos);
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    assert(link.client.cancelScan(link.now));
    const auto refused = link.deliver();
    assert(refused.find(" ok ") == std::string::npos);
    link.receive(refused);
    assert(link.client.scanState() == ScanState::error);
    link.client.poll(link.now);
    assert(link.outbound.find(" round_status_mode\n") != std::string::npos);
}

void finishedScanSurvivesLinkLoss() {
    TestScan scanner;
    Loopback link(&scanner);
    scanner.list.clear();
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    link.receive(link.deliver());
    scanner.state = ScanState::complete;
    link.receive(exchange(link));
    assert(link.client.scanState() == ScanState::complete);
    link.client.transportLost(link.now);
    assert(link.client.scanState() == ScanState::complete);
}

void cancelDoesNotOutliveTheLink() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool scanned = link.client.scan(link.now);
    assert(scanned);
    link.outbound.clear();
    assert(link.client.cancelScan(link.now));
    link.client.transportLost(link.now);
    assert(link.client.scanState() == ScanState::error);
    // After the reconnect, Flipper reads the status. It sends no Stop for the lost scan.
    link.now += 300;
    link.handshake();
    assert(scanner.stops == 0);
}

void refreshKeepsTheCommandOnTheWire() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    const auto reply = link.deliver();
    link.client.refresh(link.now);
    assert(link.client.pending() == Request::start);
    assert(link.client.link() == Link::connecting);
    link.receive(reply);
    assert(link.client.pending() == Request::none && link.client.state() == State::running);
    // The command reply does not confirm the link. Flipper reads the status at once.
    assert(link.client.link() == Link::connecting);
    link.client.poll(link.now);
    assert(link.outbound.find(" round_status\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.link() == Link::ready);
}

void requestTimeout() {
    {
        Loopback link;
        link.handshake();
        const bool started = link.client.start(target, link.now);
        assert(started);
        const auto reply = link.deliver();
        link.client.poll(link.now + 899);
        assert(link.client.link() == Link::ready && link.client.pending() == Request::start);
        assert(link.outbound.empty());
        // A reply after 900 ms is too late.
        link.now += 900;
        link.receive(reply);
        assert(link.client.link() == Link::lost && link.client.state() == State::idle);
    }
    {
        Loopback link;
        link.handshake();
        const bool started2 = link.client.start(target, link.now);
        assert(started2);
        link.client.poll(link.now + 900);
        assert(link.client.link() == Link::lost);
    }
}

void damagedLinesAreDropped() {
    Loopback link;
    link.handshake();
    // A line longer than any reply does not spill into the next one. The buffer holds 239 bytes
    // with the line feed, so check the lengths around that limit as well.
    std::string reply;
    for (const size_t length : {239U, 240U, 241U, 600U}) {
        link.receive("!" + std::string(length - 2, 'a') + "\n");
        reply = statusReply(link);
        link.receive(reply);
        assert(link.client.pending() == Request::none);
    }
    // A control byte inside a reply drops the whole line.
    reply = statusReply(link);
    link.receive("!\x01" + reply.substr(1));
    assert(link.client.pending() == Request::status);
    std::string damaged = reply;
    damaged.insert(30, 1, '\x01');
    link.receive(damaged);
    assert(link.client.pending() == Request::status);
    link.receive(reply);
    assert(link.client.pending() == Request::none);
}

// Flipper must not use a mutation ID that reaches the read bit.
void mutationIdsRunOut() {
    const char* const last[]{"7ffffffffffffffe", "7fffffffffffffff"};
    for (unsigned used = 0; used < 2; ++used) {
        Loopback link;
        link.client.poll(link.now);
        link.receive(tamper(link.deliver(), " idle none 0000000000000000 ",
                            std::string(" idle none ") + last[used] + " "));
        link.client.poll(link.now);
        link.receive(link.deliver());
        assert(link.client.link() == Link::ready);
        assert(link.client.canStart() == (used == 0));
        if (used == 0) {
            const bool started = link.client.start(target, link.now);
            assert(started);
            assert(link.outbound.find(" 7fffffffffffffff 00000001 round ") != std::string::npos);
            link.receive(link.deliver());
            assert(link.client.state() == State::running);
            assert(!link.client.stop(link.client.visitId(), link.now));
        } else {
            const bool started2 = link.client.start(target, link.now);
            assert(!started2);
        }
    }
}

void missingFeatureIsIncompatible() {
    Loopback link;
    link.client.poll(link.now);
    link.receive(tamper(link.deliver(), " 03\n", " 02\n"));
    assert(link.client.link() == Link::incompatible);
    assert(link.client.pending() == Request::none);
}

void restartedBoardStartsNewIds() {
    Loopback link;
    link.handshake();
    link.outbound = "@01 123456789abcdef0 0000000000000001 00000001 start 020000000001 06\n";
    link.deliver();
    const airrounds::session::Target changed{{2, 0, 0, 0, 0, 2}, 6};
    const bool started = link.client.start(changed, link.now);
    assert(started);
    link.receive(link.deliver());
    assert(link.client.rejected() == Request::start);
    assert(link.client.link() == Link::connecting);

    // The board restarts. The old rejection and mutation IDs belong to the old boot.
    Visit restartedVisit;
    Protocol restarted(restartedVisit, boot + 1);
    link.target = &restarted;
    link.client.poll(link.now);
    link.receive(link.deliver());
    assert(link.client.link() == Link::lost);
    link.now += 300;
    link.handshake();
    assert(link.client.rejected() == Request::none);
    const bool started2 = link.client.start(target, link.now);
    assert(started2);
    assert(link.outbound.find(" 0000000000000001 00000001 round ") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.state() == State::running && restartedVisit.starts == 1);
}

void newCommandClearsTheRejection() {
    Loopback link;
    link.handshake();
    link.outbound = "@01 123456789abcdef0 0000000000000001 00000001 start 020000000001 06\n";
    link.deliver();
    const airrounds::session::Target changed{{2, 0, 0, 0, 0, 2}, 6};
    const bool started = link.client.start(changed, link.now);
    assert(started);
    link.receive(link.deliver());
    assert(link.client.rejected() == Request::start);
    link.receive(statusReply(link));
    assert(link.client.rejected() == Request::start && link.client.link() == Link::ready);
    assert(link.client.stop(link.client.visitId(), link.now));
    assert(link.client.rejected() == Request::none);
}

void statusErrorDropsTheLink() {
    Loopback link;
    link.handshake();
    link.receive(tamper(statusReply(link), " ok ", " bad_request "));
    assert(link.client.link() == Link::lost);
    assert(link.client.rejected() == Request::none);
}

void startReplyMustNameTheCommand() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(target, link.now);
    assert(started);
    const auto reply = link.deliver();
    link.receive(tamper(reply, " 0000000000000001 03 ", " 0000000000000002 03 "));
    assert(link.client.pending() == Request::start);
    link.receive(tamper(reply, " ok 00000001 ", " ok 00000002 "));
    assert(link.client.pending() == Request::start);
    link.receive(reply);
    assert(link.client.state() == State::running);
}

void inconsistentRoundsAreIgnored() {
    {
        Loopback link;
        link.handshake();
        const bool started = link.client.start(twoPointProfile(), link.now);
        assert(started);
        link.receive(link.deliver());
        // A session must be idle exactly when its ID is zero.
        ignoresTamperedStatus(link, " 00000001 running ", " 00000000 running ");
        // A running round has a point left.
        auto reply = statusReply(link);
        link.receive(tamper(tamper(reply, "020000000001060", "020000000001061"), "0200000000020b0",
                            "0200000000020b1"));
        assert(link.client.pending() == Request::status);
        link.receive(reply);
        // Before an error, a point can only be saved or missed.
        link.visit.done = true;
        link.visit.outcome = Outcome::saved;
        link.board.poll();
        ignoresTamperedStatus(link, "020000000001062", "020000000001063");
        assert(link.client.round().results[0] == Outcome::saved);
        link.visit.done = true;
        link.visit.outcome = Outcome::not_observed;
        link.board.poll();
        link.receive(statusReply(link));
        assert(link.client.state() == State::complete);
        // A finished round keeps its state and every result.
        ignoresTamperedStatus(link, " complete saved ", " stopped saved ");
        ignoresTamperedStatus(link, "0200000000020b1", "0200000000020b2");
        assert(link.client.state() == State::complete);
        assert(link.client.round().results[1] == Outcome::not_observed);
    }
    {
        Loopback link;
        link.handshake();
        const bool started2 = link.client.start(twoPointProfile(), link.now);
        assert(started2);
        link.receive(link.deliver());
        link.visit.done = true;
        link.visit.outcome = Outcome::storage_error;
        link.board.poll();
        // The failed point carries the error. An error needs a finished point.
        reopenIgnores(link, "020000000001064", "020000000001063");
        reopenIgnores(link, "020000000001064", "020000000001060");
        assert(link.client.state() == State::error);
    }
    {
        Loopback link;
        link.handshake();
        const bool started3 = link.client.start(twoPointProfile(), link.now);
        assert(started3);
        link.receive(link.deliver());
        link.visit.outcome = Outcome::not_observed;
        assert(link.client.stop(link.client.visitId(), link.now));
        link.receive(link.deliver());
        assert(link.client.state() == State::stopped);
        // A stopped round needs a finished point.
        reopenIgnores(link, "020000000001061", "020000000001060");
    }
}

void interruptionNeedsAMissedPoint() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool started = link.client.start(twoPointProfile(), link.now);
    assert(started);
    link.receive(link.deliver());
    // Stop cuts the first visit short.
    link.visit.outcome = Outcome::not_observed;
    assert(link.client.stop(link.client.visitId(), link.now));
    link.receive(link.deliver());
    const auto reply = statusReply(link);
    assert(reply.find(" interrupted 1 ") != std::string::npos);
    link.receive(reply);
    assert(link.client.round().interruption == VisitInterruption::yes);
    // An interruption needs a missed point before it.
    reopenIgnores(link, "020000000001061", "020000000001060");
    assert(link.client.round().interruption == VisitInterruption::yes);
}

void savingPointCanStop() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(twoPointProfile(), link.now);
    assert(started);
    link.receive(link.deliver());
    link.visit.done = true;
    link.board.poll();
    link.receive(statusReply(link));
    assert(link.client.state() == State::finalizing && link.client.round().next() == 0);
    assert(link.client.canStop());
}

void restartedBoardReusesTheSessionNumber() {
    Loopback link;
    link.handshake();
    const bool started = link.client.start(twoPointProfile(), link.now);
    assert(started);
    link.receive(link.deliver());
    // The board restarts, and another client starts session 1 there with another point.
    Visit restartedVisit;
    Protocol restarted(restartedVisit, boot + 1);
    link.outbound = "@01 123456789abcdef1 0000000000000001 00000001 round 020000000009 06\n";
    assert(link.deliverTo(restarted).find(" ok ") != std::string::npos);
    link.target = &restarted;
    link.client.poll(link.now + 350);
    link.receive(link.deliver());
    assert(link.client.link() == Link::lost);
    link.now += 650;
    link.handshake();
    assert(link.client.visitId().matches({boot + 1, 1}));
    assert(link.client.round().profile.size() == 1);
}

void replyDetailsMustMatchTheRead() {
    {
        Loopback link;
        link.handshake();
        const bool started = link.client.start(target, link.now);
        assert(started);
        link.receive(link.deliver());
        ignoresTamperedStatus(link, " 03 aps 020000000001060\n", " 03\n");
    }
    {
        Loopback link;
        link.visit.journalSupported = true;
        link.handshake();
        const bool started2 = link.client.start(target, link.now);
        assert(started2);
        link.receive(link.deliver());
        ignoresTamperedStatus(link, " journal none aps ", " aps ");
    }
    {
        TestScan scanner;
        Loopback link(&scanner);
        link.handshake();
        ignoresTamperedStatus(link, " interrupted 0 mode 00 aps", " aps");
    }
    // A version field belongs to the firmware read only. It can follow the features of a
    // reply that carries no other details: a legacy status, a hello, or a scan mutation.
    {
        Loopback link;
        link.handshake(false); // The client reads plain status, so the reply ends at features.
        ignoresTamperedStatus(link, " 03\n", " 03 firmware 0.1\n");
    }
    {
        Loopback link;
        link.client.poll(link.now);
        const auto hello = link.deliver();
        link.receive(tamper(hello, " 03\n", " 03 firmware 0.1\n"));
        assert(link.client.pending() == Request::hello);
        link.receive(hello);
        assert(link.client.pending() == Request::none);
    }
    {
        TestScan scanner;
        Loopback link(&scanner);
        link.handshake();
        const bool scanning = link.client.scan(link.now);
        assert(scanning);
        const auto reply = link.deliver();
        link.receive(tamper(reply, " 3b\n", " 3b firmware 0.1\n"));
        assert(link.client.pending() == Request::scan);
        link.receive(reply);
        assert(link.client.pending() == Request::none);
    }
}

// R5 reply parsing: the modes list, the mode marker, result digit 5, and the absence_confirmed
// wire name.
void captureModeParsing() {
    const std::string head = "!01 123456789abcdef0 8000000000000001 00000000 ok 00000000 idle none "
                             "0000000000000000 ";
    Reply reply;
    // The modes list parses under bit 5 (3b).
    assert(readReply((head + "3b modes 02 00 01\n").c_str(), reply) && reply.hasModes &&
           reply.modeCount == 2 && reply.modeIds[0] == 0 && reply.modeIds[1] == 1);
    // Without bit 5 the modes marker is rejected.
    assert(!readReply((head + "1b modes 02 00 01\n").c_str(), reply));
    // A count above 8, a repeated ID, or a trailing field rejects the reply.
    assert(!readReply((head + "3b modes 09 00 01 02 03 04 05 06 07 08\n").c_str(), reply));
    assert(!readReply((head + "3b modes 02 01 01\n").c_str(), reply));
    assert(!readReply((head + "3b modes 01 00 aps\n").c_str(), reply));

    // round_status_mode parses the mode marker before aps and accepts result digit 5.
    assert(readReply((head + "3b interrupted 0 mode 01 aps 020000000001065\n").c_str(), reply) &&
           reply.hasMode && reply.mode == 1 &&
           reply.round.results[0] == Outcome::absence_confirmed);
    // A round reply without the mode marker rejects digit 5 and keeps the digit-4 ceiling.
    assert(!readReply((head + "3b aps 020000000001065\n").c_str(), reply));
    assert(readReply((head + "3b aps 020000000001062\n").c_str(), reply) &&
           reply.round.results[0] == Outcome::saved);

    assert(std::string(wireName(Outcome::absence_confirmed)) == "absence_confirmed");
}

// An EAPOL round: the mode tail on the round line, the reported mode, and a 300-second round that
// keeps the link up.
void captureModeClientRound() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    airrounds::session::Profile one;
    const bool profileAdded = one.add(target);
    assert(profileAdded);
    const bool started = link.client.start(one, link.now, 0x01);
    assert(started);
    assert(link.outbound.find(" mode 01\n") != std::string::npos);
    link.receive(link.deliver());
    link.receive(statusReply(link));
    assert(link.client.reportedMode() == 0x01);
    // The request timeout and status poll are per request, not per round, so a long round holds.
    for (int cycle = 0; cycle < 900; ++cycle) { // 900 * 350 ms is over 300 seconds.
        link.now += 350;
        link.client.poll(link.now);
        if (!link.outbound.empty()) {
            link.receive(link.deliver());
        }
        assert(link.client.link() == Link::ready);
    }
}

// A bit-7 board makes the client advertise the Flipper destination. A Flipper-destination round
// carries a dest 1 tail, and the board accepts it.
void flipperDestinationSendsTheTail() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.handshake();
    assert(link.client.supportsFlipperCapture());

    airrounds::session::Profile one;
    const bool profileAdded = one.add(target);
    assert(profileAdded);
    const bool started = link.client.start(one, link.now, 0x00, captureDestFlipper);
    assert(started);
    assert(link.outbound.find(" dest 1\n") != std::string::npos);
    const auto reply = link.deliver();
    assert(reply.find(" ok ") != std::string::npos && reply.find(" running ") != std::string::npos);
    link.receive(reply);
    assert(link.client.link() == Link::ready);

    // A board round omits the tail, so a board destination keeps the plain line.
    TestScan plainScan;
    Loopback board(&plainScan);
    board.visit.flipperCapture = true;
    board.handshake();
    airrounds::session::Profile two;
    const bool added = two.add(target);
    assert(added);
    const bool boardStarted = board.client.start(two, board.now, 0x00, captureDestBoard);
    assert(boardStarted);
    assert(board.outbound.find(" dest ") == std::string::npos);
}

// The longest start frame carries a full profile and both tails: a Flipper-destination round in a
// non-Beacon mode. It must stay inside frameCapacity, or sendFrame writes past its stack buffer and
// the board cannot receive the line.
void flipperRoundFitsTheFrameBudget() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.handshake();

    airrounds::session::Profile full;
    for (uint8_t index = 1; index <= airrounds::session::Profile::capacity; ++index) {
        const bool added = full.add({{2, 0, 0, 0, 0, index}, 6});
        assert(added);
    }
    assert(full.size() == airrounds::session::Profile::capacity);

    const bool started = link.client.start(full, link.now, 0x01, captureDestFlipper);
    assert(started);
    assert(link.outbound.find(" mode 01") != std::string::npos);
    assert(link.outbound.find(" dest 1\n") != std::string::npos);
    assert(link.outbound.size() <= frameCapacity);
}

// Drive a started Flipper-destination round to the end: observe, finalize, and run the client until
// its request queue drains or the round leaves finalizing. Returns the last board state the client
// holds.
void runPullRound(Loopback& link) {
    link.visit.done = true;
    link.board.poll();
    for (int cycle = 0; cycle < 60 && (link.client.state() == State::running ||
                                       link.client.state() == State::finalizing);
         ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        if (!link.outbound.empty()) {
            link.receive(link.deliver());
        }
    }
}

using DiskEntry = std::pair<const std::string, std::vector<unsigned char>>;

bool isCaptureFile(const DiskEntry& entry) {
    return entry.first.find("/captures/visit-") != std::string::npos &&
           entry.first.rfind(".pcap") == entry.first.size() - 5;
}

bool isSessionLog(const DiskEntry& entry) {
    return entry.first.find("/captures/session-") != std::string::npos &&
           entry.first.rfind(".log") == entry.first.size() - 4;
}

bool capturePublished(const Loopback& link, size_t& size) {
    const auto found =
        std::find_if(link.storage.files.begin(), link.storage.files.end(), isCaptureFile);
    if (found == link.storage.files.end()) {
        return false;
    }
    size = found->second.size();
    return true;
}

// A Flipper-destination round pulls the staged capture, verifies the seal, publishes the file under
// captures/, and acks ok, so the board saves the point.
void flipperCapturePullPublishesTheFile() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.handshake();
    assert(link.client.supportsFlipperCapture());

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    assert(link.client.state() == State::running);

    runPullRound(link);
    assert(link.client.state() == State::complete);
    assert(link.client.outcome() == Outcome::saved);

    size_t size = 0;
    assert(capturePublished(link, size));
    assert(size == link.visit.pcap.size());
    // The staging file is renamed away, not left behind.
    assert(link.storage.files.count(APP_DATA_PATH("captures/pull.part")) == 0);
}

// A card that corrupts the written bytes fails the seal check, so the client acks err and the board
// marks the point a storage error. No .pcap is published.
void flipperCaptureCrcMismatchFailsThePoint() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.storage.damageWrite = [](std::vector<unsigned char>& stored) {
        if (!stored.empty()) {
            stored.back() ^= 0xffU;
        }
    };
    link.handshake();

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());

    runPullRound(link);
    assert(link.client.state() == State::error);
    assert(link.client.outcome() == Outcome::storage_error);

    size_t size = 0;
    assert(!capturePublished(link, size));
    assert(link.storage.files.count(APP_DATA_PATH("captures/pull.part")) == 0);
}

// A link lost mid-pull drops the partial file. After the board reconnects, a fresh
// round_status_mode restarts the pull from the seal, and the capture still publishes.
void flipperCapturePullSurvivesALostLink() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap(160); // 200 bytes: three full chunks and an 8-byte last one.
    link.handshake();

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());

    // Finalize and run one capture_read, then drop the link before the seal.
    link.visit.done = true;
    link.board.poll();
    link.now += 350;
    link.client.poll(link.now); // round_status_mode -> starts the pull
    link.board.poll();
    link.receive(link.deliver());
    link.now += 350;
    link.client.poll(link.now); // first capture_read
    assert(link.outbound.find(" capture_read 0000\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.storage.files.count(APP_DATA_PATH("captures/pull.part")) == 1);
    link.now += 350;
    link.client.poll(link.now); // second capture_read
    assert(link.outbound.find(" capture_read 0040\n") != std::string::npos);
    link.outbound.clear(); // the reply never arrives
    link.now += 1001;
    link.client.poll(link.now);
    assert(link.client.link() == Link::lost);
    // The lost link drops the partial file at once; the pull restarts from offset 0.
    assert(link.storage.files.count(APP_DATA_PATH("captures/pull.part")) == 0);

    // Reconnect to the same board and let the pull finish.
    link.now += 1000;
    link.client.poll(link.now);
    link.receive(link.deliver()); // hello
    for (int cycle = 0; cycle < 60 && link.client.state() != State::complete; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        if (!link.outbound.empty()) {
            link.receive(link.deliver());
        }
    }
    assert(link.client.state() == State::complete);
    assert(link.client.outcome() == Outcome::saved);
    size_t size = 0;
    assert(capturePublished(link, size));
    assert(size == link.visit.pcap.size());
}

const std::string* journalText(const Loopback& link) {
    const auto found =
        std::find_if(link.storage.files.begin(), link.storage.files.end(), isSessionLog);
    if (found == link.storage.files.end()) {
        return nullptr;
    }
    static std::string text;
    text.assign(found->second.begin(), found->second.end());
    return &text;
}

// A Flipper round that ends before any status poll still gets its journal, because the accepted
// Start names the round; a later board round in the same boot writes none.
void flipperJournalFollowsTheStartedRound() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.handshake();
    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    // Nothing is staged, so the board ends the round as soon as the point finishes.
    link.visit.outcome = Outcome::not_observed;
    link.visit.done = true;
    link.board.poll();
    for (int cycle = 0; cycle < 6 && link.client.state() == State::running; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        link.receive(link.deliver());
    }
    assert(link.client.state() == State::complete);
    const auto journals = [&link] {
        return std::count_if(link.storage.files.begin(), link.storage.files.end(), isSessionLog);
    };
    assert(journals() == 1);

    link.now += 350;
    assert(link.client.start(one, link.now, 0x00, captureDestBoard));
    link.receive(link.deliver());
    link.visit.outcome = Outcome::saved;
    link.visit.done = true;
    link.board.poll();
    for (int cycle = 0; cycle < 6 && link.client.state() == State::running; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        link.receive(link.deliver());
    }
    assert(link.client.state() == State::complete && link.client.visitId().session == 2);
    assert(journals() == 1);
}

// A bit-7 board that lacks capture modes (bit 5) cannot report the dest marker the pull follows,
// so the client keeps the board card for it.
void flipperCaptureNeedsCaptureModes() {
    Loopback link;
    link.visit.flipperCapture = true;
    link.handshake();
    assert(!link.client.supportsFlipperCapture());
}

// A card read the board refuses as busy is read again once a status shows the board idle, so a
// reconnect during a round does not leave the card state unknown for the rest of the boot.
void busyCardReadRetriesWhenIdle() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.selfTest = true;
    link.visit.mounted = false;
    link.client.poll(link.now);
    link.receive("ROM: reset" + link.deliver()); // hello
    bool refused = false;
    for (int cycle = 0; cycle < 12 && link.client.link() != Link::ready; ++cycle) {
        link.client.poll(link.now);
        const bool card = link.outbound.find(" card\n") != std::string::npos;
        auto reply = link.deliver();
        if (card && !refused) {
            reply = tamper(tamper(reply, " card 0", ""), " ok ", " busy ");
            refused = true;
        }
        link.receive(reply);
    }
    assert(refused && link.client.link() == Link::ready);
    assert(link.client.cardState() == BoardCard::reading);
    assert(!link.client.cardMissing());
    // Start waits for the owed card read, which decides the destination.
    assert(!link.client.canStart());
    // The idle status lifts the deferral; the next cycle reads the card.
    link.now += 350;
    link.client.poll(link.now);
    assert(link.outbound.find(" card\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.cardState() == BoardCard::absent);
    assert(link.client.canStart());
}

// The self-test mounts the card again, so its microSD result replaces the connect-time state.
void selfTestRefreshesTheCardState() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.selfTest = true;
    link.visit.mounted = true;
    link.handshake();
    assert(link.client.cardState() == BoardCard::present);
    link.visit.selfTestResult = {CheckResult::fail, CheckResult::pass, CheckResult::blocked,
                                 CheckResult::blocked};
    link.client.runSelfTest();
    for (int cycle = 0; cycle < 6 && link.client.selfTestRun() != SelfTestRun::done; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.receive(link.deliver());
    }
    assert(link.client.selfTestRun() == SelfTestRun::done);
    assert(link.client.cardState() == BoardCard::absent && link.client.cardMissing());
}

// A capture_ack the board rejects after an ok verdict (its pull deadline expired) withdraws the
// published capture, so a point the board records as a storage error leaves no sealed file.
void rejectedAckWithdrawsTheCapture() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.handshake();

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    link.visit.done = true;
    link.board.poll();
    bool rejected = false;
    for (int cycle = 0; cycle < 30 && !rejected; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        const bool ack = link.outbound.find(" capture_ack ") != std::string::npos;
        if (ack) {
            size_t size = 0;
            assert(capturePublished(link, size)); // published before the ack goes out
            // The board's 15 s pull deadline passes before the ack arrives, so it rejects it.
            link.visit.clockUs += 16000000;
            link.board.poll();
        }
        const auto reply = link.deliver();
        if (ack) {
            assert(reply.find(" bad_request ") != std::string::npos);
            rejected = true;
        }
        link.receive(reply);
    }
    assert(rejected);
    size_t size = 0;
    assert(!capturePublished(link, size));
    for (int cycle = 0; cycle < 6 && link.client.state() != State::error; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.receive(link.deliver());
    }
    assert(link.client.state() == State::error);
    assert(link.client.outcome() == Outcome::storage_error);
    // The journal does not credit the withdrawn file with its byte count.
    for (int cycle = 0; cycle < 6 && journalText(link) == nullptr; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.receive(link.deliver());
    }
    const std::string* journal = journalText(link);
    assert(journal != nullptr && journal->find(" verified_file_size=0 ") != std::string::npos);
}

// An ok ack lost with the link while the board's pull deadline expires leaves the board recording a
// storage error. After the reconnect the client withdraws the capture it published for that point.
void lostAckWithdrawsTheCapture() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.handshake();

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    link.visit.done = true;
    link.board.poll();
    bool lost = false;
    for (int cycle = 0; cycle < 30 && !lost; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        if (link.outbound.find(" capture_ack ") != std::string::npos) {
            link.outbound.clear(); // the ack never reaches the board
            lost = true;
        } else {
            link.receive(link.deliver());
        }
    }
    assert(lost);
    size_t size = 0;
    assert(capturePublished(link, size));
    link.now += 1001;
    link.client.poll(link.now);
    assert(link.client.link() == Link::lost);
    link.visit.clockUs += 16000000; // the board's 15 s pull deadline passes
    link.board.poll();
    for (int cycle = 0; cycle < 12 && link.client.state() != State::error; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        if (!link.outbound.empty()) {
            link.receive(link.deliver());
        }
    }
    assert(link.client.state() == State::error);
    assert(link.client.outcome() == Outcome::storage_error);
    assert(!capturePublished(link, size));
    const std::string* journal = journalText(link);
    assert(journal != nullptr && journal->find(" verified_file_size=0 ") != std::string::npos);
}

// A card read refused busy during a running round is not retried while the round runs, and is read
// once the round ends.
void busyCardReadWaitsForTheRound() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.selfTest = true;
    link.visit.mounted = true;
    link.handshake();
    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now));
    link.receive(link.deliver());
    assert(link.client.state() == State::running);
    link.visit.mounted = false;
    // Lose the link mid-round; the reconnect reads the card and the running round refuses it.
    link.now += 350;
    link.client.poll(link.now);
    link.outbound.clear();
    link.now += 1001;
    link.client.poll(link.now);
    assert(link.client.link() == Link::lost);
    unsigned cardReads = 0;
    for (int cycle = 0; cycle < 12; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        cardReads += link.outbound.find(" card\n") != std::string::npos ? 1U : 0U;
        if (!link.outbound.empty()) {
            link.receive(link.deliver());
        }
    }
    assert(cardReads == 1 && link.client.state() == State::running);
    assert(link.client.cardState() == BoardCard::reading);
    // The round ends; the next cycles read the card once and learn it is gone.
    link.visit.outcome = Outcome::saved;
    link.visit.done = true;
    link.board.poll();
    for (int cycle = 0; cycle < 12 && link.client.cardState() == BoardCard::reading; ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        cardReads += link.outbound.find(" card\n") != std::string::npos ? 1U : 0U;
        if (!link.outbound.empty()) {
            link.receive(link.deliver());
        }
    }
    assert(cardReads == 2 && link.client.cardState() == BoardCard::absent);
    assert(link.client.canStart());
}

// A journal already on the card for the session is kept, not overwritten. Firmware from before the
// marker fix sends dest 1 after the round ends too, so an app relaunched then would write a journal
// with no pulled sizes over the one the pulling client wrote.
void existingJournalIsKept() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.handshake();
    const char* path = APP_DATA_PATH("captures/session-123456789abcdef0-00000001.log");
    link.storage.files[path] = {'k', 'e', 'p', 't'};

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    runPullRound(link);
    assert(link.client.state() == State::complete);
    assert(link.client.visitId().session == 1);
    assert((link.storage.files.at(path) == std::vector<unsigned char>{'k', 'e', 'p', 't'}));
    assert(link.storage.files.count(APP_DATA_PATH("captures/session.log.part")) == 0);
    assert(link.client.journalState() != JournalState::failed);
}

// A journal the Flipper card cannot hold reports failed, so the result screen shows the session log
// failure as it does for a board journal.
void flipperJournalFailureIsReported() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.storage.capacity = 100; // the 44-byte capture fits; the journal does not
    link.handshake();

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    runPullRound(link);
    assert(link.client.state() == State::complete);
    assert(link.client.outcome() == Outcome::saved);
    assert(link.client.journalState() == JournalState::failed);
    assert(link.storage.files.count(APP_DATA_PATH("captures/session.log.part")) == 0);
}

// A finished Flipper round writes one session journal recording the version, state, outcome, and
// the per-point capture with its verified byte count and filename.
void flipperCaptureWritesTheJournal() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.client.setAppVersion("9.9");
    link.handshake();

    airrounds::session::Profile one;
    assert(one.add(target));
    assert(link.client.start(one, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    runPullRound(link);
    assert(link.client.state() == State::complete);

    const std::string* journal = journalText(link);
    assert(journal != nullptr);
    assert(journal->find("format=airrounds-session-flipper-v1 dest=flipper\n") == 0);
    assert(journal->find("app=9.9 ") != std::string::npos);
    // The client reads the firmware after hello, so the journal never records it unknown.
    assert(journal->find("firmware=unknown") == std::string::npos);
    assert(journal->find(" state=complete outcome=saved points=1\n") != std::string::npos);
    assert(journal->find("point=1 ") != std::string::npos);
    assert(journal->find(" outcome=saved verified_file_size=44 pcap=visit-") != std::string::npos);
    // The staging file does not survive the publish.
    assert(link.storage.files.count(APP_DATA_PATH("captures/session.log.part")) == 0);
}

// A two-point Flipper round pulls a capture per point. Each file carries its one-based slot in the
// name, and the journal records both points with their byte counts.
void flipperCaptureTwoPointRound() {
    TestScan scanner;
    Loopback link(&scanner);
    link.visit.flipperCapture = true;
    link.visit.stageValidPcap();
    link.handshake();

    airrounds::session::Profile two;
    assert(two.add(target));
    assert(two.add({{2, 0, 0, 0, 0, 2}, 6}));
    assert(link.client.start(two, link.now, 0x00, captureDestFlipper));
    link.receive(link.deliver());
    assert(link.client.state() == State::running);

    // Both points observe and finalize; the round ends only after the second capture is acked. Each
    // Start resets observationDone, so keep every point observed through the round.
    for (int cycle = 0; cycle < 160 && (link.client.state() == State::running ||
                                        link.client.state() == State::finalizing);
         ++cycle) {
        link.visit.done = true;
        link.board.poll();
        link.now += 350;
        link.client.poll(link.now);
        link.board.poll();
        if (!link.outbound.empty()) {
            link.receive(link.deliver());
        }
    }
    assert(link.client.state() == State::complete);
    assert(link.client.outcome() == Outcome::saved);

    // Two distinct capture files, each tagged with its slot.
    const auto captures =
        std::count_if(link.storage.files.begin(), link.storage.files.end(), isCaptureFile);
    assert(captures == 2);
    assert(link.storage.files.count(APP_DATA_PATH("captures/pull.part")) == 0);

    const std::string* journal = journalText(link);
    assert(journal != nullptr);
    assert(journal->find(" points=2\n") != std::string::npos);
    assert(journal->find("point=1 ") != std::string::npos);
    assert(journal->find("point=2 ") != std::string::npos);
    assert(journal->find("-01.pcap") != std::string::npos);
    assert(journal->find("-02.pcap") != std::string::npos);
}

// A modes read that times out or is rejected keeps the link up and leaves the choice pending; a
// later retry learns the list without starving the status poll.
void captureModeModesFailure() {
    TestScan scanner;
    Loopback link(&scanner);
    link.client.poll(link.now);
    link.receive(link.deliver()); // hello
    link.client.poll(link.now);
    assert(link.outbound.find(" modes\n") != std::string::npos);
    link.outbound.clear(); // Drop the request: the modes read times out.
    link.now += 1000;
    link.client.poll(link.now); // The timeout clears the pending modes read.
    assert(link.client.modesPending());
    link.client.poll(link.now); // The status poll runs next.
    assert(link.outbound.find(" round_status_mode\n") != std::string::npos);
    link.receive(link.deliver());
    assert(link.client.link() == Link::ready && link.client.modesPending());
    // Retry until the list is learned; reject the first modes reply, accept the next.
    bool rejectedOnce = false;
    for (int cycle = 0; cycle < 12 && link.client.modesPending(); ++cycle) {
        link.now += 350;
        link.client.poll(link.now);
        const bool isModes = link.outbound.find(" modes\n") != std::string::npos;
        auto reply = link.deliver();
        if (isModes && !rejectedOnce) {
            reply = tamper(reply, " ok ", " bad_request ");
            rejectedOnce = true;
        }
        link.receive(reply);
        assert(link.client.link() == Link::ready);
    }
    assert(rejectedOnce && !link.client.modesPending());
    assert(link.client.boardModeCount() == 2 && link.client.boardModeIds()[1] == 0x01);
}

// A confirmed absence (digit 5) in a round_status_mode reply is accepted, and a later round_stop
// reply in the old encoding keeps the confirmed absence and the link.
void captureModeDigitFiveFlow() {
    TestScan scanner;
    Loopback link(&scanner);
    link.handshake();
    const bool started = link.client.start(twoPointProfile(), link.now, 0x01);
    assert(started);
    link.receive(link.deliver());
    // Point 0 saves; point 1 keeps running.
    link.visit.outcome = Outcome::saved;
    link.visit.done = true;
    link.board.poll();
    link.visit.done = false;
    auto reply = statusReply(link);
    // Tamper point 0 to a confirmed absence; the client accepts it under the mode marker.
    link.receive(tamper(reply, "020000000001062", "020000000001065"));
    assert(link.client.round().results[0] == Outcome::absence_confirmed);
    assert(link.client.link() == Link::ready);
    // Stop: the round_stop reply carries the old encoding, but the snapshot keeps digit 5.
    const bool stopped = link.client.stop(link.client.visitId(), link.now);
    assert(stopped);
    link.receive(link.deliver());
    assert(link.client.link() == Link::ready);
    assert(link.client.round().results[0] == Outcome::absence_confirmed);
}

} // namespace

int main() try {
    stopAndSave();
    lostStartAndResume();
    newCommandAfterDroppedWrite();
    stopKeepsTheSelectedVisit();
    commandRejectionStaysVisible();
    freshStatusAfterReturn();
    noMutationWithoutCompatibleStatus();
    loseStopReplyDuringSave();
    roundStopWhileSavingAndReconnect();
    roundRepliesKeepTheRequestedProfile();
    roundRepliesKeepFinishedResults();
    nextRoundCanUseAnotherProfile();
    singlePointKeepsItsAddressAfterReopenAndStop();
    oldFirmwareKeepsSingleVisit();
    journalFailureKeepsTheCaptureResult();
    wrongBootDropsTheLink();
    lastSessionIdBlocksStart();
    scanReadsEveryRow();
    emptyScanCompletes();
    scanRowsMustArriveInOrder();
    scanRepliesMustMatchTheRequest();
    scanRejectionIsAnError();
    noScanWithoutBoardSupport();
    cancelBeforeScanReply();
    cancelDuringScanRead();
    cancelAfterScanReply();
    lostLinkEndsTheScan();
    secondScanStartsOver();
    scanRowsNeedDistinctAddresses();
    scanStopUsesAnIdAboveOtherClients();
    failedScanDropsTheCancel();
    finishedScanSurvivesLinkLoss();
    cancelDoesNotOutliveTheLink();
    refreshKeepsTheCommandOnTheWire();
    requestTimeout();
    damagedLinesAreDropped();
    mutationIdsRunOut();
    missingFeatureIsIncompatible();
    restartedBoardStartsNewIds();
    newCommandClearsTheRejection();
    statusErrorDropsTheLink();
    startReplyMustNameTheCommand();
    inconsistentRoundsAreIgnored();
    interruptionNeedsAMissedPoint();
    savingPointCanStop();
    restartedBoardReusesTheSessionNumber();
    replyDetailsMustMatchTheRead();
    firmwareIsReadOnDemand();
    olderBoardHasNoFirmwareRead();
    firmwareIsReadAgainAfterALostLink();
    badFirmwareReplyKeepsTheLink();
    missingFirmwareReplyKeepsTheLink();
    captureModeParsing();
    captureModeClientRound();
    captureModeModesFailure();
    captureModeDigitFiveFlow();
    flipperDestinationSendsTheTail();
    flipperRoundFitsTheFrameBudget();
    flipperCapturePullPublishesTheFile();
    flipperCaptureCrcMismatchFailsThePoint();
    flipperCapturePullSurvivesALostLink();
    flipperCaptureWritesTheJournal();
    flipperCaptureTwoPointRound();
    flipperCaptureNeedsCaptureModes();
    busyCardReadRetriesWhenIdle();
    selfTestRefreshesTheCardState();
    rejectedAckWithdrawsTheCapture();
    lostAckWithdrawsTheCapture();
    busyCardReadWaitsForTheRound();
    flipperJournalFollowsTheStartedRound();
    existingJournalIsKept();
    flipperJournalFailureIsReported();
    std::cout << "Flipper client checks passed\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return EXIT_FAILURE;
}
