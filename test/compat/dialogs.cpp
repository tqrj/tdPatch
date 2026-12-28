#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 独立小端样本。223 层（8b005a6ec7，L235）的未读反应数后紧接通知设置。
// 237 层同一位置多了投票未读数。两种对话共用的末尾含 pts、归档号和自动删除时间。
const string counts = "350000001e37a5a223010000010000002a0000002700000028000000030000000100000002000000";
const string settings = "0c2c62990400000000f153652d0100000100000080510100";
const string old_dialog = "c6088ad5" + counts + settings;
const string current_dialog = "f3f789fc" + counts + "05000000" + settings;
const string empty = "15c4b51c00000000";

template <class Method>
void reject_page(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  Method::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

void check_dialog(const dialog &d, int polls) {
  ASSERT_EQ(0x100000123LL, checked<peerChannel>(d.peer_).channel_id_);
  ASSERT_TRUE(d.pinned_ && !d.spam_);
  ASSERT_EQ(42, d.top_message_);
  ASSERT_EQ(39, d.read_inbox_max_id_);
  ASSERT_EQ(40, d.read_outbox_max_id_);
  ASSERT_EQ(3, d.unread_count_);
  ASSERT_EQ(1, d.unread_mentions_count_);
  ASSERT_EQ(2, d.unread_reactions_count_);
  ASSERT_EQ(polls, d.unread_poll_votes_count_);
  ASSERT_EQ(1700000000, checked<peerNotifySettings>(d.notify_settings_).mute_until_);
  ASSERT_EQ(301, d.pts_);
  ASSERT_EQ(1, d.folder_id_);
  ASSERT_EQ(86400, d.ttl_period_);
}

TEST(Compat237, MixedDialogs) {
  const string head = "93d9fd2d0000000015c4b51c03000000" + current_dialog;
  const string tail = current_dialog + empty + empty + empty;
  auto data = wire(head + old_dialog + tail);
  td::TlBufferParser p(&data);
  auto result = messages_getDialogs::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &page = checked<messages_dialogs>(result);
  ASSERT_EQ(3u, page.dialogs_.size());
  check_dialog(checked<dialog>(page.dialogs_[0]), 5);
  check_dialog(checked<dialog>(page.dialogs_[1]), 0);
  check_dialog(checked<dialog>(page.dialogs_[2]), 5);
  reject_page<messages_getDialogs>(head + "c6088ad5" + counts + tail);  // 通知设置位置遇到另一条对话。
}

// 5aec5b120e 的 L130、105481a3da 的 L130。前一个群缺少社区字段，后一个已退出且关联社区。
// 同名群采用不同的 64 位标识，237 的第三个群另有 pinned_msg_id。
const string channel_227 = "1cb1321c4021020000000000230100000100000044332211010000000341626303616263"
                           "1c01c13700f1536512000000";
const string channel_230 = "c6349fd404010400000010002401000001000000034162631c01c13701f15365"
                           "1804129f00000002000000002c00000001000000";
const string channel_237 = "4052d17a00010000000040002501000001000000034e65771c01c13702f1536537000000";
const string channels = "15c4b51c03000000" + channel_227 + channel_230 + channel_237;

TEST(Compat237, DialogChannels) {
  const string head = "93d9fd2d00000000" + empty + empty;
  auto data = wire(head + channels + empty);
  td::TlBufferParser p(&data);
  auto result = messages_getDialogs::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  const auto &chats = checked<messages_dialogs>(result).chats_;
  ASSERT_EQ(3u, chats.size());
  auto &first = checked<channel>(chats[0]);
  ASSERT_EQ(0x100000123LL, first.id_);
  ASSERT_EQ(0x111223344LL, first.access_hash_);
  ASSERT_EQ("Abc", first.title_);
  ASSERT_EQ("abc", first.username_);
  ASSERT_TRUE(first.megagroup_ && !first.left_);
  ASSERT_EQ(18, first.participants_count_);
  ASSERT_EQ(0, first.flags2_);
  auto &second = checked<channel>(chats[1]);
  ASSERT_EQ(0x100000124LL, second.id_);
  ASSERT_EQ("Abc", second.title_);
  ASSERT_TRUE(second.megagroup_ && second.left_);
  ASSERT_TRUE(checked<chatBannedRights>(second.default_banned_rights_).send_plain_);
  ASSERT_EQ(1 << 20, second.flags2_);
  ASSERT_EQ(0x10000002cLL, second.linked_community_id_);
  auto &last = checked<channel>(chats[2]);
  ASSERT_EQ(0x100000125LL, last.id_);
  ASSERT_EQ("New", last.title_);
  ASSERT_EQ(55, last.pinned_msg_id_);
  reject_page<messages_getDialogs>(head + "15c4b51c01000000" + channel_227.substr(0, channel_227.size() - 8));
  reject_page<messages_getDialogs>(head + "15c4b51c01000000" + channel_230.substr(0, channel_230.size() - 8));
}

// 5aec5b120e L115。第一个用户末尾的付费消息字段仍为 long，紧跟的 237 用户才有社区字段。
const string user_227 = "884377310b000000008000006300000001000000785634120100000003426f6203626f620800000001000000";
const string users = "15c4b51c02000000" + user_227 + "83ccb8b10200000000002000640000000100000003416e612c00000001000000";
const string messages = "15c4b51c0100000084caa690010000002a0000001e37a5a22301000001000000";
const string dialog_body = "15c4b51c01000000" + old_dialog + messages + channels + users;

template <class Page>
void check_peers(const Page &page) {
  ASSERT_EQ(1u, page.messages_.size());
  auto &last = checked<messageEmpty>(page.messages_[0]);
  ASSERT_EQ(42, last.id_);
  ASSERT_EQ(0x100000123LL, checked<peerChannel>(last.peer_id_).channel_id_);
  ASSERT_EQ(3u, page.chats_.size());
  ASSERT_EQ(0x100000123LL, checked<channel>(page.chats_[0]).id_);
  ASSERT_EQ(2u, page.users_.size());
  auto &sender = checked<user>(page.users_[0]);
  ASSERT_EQ(0x100000063LL, sender.id_);
  ASSERT_EQ(0x112345678LL, sender.access_hash_);
  ASSERT_EQ("Bob", sender.first_name_);
  ASSERT_EQ("bob", sender.username_);
  ASSERT_EQ(1 << 15, sender.flags2_);
  ASSERT_EQ(0x100000008LL, sender.send_paid_messages_stars_);
  auto &next = checked<user>(page.users_[1]);
  ASSERT_EQ("Ana", next.first_name_);
  ASSERT_EQ(0x10000002cLL, next.linked_community_id_);
}

template <class Page>
void check_page(const Page &page, bool topics) {
  ASSERT_EQ(topics ? 1u : 0u, page.topics_.size());
  if (topics) {
    ASSERT_EQ(9, checked<forumTopicDeleted>(page.topics_[0]).id_);
  }
  ASSERT_EQ(1u, page.dialogs_.size());
  check_dialog(checked<dialog>(page.dialogs_[0]), 0);
  check_peers(page);
}

const string topic_list = "15c4b51c010000009b103f0209000000";

TEST(Compat237, DialogUsers) {
  auto data = wire("93d9fd2d01000000" + topic_list + dialog_body);
  td::TlBufferParser p(&data);
  auto result = messages_getDialogs::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  check_page(checked<messages_dialogs>(result), true);
  reject_page<messages_getDialogs>("93d9fd2d00000000" + empty + empty + empty + "15c4b51c01000000" +
                                   user_227.substr(0, user_227.size() - 8));
}

// 562a82abf9 L318、319。两种旧容器都没有 flags，只有分片在第一个向量前提供总数。
TEST(Compat237, DialogPagination) {
  const string full = "406cba15" + dialog_body;
  const string slice = "f394e07129000000" + dialog_body;
  const string current = "447074d10100000029000000" + topic_list + dialog_body;
  auto data = wire(full);
  td::TlBufferParser p(&data);
  auto result = messages_getDialogs::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  check_page(checked<messages_dialogs>(result), false);
  for (const auto &body : {slice, current}) {
    auto bytes = wire(body);
    td::TlBufferParser parser(&bytes);
    auto response = messages_getDialogs::fetch_result(parser);
    parser.fetch_end();
    ASSERT_TRUE(!parser.get_error());
    auto &page = checked<messages_dialogsSlice>(response);
    ASSERT_EQ(41, page.count_);
    check_page(page, body == current);
  }
  for (const auto &body : {full, slice}) {
    reject_page<messages_getDialogs>(body.substr(0, body.size() - 8));
    reject_page<messages_getDialogs>(body + "00000000");
  }
  reject_page<messages_getDialogs>("406cba1515c4b51cffffffff" + empty + empty + empty);
  reject_page<messages_getDialogs>("f394e0712900000015c4b51c01000000" + user_227 + empty + empty + empty);
}

// 562a82abf9 L896。指定会话的 users 向量之后还必须完整读取 updates.state。
TEST(Compat237, PeerDialogs) {
  const string body = dialog_body + "3e2a6ca5650000000400000001f153651100000006000000";
  const string legacy = "54c37133" + body;
  const string current = "e5f349a701000000" + topic_list + body;
  for (const auto &hex : {legacy, current}) {
    auto data = wire(hex);
    td::TlBufferParser p(&data);
    auto result = messages_getPeerDialogs::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(!p.get_error());
    auto &page = checked<messages_peerDialogs>(result);
    check_page(page, hex == current);
    auto &state = checked<updates_state>(page.state_);
    ASSERT_EQ(101, state.pts_);
    ASSERT_EQ(4, state.qts_);
    ASSERT_EQ(1700000001, state.date_);
    ASSERT_EQ(17, state.seq_);
    ASSERT_EQ(6, state.unread_count_);
  }
  reject_page<messages_getPeerDialogs>(legacy.substr(0, legacy.size() - 8));
  reject_page<messages_getPeerDialogs>(legacy + "00000000");
  reject_page<messages_getPeerDialogs>("406cba15" + body);  // 不能把普通整页当成指定会话。
}

// 8b005a6ec7 L1627 与 562a82abf9 L1698。223 话题在未读反应数后立即读取创建者。
// 整页及逐条布局彼此独立，旧容器没有 top_icons 向量，仍保留主题排序方式和结尾 pts。
TEST(Compat237, ForumTopics) {
  const string legacy = "d3177636010000000a000000";
  const string current = "956ecea90300000015c4b51c0100000007000000010000000a000000";
  const string title = "0900000000f153651e37a5a223010000010000000348656c44332200";
  const string counters = "2a0000002700000028000000030000000100000002000000";
  const string old_topic = "ca0effcd05000000" + title + "0800000001000000" + counters;
  const string new_topic = "15d8dafc04000000" + title + counters + "07000000";
  const string author = "2217515963000000010000000c2c62990400000001f15365";
  const string tail = messages + channels + users + "99010000";
  for (const auto &head : {legacy, current}) {
    for (const auto &item : {old_topic, new_topic}) {
      auto data = wire(head + "15c4b51c01000000" + item + author + tail);
      td::TlBufferParser p(&data);
      auto result = messages_getForumTopics::fetch_result(p);
      p.fetch_end();
      ASSERT_TRUE(!p.get_error());
      auto &page = checked<messages_forumTopics>(result);
      ASSERT_TRUE(page.order_by_create_date_);
      ASSERT_EQ(10, page.count_);
      ASSERT_EQ(head == legacy ? 0u : 1u, page.top_icons_.size());
      if (head == current) {
        ASSERT_EQ(0x100000007LL, page.top_icons_[0]);
      }
      ASSERT_EQ(1u, page.topics_.size());
      auto &topic = checked<forumTopic>(page.topics_[0]);
      ASSERT_TRUE(topic.closed_);
      ASSERT_EQ(9, topic.id_);
      ASSERT_EQ(0x100000123LL, checked<peerChannel>(topic.peer_).channel_id_);
      ASSERT_EQ("Hel", topic.title_);
      ASSERT_EQ(item == old_topic ? 0x100000008LL : 0, topic.icon_emoji_id_);
      ASSERT_EQ(42, topic.top_message_);
      ASSERT_EQ(39, topic.read_inbox_max_id_);
      ASSERT_EQ(40, topic.read_outbox_max_id_);
      ASSERT_EQ(3, topic.unread_count_);
      ASSERT_EQ(1, topic.unread_mentions_count_);
      ASSERT_EQ(2, topic.unread_reactions_count_);
      ASSERT_EQ(item == old_topic ? 0 : 7, topic.unread_poll_votes_count_);
      ASSERT_EQ(0x100000063LL, checked<peerUser>(topic.from_id_).user_id_);
      ASSERT_EQ(1700000001, checked<peerNotifySettings>(topic.notify_settings_).mute_until_);
      check_peers(page);
      ASSERT_EQ(409, page.pts_);
    }
  }
  const string prefix = legacy + "15c4b51c01000000" + old_topic;
  reject_page<messages_getForumTopics>(prefix + "07000000" + author + tail);
  reject_page<messages_getForumTopics>(prefix + author + tail.substr(0, tail.size() - 8));
  reject_page<messages_getForumTopics>(prefix + author + tail + "00000000");
}
}  // namespace
