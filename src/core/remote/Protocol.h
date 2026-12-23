#pragma once

#include <algorithm>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace bei::core::remote {

using Word                    = std::uint32_t;
inline constexpr Word VERSION = 1;
enum Capability : Word { Craft = 1, Smelt = 2, Smith = 4, Give = 8, All = Craft | Smelt | Smith | Give };
enum class Op : Word { Hello, Inventory, Table, Furnace, Blast, Smoker, Smithing, Give };
enum class Status : Word { Ready, Done, Invalid, Missing, Full, Denied, Stale, Busy };

// This is an authorization preflight, not a grant. The player-origin command must
// still pass vanilla's checks. Never allow /give to drop overflow into the world.
constexpr Status checkGive(bool commands, bool authorized, Word count, Word stackLimit, Word space) {
    if (!commands || !authorized) return Status::Denied;
    if (!count || count > stackLimit) return Status::Invalid;
    return space >= count ? Status::Ready : Status::Full;
}

constexpr Word capability(Op op) {
    switch (op) {
    case Op::Inventory:
    case Op::Table:
        return Craft;
    case Op::Furnace:
    case Op::Blast:
    case Op::Smoker:
        return Smelt;
    case Op::Smithing:
        return Smith;
    case Op::Give:
        return Give;
    default:
        return 0;
    }
}

// Fixed-width little-endian words followed by one bounded identifier. Requests never carry
// stack data, slot numbers, ingredient lists, command text or a target player.
struct Message {
    Word                 session{}, sequence{}, code{}, value{}, aux{}, window{};
    std::string          id;
    static constexpr int Header = 24, Limit = Header + 256;

    std::string encode() const {
        std::string bytes;
        for (Word n : {session, sequence, code, value, aux, window})
            for (int i = 0; i < 4; ++i) bytes.push_back(static_cast<char>((n >> (8 * i)) & 255));
        return bytes + id;
    }
    static std::optional<Message> decode(std::string_view bytes) {
        if (bytes.size() < Header || bytes.size() > Limit) return {};
        Message msg;
        for (auto* n : {&msg.session, &msg.sequence, &msg.code, &msg.value, &msg.aux, &msg.window}) {
            for (int i = 0; i < 4; ++i) *n |= Word(static_cast<unsigned char>(bytes[i])) << (8 * i);
            bytes.remove_prefix(4);
        }
        msg.id = bytes;
        return msg;
    }

    bool validAction() const {
        auto op = static_cast<Op>(code);
        if (!session || !sequence || !capability(op) || id.empty() || id.size() > 256) return false;
        if (op != Op::Give) return window <= 100 && aux <= 1 && id.find('\0') == std::string::npos;
        auto colon = id.find(':');
        return !window && value >= 1 && value <= 255 && aux < 32767 && colon != std::string::npos && colon != 0
            && colon + 1 < id.size() && id.rfind(':') == colon
            && std::all_of(
                id.begin(),
                id.end(),
                [](char c) {
                    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == ':'
                        || c == '_' || c == '.' || c == '-' || c == '/';
                }
            );
    }
};

// A hello retry cannot rewind the high-water mark. Consume a request before touching the
// world, including refusals. Only disconnect destroys the player's ledger.
struct Ledger {
    Word session{}, capabilities{}, last{};
    bool hello(Message const& m) {
        if (!m.session || m.sequence || m.code || m.value != VERSION || m.window || !m.id.empty()) return false;
        if (session) return session == m.session;
        session      = m.session;
        capabilities = m.aux & All;
        return true;
    }
    bool accept(Message const& m) {
        if (m.session != session || m.sequence <= last || !m.validAction()
            || !(capabilities & capability(static_cast<Op>(m.code))))
            return false;
        last = m.sequence;
        return true;
    }
};

struct ClientSession {
    Word session{}, capabilities{}, last{}, pending{};
    bool receive(Message const& m) {
        if (!session || m.session != session || !m.id.empty() || m.window) return false;
        if (!m.sequence) {
            if (m.code != Word(Status::Ready) || m.value != VERSION || last) return false;
            capabilities = m.aux & All;
            return true;
        }
        if (m.sequence != pending || !m.code || m.code > Word(Status::Busy)) return false;
        pending = 0;
        return true;
    }
    bool begin(Message& m) {
        if (pending || !(capabilities & capability(static_cast<Op>(m.code)))) return false;
        m.session  = session;
        m.sequence = last + 1;
        if (!m.validAction()) return false;
        pending = last = m.sequence;
        return true;
    }
};
} // namespace bei::core::remote
