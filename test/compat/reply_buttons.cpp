#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// Desktop 2fd50c54 第 681–697 行为早期布局，TDLib b768eb29 第 737–753 行可选样式。
// 旧内联键盘和普通键盘共用 0x77608b83。被测按钮两边放现版按钮，普通行后还跟 placeholder。
const string rows = "15c4b51c01000000838b607715c4b51c03000000";
const string text = "026f6b00";                            // ok
const string style = "3034dd4f0c00000079df0d8648700000";  // bg_success + icon

template <class Button>
void check_label(const Button &button, bool styled) {
  ASSERT_EQ("ok", button.text_);
  ASSERT_EQ(styled ? 1024 : 0, button.flags_);
  ASSERT_EQ(styled, button.style_ != nullptr);
  if (styled) {
    auto &s = checked<keyboardButtonStyle>(button.style_);
    ASSERT_TRUE(s.bg_success_);
    ASSERT_EQ(123456789012345LL, s.icon_);
  }
}

template <class Check>
void check_reply(const string &encoded, bool styled, Check check) {
  auto data = wire("d199dd8508000000" + rows + "2fa7672f0000000001610000f9363ddf" + encoded +
                   "2fa7672f00000000017a0000e990ddc903656e64");
  td::TlBufferParser p(&data);
  auto result = ReplyMarkup::fetch(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error() << " " << encoded;
  auto &markup = checked<replyKeyboardMarkup>(result);
  ASSERT_EQ(1u, markup.rows_.size());
  auto &buttons = checked<keyboardButtonRow>(markup.rows_[0]).buttons_;
  ASSERT_EQ(3u, buttons.size());
  checked<buttonTypeRequestPhone>(checked<keyboardButton>(buttons[0]).type_);
  auto &button = checked<keyboardButton>(buttons[1]);
  check_label(button, styled);
  check(button.type_);
  auto &trailing = checked<keyboardButton>(buttons[2]);
  ASSERT_EQ("z", trailing.text_);
  checked<buttonTypeDefault>(trailing.type_);
  ASSERT_EQ("end", markup.placeholder_);
}

template <class Check>
void check_both_rows(const string &encoded, bool styled, Check check) {
  check_reply(encoded, styled, check);
  auto data = wire("5402a348" + rows + "22a3c11100000000016100009d6138a4" + encoded +
                   "22a3c11100000000017a000072321db403656e64");
  td::TlBufferParser p(&data);
  auto result = ReplyMarkup::fetch(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error() << " " << encoded;
  auto &markup = checked<replyInlineMarkup>(result);
  ASSERT_EQ(1u, markup.rows_.size());
  auto &buttons = checked<keyboardInlineButtonRow>(markup.rows_[0]).buttons_;
  ASSERT_EQ(3u, buttons.size());
  auto &button = checked<keyboardInlineButton>(buttons[1]);
  check_label(button, styled);
  checked<inlineButtonTypeDisabled>(button.type_);
  auto &trailing = checked<keyboardInlineButton>(buttons[2]);
  ASSERT_EQ("z", trailing.text_);
  ASSERT_EQ("end", checked<inlineButtonTypeCopy>(trailing.type_).copy_text_);
}

TEST(Compat237, ReplyText) {
  auto send_text = [](const auto &type) {
    checked<buttonTypeDefault>(type);
  };
  check_reply("2fa7672f00000000" + text + "e990ddc9", false, send_text);  // 237
  check_both_rows("8048faa2" + text, false, send_text);
  check_both_rows("ff0c177d00000000" + text, false, send_text);
  check_both_rows("ff0c177d00040000" + style + text, true, send_text);
}

TEST(Compat237, ReplyPhoneAndLocation) {
  auto phone = [](const auto &type) {
    checked<buttonTypeRequestPhone>(type);
  };
  auto location = [](const auto &type) {
    checked<buttonTypeRequestGeoLocation>(type);
  };
  check_both_rows("296c6ab1" + text, false, phone);
  check_both_rows("8ffd7e4100000000" + text, false, phone);
  check_both_rows("8ffd7e4100040000" + style + text, true, phone);
  check_both_rows("3f6b79fc" + text, false, location);
  check_both_rows("4df940aa00000000" + text, false, location);
  check_both_rows("4df940aa00040000" + style + text, true, location);
}

TEST(Compat237, ReplyPoll) {
  // quiz 是可选的装箱 Bool；缺省、限定普通投票、限定测验是三种不同动作。
  auto poll = [](bool has_quiz, bool quiz) {
    return [has_quiz, quiz](const auto &type) {
      auto &request = checked<buttonTypeRequestPoll>(type);
      ASSERT_EQ(has_quiz ? 1 : 0, request.flags_);
      ASSERT_EQ(quiz, request.quiz_);
    };
  };
  check_both_rows("5d51c7bb00000000" + text, false, poll(false, false));
  check_both_rows("5d51c7bb01000000379779bc" + text, false, poll(true, false));
  check_both_rows("5d51c7bb01000000b5757299" + text, false, poll(true, true));
  check_both_rows("82d7117a00000000" + text, false, poll(false, false));
  check_both_rows("82d7117a01040000" + style + "379779bc" + text, true, poll(true, false));
  check_both_rows("82d7117a01040000" + style + "b5757299" + text, true, poll(true, true));
}

TEST(Compat237, ReplyRequestPeer) {
  const string users = "f7ffffff008a3b5f03000000379779bcb575729904000000";  // 非机器人会员，最多 4 人
  const string chat = "4d0000001b6ef0c939000000b5757299379779bc01000000";
  auto check_users = [](const auto &request) {
    ASSERT_EQ(-9, request.button_id_);
    ASSERT_EQ(4, request.max_quantity_);
    auto &peer = checked<requestPeerTypeUser>(request.peer_type_);
    ASSERT_EQ(3, peer.flags_);
    ASSERT_TRUE(!peer.bot_ && peer.premium_);
  };
  auto select_users = [&](const auto &type) {
    auto &request = checked<buttonTypeRequestPeer>(type);
    ASSERT_EQ(0, request.flags_);
    check_users(request);
  };
  check_both_rows("d8bfd753" + text + users, false, select_users);
  check_both_rows("f5150f5b00000000" + text + users, false, select_users);
  check_both_rows("f5150f5b00040000" + style + text + chat, true, [](const auto &type) {
    auto &request = checked<buttonTypeRequestPeer>(type);
    ASSERT_EQ(0, request.flags_);
    ASSERT_EQ(77, request.button_id_);
    ASSERT_EQ(1, request.max_quantity_);
    auto &peer = checked<requestPeerTypeChat>(request.peer_type_);
    ASSERT_EQ(57, peer.flags_);
    ASSERT_TRUE(peer.creator_ && peer.bot_participant_ && peer.has_username_ && !peer.forum_);
  });

  // 输入型的三个资料请求位属于动作，不能与样式位混在一起，也不能变成普通选择按钮。
  auto input = [&](int flags) {
    return [&, flags](const auto &type) {
      auto &request = checked<inputButtonTypeRequestPeer>(type);
      ASSERT_EQ(flags, request.flags_);
      ASSERT_EQ((flags & 1) != 0, request.name_requested_);
      ASSERT_EQ((flags & 2) != 0, request.username_requested_);
      ASSERT_EQ((flags & 4) != 0, request.photo_requested_);
      check_users(request);
    };
  };
  check_both_rows("052d66c905000000" + text + users, false, input(5));
  check_both_rows("5681b70200000000" + text + users, false, input(0));
  check_both_rows("5681b70202040000" + style + text + users, true, input(2));

  // 选择对象也能作为 RPC 的独立返回值出现。
  auto data = wire("d8bfd753" + text + users);
  td::TlBufferParser p(&data);
  auto result = bots_getRequestedWebViewButton::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &button = checked<keyboardButton>(result);
  check_label(button, false);
  select_users(button.type_);
}

TEST(Compat237, ReplySimpleWebView) {
  const string url = "1468747470733a2f2f6578616d706c652e6f72672f000000";
  auto open_app = [](const auto &type) {
    ASSERT_EQ("https://example.org/", checked<buttonTypeSimpleWebView>(type).url_);
  };
  check_both_rows("5c50c0a0" + text + url, false, open_app);
  check_both_rows("70435ce100000000" + text + url, false, open_app);
  check_both_rows("70435ce100040000" + style + text + url, true, open_app);
}

TEST(Compat237, ReplyRejectsMalformedInput) {
  const string row = "15c4b51c01000000838b607715c4b51c01000000";
  const string user = "d8bfd753" + text + "4d000000008a3b5f00000000";
  for (auto &prefix : {"d199dd8500000000", "5402a348"}) {
    auto reject = [&](const string &button) {
      auto data = wire(prefix + row + button);
      td::TlBufferParser p(&data);
      ReplyMarkup::fetch(p);
      p.fetch_end();
      ASSERT_TRUE(p.get_error());
    };
    reject("8ffd7e4100040000b5757299" + text);               // 样式位置出现 Bool
    reject("5d51c7bb0100000000000000" + text);               // quiz 不是 Bool
    reject("d8bfd753" + text + "4d000000b575729901000000");   // RequestPeerType 类型错误
    reject(user);                                             // 缺少数量上限
    reject("5c50c0a0" + text);                                // 缺少 URL 字段
    reject("8048faa2" + text + "00000000");                   // 多余尾部
  }
}
}  // namespace
