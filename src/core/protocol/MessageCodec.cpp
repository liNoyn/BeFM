#include "core/protocol/MessageCodec.h"

#include <algorithm>
#include <cstring>

namespace svc::core::protocol {
namespace {

constexpr std::size_t kMaxStringBytes = 256;
constexpr std::size_t kMaxListEntries = 512;

class ByteWriter {
public:
    std::vector<uint8_t> buf;

    void writeU8(uint8_t v) { buf.push_back(v); }

    void writeBool(bool v) { writeU8(v ? 1 : 0); }

    void writeU16(uint16_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }

    void writeU32(uint32_t v) {
        buf.push_back(static_cast<uint8_t>(v & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 16) & 0xFF));
        buf.push_back(static_cast<uint8_t>((v >> 24) & 0xFF));
    }

    void writeF32(float v) {
        uint32_t bits = 0;
        std::memcpy(&bits, &v, sizeof(bits));
        writeU32(bits);
    }

    void writeUuid(UuidBytes const& id) { buf.insert(buf.end(), id.begin(), id.end()); }

    void writeVec3(Vec3f const& v) {
        writeF32(v.x);
        writeF32(v.y);
        writeF32(v.z);
    }

    void writeString(std::string const& s) {
        auto const len = static_cast<uint16_t>(std::min(s.size(), kMaxStringBytes));
        writeU16(len);
        buf.insert(buf.end(), s.begin(), s.begin() + len);
    }

    void writeBytes(std::vector<uint8_t> const& data) {
        auto const len = static_cast<uint16_t>(std::min<std::size_t>(data.size(), AudioConstants::kMaxOpusPayloadBytes));
        writeU16(len);
        buf.insert(buf.end(), data.begin(), data.begin() + len);
    }

    void writePlayerState(PlayerVoiceState const& st) {
        writeUuid(st.playerId);
        writeString(st.name);
        writeBool(st.muted);
        writeBool(st.disabled);
        writeUuid(st.groupId);
    }

    void writeGroupInfo(GroupInfo const& g) {
        writeUuid(g.id);
        writeString(g.name);
        writeU8(static_cast<uint8_t>(g.type));
        writeBool(g.hasPassword);
    }
};

class ByteReader {
public:
    explicit ByteReader(std::span<uint8_t const> data) : data_(data) {}

    [[nodiscard]] bool readU8(uint8_t& out) {
        if (pos_ + 1 > data_.size()) return false;
        out = data_[pos_++];
        return true;
    }

    [[nodiscard]] bool readBool(bool& out) {
        uint8_t v = 0;
        if (!readU8(v)) return false;
        out = (v != 0);
        return true;
    }

    [[nodiscard]] bool readU16(uint16_t& out) {
        if (pos_ + 2 > data_.size()) return false;
        out = static_cast<uint16_t>(data_[pos_]) | (static_cast<uint16_t>(data_[pos_ + 1]) << 8);
        pos_ += 2;
        return true;
    }

    [[nodiscard]] bool readU32(uint32_t& out) {
        if (pos_ + 4 > data_.size()) return false;
        out = static_cast<uint32_t>(data_[pos_]) | (static_cast<uint32_t>(data_[pos_ + 1]) << 8)
            | (static_cast<uint32_t>(data_[pos_ + 2]) << 16) | (static_cast<uint32_t>(data_[pos_ + 3]) << 24);
        pos_ += 4;
        return true;
    }

    [[nodiscard]] bool readF32(float& out) {
        uint32_t bits = 0;
        if (!readU32(bits)) return false;
        std::memcpy(&out, &bits, sizeof(out));
        return true;
    }

    [[nodiscard]] bool readUuid(UuidBytes& out) {
        if (pos_ + 16 > data_.size()) return false;
        std::memcpy(out.data(), data_.data() + pos_, 16);
        pos_ += 16;
        return true;
    }

    [[nodiscard]] bool readVec3(Vec3f& out) {
        return readF32(out.x) && readF32(out.y) && readF32(out.z);
    }

    [[nodiscard]] bool readString(std::string& out) {
        uint16_t len = 0;
        if (!readU16(len) || len > kMaxStringBytes || pos_ + len > data_.size()) return false;
        out.assign(reinterpret_cast<char const*>(data_.data() + pos_), len);
        pos_ += len;
        return true;
    }

    [[nodiscard]] bool readBytes(std::vector<uint8_t>& out) {
        uint16_t len = 0;
        if (!readU16(len) || len > AudioConstants::kMaxOpusPayloadBytes || pos_ + len > data_.size()) return false;
        out.assign(
            data_.begin() + static_cast<std::ptrdiff_t>(pos_),
            data_.begin() + static_cast<std::ptrdiff_t>(pos_ + len)
        );
        pos_ += len;
        return true;
    }

    [[nodiscard]] bool readPlayerState(PlayerVoiceState& st) {
        return readUuid(st.playerId) && readString(st.name) && readBool(st.muted) && readBool(st.disabled)
            && readUuid(st.groupId);
    }

    [[nodiscard]] bool readGroupInfo(GroupInfo& g) {
        uint8_t t = 0;
        if (!readUuid(g.id) || !readString(g.name) || !readU8(t) || !readBool(g.hasPassword)) return false;
        if (t > static_cast<uint8_t>(GroupType::Isolated)) return false;
        g.type = static_cast<GroupType>(t);
        return true;
    }

private:
    std::span<uint8_t const> data_;
    std::size_t              pos_ = 0;
};

} // namespace

std::vector<uint8_t> MessageCodec::encode(VoiceMessage const& message) {
    ByteWriter w;
    w.buf.reserve(64);
    w.writeU8(kMagic0);
    w.writeU8(kMagic1);
    w.writeU8(kWireVersion);

    std::visit(
        [&w](auto const& m) {
            using T = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<T, HelloMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::Hello));
                w.writeU32(m.protocolVersion);
                w.writeU32(m.capabilities);
            } else if constexpr (std::is_same_v<T, WelcomeMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::Welcome));
                w.writeU32(m.protocolVersion);
                w.writeU32(m.capabilities);
                w.writeU32(m.sampleRate);
                w.writeU16(m.frameDurationMs);
                w.writeF32(m.maxVoiceDistance);
                w.writeF32(m.whisperDistance);
                w.writeBool(m.groupsEnabled);
                w.writeU32(m.opusBitrateBps);
                w.writeBool(m.enableDtx);
            } else if constexpr (std::is_same_v<T, PlayerStateMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::PlayerState));
                w.writePlayerState(m.state);
            } else if constexpr (std::is_same_v<T, PlayerStatesSyncMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::PlayerStatesSync));
                auto const count = static_cast<uint16_t>(std::min(m.states.size(), kMaxListEntries));
                w.writeU16(count);
                for (uint16_t i = 0; i < count; ++i) w.writePlayerState(m.states[i]);
            } else if constexpr (std::is_same_v<T, GroupActionMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::GroupAction));
                w.writeU8(static_cast<uint8_t>(m.action));
                w.writeUuid(m.groupId);
                w.writeString(m.name);
                w.writeString(m.password);
                w.writeU8(static_cast<uint8_t>(m.type));
            } else if constexpr (std::is_same_v<T, GroupListSyncMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::GroupListSync));
                auto const count = static_cast<uint16_t>(std::min(m.groups.size(), kMaxListEntries));
                w.writeU16(count);
                for (uint16_t i = 0; i < count; ++i) w.writeGroupInfo(m.groups[i]);
            } else if constexpr (std::is_same_v<T, ClientSettingsSyncMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::ClientSettingsSync));
                w.writeBool(m.useVad);
                w.writeF32(m.vadThresholdDb);
                w.writeBool(m.noiseSuppression);
                w.writeF32(m.micGain);
                w.writeF32(m.outputVolume);
                w.writeBool(m.hrtfEnabled);
                w.writeBool(m.hudEnabled);
                w.writeBool(m.micTestEnabled);
                w.writeBool(m.deafened);
            } else if constexpr (std::is_same_v<T, UiRequestMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::UiRequest));
                w.writeU8(static_cast<uint8_t>(m.menu));
            } else if constexpr (std::is_same_v<T, PlayerVolumeOverrideMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::PlayerVolumeOverride));
                w.writeUuid(m.targetPlayerId);
                w.writeF32(m.volume);
                w.writeBool(m.localMuted);
            } else if constexpr (std::is_same_v<T, MicAudioMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::MicAudio));
                w.writeU32(m.sequenceNumber);
                w.writeBool(m.whispering);
                w.writeBytes(m.opusPayload);
            } else if constexpr (std::is_same_v<T, EntityAudioMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::EntityAudio));
                w.writeUuid(m.senderId);
                w.writeU32(m.sequenceNumber);
                w.writeVec3(m.position);
                w.writeF32(m.maxDistance);
                w.writeBool(m.whispering);
                w.writeBytes(m.opusPayload);
            } else if constexpr (std::is_same_v<T, StaticAudioMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::StaticAudio));
                w.writeUuid(m.senderId);
                w.writeUuid(m.groupId);
                w.writeU32(m.sequenceNumber);
                w.writeBytes(m.opusPayload);
            } else if constexpr (std::is_same_v<T, UdpAuthInfoMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::UdpAuthInfo));
                w.writeString(m.serverHost);
                w.writeU16(m.udpPort);
                w.writeUuid(m.secret);
                w.writeBool(m.isRelay);
            } else if constexpr (std::is_same_v<T, UdpAuthAckMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::UdpAuthAck));
                w.writeBool(m.accepted);
            } else if constexpr (std::is_same_v<T, AdminMuteNoticeMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::AdminMuteNotice));
                w.writeBool(m.forceMuted);
            } else if constexpr (std::is_same_v<T, RelayAudioMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::RelayAudio));
                w.writeU32(m.sequenceNumber);
                w.writeU32(static_cast<uint32_t>(m.dimensionId));
                w.writeVec3(m.headPos);
                w.writeUuid(m.groupId);
                w.writeU8(static_cast<uint8_t>(m.groupType));
                w.writeBool(m.whispering);
                w.writeBool(m.deafened);
                w.writeBytes(m.opusPayload);
            } else if constexpr (std::is_same_v<T, RelayPresenceMessage>) {
                w.writeU8(static_cast<uint8_t>(MessageType::RelayPresence));
                w.writeU32(static_cast<uint32_t>(m.dimensionId));
                w.writeVec3(m.headPos);
                w.writeUuid(m.groupId);
                w.writeU8(static_cast<uint8_t>(m.groupType));
                w.writeBool(m.deafened);
            }
        },
        message
    );
    return w.buf;
}

std::optional<VoiceMessage> MessageCodec::decode(std::span<uint8_t const> bytes) {
    ByteReader r(bytes);
    uint8_t    m0 = 0, m1 = 0, ver = 0, typeByte = 0;
    if (!r.readU8(m0) || !r.readU8(m1) || !r.readU8(ver) || !r.readU8(typeByte)) return std::nullopt;
    if (m0 != kMagic0 || m1 != kMagic1 || ver != kWireVersion) return std::nullopt;

    switch (static_cast<MessageType>(typeByte)) {
    case MessageType::Hello: {
        HelloMessage m;
        if (!r.readU32(m.protocolVersion) || !r.readU32(m.capabilities)) return std::nullopt;
        return m;
    }
    case MessageType::Welcome: {
        WelcomeMessage m;
        if (!r.readU32(m.protocolVersion) || !r.readU32(m.capabilities) || !r.readU32(m.sampleRate)
            || !r.readU16(m.frameDurationMs) || !r.readF32(m.maxVoiceDistance) || !r.readF32(m.whisperDistance)
            || !r.readBool(m.groupsEnabled)) {
            return std::nullopt;
        }
        // Backward-compatible optional tail fields
        (void)r.readU32(m.opusBitrateBps);
        (void)r.readBool(m.enableDtx);
        return m;
    }
    case MessageType::PlayerState: {
        PlayerStateMessage m;
        if (!r.readPlayerState(m.state)) return std::nullopt;
        return m;
    }
    case MessageType::PlayerStatesSync: {
        PlayerStatesSyncMessage m;
        uint16_t                count = 0;
        if (!r.readU16(count) || count > kMaxListEntries) return std::nullopt;
        m.states.resize(count);
        for (uint16_t i = 0; i < count; ++i) {
            if (!r.readPlayerState(m.states[i])) return std::nullopt;
        }
        return m;
    }
    case MessageType::GroupAction: {
        GroupActionMessage m;
        uint8_t            act = 0, typ = 0;
        if (!r.readU8(act) || !r.readUuid(m.groupId) || !r.readString(m.name) || !r.readString(m.password)
            || !r.readU8(typ)) {
            return std::nullopt;
        }
        if (act > static_cast<uint8_t>(GroupActionKind::Leave) || typ > static_cast<uint8_t>(GroupType::Isolated)) {
            return std::nullopt;
        }
        m.action = static_cast<GroupActionKind>(act);
        m.type   = static_cast<GroupType>(typ);
        return m;
    }
    case MessageType::GroupListSync: {
        GroupListSyncMessage m;
        uint16_t             count = 0;
        if (!r.readU16(count) || count > kMaxListEntries) return std::nullopt;
        m.groups.resize(count);
        for (uint16_t i = 0; i < count; ++i) {
            if (!r.readGroupInfo(m.groups[i])) return std::nullopt;
        }
        return m;
    }
    case MessageType::ClientSettingsSync: {
        ClientSettingsSyncMessage m;
        if (!r.readBool(m.useVad) || !r.readF32(m.vadThresholdDb) || !r.readBool(m.noiseSuppression)
            || !r.readF32(m.micGain) || !r.readF32(m.outputVolume) || !r.readBool(m.hrtfEnabled)
            || !r.readBool(m.hudEnabled) || !r.readBool(m.micTestEnabled) || !r.readBool(m.deafened)) {
            return std::nullopt;
        }
        return m;
    }
    case MessageType::UiRequest: {
        UiRequestMessage m;
        uint8_t          menu = 0;
        if (!r.readU8(menu) || menu > static_cast<uint8_t>(UiMenuKind::PlayerVolumes)) return std::nullopt;
        m.menu = static_cast<UiMenuKind>(menu);
        return m;
    }
    case MessageType::PlayerVolumeOverride: {
        PlayerVolumeOverrideMessage m;
        if (!r.readUuid(m.targetPlayerId) || !r.readF32(m.volume) || !r.readBool(m.localMuted)) return std::nullopt;
        return m;
    }
    case MessageType::MicAudio: {
        MicAudioMessage m;
        if (!r.readU32(m.sequenceNumber) || !r.readBool(m.whispering) || !r.readBytes(m.opusPayload)) {
            return std::nullopt;
        }
        return m;
    }
    case MessageType::EntityAudio: {
        EntityAudioMessage m;
        if (!r.readUuid(m.senderId) || !r.readU32(m.sequenceNumber) || !r.readVec3(m.position)
            || !r.readF32(m.maxDistance) || !r.readBool(m.whispering) || !r.readBytes(m.opusPayload)) {
            return std::nullopt;
        }
        return m;
    }
    case MessageType::StaticAudio: {
        StaticAudioMessage m;
        if (!r.readUuid(m.senderId) || !r.readUuid(m.groupId) || !r.readU32(m.sequenceNumber)
            || !r.readBytes(m.opusPayload)) {
            return std::nullopt;
        }
        return m;
    }
    case MessageType::UdpAuthInfo: {
        UdpAuthInfoMessage m;
        if (!r.readString(m.serverHost) || !r.readU16(m.udpPort) || !r.readUuid(m.secret)) return std::nullopt;
        (void)r.readBool(m.isRelay);
        return m;
    }
    case MessageType::UdpAuthAck: {
        UdpAuthAckMessage m;
        if (!r.readBool(m.accepted)) return std::nullopt;
        return m;
    }
    case MessageType::AdminMuteNotice: {
        AdminMuteNoticeMessage m;
        if (!r.readBool(m.forceMuted)) return std::nullopt;
        return m;
    }
    case MessageType::RelayAudio: {
        RelayAudioMessage m;
        uint32_t          dimU32 = 0;
        uint8_t           gType  = 0;
        if (!r.readU32(m.sequenceNumber) || !r.readU32(dimU32) || !r.readVec3(m.headPos) || !r.readUuid(m.groupId)
            || !r.readU8(gType) || !r.readBool(m.whispering) || !r.readBool(m.deafened) || !r.readBytes(m.opusPayload)) {
            return std::nullopt;
        }
        if (gType > static_cast<uint8_t>(GroupType::Isolated)) return std::nullopt;
        m.dimensionId = static_cast<int32_t>(dimU32);
        m.groupType   = static_cast<GroupType>(gType);
        return m;
    }
    case MessageType::RelayPresence: {
        RelayPresenceMessage m;
        uint32_t             dimU32 = 0;
        uint8_t              gType  = 0;
        if (!r.readU32(dimU32) || !r.readVec3(m.headPos) || !r.readUuid(m.groupId) || !r.readU8(gType)
            || !r.readBool(m.deafened)) {
            return std::nullopt;
        }
        if (gType > static_cast<uint8_t>(GroupType::Isolated)) return std::nullopt;
        m.dimensionId = static_cast<int32_t>(dimU32);
        m.groupType   = static_cast<GroupType>(gType);
        return m;
    }
    default:
        return std::nullopt;
    }
}

} // namespace svc::core::protocol
