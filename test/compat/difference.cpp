#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// TDLib b768eb2911（228）第 2272 行。from_id、peer_id 和 receiver_id 各不相同且均超过 32 位。
const string ephemeral_body = "2a0000002217515963000000010000001e37a5a223010000010000006400000001000000";
const string ephemeral_min = "1adcc6d900000000" + ephemeral_body + "00f1536503616263";
const string ephemeral_full = "1adcc6d95f000000" + ephemeral_body + "2100000000f1536503616263"
                              "15c4b51c01000000c90b61bd01000000020000002063ed3d855b3ea00400000075abb5dd1000000029000000";
// 此处的 237 样本省略可选 peer_id，尾部有 chat_instance、anchor_msg_id。
const string ephemeral_current = "e9be27dd000c00002b000000221751596300000001000000640000000100000001f153650378797a"
                                 "65000000010000002a000000";

void reject_update(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  Update::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

TEST(Compat237, EphemeralMessagePeer) {
  const string push = "a1bbbc20";  // updateNewEphemeralMessage
  auto check = [&](const string &message_bytes, bool full) {
    auto data = wire(push + message_bytes);
    td::TlBufferParser p(&data);
    auto result = Update::fetch(p);
    p.fetch_end();
    ASSERT_TRUE(!p.get_error());
    auto &msg = checked<ephemeralMessage>(checked<updateNewEphemeralMessage>(result).message_);
    ASSERT_EQ(full ? 0x25f : 0x200, msg.flags_);
    ASSERT_EQ(full, msg.out_);
    ASSERT_EQ(42, msg.id_);
    ASSERT_EQ(0x100000063LL, checked<peerUser>(msg.from_id_).user_id_);
    ASSERT_EQ(0x100000123LL, checked<peerChannel>(msg.peer_id_).channel_id_);
    ASSERT_EQ(0x100000064LL, msg.receiver_id_);
    ASSERT_EQ(full ? 33 : 0, msg.top_msg_id_);
    ASSERT_EQ(1700000000, msg.date_);
    ASSERT_EQ("abc", msg.message_);
    ASSERT_TRUE(msg.rich_message_ == nullptr);
    ASSERT_EQ(0, msg.chat_instance_);
    ASSERT_EQ(0, msg.anchor_msg_id_);
    if (full) {
      ASSERT_EQ(1u, msg.entities_.size());
      auto &bold = checked<messageEntityBold>(msg.entities_.front());
      ASSERT_EQ(1, bold.offset_);
      ASSERT_EQ(2, bold.length_);
      checked<messageMediaEmpty>(msg.media_);
      ASSERT_TRUE(checked<replyKeyboardHide>(msg.reply_markup_).selective_);
      ASSERT_EQ(41, checked<messageReplyHeader>(msg.reply_to_).reply_to_msg_id_);
    } else {
      ASSERT_TRUE(msg.entities_.empty() && !msg.media_ && !msg.reply_markup_ && !msg.reply_to_);
    }
  };
  check(ephemeral_full, true);
  check(ephemeral_min, false);
  auto data = wire(push + ephemeral_current);
  td::TlBufferParser p(&data);
  auto result = Update::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &msg = checked<ephemeralMessage>(checked<updateNewEphemeralMessage>(result).message_);
  ASSERT_TRUE(!msg.peer_id_);
  ASSERT_EQ(0x100000065LL, msg.chat_instance_);
  ASSERT_EQ(42, msg.anchor_msg_id_);
  reject_update(push + ephemeral_full.substr(0, ephemeral_full.size() - 8));
  reject_update(push + ephemeral_min + "00000000");
  reject_update(push + "1adcc6d9000000002a000000221751596300000001000000efbeadde23010000010000006400000001000000"
                       "00f1536503616263");
}

// TDLib b768eb2911（228）第 509 行。旧回调无 flags，旧消息的必填 peer_id 独立于外层 peer。
const string callback = "6207389b080706050403020163000000010000009a01c63621030000010000002a0000000300ff7f" +
                        ephemeral_min;

TEST(Compat237, EphemeralCallbackPeer) {
  const string current = "d679107c02000000090706050403020164000000010000002b000000016100006600000001000000" +
                         ephemeral_current;
  auto data = wire("4042ae7415c4b51c03000000a1bbbc20" + ephemeral_current + callback + current +
                   "15c4b51c0000000015c4b51c0000000002f1536512000000");
  td::TlBufferParser p(&data);
  auto result = Updates::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &batch = checked<updates>(result);
  ASSERT_EQ(3u, batch.updates_.size());
  ASSERT_EQ(43, checked<ephemeralMessage>(checked<updateNewEphemeralMessage>(batch.updates_[0]).message_).id_);
  auto &old = checked<updateEphemeralBotCallbackQuery>(batch.updates_[1]);
  ASSERT_EQ(1, old.flags_);
  ASSERT_EQ(0x102030405060708LL, old.query_id_);
  ASSERT_EQ(0x100000063LL, old.user_id_);
  ASSERT_EQ(0x100000321LL, checked<peerChat>(old.peer_).chat_id_);
  ASSERT_EQ(42, old.msg_id_);
  ASSERT_EQ("00ff7f", td::hex_encode(old.data_.as_slice()));
  ASSERT_EQ(0, old.chat_instance_);
  auto &message = checked<ephemeralMessage>(old.message_);
  ASSERT_EQ(0x200, message.flags_);
  ASSERT_EQ(0x100000123LL, checked<peerChannel>(message.peer_id_).channel_id_);
  ASSERT_EQ("abc", message.message_);
  auto &last = checked<updateEphemeralBotCallbackQuery>(batch.updates_[2]);
  ASSERT_TRUE(!last.peer_);
  ASSERT_EQ(0x100000066LL, last.chat_instance_);
  ASSERT_EQ("xyz", checked<ephemeralMessage>(last.message_).message_);
  ASSERT_EQ(1700000002, batch.date_);
  ASSERT_EQ(18, batch.seq_);
  reject_update(callback.substr(0, callback.size() - 8));
  reject_update(callback + "00000000");
  reject_update("6207389b08070605040302016300000001000000" + ephemeral_min);  // peer 位置出现消息
}

// TDLib 562a82abf9（233）第 533、534 行。五个向量非空，旧 other_updates 中还嵌套旧回调和旧临时消息。
const string topics = "15c4b51c010000009b103f0222000000";
const string vectors = "15c4b51c0100000084caa690010000002a000000221751596300000001000000"
                       "15c4b51c01000000064b732367000000010000002300000002f1536503010203"
                       "15c4b51c01000000";
const string peers = "15c4b51c0100000065285629210300000100000015c4b51c010000007a4bbcd36300000001000000";
const string tail = "3e2a6ca5670000000b00000003f153651300000005000000";

template <class Difference>
void check_updates(const Difference &diff, bool current) {
  ASSERT_EQ(current ? 1 : 0, diff.flags_);
  ASSERT_EQ(current ? 1u : 0u, diff.topics_.size());
  if (current) {
    ASSERT_EQ(34, checked<forumTopicDeleted>(diff.topics_.front()).id_);
  }
  ASSERT_EQ(1u, diff.new_messages_.size());
  auto &msg = checked<messageEmpty>(diff.new_messages_.front());
  ASSERT_EQ(42, msg.id_);
  ASSERT_EQ(0x100000063LL, checked<peerUser>(msg.peer_id_).user_id_);
  ASSERT_EQ(1u, diff.new_encrypted_messages_.size());
  auto &encrypted = checked<encryptedMessageService>(diff.new_encrypted_messages_.front());
  ASSERT_EQ(0x100000067LL, encrypted.random_id_);
  ASSERT_EQ(35, encrypted.chat_id_);
  ASSERT_EQ(1700000002, encrypted.date_);
  ASSERT_EQ("010203", td::hex_encode(encrypted.bytes_.as_slice()));
  ASSERT_EQ(1u, diff.other_updates_.size());
  if (current) {
    auto &update = checked<updateNewEphemeralMessage>(diff.other_updates_.front());
    ASSERT_EQ(43, checked<ephemeralMessage>(update.message_).id_);
  } else {
    auto &update = checked<updateEphemeralBotCallbackQuery>(diff.other_updates_.front());
    ASSERT_EQ(42, checked<ephemeralMessage>(update.message_).id_);
  }
  ASSERT_EQ(1u, diff.chats_.size());
  ASSERT_EQ(0x100000321LL, checked<chatEmpty>(diff.chats_.front()).id_);
  ASSERT_EQ(1u, diff.users_.size());
  ASSERT_EQ(0x100000063LL, checked<userEmpty>(diff.users_.front()).id_);
}

void check_state(const object_ptr<updates_state> &result) {
  auto &state = checked<updates_state>(result);
  ASSERT_EQ(103, state.pts_);
  ASSERT_EQ(11, state.qts_);
  ASSERT_EQ(1700000003, state.date_);
  ASSERT_EQ(19, state.seq_);
  ASSERT_EQ(5, state.unread_count_);
}

void reject_difference(const string &legacy) {
  const string body = legacy + vectors + callback + peers;
  for (const auto &hex : {body + tail.substr(0, tail.size() - 8), body + tail + "00000000",
                          legacy + "15c4b51cffffffff" + vectors.substr(16) + callback + peers + tail, body + ephemeral_min}) {
    auto data = wire(hex);
    td::TlBufferParser p(&data);
    updates_getDifference::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(p.get_error());
  }
}

TEST(Compat237, Difference) {
  for (bool current : {false, true}) {
    auto data = wire((current ? "40ca8fb701000000" + topics : "a09cf400") + vectors +
                     (current ? "a1bbbc20" + ephemeral_current : callback) + peers + tail);
    td::TlBufferParser p(&data);
    auto result = updates_getDifference::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(!p.get_error());
    auto &diff = checked<updates_difference>(result);
    check_updates(diff, current);
    check_state(diff.state_);
  }
  reject_difference("a09cf400");
}

TEST(Compat237, DifferenceSlice) {
  for (bool current : {false, true}) {
    auto data = wire((current ? "532fc50701000000" + topics : "8119fba8") + vectors +
                     (current ? "a1bbbc20" + ephemeral_current : callback) + peers + tail);
    td::TlBufferParser p(&data);
    auto result = updates_getDifference::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(!p.get_error());
    auto &diff = checked<updates_differenceSlice>(result);
    check_updates(diff, current);
    check_state(diff.intermediate_state_);
  }
  reject_difference("8119fba8");
}
}  // namespace
