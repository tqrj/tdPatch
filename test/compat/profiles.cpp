#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// users.userFull 和 messages.chatFull 都在资料对象后携带两个向量。检查后续对象归属和整包边界。
const string profile_peers = "15c4b51c02000000"
                             "4052d17a002100000000000021030000000000004926000000000000036772701c01c13700f15365"
                             "54e9ef65002000000000000022030000000000004a26000000000000036875621c01c13700f15365"
                             "15c4b51c020000007a4bbcd34d000000000000007a4bbcd36300000000000000";

template <class Query>
auto read_profile_result(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  auto result = Query::fetch_result(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  ASSERT_TRUE(result != nullptr);
  return result;
}

template <class Query>
auto read_profile(const string &hex) {
  auto result = read_profile_result<Query>(hex + profile_peers);
  ASSERT_EQ(2u, result->chats_.size());
  auto &group = checked<channel>(result->chats_[0]);
  ASSERT_EQ(801, group.id_);
  ASSERT_EQ("grp", group.title_);
  auto &hub = checked<community>(result->chats_[1]);
  ASSERT_EQ(802, hub.id_);
  ASSERT_EQ("hub", hub.title_);
  ASSERT_EQ(2u, result->users_.size());
  ASSERT_EQ(77, checked<userEmpty>(result->users_[0]).id_);
  ASSERT_EQ(99, checked<userEmpty>(result->users_[1]).id_);
  return result;
}

TEST(Compat237, ProfileVerificationText) {
  auto check = [](const string &verification, bool current) {
    auto result = read_profile<users_getFullUser>(
        "2e156d3bad74c71203000000005000004d000000000000000362696f4bc84124000000000c2c62990000000007000000" +
        verification + "3900000000000000");
    auto &user = checked<userFull>(result->full_user_);
    ASSERT_EQ(77, user.id_);
    ASSERT_EQ("bio", user.about_);
    auto &bot = checked<botVerification>(user.bot_verification_);
    ASSERT_EQ(99, bot.bot_id_);
    ASSERT_EQ(0x100000123LL, bot.icon_);
    auto &text = checked<textWithEntities>(bot.description_);
    ASSERT_EQ("认证", text.text_);
    ASSERT_EQ(current ? 1u : 0u, text.entities_.size());
    if (current) {
      auto &bold = checked<messageEntityBold>(text.entities_[0]);
      ASSERT_EQ(0, bold.offset_);
      ASSERT_EQ(2, bold.length_);
    }
    ASSERT_EQ(57, user.send_paid_messages_stars_);
  };
  check("d90e2ef76300000000000000230100000100000046311f7506e8aea4e8af810015c4b51c01000000c90b61bd0000000002000000",
        true);
  // TDLib 229 (98e8620823)，botVerification#f93cd45c 的 description 为必填字符串。
  check("5cd43cf96300000000000000230100000100000006e8aea4e8af8100", false);
}

// 现版 userFull 内嵌 BotInfo，后接 pinned_msg_id 和 common_chats_count。
auto read_profile_bot(const string &info) {
  auto result = read_profile<users_getFullUser>(
      "2e156d3bad74c71248000000000000004d000000000000004bc84124000000000c2c62990000000099028a4d" +
      info + "5b00000007000000");
  auto &user = checked<userFull>(result->full_user_);
  ASSERT_EQ(77, user.id_);
  ASSERT_EQ(91, user.pinned_msg_id_);
  ASSERT_EQ(7, user.common_chats_count_);
  ASSERT_EQ(77, checked<botInfo>(user.bot_info_).user_id_);
  return result;
}

TEST(Compat237, ProfileVerifierSettings) {
  auto check = [](const string &settings, bool can_modify, const char *description) {
    auto result = read_profile_bot("010200004d00000000000000" + settings);
    auto &bot = checked<botVerifierSettings>(result->full_user_->bot_info_->verifier_settings_);
    ASSERT_EQ(0x100000123LL, bot.icon_);
    ASSERT_EQ("org", bot.company_);
    ASSERT_EQ(can_modify, bot.can_modify_custom_description_);
    ASSERT_EQ(description != nullptr, (bot.flags_ & 1) != 0);
    ASSERT_EQ(description != nullptr, bot.custom_description_ != nullptr);
    if (description) {
      auto &text = checked<textWithEntities>(bot.custom_description_);
      ASSERT_EQ(description, text.text_);
      ASSERT_TRUE(text.entities_.empty());
    }
  };
  check("ffef2aa1030000002301000001000000036f726746311f750341264215c4b51c00000000", true, "A&B");
  // TDLib 229 (98e8620823)，botVerifierSettings#b0cd6617。权限位与说明存在位相互独立。
  check("1766cdb0030000002301000001000000036f726703412642", true, "A&B");
  check("1766cdb0010000002301000001000000036f726700000000", false, "");
  check("1766cdb0020000002301000001000000036f7267", true, nullptr);
}

// TDLib 227 (5aec5b120e)，botCommand#c27ac8c7 没有 flags。只有两侧的现版命令可为临时命令。
TEST(Compat237, ProfileBotCommand) {
  auto result = read_profile_bot("850000004d0000000000000015c4b51c03000000"
                                 "d2d6529801000000036f6e6503616263"
                                 "c7c87ac20468656c7000000006e5b8aee58aa900"
                                 "d2d65298010000000374776f0378797a036f7267");
  auto &bot = *result->full_user_->bot_info_;
  ASSERT_EQ(3u, bot.commands_.size());
  ASSERT_TRUE(checked<botCommand>(bot.commands_[0]).ephemeral_);
  auto &command = checked<botCommand>(bot.commands_[1]);
  ASSERT_TRUE(!command.ephemeral_);
  ASSERT_EQ("help", command.command_);
  ASSERT_EQ("帮助", command.description_);
  auto &next = checked<botCommand>(bot.commands_[2]);
  ASSERT_TRUE(next.ephemeral_);
  ASSERT_EQ("two", next.command_);
  ASSERT_EQ("xyz", next.description_);
  ASSERT_EQ("org", bot.privacy_policy_url_);
}

// TDLib 233 (562a82abf9)，peerSettings#f47741f7 到 photo_change_date 为止。
TEST(Compat237, ProfilePeerSettings) {
  auto check = [](const string &settings, bool current) {
    auto result = read_profile<messages_getPeerSettings>("4db98068" + settings);
    auto &peer = checked<peerSettings>(result->settings_);
    ASSERT_TRUE(peer.report_spam_ && peer.business_bot_paused_);
    ASSERT_TRUE(!peer.business_bot_can_reply_ && !peer.invite_members_);
    ASSERT_EQ("req", peer.request_chat_title_);
    ASSERT_EQ(1700000000, peer.request_chat_date_);
    ASSERT_EQ(99, peer.business_bot_id_);
    ASSERT_EQ("url", peer.business_bot_manage_url_);
    ASSERT_EQ("GB", peer.phone_country_);
    ASSERT_EQ(1700000100, peer.photo_change_date_);
    ASSERT_EQ(current, peer.spam_);
    ASSERT_EQ(current ? 0x3f2a01 : 0x72a01, peer.flags_);
    ASSERT_EQ(current ? 77 : 0, peer.bot_inviter_id_);
    ASSERT_EQ(current ? 99 : 0, peer.bot_owner_id_);
  };
  const string fields = "0372657100f1536563000000000000000375726c0247420011f1536564f15365";
  check("4bc84124012a3f00" + fields + "4d000000000000006300000000000000", true);
  check("f74177f4012a0700" + fields, false);
  auto empty = read_profile<messages_getPeerSettings>("4db98068f74177f400000000");
  auto &blank = checked<peerSettings>(empty->settings_);
  ASSERT_EQ(0, blank.flags_);
  ASSERT_TRUE(!blank.business_bot_can_reply_ && !blank.invite_members_ && !blank.spam_);
}

// TDLib 223 (8b005a6ec7)，reactionsNotifySettings#56e34970 的两个来源之后就是铃声和预览开关。
TEST(Compat237, ProfileReactionNotifications) {
  auto check = [](const string &hex, int flags, bool previews) {
    auto result = read_profile_result<account_getReactionsNotifySettings>(hex);
    ASSERT_EQ(flags, result->flags_);
    ASSERT_EQ((flags & 1) != 0, result->messages_notify_from_ != nullptr);
    ASSERT_EQ((flags & 2) != 0, result->stories_notify_from_ != nullptr);
    ASSERT_EQ((flags & 4) != 0, result->poll_votes_notify_from_ != nullptr);
    if (flags & 1) {
      checked<reactionNotificationsFromContacts>(result->messages_notify_from_);
    }
    if (flags & 2) {
      checked<reactionNotificationsFromAll>(result->stories_notify_from_);
    }
    if (flags & 4) {
      checked<reactionNotificationsFromContacts>(result->poll_votes_notify_from_);
    }
    checked<notificationSoundDefault>(result->sound_);
    ASSERT_EQ(previews, result->show_previews_);
  };
  check("58eae471070000001aa6c3baa0229e4b1aa6c3babebee897b5757299", 7, true);
  check("7049e356030000001aa6c3baa0229e4bbebee897b5757299", 3, true);
  check("7049e35602000000a0229e4bbebee897379779bc", 2, false);
  check("7049e356010000001aa6c3babebee897b5757299", 1, true);
  check("7049e35600000000bebee897379779bc", 0, false);
}

// TDLib 225 (7e3361e5a4)，connectedBot#cd64636c 的 rights 后没有设备、日期和地点。
TEST(Compat237, ProfileConnectedBot) {
  auto result = read_profile_result<account_getConnectedBots>(
      "7bf8d71715c4b51c02000000"
      "6c6364cd00000000630000000000000073f38cb851000000"
      "15c4b51c010000004d0000000000000015c4b51c010000002301000001000000f74c62a002000000"
      "01d03e03070000004d0000000000000073f38cb804000000f74c62a001000000036d616300f15365024c4100"
      "15c4b51c010000007a4bbcd36300000000000000");
  ASSERT_EQ(2u, result->connected_bots_.size());
  auto &old = checked<connectedBot>(result->connected_bots_[0]);
  ASSERT_EQ(99, old.bot_id_);
  ASSERT_EQ(0, old.flags_);
  ASSERT_TRUE(old.device_.empty() && old.location_.empty());
  ASSERT_EQ(0, old.date_);
  auto &recipients = checked<businessBotRecipients>(old.recipients_);
  ASSERT_TRUE(recipients.existing_chats_ && !recipients.new_chats_);
  ASSERT_EQ(1u, recipients.users_.size());
  ASSERT_EQ(77, recipients.users_[0]);
  ASSERT_EQ(1u, recipients.exclude_users_.size());
  ASSERT_EQ(0x100000123LL, recipients.exclude_users_[0]);
  auto &rights = checked<businessBotRights>(old.rights_);
  ASSERT_TRUE(rights.read_messages_ && !rights.reply_);
  auto &current = checked<connectedBot>(result->connected_bots_[1]);
  ASSERT_EQ(77, current.bot_id_);
  ASSERT_TRUE(checked<businessBotRights>(current.rights_).reply_);
  ASSERT_EQ("mac", current.device_);
  ASSERT_EQ(1700000000, current.date_);
  ASSERT_EQ("LA", current.location_);
  ASSERT_EQ(1u, result->users_.size());
  ASSERT_EQ(99, checked<userEmpty>(result->users_[0]).id_);
}

// 每版都设置其最后一个可选字段，防止仅改构造器号把后续群或用户向量读成新增字段。
TEST(Compat237, ProfileUserFull) {
  auto check = [](const string &header, const string &tail, int flags2) {
    auto result = read_profile<users_getFullUser>(
        "2e156d3b" + header + "4d000000000000000362696f4bc84124000000000c2c629900000000"
                              "5b000000070000000100000046311f75036d656d15c4b51c00000000" + tail);
    auto &user = checked<userFull>(result->full_user_);
    ASSERT_EQ(77, user.id_);
    ASSERT_EQ("bio", user.about_);
    ASSERT_TRUE(user.blocked_ && !user.can_pin_message_);
    ASSERT_EQ(91, user.pinned_msg_id_);
    ASSERT_EQ(7, user.common_chats_count_);
    ASSERT_EQ(1, user.folder_id_);
    ASSERT_EQ("mem", checked<textWithEntities>(user.note_).text_);
    ASSERT_EQ(flags2, user.flags2_);
    ASSERT_EQ((flags2 & (1 << 26)) != 0, user.unofficial_security_risk_);
    ASSERT_EQ((flags2 & (1 << 25)) ? 99 : 0, user.bot_manager_id_);
    ASSERT_EQ((flags2 & (1 << 19)) != 0, user.wallet_card_ != nullptr);
    ASSERT_EQ((flags2 & (1 << 27)) != 0, user.share_theme_ != nullptr);
    ASSERT_EQ((flags2 & (1 << 28)) != 0, user.bot_profile_widget_ != nullptr);
    if (user.wallet_card_) {
      auto &card = checked<wallet_card>(user.wallet_card_);
      ASSERT_EQ("abc", card.address_);
      ASSERT_EQ(0x100000123LL, card.balance_);
    }
    if (user.share_theme_) {
      checked<shareThemeDefault>(user.share_theme_);
    }
    if (user.bot_profile_widget_) {
      auto &widget = checked<botProfileWidget>(user.bot_profile_widget_);
      ASSERT_TRUE(widget.can_query_);
      ASSERT_EQ(td::Slice("\x01\x00\xff", 3), widget.payload_.as_slice());
    }
  };
  const string manager = "6300000000000000";
  const string wallet = manager + "b143d08e00000000036162632301000001000000";
  const string theme = wallet + "4fe8ac95";
  check("ad74c712430800000000481e", theme + "22801a7c01000000030100ff", 0x1e480000);
  check("3ec12ba04308000000004000", "", 0x00400000);          // TDLib 223，8b005a6ec7
  check("45e6cb064308000000004006", manager, 0x06400000);     // TDLib 230，105481a3da
  check("c60e555b4308000000004806", wallet, 0x06480000);      // iOS 232 过渡表，d058343559
  check("fd2a0cb9430800000000480e", theme, 0x0e480000);       // TDLib 234，5d2c992b04
  for (const string &id : {"3ec12ba0", "45e6cb06", "c60e555b", "fd2a0cb9"}) {
    auto result = read_profile<users_getFullUser>(
        "2e156d3b" + id + "00000000000000004d00000000000000f74177f4000000000c2c62990000000007000000");
    auto &user = checked<userFull>(result->full_user_);
    ASSERT_EQ(7, user.common_chats_count_);
    ASSERT_TRUE(!user.can_pin_message_ && !user.bot_verification_ && !user.bot_info_);
    ASSERT_EQ(0, user.flags2_);
    ASSERT_TRUE(!user.wallet_card_ && !user.share_theme_ && !user.bot_profile_widget_);
  }
}

// 225 只到 main_tab，230 带 guard_bot_id 和欢迎消息标志，237 末尾还能有分享主题。
TEST(Compat237, ProfileChannelFull) {
  auto check = [](const string &header, const string &tail, bool guard, bool theme) {
    auto result = read_profile<channels_getFullChannel>(
        "9cd1d7e5" + header + "210300000000000003747062f100000003000000040000000500000006000000"
                              "1300000014000000010000002db2312303000000000000000c2c62990400000000f15365"
                              "15c4b51c00000000490000005cd43cf963000000000000002301000001000000036f7267"
                              "96d68cb9" + tail);
    auto &full = checked<channelFull>(result->full_chat_);
    ASSERT_EQ(801, full.id_);
    ASSERT_EQ("tpb", full.about_);
    ASSERT_TRUE(full.can_view_participants_ && !full.can_delete_channel_);
    ASSERT_EQ(0x200f, full.flags_);
    ASSERT_EQ(241, full.participants_count_);
    ASSERT_EQ(3, full.admins_count_);
    ASSERT_EQ(4, full.kicked_count_);
    ASSERT_EQ(5, full.banned_count_);
    ASSERT_EQ(6, full.online_count_);
    ASSERT_EQ(19, full.read_inbox_max_id_);
    ASSERT_EQ(20, full.read_outbox_max_id_);
    ASSERT_EQ(1, full.unread_count_);
    ASSERT_EQ(3, checked<photoEmpty>(full.chat_photo_).id_);
    ASSERT_EQ(1700000000, checked<peerNotifySettings>(full.notify_settings_).mute_until_);
    ASSERT_EQ(73, full.pts_);
    auto &bot = checked<botVerification>(full.bot_verification_);
    ASSERT_EQ(99, bot.bot_id_);
    ASSERT_EQ("org", checked<textWithEntities>(bot.description_).text_);
    checked<profileTabPosts>(full.main_tab_);
    ASSERT_EQ(guard, full.has_welcome_messages_);
    ASSERT_EQ(guard ? 77 : 0, full.guard_bot_id_);
    ASSERT_EQ(theme, full.share_theme_ != nullptr);
    if (theme) {
      checked<shareThemeDefault>(full.share_theme_);
    }
  };
  check("40ddc4c40f2000000000c203", "4d000000000000004fe8ac95", true, true);
  check("9db2e0e40f20000000004200", "", false, false);                   // TDLib 225，7e3361e5a4
  check("3a8d4ea00f2000000000c201", "4d00000000000000", true, false);   // TDLib 230，105481a3da

  // 无成员数量或查看权限。未提供的 guard_bot_id 和分享主题不能读走后面的群向量。
  for (const string &id : {"9db2e0e4", "3a8d4ea0"}) {
    auto result = read_profile<channels_getFullChannel>(
        "9cd1d7e5" + id + "0000000000000000210300000000000000000000000000000000000000000000"
                          "2db2312300000000000000000c2c62990000000015c4b51c0000000049000000");
    auto &full = checked<channelFull>(result->full_chat_);
    ASSERT_EQ(801, full.id_);
    ASSERT_TRUE(!(full.flags_ & channelFull::PARTICIPANTS_COUNT_MASK));
    ASSERT_TRUE(!full.can_view_participants_ && !full.has_welcome_messages_);
    ASSERT_EQ(0, full.flags2_);
    ASSERT_EQ(73, full.pts_);
  }
}

// TDLib 233 (562a82abf9)，communityFull#cbb7a507 的 linked_peers 后直接读取已提供的数量。
TEST(Compat237, ProfileCommunityFull) {
  auto check = [](const string &header, const string &settings, bool current) {
    auto result = read_profile<channels_getFullChannel>(
        "9cd1d7e5" + header + "2203000000000000036374792db23123030000000000000015c4b51c01000000"
                              "bd1e147605000000379779bc1e37a5a22103000000000000" + settings +
        "020000000400000006000000");
    auto &full = checked<communityFull>(result->full_chat_);
    ASSERT_EQ(802, full.id_);
    ASSERT_EQ("cty", full.about_);
    ASSERT_EQ(3, checked<photoEmpty>(full.chat_photo_).id_);
    ASSERT_EQ(1u, full.linked_peers_.size());
    auto &link = checked<communityPeer>(full.linked_peers_[0]);
    ASSERT_TRUE(link.can_view_history_ && !link.visible_);
    ASSERT_EQ(801, checked<peerChannel>(link.peer_).channel_id_);
    ASSERT_EQ(current, full.notify_settings_ != nullptr);
    if (current) {
      ASSERT_EQ(1700000000, checked<peerNotifySettings>(full.notify_settings_).mute_until_);
    }
    ASSERT_EQ(2, full.admins_count_);
    ASSERT_EQ(4, full.kicked_count_);
    ASSERT_EQ(6, full.peer_link_requests_pending_);
  };
  check("fb0267700f000000", "0c2c62990400000000f15365", true);
  check("07a5b7cb07000000", "", false);
  auto empty = read_profile<channels_getFullChannel>(
      "9cd1d7e507a5b7cb000000002203000000000000036374792db23123030000000000000015c4b51c00000000");
  auto &full = checked<communityFull>(empty->full_chat_);
  ASSERT_EQ(0, full.flags_);
  ASSERT_TRUE(!full.notify_settings_ && full.linked_peers_.empty());
}

template <class Query>
void reject_profile(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  Query::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

TEST(Compat237, ProfileRejectsMalformedInput) {
  const string user = "3ec12ba000000000001000004d00000000000000f74177f4000000000c2c62990000000007000000";
  const string bot = "5cd43cf963000000000000002301000001000000";
  const string valid = "2e156d3b" + user + bot + "036f7267" + profile_peers;
  read_profile_result<users_getFullUser>(valid);
  reject_profile<users_getFullUser>(valid.substr(0, valid.size() - 8));  // 最后一个用户 ID 被截断
  reject_profile<users_getFullUser>(valid + "00000000");
  reject_profile<users_getFullUser>("2e156d3b" + user + bot + "0c616263");  // 说明声明 12 字节，仅剩 3 字节
  reject_profile<users_getFullUser>("2e156d3b" + user + "efbeadde" + profile_peers);
  reject_profile<channels_getFullChannel>("9cd1d7e5" + valid.substr(8));  // UserFull 出现在 ChatFull 的位置
  reject_profile<channels_getFullChannel>(
      "9cd1d7e507a5b7cb000000002203000000000000036374792db23123030000000000000015c4b51cffffffff" +
      profile_peers);  // 社区关联向量长度为负
  reject_profile<account_getConnectedBots>(
      "7bf8d71715c4b51c010000006c6364cd00000000630000000000000073f38cb800000000efbeadde15c4b51c00000000");
  reject_profile<account_getReactionsNotifySettings>("7049e35600000000bebee897efbeadde");  // 非法 Bool
}
}  // namespace
