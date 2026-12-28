#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 旧内联键盘用 0x77608b83 读行。旧按钮在两个现版按钮之间，末个复制动作检查后续字段对齐。
// 早期按钮据 Desktop 2fd50c54 第 683–698 行，带样式的据 TDLib b768eb29 第 739–754 行。
const string row = "5402a34815c4b51c01000000838b607715c4b51c03000000";
const string first = "22a3c11100000000016100009d6138a4";
const string last = "22a3c11100000000017a000072321db403656e64";
const string style = "3034dd4f0c00000079df0d8648700000";  // bg_success + icon
const string text = "026f6b00";

template <class Check>
void check_inline_action(const string &encoded, bool styled, Check check) {
  auto data = wire(row + first + encoded + last);
  td::TlBufferParser p(&data);
  auto result = ReplyMarkup::fetch(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error() << " " << encoded;
  auto &markup = checked<replyInlineMarkup>(result);
  ASSERT_EQ(1u, markup.rows_.size());
  auto &buttons = checked<keyboardInlineButtonRow>(markup.rows_[0]).buttons_;
  ASSERT_EQ(3u, buttons.size());
  checked<inlineButtonTypeDisabled>(checked<keyboardInlineButton>(buttons[0]).type_);
  auto &button = checked<keyboardInlineButton>(buttons[1]);
  ASSERT_EQ("ok", button.text_);
  ASSERT_EQ(styled ? 1024 : 0, button.flags_);
  ASSERT_EQ(styled, button.style_ != nullptr);
  if (styled) {
    auto &s = checked<keyboardButtonStyle>(button.style_);
    ASSERT_TRUE(s.bg_success_);
    ASSERT_EQ(123456789012345LL, s.icon_);
  }
  check(button.type_);
  auto &trailing = checked<keyboardInlineButton>(buttons[2]);
  ASSERT_EQ("z", trailing.text_);
  ASSERT_EQ("end", checked<inlineButtonTypeCopy>(trailing.type_).copy_text_);
}

template <class Check>
void check_inline(const string &encoded, bool styled, Check check) {
  check_inline_action(encoded, styled, check);
  check_omitted_reply(encoded);
}

TEST(Compat237, InlineCallback) {
  const string payload = "0400ff8001000000";
  auto callback = [](bool password) {
    return [password](const auto &type) {
      auto &action = checked<inlineButtonTypeCallback>(type);
      ASSERT_EQ(password, action.requires_password_);
      ASSERT_EQ(td::Slice("\x00\xff\x80\x01", 4), action.data_.as_slice());
    };
  };
  check_inline_action("22a3c11100000000" + text + "38bc552901000000" + payload, false, callback(true));
  check_inline("6bdbbb3500000000" + text + payload, false, callback(false));
  check_inline("6bdbbb3501000000" + text + payload, false, callback(true));
  check_inline("60c92be600000000" + text + payload, false, callback(false));
  check_inline("60c92be601040000" + style + text + payload, true, callback(true));
}

const string url = "1468747470733a2f2f6578616d706c652e6f72672f000000";
const string input_user = "c65811f2020000000100000079df0d8648700000";  // inputUser

TEST(Compat237, InlineLoginUrl) {
  auto login = [](const string &forward) {
    return [forward](const auto &type) {
      auto &action = checked<inlineButtonTypeUrlAuth>(type);
      ASSERT_EQ("https://example.org/", action.url_);
      ASSERT_EQ(77, action.button_id_);
      ASSERT_EQ(forward, action.fwd_text_);
      ASSERT_EQ(forward.empty() ? 0 : 1, action.flags_);
    };
  };
  check_inline("298db71000000000" + text + url + "4d000000", false, login(""));
  check_inline("f90610f501040000" + style + text + "03667764" + url + "4d000000", true, login("fwd"));

  // 输入类型没有可用的 button_id。保留 InputUser，bot 从必填变成可选，要设置存在位。
  check_inline("d47f2ed003000000" + text + "03667764" + url + input_user, false, [](const auto &type) {
    auto &action = checked<inputInlineButtonTypeUrlAuth>(type);
    ASSERT_EQ(7, action.flags_);
    ASSERT_TRUE(action.request_write_access_);
    ASSERT_EQ("fwd", action.fwd_text_);
    ASSERT_EQ("https://example.org/", action.url_);
    auto &bot = checked<inputUser>(action.bot_);
    ASSERT_EQ(4294967298LL, bot.user_id_);
    ASSERT_EQ(123456789012345LL, bot.access_hash_);
  });
  check_inline("723e016800040000" + style + text + url + "cf8688b9", true, [](const auto &type) {
    auto &action = checked<inputInlineButtonTypeUrlAuth>(type);
    ASSERT_EQ(4, action.flags_);
    ASSERT_TRUE(!action.request_write_access_ && action.fwd_text_.empty());
    ASSERT_EQ("https://example.org/", action.url_);
    checked<inputUserEmpty>(action.bot_);
  });
}

TEST(Compat237, LoginRequiresConfirmation) {
  // TDLib 8b005a6e 第 1298 行与 105481a3 第 1353 行。只有后者可以携带认证应用名。
  const string bot_domain =
      "83ccb8b10240000000000000d20400000000000003626f7405000000"  // 机器人 1234
      "0b6578616d706c652e6f7267";                                 // example.org
  const string details =
      "03776562036d616307302e302e302e3002555300"           // web, mac, 0.0.0.0, US
      "15c4b51c0200000003313233033435360200000001000000";  // 两个匹配码和账号提示
  auto confirm = [](const string &encoded, int flags) {
    auto data = wire(encoded);
    td::TlBufferParser p(&data);
    auto result = messages_requestUrlAuth::fetch_result(p);
    p.fetch_end();
    LOG_CHECK(!p.get_error()) << p.get_error() << " " << encoded;
    auto &request = checked<urlAuthResultRequest>(result);
    ASSERT_EQ(flags, request.flags_);
    auto &bot = checked<user>(request.bot_);
    ASSERT_TRUE(bot.bot_);
    ASSERT_EQ(1234, bot.id_);
    ASSERT_EQ(5, bot.bot_info_version_);
    ASSERT_EQ("example.org", request.domain_);
    ASSERT_EQ((flags & 1) != 0, request.request_write_access_);
    ASSERT_EQ((flags & 2) != 0, request.request_phone_number_);
    ASSERT_EQ((flags & 32) != 0, request.match_codes_first_);
    ASSERT_EQ((flags & 64) != 0, request.is_app_);
    ASSERT_EQ((flags & 128) ? "app" : "", request.verified_app_name_);
    ASSERT_TRUE(!request.request_wallet_ && request.tc_session_id_ == 0 && request.tc_client_id_.empty());
    if ((flags & 4) == 0) {
      ASSERT_TRUE(request.browser_.empty() && request.platform_.empty() && request.ip_.empty() &&
                  request.region_.empty());
      ASSERT_TRUE(request.match_codes_.empty() && request.user_id_hint_ == 0);
    } else {
      ASSERT_EQ("web", request.browser_);
      ASSERT_EQ("mac", request.platform_);
      ASSERT_EQ("0.0.0.0", request.ip_);
      ASSERT_EQ("US", request.region_);
      ASSERT_EQ(2u, request.match_codes_.size());
      ASSERT_EQ("123", request.match_codes_[0]);
      ASSERT_EQ("456", request.match_codes_[1]);
      ASSERT_EQ(4294967298LL, request.user_id_hint_);
    }
  };
  confirm("6761cabdff000000" + bot_domain + details + "03617070", 255);  // 237
  confirm("1eebf8f800000000" + bot_domain, 0);
  confirm("1eebf8f801000000" + bot_domain, 1);
  confirm("1eebf8f83f000000" + bot_domain + details, 63);
  confirm("ec23d63c00000000" + bot_domain, 0);
  confirm("ec23d63c02000000" + bot_domain, 2);
  confirm("ec23d63c40000000" + bot_domain, 64);  // 应用尚无认证名称
  confirm("ec23d63cff000000" + bot_domain + details + "03617070", 255);
}

TEST(Compat237, InlineTarget) {
  check_inline("b5fbb99301000000" + text + "0361736b", false, [](const auto &type) {
    auto &action = checked<inlineButtonTypeSwitchInline>(type);
    ASSERT_TRUE(action.same_peer_);
    ASSERT_EQ("ask", action.query_);
    ASSERT_TRUE(action.peer_types_.empty());
  });
  check_inline("fc99139902040000" + style + text + "0361736b15c4b51c02000000ac0f3c830ac566d7", true,
               [](const auto &type) {
                 auto &action = checked<inlineButtonTypeSwitchInline>(type);
                 ASSERT_TRUE(!action.same_peer_);
                 ASSERT_EQ(2, action.flags_);
                 ASSERT_EQ("ask", action.query_);
                 ASSERT_EQ(2u, action.peer_types_.size());
                 checked<inlineQueryPeerTypePM>(action.peer_types_[0]);
                 checked<inlineQueryPeerTypeChat>(action.peer_types_[1]);
               });

  auto profile = [](const auto &type) {
    ASSERT_EQ(4294967298LL, checked<inlineButtonTypeUserProfile>(type).user_id_);
  };
  check_inline("c1608630" + text + "0200000001000000", false, profile);
  check_inline("095dfdc000040000" + style + text + "0200000001000000", true, profile);
  check_inline("7b0388e9" + text + "3fb1c1f7", false, [](const auto &type) {
    checked<inputUserSelf>(checked<inputInlineButtonTypeUserProfile>(type).user_id_);
  });
  check_inline("c7075e7d00040000" + style + text + input_user, true, [](const auto &type) {
    auto &target = checked<inputUser>(checked<inputInlineButtonTypeUserProfile>(type).user_id_);
    ASSERT_EQ(4294967298LL, target.user_id_);
    ASSERT_EQ(123456789012345LL, target.access_hash_);
  });
}

TEST(Compat237, InlineGameBuyCopy) {
  auto game = [](const auto &type) {
    checked<inlineButtonTypeGame>(type);
  };
  auto buy = [](const auto &type) {
    checked<inlineButtonTypeBuy>(type);
  };
  auto copy = [](const auto &type) {
    ASSERT_EQ("123", checked<inlineButtonTypeCopy>(type).copy_text_);
  };
  check_inline("cf1cf450" + text, false, game);
  check_inline("f990c58900040000" + style + text, true, game);
  check_inline("bb3fd9af" + text, false, buy);
  check_inline("0539a53f00040000" + style + text, true, buy);
  check_inline("8e69d275" + text + "03313233", false, copy);
  check_inline("10afc4bc00040000" + style + text + "03313233", true, copy);
}

TEST(Compat237, InlineWebView) {
  auto web = [](const auto &type) {
    ASSERT_EQ("https://example.org/", checked<inlineButtonTypeWebView>(type).url_);
  };
  check_inline("30727613" + text + url, false, web);
  check_inline("a0b146e800040000" + style + text + url, true, web);
}

TEST(Compat237, InlineRejectsMalformedInput) {
  auto reject = [](const string &encoded) {
    auto data = wire(encoded);
    td::TlBufferParser p(&data);
    ReplyMarkup::fetch(p);
    p.fetch_end();
    ASSERT_TRUE(p.get_error());
  };
  const string callback = "6bdbbb3501000000" + text + "0400ff8001000000";
  const string single = "5402a34815c4b51c01000000838b607715c4b51c01000000";
  // 普通行只能兼容历史 KeyboardButton。现版和过渡版内联按钮仍是错误类型。
  const string reply = "d199dd850000000015c4b51c01000000838b607715c4b51c01000000";
  reject(reply + first);
  reject(reply + "550c1c9c00000000016100009d6138a4");
  reject(reply + "efbeadde");
  reject(reply + callback.substr(0, callback.size() - 8));
  reject(reply + callback + "00000000");
  reject(reply + "7b0388e9" + text + "7a4bbcd30100000000000000");  // User 占用了 InputUser 的位置
  reject(reply + "b5fbb99302000000" + text + "0361736b15c4b51cffffffff");
  // 独立 RPC 要求返回可表示的按钮，不能把过滤后的空指针当作成功。
  reject_result<bots_getRequestedWebViewButton>(callback);
  reject(single + "22a3c11100000000" + text + callback);
  reject(single + "7b0388e9" + text + "7a4bbcd30100000000000000");          // User 占用了 InputUser 的位置
  reject(single + "b5fbb99302000000" + text + "0361736b15c4b51cffffffff");  // peer_types 数量为负
  reject(single + "298db71000000000" + text + url);                         // 缺少 button_id
  reject(single + callback.substr(0, callback.size() - 8));
  reject(single + callback + "00000000");

  const string auth = "ec23d63c800000007a4bbcd301000000000000000b6578616d706c652e6f7267";
  for (auto &encoded : {auth, auth + "0361707000000000"}) {  // 缺应用名或多余尾部
    reject_result<messages_requestUrlAuth>(encoded);
  }
}
}  // namespace
