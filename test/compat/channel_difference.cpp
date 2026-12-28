#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// TDLib 562a82ab 的 telegram_api.tl 第 377、801、802 行。手写小端样本，频道 ID 超过 32 位。
constexpr td::int64 channel_id = 0x100000123LL;

TEST(Compat237, ChannelTooLongUpdate) {
  const string with_pts = "1f948d1001000000230100000100000067000000";
  const string without_pts = "1f948d10000000002401000001000000";
  const string current = "5a4e4e0f030000002501000001000000680000002a00000000f15365";
  auto data = wire("4042ae7415c4b51c03000000" + with_pts + without_pts + current +
                   "15c4b51c0000000015c4b51c0000000001f1536511000000");
  td::TlBufferParser p(&data);
  auto result = Updates::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &batch = checked<updates>(result);
  ASSERT_EQ(3u, batch.updates_.size());
  auto &first = checked<updateChannelTooLong>(batch.updates_[0]);
  ASSERT_EQ(channel_id, first.channel_id_);
  ASSERT_EQ(1, first.flags_);
  ASSERT_EQ(103, first.pts_);
  ASSERT_EQ(0, first.last_msg_id_);
  ASSERT_EQ(0, first.last_msg_date_);
  auto &second = checked<updateChannelTooLong>(batch.updates_[1]);
  ASSERT_EQ(channel_id + 1, second.channel_id_);
  ASSERT_EQ(0, second.flags_);
  ASSERT_EQ(0, second.pts_);
  auto &last = checked<updateChannelTooLong>(batch.updates_[2]);
  ASSERT_EQ(channel_id + 2, last.channel_id_);
  ASSERT_EQ(104, last.pts_);
  ASSERT_EQ(42, last.last_msg_id_);
  ASSERT_EQ(1700000000, last.last_msg_date_);
  ASSERT_EQ(1700000001, batch.date_);
  ASSERT_EQ(17, batch.seq_);

  for (const auto &bad : {with_pts.substr(0, with_pts.size() - 8), without_pts + "00000000"}) {
    auto bytes = wire(bad);
    td::TlBufferParser parser(&bytes);
    Update::fetch(parser);
    parser.fetch_end();
    ASSERT_TRUE(parser.get_error());
  }
}

// 消息、群、用户各有独立的后续字段。当前格式还在消息或会话之前插入 topics。
const string messages = "15c4b51c0100000084caa690010000002a0000001e37a5a22301000001000000";
const string peers = "15c4b51c01000000a7a19265210300000000000003416263"
                     "15c4b51c0100000083ccb8b10200000000000000630000000000000003426f62";
const string topics = "15c4b51c010000009b103f0222000000";

template <class Difference>
void check_difference(const Difference &diff, const array<object_ptr<Message>> &items, bool final, bool current) {
  ASSERT_EQ(current ? 7 : (final ? 3 : 0), diff.flags_);
  ASSERT_EQ(final, diff.final_);
  ASSERT_EQ(final ? 60 : 0, diff.timeout_);
  ASSERT_EQ(current ? 1u : 0u, diff.topics_.size());
  if (current) {
    ASSERT_EQ(34, checked<forumTopicDeleted>(diff.topics_.front()).id_);
  }
  ASSERT_EQ(1u, items.size());
  auto &msg = checked<messageEmpty>(items.front());
  ASSERT_EQ(42, msg.id_);
  ASSERT_EQ(channel_id, checked<peerChannel>(msg.peer_id_).channel_id_);
  ASSERT_EQ(1u, diff.chats_.size());
  auto &group = checked<chatForbidden>(diff.chats_.front());
  ASSERT_EQ(801, group.id_);
  ASSERT_EQ("Abc", group.title_);
  ASSERT_EQ(1u, diff.users_.size());
  auto &sender = checked<user>(diff.users_.front());
  ASSERT_EQ(99, sender.id_);
  ASSERT_EQ("Bob", sender.first_name_);
}

void reject_difference(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  updates_getChannelDifference::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

TEST(Compat237, ChannelDifference) {
  const string other_updates = "15c4b51c0100000008ac26f223010000010000002a00000055000000";
  const string body = messages + other_updates + peers;
  auto check = [&](const string &prefix, bool final, bool current) {
    auto data = wire(prefix + body);
    td::TlBufferParser p(&data);
    auto result = updates_getChannelDifference::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(!p.get_error());
    auto &diff = checked<updates_channelDifference>(result);
    ASSERT_EQ(103, diff.pts_);
    check_difference(diff, diff.new_messages_, final, current);
    ASSERT_EQ(1u, diff.other_updates_.size());
    auto &views = checked<updateChannelMessageViews>(diff.other_updates_.front());
    ASSERT_EQ(channel_id, views.channel_id_);
    ASSERT_EQ(42, views.id_);
    ASSERT_EQ(85, views.views_);
  };
  const string legacy = "4e67642003000000670000003c000000";
  check(legacy, true, false);
  check("4e6764200000000067000000", false, false);
  check("3de19dd207000000670000003c000000" + topics, true, true);
  reject_difference(legacy + body.substr(0, body.size() - 8));
  reject_difference(legacy + body + "00000000");
  reject_difference(legacy + messages + "15c4b51cffffffff" + peers);
}

TEST(Compat237, ChannelDifferenceTooLong) {
  // 大缺口的 pts 在 dialog 内，紧跟通知设置，末条及未读数分别由 dialog 给出。
  const string snapshot = "f3f789fc010000001e37a5a223010000010000002a000000270000002800000003000000"
                          "0100000002000000000000000c2c6299000000002d010000";
  const string body = snapshot + messages + peers;
  auto check = [&](const string &prefix, bool final, bool current) {
    auto data = wire(prefix + body);
    td::TlBufferParser p(&data);
    auto result = updates_getChannelDifference::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(!p.get_error());
    auto &diff = checked<updates_channelDifferenceTooLong>(result);
    auto &chat = checked<dialog>(diff.dialog_);
    ASSERT_EQ(channel_id, checked<peerChannel>(chat.peer_).channel_id_);
    ASSERT_EQ(42, chat.top_message_);
    ASSERT_EQ(39, chat.read_inbox_max_id_);
    ASSERT_EQ(40, chat.read_outbox_max_id_);
    ASSERT_EQ(3, chat.unread_count_);
    ASSERT_EQ(1, chat.unread_mentions_count_);
    ASSERT_EQ(2, chat.unread_reactions_count_);
    ASSERT_EQ(301, chat.pts_);
    check_difference(diff, diff.messages_, final, current);
  };
  const string legacy = "fec6bca4030000003c000000";
  check(legacy, true, false);
  check("fec6bca400000000", false, false);
  check("8177b315070000003c000000" + topics, true, true);
  reject_difference(legacy + body.substr(0, body.size() - 8));
  reject_difference(legacy + body + "00000000");
  reject_difference(legacy + topics + body);  // 会话位置出现错误类型。
}
}  // namespace
