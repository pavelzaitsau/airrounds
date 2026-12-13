#pragma once

#include <inttypes.h>
#include <stdio.h>

#include "firmware_version.h"
#include "passive_round.h"

namespace airrounds {
namespace uart {

class Protocol {
public:
    enum : size_t { replyCapacity = wireReplyCapacity };

    Protocol(VisitBackend& visit, uint64_t bootId, ScanBackend* scan = nullptr)
        : round_(visit), boot_(bootId), scan_(scan) {}

    bool receive(TimedByte byte, char (&reply)[replyCapacity]) {
        if (!reader_.push(byte)) {
            return false;
        }
        Fields fields(reader_.body());
        Envelope request;
        if (!request.read(fields)) {
            return false;
        }
        const Field verb = fields.take();
        const bool hello = verb.is("hello");
        size_t scanIndex = 0;
        uint32_t captureOffset = 0;
        const Code code = dispatch(request, verb, fields, scanIndex, captureOffset);
        // A rejection must keep the IDs from the request it rejected.
        const auto replyVersion = static_cast<unsigned>(hello ? version : request.wireVersion);
        const uint64_t replyBoot = hello ? boot_ : request.key.boot;
        const auto advertised =
            features | (round_.supportsJournal() ? sessionJournalFeature : 0U) |
            (round_.supportsSelfTest() ? selfTestFeature : 0U) |
            (round_.supportsFlipperCapture() ? flipperCaptureFeature : 0U) |
            (scan_ != nullptr ? scanFeature | roundDetailFeature | captureModeFeature : 0U);
        const int count = snprintf(reply, sizeof(reply),
                                   "!%02x %016" PRIx64 " %016" PRIx64 " %08" PRIx64 " %s %08" PRIx32
                                   " %s %s %016" PRIx64 " %02x",
                                   replyVersion, replyBoot, request.key.request, request.key.scope,
                                   wireName(code), session_, wireName(round_.state()),
                                   wireName(round_.outcome()), lastMutation_, advertised);
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply)) {
            return false;
        }
        size_t used = static_cast<size_t>(count);
        if (code == Code::ok && verb.is("scan_read") && !appendScan(reply, used, scanIndex)) {
            return false;
        }
        if (code == Code::ok && verb.is("capture_read")) {
            // A valid read resets the inactivity deadline, then serves the chunk or the seal.
            round_.capturePulled();
            if (!appendCapture(reply, used, captureOffset)) {
                return false;
            }
        }
        if (code == Code::ok && verb.is("firmware") && !appendFirmware(reply, used)) {
            return false;
        }
        if (code == Code::ok && verb.is("modes") && !appendModes(reply, used)) {
            return false;
        }
        if (code == Code::ok && verb.is("card") && !appendCard(reply, used)) {
            return false;
        }
        if (code == Code::ok && verb.is("selftest") && !appendSelfTest(reply, used)) {
            return false;
        }
        return finishReply(reply, used, verb, code);
    }

    void poll() {
        if (scan_ != nullptr) {
            scan_->pollScan();
        }
        round_.poll();
    }

private:
    bool scanning() const { return scan_ != nullptr && scan_->scanState() == ScanState::running; }

    bool validScanId(Fields& fields) const {
        uint64_t id = 0;
        return fields.take().hex(16, id) && id != 0 && id == scanId_;
    }

    // Writes count bytes as lowercase hex. The caller reserves the 2*count bytes first.
    static void appendHex(char (&reply)[replyCapacity], size_t& used, const uint8_t* bytes,
                          size_t count) {
        constexpr char digits[] = "0123456789abcdef";
        for (size_t index = 0; index < count; ++index) {
            reply[used++] = digits[bytes[index] >> 4U];
            reply[used++] = digits[bytes[index] & 0x0fU];
        }
    }

    bool appendScan(char (&reply)[replyCapacity], size_t& used, size_t index) const {
        if (scan_ == nullptr) {
            return false;
        }
        const auto state = scan_->scanState();
        const auto count = state == ScanState::complete ? scan_->scanList().size() : 0;
        const int header =
            snprintf(reply + used, sizeof(reply) - used, " scan %s %02x %02x", wireName(state),
                     static_cast<unsigned>(count), static_cast<unsigned>(index));
        if (header <= 0 || static_cast<size_t>(header) >= sizeof(reply) - used) {
            return false;
        }
        used += static_cast<size_t>(header);
        if (count == 0) {
            return true;
        }
        const auto& entry = scan_->scanList()[index];
        const int target = snprintf(reply + used, sizeof(reply) - used, " %012" PRIx64 " %02x ",
                                    session::addressValue(entry.target),
                                    static_cast<unsigned>(entry.target.channel));
        if (target <= 0 || static_cast<size_t>(target) >= sizeof(reply) - used) {
            return false;
        }
        used += static_cast<size_t>(target);
        if (sizeof(reply) - used < entry.nameSize * 2 + 2) {
            return false;
        }
        if (entry.nameSize == 0) {
            reply[used++] = '-';
        }
        appendHex(reply, used, entry.name, entry.nameSize);
        return true;
    }

    // The capture_read reply. For an offset inside the staged capture, appends one chunk of up to
    // 64 raw bytes as hex (128 chars). For an offset at or past the size, appends the seal, so a
    // Flipper that reads to the end always gets the size and CRC to verify its file.
    bool appendCapture(char (&reply)[replyCapacity], size_t& used, uint32_t offset) const {
        const uint32_t size = round_.captureSize();
        if (offset >= size) {
            const int count =
                snprintf(reply + used, sizeof(reply) - used,
                         " capture_seal %08" PRIx32 " %08" PRIx32, size, round_.captureCrc());
            if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply) - used) {
                return false;
            }
            used += static_cast<size_t>(count);
            return true;
        }
        uint8_t chunk[64];
        const uint32_t remaining = size - offset;
        const size_t want =
            remaining < sizeof(chunk) ? static_cast<size_t>(remaining) : sizeof(chunk);
        const size_t got = round_.readCapture(offset, chunk, want);
        const int header =
            snprintf(reply + used, sizeof(reply) - used, " capture %04" PRIx32 " ", offset);
        if (header <= 0 || static_cast<size_t>(header) >= sizeof(reply) - used) {
            return false;
        }
        used += static_cast<size_t>(header);
        // Leave room for the hex pair of every byte and the two-byte reply terminator.
        if (sizeof(reply) - used < got * 2 + 2) {
            return false;
        }
        appendHex(reply, used, chunk, got);
        return true;
    }

    static bool appendFirmware(char (&reply)[replyCapacity], size_t& used) {
        const int count =
            snprintf(reply + used, sizeof(reply) - used, " firmware %s", firmwareVersion);
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply) - used) {
            return false;
        }
        used += static_cast<size_t>(count);
        return true;
    }

    // The board lists Beacon (00) and EAPOL (01), two hex digits each. The active build also lists
    // the active mode (02); the default build never does, so it stays provably receive-only.
    static bool appendModes(char (&reply)[replyCapacity], size_t& used) {
#ifdef AIRROUNDS_ACTIVE
        const int count =
            snprintf(reply + used, sizeof(reply) - used, " modes 03 %02x %02x %02x",
                     static_cast<unsigned>(beaconModeId), static_cast<unsigned>(eapolModeId),
                     static_cast<unsigned>(activeModeId));
#else
        const int count =
            snprintf(reply + used, sizeof(reply) - used, " modes 02 %02x %02x",
                     static_cast<unsigned>(beaconModeId), static_cast<unsigned>(eapolModeId));
#endif
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply) - used) {
            return false;
        }
        used += static_cast<size_t>(count);
        return true;
    }

    // card reports the microSD mount state; selftest runs the four board checks. Both run outside a
    // round, so a running round or a scan answers busy, and runSelfTest executes here.
    bool appendCard(char (&reply)[replyCapacity], size_t& used) {
        const int count = snprintf(reply + used, sizeof(reply) - used, " card %u",
                                   round_.cardMounted() ? 1U : 0U);
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply) - used) {
            return false;
        }
        used += static_cast<size_t>(count);
        return true;
    }

    bool appendSelfTest(char (&reply)[replyCapacity], size_t& used) {
        const SelfTest result = round_.runSelfTest();
        const int count =
            snprintf(reply + used, sizeof(reply) - used, " selftest %c%c%c%c", checkChar(result.sd),
                     checkChar(result.radio), checkChar(result.probe), checkChar(result.write));
        if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply) - used) {
            return false;
        }
        used += static_cast<size_t>(count);
        return true;
    }

    bool detailQuery(Field verb) const {
        return scan_ != nullptr && verb.is("round_status_detail");
    }

    // round_status_mode and the modes list read both need feature bit 5, which a board with a scan
    // advertises.
    bool modeStatusQuery(Field verb) const {
        return scan_ != nullptr && verb.is("round_status_mode");
    }

    bool modesListQuery(Field verb) const { return scan_ != nullptr && verb.is("modes"); }

    // A round may select only a mode the board lists. The default build does not list the active
    // mode, so it rejects a mode 02 tail with bad_request; only the active build accepts it.
    static bool knownMode(uint8_t modeId) {
        if (modeId == beaconModeId || modeId == eapolModeId) {
            return true;
        }
#ifdef AIRROUNDS_ACTIVE
        if (modeId == activeModeId) {
            return true;
        }
#endif
        return false;
    }

    bool journalQuery(Field verb) const {
        return round_.supportsJournal() &&
               (verb.is("round_status_log") || detailQuery(verb) || modeStatusQuery(verb));
    }

    // Appends journal, interrupted, the mode marker, and the dest marker, in that order, before
    // aps. Kept separate from finishReply so each stays under the clang-tidy cognitive-complexity
    // limit.
    bool appendRoundMarkers(char (&reply)[replyCapacity], size_t& used, bool journal, bool detail,
                            bool mode, bool dest) const {
        if (journal) {
            const auto count = snprintf(reply + used, sizeof(reply) - used, " journal %s",
                                        wireName(round_.journalState()));
            if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply) - used) {
                return false;
            }
            used += static_cast<size_t>(count);
        }
        if (detail) {
            char marker[] = " interrupted 0";
            if (sizeof(reply) - used < sizeof(marker)) {
                return false;
            }
            if (round_.status().interruption == VisitInterruption::yes) {
                marker[sizeof(marker) - 2] = '1';
            }
            memcpy(reply + used, marker, sizeof(marker));
            used += sizeof(marker) - 1;
        }
        if (mode) {
            // round_status_mode inserts mode <id> just before aps.
            const int count = snprintf(reply + used, sizeof(reply) - used, " mode %02x",
                                       static_cast<unsigned>(round_.status().mode));
            if (count <= 0 || static_cast<size_t>(count) >= sizeof(reply) - used) {
                return false;
            }
            used += static_cast<size_t>(count);
        }
        if (dest) {
            // A bit-7 board inserts dest 1 after mode for a running or finalizing Flipper-card
            // round, so a reconnected Flipper resumes the pull. Every other reply carries no
            // marker: an app without bit 7 reads aps right after mode, and any other field there
            // drops its link.
            const char marker[] = " dest 1";
            if (sizeof(reply) - used < sizeof(marker)) {
                return false;
            }
            memcpy(reply + used, marker, sizeof(marker));
            used += sizeof(marker) - 1;
        }
        return true;
    }

    bool appendAps(char (&reply)[replyCapacity], size_t& used) const {
        constexpr char marker[] = " aps";
        if (sizeof(reply) - used < sizeof(marker)) {
            return false;
        }
        memcpy(reply + used, marker, sizeof(marker));
        used += sizeof(marker) - 1;
        const auto& status = round_.status();
        for (size_t index = 0; index < status.profile.size(); ++index) {
            const auto& target = status.profile[index];
            const int count =
                snprintf(reply + used, sizeof(reply) - used, " %012" PRIx64 "%02x%x",
                         session::addressValue(target), static_cast<unsigned>(target.channel),
                         static_cast<unsigned>(status.results[index]));
            if (count != 16 || static_cast<size_t>(count) >= sizeof(reply) - used) {
                return false;
            }
            used += static_cast<size_t>(count);
        }
        return true;
    }

    bool finishReply(char (&reply)[replyCapacity], size_t used, Field verb, Code code) const {
        // A rejected reply carries no round fields: the longest round_status_mode reply fills the
        // budget, so a non-ok reply must leave aps, journal, interrupted, and mode off or overflow
        // wireReplyCapacity. See docs/handshake-and-deauth.md.
        const bool ok = code == Code::ok;
        const bool mode = ok && modeStatusQuery(verb);
        // The marker lasts only while the round runs or waits for its pull: an app without bit 7
        // that polls a board after a Flipper-destination round must not lose its link for good.
        const bool dest = mode && round_.supportsFlipperCapture() &&
                          round_.destination() == captureDestFlipper &&
                          (round_.state() == State::running || round_.state() == State::finalizing);
        const bool journal = ok && journalQuery(verb);
        const bool detail = ok && (detailQuery(verb) || mode);
        const bool aps = ok && (detail || journal || verb.is("round") || verb.is("round_status") ||
                                verb.is("round_stop"));
        if (!appendRoundMarkers(reply, used, journal, detail, mode, dest) ||
            (aps && !appendAps(reply, used))) {
            return false;
        }
        if (sizeof(reply) - used < 2) {
            return false;
        }
        reply[used] = '\n';
        reply[used + 1] = '\0';
        return true;
    }

    Code dispatch(const Envelope& request, Field verb, Fields& fields, size_t& scanIndex,
                  uint32_t& captureOffset) {
        if (request.wireVersion != version) {
            return Code::unsupported_version;
        }
        const auto scope = static_cast<uint32_t>(request.key.scope);
        const bool readRequest = (request.key.request & readRequestBit) != 0;
        if (verb.is("hello")) {
            return readRequest && request.key.boot == 0 && scope == 0 && fields.atEnd()
                       ? Code::ok
                       : Code::bad_request;
        }
        if (request.key.boot != boot_) {
            return Code::wrong_boot;
        }
        if (readRequest) {
            return readCommand(verb, scope, fields, scanIndex, captureOffset);
        }
        const bool starts = verb.is("start") || verb.is("round");
        const bool scanMutation = scan_ != nullptr && (verb.is("scan") || verb.is("scan_stop"));
        const bool captureAck = round_.supportsFlipperCapture() && verb.is("capture_ack");
        if (!starts && !verb.is("stop") && !verb.is("round_stop") && !scanMutation && !captureAck) {
            return Code::bad_request;
        }
        return mutate(request.key, verb, starts, fields);
    }

    // Every read command. An unknown read verb, or a read on a board without the feature it needs,
    // falls through to bad_request, as it did before R5.
    Code readCommand(Field verb, uint32_t scope, Fields& fields, size_t& scanIndex,
                     uint32_t& captureOffset) const {
        if ((verb.is("status") || verb.is("round_status") || journalQuery(verb) ||
             detailQuery(verb) || modeStatusQuery(verb)) &&
            fields.atEnd()) {
            return scope == 0 || scope == session_ ? Code::ok : Code::unknown_session;
        }
        if ((verb.is("firmware") || modesListQuery(verb)) && fields.atEnd()) {
            return scope == 0 ? Code::ok : Code::unknown_session;
        }
        if ((verb.is("card") || verb.is("selftest")) && round_.supportsSelfTest() &&
            fields.atEnd()) {
            if (scope != 0) {
                return Code::unknown_session;
            }
            if (scanning() || round_.state() == State::running ||
                round_.state() == State::finalizing) {
                return Code::busy;
            }
            return Code::ok;
        }
        if (verb.is("scan_read")) {
            return readScan(scope, fields, scanIndex);
        }
        if (verb.is("capture_read")) {
            return readCapture(scope, fields, captureOffset);
        }
        return Code::bad_request;
    }

    // capture_read serves the staged Flipper capture. It is valid only while the active session is
    // finalizing with a capture staged in RAM: a wrong scope is unknown_session, a running round or
    // scan is busy, and anything else (a pre-bit-7 board, a malformed offset, no staged capture) is
    // bad_request. A valid read does not advance any state; the Flipper drives the offset.
    Code readCapture(uint32_t scope, Fields& fields, uint32_t& captureOffset) const {
        if (!round_.supportsFlipperCapture()) {
            return Code::bad_request;
        }
        uint64_t offset = 0;
        const bool validArg = fields.take().hex(4, offset) && fields.atEnd();
        if (scope == 0 || scope != session_) {
            return Code::unknown_session;
        }
        if (scanning() || round_.state() == State::running) {
            return Code::busy;
        }
        if (!validArg || !round_.capturePending()) {
            return Code::bad_request;
        }
        captureOffset = static_cast<uint32_t>(offset);
        return Code::ok;
    }

    Code readScan(uint32_t scope, Fields& fields, size_t& scanIndex) const {
        if (scan_ == nullptr) {
            return Code::bad_request;
        }
        if (scope != 0 || !validScanId(fields)) {
            return Code::unknown_session;
        }
        uint64_t index = 0;
        if (!fields.take().hex(2, index) || !fields.atEnd()) {
            return Code::bad_request;
        }
        const auto count = scan_->scanState() == ScanState::complete ? scan_->scanList().size() : 0;
        if (index >= (count == 0 ? 1U : count)) {
            return Code::bad_request;
        }
        scanIndex = static_cast<size_t>(index);
        return Code::ok;
    }

    Code mutate(const ReplyKey& key, Field verb, bool starts, Fields& fields) {
        const uint64_t request = key.request;
        const auto scope = static_cast<uint32_t>(key.scope);
        if (request < lastMutation_) {
            return Code::stale_request;
        }
        if (request == lastMutation_) {
            return strcmp(lastCommand_, reader_.body()) == 0 ? lastCode_ : Code::conflict;
        }
        lastMutation_ = request;
        memcpy(lastCommand_, reader_.body(), sizeof(lastCommand_));
        if (starts) {
            lastCode_ = start(scope, fields, verb.is("round"));
        } else if (verb.is("scan")) {
            lastCode_ = scope == 0 && fields.atEnd() ? beginScan(request) : Code::bad_request;
        } else if (verb.is("scan_stop")) {
            lastCode_ = scope == 0 && validScanId(fields) && fields.atEnd() ? cancelScan()
                                                                            : Code::bad_request;
        } else if (verb.is("capture_ack")) {
            lastCode_ = acceptCaptureAck(scope, fields);
        } else {
            lastCode_ = fields.atEnd() ? stop(scope) : Code::bad_request;
        }
        return lastCode_;
    }

    // capture_ack resolves the staged Flipper capture the board served over capture_read. It is
    // valid only for the active session finalizing with a capture staged for the named slot: a
    // wrong scope is unknown_session; a bad slot, verdict, or no staged capture is bad_request. ok
    // maps the point to saved, err to storage_error. mutate() caches the reply, so a retry after
    // the round advances returns the first verdict rather than re-running against a changed state.
    Code acceptCaptureAck(uint32_t scope, Fields& fields) {
        uint64_t slot = 0;
        const bool hasSlot = fields.take().hex(2, slot);
        const Field verdict = fields.take();
        const bool ok = verdict.is("ok");
        const bool err = verdict.is("err");
        if (scope == 0 || scope != session_) {
            return Code::unknown_session;
        }
        if (!hasSlot || (!ok && !err) || !fields.atEnd() || !round_.capturePending() ||
            slot != round_.captureSlot()) {
            return Code::bad_request;
        }
        round_.acknowledgeCapture(ok);
        return Code::ok;
    }

    Code beginScan(uint64_t id) {
        if (scanning() || round_.state() == State::running || round_.state() == State::finalizing) {
            return Code::busy;
        }
        scanId_ = id;
        scan_->startScan();
        return Code::ok;
    }

    Code cancelScan() {
        // cancelScan runs only on the scan_stop path, which a board without a scan rejects earlier;
        // the guard states that invariant for the analyzer and never fires in practice.
        if (scan_ == nullptr) {
            return Code::bad_request;
        }
        if (scanning()) {
            scan_->stopScan();
        }
        return scan_->scanState() == ScanState::error ? Code::radio_error : Code::ok;
    }

    // The optional tail after the targets: `mode <id>` (round, feature bit 5) and `dest <0|1>`
    // (feature bit 7) in either order, each at most once. `field` is the first marker, already
    // taken. A tail with no point, a duplicate, an unknown marker, or an invalid value is bad
    // grammar.
    Code parseStartTail(Field field, Fields& fields, bool multiple, bool anyPoint, uint8_t& modeId,
                        uint8_t& dest) const {
        const bool allowMode = multiple && scan_ != nullptr;
        const bool allowDest = round_.supportsFlipperCapture();
        bool haveMode = false;
        bool haveDest = false;
        for (;;) {
            if (!anyPoint) {
                return Code::bad_request;
            }
            if (allowMode && !haveMode && field.is("mode")) {
                uint64_t id = 0;
                if (!fields.take().hex(2, id) || !knownMode(static_cast<uint8_t>(id))) {
                    return Code::bad_request;
                }
                modeId = static_cast<uint8_t>(id);
                haveMode = true;
            } else if (allowDest && !haveDest && field.is("dest")) {
                uint64_t id = 0;
                if (!fields.take().hex(1, id) || id > captureDestFlipper) {
                    return Code::bad_request;
                }
                dest = static_cast<uint8_t>(id);
                haveDest = true;
            } else {
                return Code::bad_request;
            }
            if (fields.atEnd()) {
                return Code::ok;
            }
            field = fields.take();
        }
    }

    Code start(uint32_t scope, Fields& fields, bool multiple) {
        session::Profile profile;
        // A single start takes one target; a round takes up to the profile capacity.
        const size_t limit = !multiple ? 1
                                       : (scan_ == nullptr ? session::Profile::legacyCapacity
                                                           : session::Profile::capacity);
        uint8_t modeId = beaconModeId;
        uint8_t dest = captureDestBoard;
        for (Field field = fields.take();; field = fields.take()) {
            // A tail marker ends the targets. The marker is tested before the limit, so a full
            // profile can still carry it.
            if (field.is("mode") || field.is("dest")) {
                const Code tail =
                    parseStartTail(field, fields, multiple, profile.size() != 0, modeId, dest);
                if (tail != Code::ok) {
                    return tail;
                }
                break;
            }
            if (profile.size() == limit) {
                return Code::bad_request;
            }
            uint64_t bssid = 0;
            uint64_t channel = 0;
            if (!field.hex(12, bssid) || !fields.take().hex(2, channel)) {
                return Code::bad_request;
            }
            session::Target target{{}, static_cast<uint8_t>(channel)};
            session::setAddress(target, bssid);
            if (!profile.add(target)) {
                return Code::bad_target;
            }
            if (fields.atEnd()) {
                break;
            }
        }
        return startSession(scope, profile, modeId, dest);
    }

    Code startSession(uint32_t scope, const session::Profile& profile, uint8_t modeId,
                      uint8_t dest) {
        if (scope == 0) {
            return Code::unknown_session;
        }
        if (scope == session_) {
            // A retry of the running session compares the profile, the mode, and the destination; a
            // change to any is a conflict, as the reserved protocol defines.
            return round_.status().profile.matches(profile) && round_.status().mode == modeId &&
                           round_.destination() == dest
                       ? Code::ok
                       : Code::conflict;
        }
        if (scope - 1 != session_) {
            return Code::unknown_session;
        }
        if (scanning() || !round_.start({boot_, scope}, profile, modeId, dest)) {
            return Code::busy;
        }

        session_ = scope;
        return Code::ok;
    }

    Code stop(uint32_t scope) {
        if (scope == 0 || scope != session_) {
            return Code::unknown_session;
        }
        round_.stop();
        return Code::ok;
    }

    PassiveRound round_;
    const uint64_t boot_ = 0;
    ScanBackend* scan_ = nullptr;
    uint64_t scanId_ = 0;
    FrameReader reader_;
    uint64_t lastMutation_ = 0;
    char lastCommand_[frameCapacity]{};
    Code lastCode_ = Code::bad_request;
    uint32_t session_ = 0;
};

} // namespace uart
} // namespace airrounds
