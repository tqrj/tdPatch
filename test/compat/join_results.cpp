#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// WebView 之后是机器人和另一位用户，机器人标识和查询编号都超过 32 位。
const string join_users = "15c4b51c02000000"
                          "83ccb8b103400000000010006300000001000000e703000000000000054775617264000007000000"
                          "7a4bbcd34d00000000000000";

template <class Query>
void check_guard_result(const string &head, td::int64 query_id) {
  auto data = wire(head + join_users);
  td::TlBufferParser p(&data);
  auto result = Query::fetch_result(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  auto &pending = checked<messages_chatInviteJoinResultWebView>(result);
  ASSERT_EQ(0x100000063LL, pending.bot_id_);
  ASSERT_EQ(query_id, pending.query_id_);
  ASSERT_EQ(2u, pending.users_.size());
  auto &bot = checked<user>(pending.users_[0]);
  ASSERT_EQ(0x100000063LL, bot.id_);
  ASSERT_TRUE(bot.bot_ && bot.bot_guard_);
  ASSERT_EQ(999, bot.access_hash_);
  ASSERT_EQ("Guard", bot.first_name_);
  ASSERT_EQ(7, bot.bot_info_version_);
  ASSERT_EQ(77, checked<userEmpty>(pending.users_[1]).id_);
}

TEST(Compat237, JoinWebViewDirectQuery) {
  check_guard_result<channels_joinChannel>("d329ca6163000000010000000100000000002000", 9007199254740993LL);
  // Desktop 226（5c5bacaf41，L2175）在 bot_id 与 query_id 之间多一个 URL。
  check_guard_result<messages_importChatInvite>("f4bd4b776300000001000000066c6567616379000100000000002000",
                                               9007199254740993LL);
}

// TDLib 227（5aec5b120e，L2228、L1570）由嵌套 WebViewResult 的位 0 决定是否读 query_id。
// 缺号时保留待审批及机器人资料，不能从 URL 中的 ?query_id=9 推测编号。
TEST(Compat237, JoinWebViewNestedQuery) {
  const string webview = "37c3512f630000000100000098ff224d";
  check_guard_result<channels_joinChannel>(webview + "03000000feffffffffffffff066c656761637900", -2);
  check_guard_result<messages_importChatInvite>(webview + "020000000b3f71756572795f69643d39", 0);
}

// TDLib 223～225（7e3361e5a4，L434）只有申请人资料，qts 后直接接下一条更新。
const string requester_fields = "1e37a5a2210300000000000000f153654d000000000000000362696fb77a10ed2a000000";

TEST(Compat237, JoinRequesterUpdate) {
  auto check = [](const string &request, bool with_query) {
    auto data = wire("4042ae7415c4b51c0300000006dd29a2" + request + "094c5b632203000000000000" + join_users +
                     "15c4b51c0000000001f1536511000000");
    td::TlBufferParser p(&data);
    auto result = Updates::fetch(p);
    p.fetch_end();
    LOG_CHECK(!p.get_error()) << p.get_error();
    auto &batch = checked<updates>(result);
    ASSERT_EQ(3u, batch.updates_.size());
    checked<updateConfig>(batch.updates_[0]);
    auto &pending = checked<updateBotChatInviteRequester>(batch.updates_[1]);
    ASSERT_EQ(801, checked<peerChannel>(pending.peer_).channel_id_);
    ASSERT_EQ(1700000000, pending.date_);
    ASSERT_EQ(77, pending.user_id_);
    ASSERT_EQ("bio", pending.about_);
    checked<chatInvitePublicJoinRequests>(pending.invite_);
    ASSERT_EQ(42, pending.qts_);
    ASSERT_EQ(with_query ? 1 : 0, pending.flags_);
    ASSERT_EQ(with_query ? 9007199254740993LL : 0, pending.query_id_);
    ASSERT_EQ(802, checked<updateChannel>(batch.updates_[2]).channel_id_);
    ASSERT_EQ(2u, batch.users_.size());
    ASSERT_EQ(77, checked<userEmpty>(batch.users_[1]).id_);
    ASSERT_EQ(1700000001, batch.date_);
    ASSERT_EQ(17, batch.seq_);
  };
  check("794db37c01000000" + requester_fields + "0100000000002000", true);
  check("794db37c00000000" + requester_fields, false);
  check("86a9df11" + requester_fields, false);
}

template <class Result>
void reject_join_data(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  Result::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

TEST(Compat237, JoinRejectsMalformedInput) {
  const string direct = "f4bd4b776300000001000000066c6567616379000100000000002000";
  const string nested = "37c3512f6300000001000000";
  reject_join_data<messages_ChatInviteJoinResult>(direct + "15c4b51cffffffff");
  reject_join_data<messages_ChatInviteJoinResult>(direct + join_users.substr(0, join_users.size() - 8));
  reject_join_data<messages_ChatInviteJoinResult>(direct + join_users + "01000000");
  reject_join_data<messages_ChatInviteJoinResult>(nested + "efbeadde" + join_users);
  reject_join_data<messages_ChatInviteJoinResult>(nested + "b77a10ed" + join_users);
  reject_join_data<messages_ChatInviteJoinResult>(nested + "98ff224d0100000001000000");
  reject_join_data<messages_ChatInviteJoinResult>(nested + "98ff224d000000000375726c" + join_users + "00000000");
  reject_join_data<Update>("86a9df11" + requester_fields.substr(0, requester_fields.size() - 8));
  reject_join_data<Update>("86a9df11" + requester_fields + "0100000000002000");
  reject_join_data<messages_ChatInviteJoinResult>("86a9df11" + requester_fields);
}
}  // namespace
