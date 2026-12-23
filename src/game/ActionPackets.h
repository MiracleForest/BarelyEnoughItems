#pragma once

#include "core/remote/Protocol.h"

#include "ll/api/network/packet/Packet.h"
#include "mc/deps/core/utility/BinaryStream.h"
#include "mc/deps/core/utility/ReadOnlyBinaryStream.h"

namespace bei::game {

template <class Derived>
class ActionPacket : public ll::network::PacketBase<Derived> {
public:
    static constexpr unsigned PacketVersion = core::remote::VERSION;
    static constexpr bool     Optional      = true;
    core::remote::Message     message;

    void                  write(BinaryStream& out) const override { out.writeString(message.encode(), "action", ""); }
    Bedrock::Result<void> read(ReadOnlyBinaryStream& in) override {
        auto data = in.getString(core::remote::Message::Limit);
        if (!data) return nonstd::make_unexpected(data.error());
        message = core::remote::Message::decode(*data).value_or(core::remote::Message{});
        return {};
    }
};

class Request final : public ActionPacket<Request> {
public:
    static constexpr std::string_view CustomPacketId = "bei:action";
    static constexpr auto             Side           = ll::network::PacketSide::Server;
};
class Reply final : public ActionPacket<Reply> {
public:
    static constexpr std::string_view CustomPacketId = "bei:result";
    static constexpr auto             Side           = ll::network::PacketSide::Client;
};
} // namespace bei::game
