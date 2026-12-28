#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 独立编排 messages.messages。在两条现版消息之间放入目标消息，后接话题、群和用户向量。
string history_page(const string &target) {
  return "eae7731d15c4b51c03000000"
         "d3b9007602010000000000006400000022175159b168de3a0000000022175159630000000000000064f15365036e6577" +
         target +
         "d3b9007600010000000000006200000022175159630000000000000022175159630000000000000062f15365056d796f6c640000"
         "15c4b51c0000000015c4b51c01000000a7a19265210300000000000003677270"
         "15c4b51c010000007a4bbcd36300000000000000";
}

object_ptr<messages_Messages> read_history(const string &target) {
  auto data = wire(history_page(target));
  td::TlBufferParser p(&data);
  auto result = messages_getHistory::fetch_result(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  auto &page = checked<messages_messages>(result);
  ASSERT_EQ(3u, page.messages_.size());
  auto &newer = checked<message>(page.messages_[0]);
  ASSERT_EQ(100, newer.id_);
  ASSERT_EQ("new", newer.message_);
  ASSERT_TRUE(newer.out_);
  ASSERT_EQ(987654321, checked<peerUser>(newer.from_id_).user_id_);
  auto &target_message = checked<message>(page.messages_[1]);
  ASSERT_EQ(99, target_message.id_);
  ASSERT_EQ(99, checked<peerUser>(target_message.peer_id_).user_id_);
  ASSERT_EQ(1700000099, target_message.date_);
  ASSERT_EQ("hello", target_message.message_);
  auto &older = checked<message>(page.messages_[2]);
  ASSERT_EQ(98, older.id_);
  ASSERT_EQ("myold", older.message_);
  ASSERT_TRUE(!older.out_);
  ASSERT_EQ(99, checked<peerUser>(older.from_id_).user_id_);
  ASSERT_TRUE(page.topics_.empty());
  ASSERT_EQ(1u, page.chats_.size());
  auto &group = checked<chatForbidden>(page.chats_[0]);
  ASSERT_EQ(801, group.id_);
  ASSERT_EQ("grp", group.title_);
  ASSERT_EQ(1u, page.users_.size());
  ASSERT_EQ(99, checked<userEmpty>(page.users_[0]).id_);
  return result;
}

void check_history_entity(const message &msg) {
  ASSERT_EQ(1u, msg.entities_.size());
  auto &bold = checked<messageEntityBold>(msg.entities_[0]);
  ASSERT_EQ(1, bold.offset_);
  ASSERT_EQ(3, bold.length_);
}

TEST(Compat237, HistoryMessage) {
  // TDLib 224 (6f8eb8e899) 的 3ae56482 没有 guestchat_via_from，225 (7e3361e5a4) 的 95ef6f2b 可带此项。
  // 两版都有两组 flags、from_rank 和末尾的 summary_from_language，没有 rich_message。
  auto check = [](const string &id, bool guest) {
    const string prefix = guest ? "8001000000180800" : "8001000000180000";
    const string via = guest ? "221751595800000000000000" : "";
    auto result = read_history(id + prefix +
                               "63000000221751596300000000000000036d6f64221751596300000000000000" + via +
                               "63f153650568656c6c6f000015c4b51c01000000c90b61bd010000000300000002656e00");
    auto &msg = checked<message>(checked<messages_messages>(result).messages_[1]);
    ASSERT_EQ(99, checked<peerUser>(msg.from_id_).user_id_);
    ASSERT_EQ("mod", msg.from_rank_);
    ASSERT_TRUE(!msg.out_);
    ASSERT_EQ(guest, msg.guestchat_via_from_ != nullptr);
    if (guest) {
      ASSERT_EQ(88, checked<peerUser>(msg.guestchat_via_from_).user_id_);
    }
    check_history_entity(msg);
    ASSERT_EQ("en", msg.summary_from_language_);
    ASSERT_TRUE(!msg.rich_message_);
  };
  check("d3b90076", true);
  check("8264e53a", false);
  check("2b6fef95", true);
}

// 现版消息只替换内嵌回复头，紧随其后的日期、正文和实体必须仍然对齐。
TEST(Compat237, HistoryReply) {
  auto check = [](const string &header, bool has_poll) {
    auto result = read_history("d3b90076880100000000000063000000221751596300000000000000221751596300000000000000" +
                               header + "63f153650568656c6c6f000015c4b51c01000000c90b61bd0100000003000000");
    auto &msg = checked<message>(checked<messages_messages>(result).messages_[1]);
    auto &reply = checked<messageReplyHeader>(msg.reply_to_);
    ASSERT_EQ(98, reply.reply_to_msg_id_);
    ASSERT_EQ(99, checked<peerUser>(reply.reply_to_peer_id_).user_id_);
    ASSERT_EQ(51, reply.reply_to_top_id_);
    ASSERT_TRUE(reply.quote_);
    ASSERT_EQ("old", reply.quote_text_);
    ASSERT_EQ(1u, reply.quote_entities_.size());
    auto &bold = checked<messageEntityBold>(reply.quote_entities_[0]);
    ASSERT_EQ(0, bold.offset_);
    ASSERT_EQ(3, bold.length_);
    ASSERT_EQ(2, reply.quote_offset_);
    ASSERT_TRUE(reply.quote_rich_.empty());
    ASSERT_EQ(has_poll, reply.reply_to_ephemeral_);
    if (has_poll) {
      ASSERT_EQ(0, reply.todo_item_id_);
      ASSERT_EQ(td::Slice("\x00\xfe", 2), reply.poll_option_.as_slice());
    } else {
      ASSERT_EQ(73, reply.todo_item_id_);
      ASSERT_TRUE(reply.poll_option_.empty());
    }
    check_history_entity(msg);
  };
  const string quote = "6200000022175159630000000000000033000000036f6c6415c4b51c01000000c90b61bd000000000300000002000000";
  check("75abb5ddd3360000" + quote + "0200fe00", true);
  check("0b561769d30e0000" + quote + "49000000", false);  // TDLib 223，末字段是 todo_item_id
  check("66dd971bd3360000" + quote + "0200fe00", true);   // TDLib 224～230，可带 poll_option
}

TEST(Compat237, HistoryPhoto) {
  // TDLib 223 (8b005a6ec7) 的 messageMediaPhoto 只有 photo、ttl_seconds 和 spoiler，没有实况视频。
  auto check = [](const string &media, bool present) {
    auto result = read_history("d3b90076800300000000000063000000221751596300000000000000221751596300000000000000"
                               "63f153650568656c6c6f0000" + media + "15c4b51c01000000c90b61bd0100000003000000");
    auto &msg = checked<message>(checked<messages_messages>(result).messages_[1]);
    auto &attachment = checked<messageMediaPhoto>(msg.media_);
    ASSERT_TRUE(!attachment.live_photo_ && !attachment.video_);
    ASSERT_EQ(present, attachment.spoiler_);
    ASSERT_EQ(present, attachment.photo_ != nullptr);
    ASSERT_EQ(present, (attachment.flags_ & messageMediaPhoto::TTL_SECONDS_MASK) != 0);
    if (present) {
      ASSERT_EQ(60, attachment.ttl_seconds_);
      auto &image = checked<photo>(attachment.photo_);
      ASSERT_EQ(123456789012345LL, image.id_);
      ASSERT_EQ(0x123456789abcdef0LL, image.access_hash_);
      ASSERT_EQ(td::Slice("\x00\xfe\xff", 3), image.file_reference_.as_slice());
      ASSERT_EQ(1700000099, image.date_);
      ASSERT_EQ(1u, image.sizes_.size());
      auto &size = checked<photoSize>(image.sizes_[0]);
      ASSERT_EQ("x", size.type_);
      ASSERT_EQ(800, size.w_);
      ASSERT_EQ(600, size.h_);
      ASSERT_EQ(54321, size.size_);
      ASSERT_EQ(2, image.dc_id_);
    }
    check_history_entity(msg);
  };
  const string image = "0d000000657a19fb0000000079df0d8648700000f0debc9a785634120300feff63f15365"
                       "15c4b51c01000000608ec77501780000200300005802000031d40000020000003c000000";
  check("63eb16e2" + image, true);
  check("d7505169" + image, true);
  check("d750516900000000", false);
}

// 旧消息只带回复头，头内无可选字段。未声明的字段不能取得存在位。
TEST(Compat237, HistoryOptionalFields) {
  for (const string &target : {
           "8264e53a0800000000000000630000002217515963000000000000000b5617690000000063f153650568656c6c6f0000",
           "2b6fef9508000000000000006300000022175159630000000000000066dd971b0000000063f153650568656c6c6f0000"}) {
    auto result = read_history(target);
    auto &msg = checked<message>(checked<messages_messages>(result).messages_[1]);
    ASSERT_EQ(8, msg.flags_);
    ASSERT_EQ(0, msg.flags2_);
    ASSERT_TRUE(!msg.from_id_ && !msg.guestchat_via_from_ && !msg.rich_message_);
    ASSERT_TRUE(msg.entities_.empty() && msg.summary_from_language_.empty());
    auto &header = checked<messageReplyHeader>(msg.reply_to_);
    ASSERT_EQ(0, header.flags_);
    ASSERT_TRUE(!header.reply_to_peer_id_ && !header.reply_to_ephemeral_);
    ASSERT_TRUE(header.poll_option_.empty() && header.quote_rich_.empty());
  }
}

TEST(Compat237, HistoryRejectsMalformedInput) {
  auto reject = [](const string &hex) {
    auto data = wire(hex);
    td::TlBufferParser p(&data);
    messages_getHistory::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(p.get_error());
  };
  const string peer = "63000000221751596300000000000000";
  const string text = "63f153650568656c6c6f0000";
  const string prefix = "8264e53a0800000000000000" + peer;
  const string target = prefix + "0b5617691000000062000000" + text;
  read_history(target);
  const string valid = history_page(target);
  reject(valid.substr(0, valid.size() - 8));
  reject(valid + "00000000");
  reject(history_page(prefix + "efbeadde00000000" + text));  // 未知回复头
  reject(history_page(prefix + "d750516900000000" + text));  // 已知旧照片不能出现在回复头的位置
  reject(history_page(prefix + "66dd971b8000000015c4b51cffffffff" + text));  // 非法的引用实体数量
  reject(history_page("2b6fef950002000000000000" + peer + text + "d750516901000000efbeadde"));  // 照片对象损坏
}
}  // namespace
