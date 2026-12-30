#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <set>
#include "net/posts.hpp"

namespace ds2coop::posts {

// Hook and game thread serialize access to this state. A reservation has no
// wall-clock expiry: an unfocused window can be paused with its menu open.
class Claims {
    struct Owner {
        int player;
        net::PostKey key;
        std::uint32_t ticket;
    };
    std::map<std::uint64_t, Owner> held;
    // Deletion may complete after another scan. Never grant the old record twice.
    std::set<std::uint64_t> spent;
    std::array<std::map<std::uint64_t, std::uint32_t>, 4> closed;

public:
    bool Locked(std::uint64_t id) const { return held.contains(id) || spent.contains(id); }

    // The record was taken but still exists (order cargo a guest holds): it can come back to a post.
    void Reuse(std::uint64_t id) { spent.erase(id); }

    void Disconnect(int player) {
        std::erase_if(held, [player](const auto& x) { return x.second.player == player; });
        closed[player].clear();
    }

    // The host said yes to this player, whose take has not been carried out here yet.
    bool HeldBy(int player, std::uint64_t id) const {
        const auto it = held.find(id);
        return it != held.end() && it->second.player == player;
    }

    bool Owns(int player, const net::PostOp& op) const {
        const auto it = held.find(op.host_id);
        return it != held.end() && it->second.player == player &&
               it->second.ticket == op.ticket && it->second.key == op.key;
    }

    bool Reserve(int player, const net::PostOp& op, bool available) {
        if (op.kind != net::PostOpKind::reserve || spent.contains(op.host_id)) return false;
        if (!available || !op.ticket || !op.host_id || player < 1 || player > 3) return false;
        const auto& history = closed[player];
        if (const auto i = history.find(op.host_id); i != history.end() &&
            static_cast<std::int32_t>(op.ticket - i->second) <= 0) return false;
        held.try_emplace(op.host_id, Owner{player, op.key, op.ticket});
        return Owns(player, op);
    }

    // Cancel also closes a request that arrived out of order or lost to
    // another guest. The record can only be consumed by its exact owner.
    bool Finish(int player, const net::PostOp& op) {
        if (player < 1 || player > 3 || !op.ticket) return false;
        auto& history = closed[player];
        if (const auto i = history.find(op.host_id); i != history.end() &&
            static_cast<std::int32_t>(op.ticket - i->second) <= 0) return true;
        if (op.kind != net::PostOpKind::cancel && op.kind != net::PostOpKind::take) return false;
        if (Owns(player, op)) {
            if (op.kind == net::PostOpKind::take) spent.insert(op.host_id);
            held.erase(op.host_id);
        } else {
            if (op.kind != net::PostOpKind::cancel) return false;
            const auto it = held.find(op.host_id);
            if (it != held.end() && it->second.player == player) return false;
        }
        history[op.host_id] = op.ticket;
        return true;
    }
};

struct Request {
    net::PostOp op;
    bool granted = false;
    std::uint64_t sent = 0;

    bool Matches(const net::PostOp& reply) const {
        return reply.ticket == op.ticket && reply.host_id == op.host_id && reply.key == op.key;
    }
    bool Accept(const net::PostOp& reply) {
        if (!Matches(reply)) return false;
        if (op.kind == net::PostOpKind::reserve && reply.kind == net::PostOpKind::grant) granted = true;
        return op.kind != net::PostOpKind::reserve && reply.kind == net::PostOpKind::receipt;
    }
    bool Allowed() const { return granted && op.kind == net::PostOpKind::reserve; }
    void Observe(bool inPost, bool onPlayer) {
        if (op.kind != net::PostOpKind::reserve) return;
        if (inPost) op.kind = net::PostOpKind::cancel;
        else if (onPlayer && granted) op.kind = net::PostOpKind::take;
        else return;  // no proof: keep the lock
        sent = 0;
    }
};
}  // namespace ds2coop::posts
