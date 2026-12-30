#pragma once
// Postboxes and MULE posts (issue #29; docs/re/posts-sync.md): every player's world keeps its own copy of each post,
// so the host's posts are the true ones. The host sends each guest what lies in the posts near it; the guest makes
// its own posts match, and sends what it takes out or puts in (its death's lost cargo included) to the host.
//   type 19 POST (host -> one guest): one post's pieces.
//     [0] 19  [1] zero  [2] piece count (0..kPostPiecesMax)  [3] slot type; key id u32, key node u64 (node +0x20 and
//     +0x18, the ids the save keeps; node 0 for a box of the game's own, 1 for one a player built, 0x100 more for its Private locker), carrier u8 (7 post, 8 station, 9 MULE post), zero x3, position f32 x3; per piece 32 bytes:
//     host record id u64, name u32, case f32, contents f32, amount f32, order link u64 (0: not order cargo).
//   type 20 POST_KEYS (host -> one guest): every post near that guest that holds anything (at most kPostKeysMax);
//     an omitted key is not proof that a post is empty.
//     [0] 20  [1] zero  [2] count  [3] zero; per post: key id u32, key node u64.
//   type 21 POST_OPS (direct, both ways): what the guest took out of or put into a post.
//     [0] 21  [1] zero  [2] count (1..kPostOpsMax)  [3] zero; per op 52 bytes: id u16 (the guest's counter), kind u8
//     (1 take, 2 put, 3 reserve, 4 grant, 5 cancel, 6 receipt, 7 made, 8 stow), slot type u8, key id u32, key node u64, host record id u64, name (put) or ticket (other) u32, case f32,
//     contents f32, amount f32 (put in), position f32 x3 (the post, put in).
//     put: the host record id field holds the guest's own record id; the host makes one piece for it however often it is
//     sent. made (host -> guest, a MULE post's put): the host's piece for it is `host record id`, the ticket the low 32
//     bits of the guest's record id. stow: the host's piece `host record id`, which MULEs took from this guest, goes into
//     the host's MULE post.
// None is relayed. POST and POST_KEYS repeat every second; each op rides in kPostOpSends messages, handled once.
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace ds2coop::net {

inline constexpr std::uint8_t kMsgPost = 19, kMsgPostKeys = 20, kMsgPostOps = 21;
inline constexpr std::size_t kPostHeader = 32, kPostPieceSize = 32, kPostPiecesMax = 33;
inline constexpr std::size_t kPostKeySize = 12, kPostKeysMax = 80;
inline constexpr std::size_t kPostOpSize = 52, kPostOpsMax = 20;
inline constexpr unsigned kPostOpSends = 4;

struct PostKey {
    std::uint32_t id = 0;
    std::uint64_t node = 0;
    bool operator==(const PostKey&) const = default;
    bool operator<(const PostKey& o) const { return id != o.id ? id < o.id : node < o.node; }
};

struct PostPiece {
    std::uint64_t host_id = 0;
    std::uint32_t name = 0;
    float case_life = 0, contents_life = 0, amount = 0;
    std::uint64_t link = 0;
};

struct Post {
    PostKey key;
    std::uint8_t slot_type = 0, carrier = 0;
    float pos[3] = {};
    std::vector<PostPiece> pieces;  // at most kPostPiecesMax are encoded
};

enum class PostOpKind : std::uint8_t { take = 1, put = 2, reserve = 3, grant = 4, cancel = 5, receipt = 6, made = 7, stow = 8 };
struct PostOp {
    std::uint16_t id = 0;
    PostOpKind kind = PostOpKind::take;
    std::uint8_t slot_type = 0;
    PostKey key;
    std::uint64_t host_id = 0;
    std::uint32_t name = 0, ticket = 0;
    float case_life = 0, contents_life = 0, amount = 0;
    float pos[3] = {};
};

inline bool PostReply(PostOpKind kind) {
    return kind == PostOpKind::grant || kind == PostOpKind::receipt || kind == PostOpKind::made;
}

std::vector<std::uint8_t> EncodePost(const Post& p);
// False for a malformed one: wrong type or size, nonzero padding, a value not finite, a position beyond 1e6.
bool DecodePost(std::span<const std::uint8_t> in, Post* out);
std::vector<std::uint8_t> EncodePostKeys(std::span<const PostKey> keys);  // at most kPostKeysMax
bool DecodePostKeys(std::span<const std::uint8_t> in, std::vector<PostKey>* out);
std::vector<std::uint8_t> EncodePostOps(std::span<const PostOp> ops);  // at most kPostOpsMax; never empty
bool DecodePostOps(std::span<const std::uint8_t> in, std::vector<PostOp>* out);

}  // namespace ds2coop::net
