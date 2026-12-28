#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 独立编排的 messages.dialogs，键盘之后紧接一个粗体实体和一条群资料。
template <class Check>
void check_keyboard_dialog(const string &keyboard, Check check) {
  auto result = read_result<messages_getDialogs>(
      "93d9fd2d0000000015c4b51c01000000f3f789fc100000009a01c6362103000000000000150000001500000015000000"
      "000000000000000000000000000000000c2c6299000000000000000015c4b51c01000000d3b90076c201000000000000"
      "1500000022175159b168de3a000000009a01c63621030000000000001c3bb16a0c6d657373616765206d61696e000000" +
      keyboard +
      "15c4b51c01000000c90b61bd000000000400000015c4b51c0100000056f2cb41000000002103000000000000046d6169"
      "6e0000001c01c13709000000dcf8a16a0100000015c4b51c00000000");
  auto &dialogs = checked<messages_dialogs>(result);
  ASSERT_EQ(1u, dialogs.messages_.size());
  auto &msg = checked<message>(dialogs.messages_[0]);
  check(msg.reply_markup_);
  ASSERT_EQ(1u, msg.entities_.size());
  auto &bold = checked<messageEntityBold>(msg.entities_[0]);
  ASSERT_EQ(0, bold.offset_);
  ASSERT_EQ(4, bold.length_);
  ASSERT_EQ(1u, dialogs.chats_.size());
  auto &group = checked<chat>(dialogs.chats_[0]);
  ASSERT_EQ(801, group.id_);
  ASSERT_EQ("main", group.title_);
}

void check_url(const string &keyboard, bool styled = false, bool force_reply = false) {
  check_keyboard_dialog(keyboard, [&](const auto &markup_ptr) {
    auto &markup = checked<replyInlineMarkup>(markup_ptr);
    ASSERT_EQ(force_reply, markup.force_reply_);
    ASSERT_EQ(1u, markup.rows_.size());
    auto &row = checked<keyboardInlineButtonRow>(markup.rows_[0]);
    ASSERT_EQ(1u, row.buttons_.size());
    auto &button = checked<keyboardInlineButton>(row.buttons_[0]);
    ASSERT_EQ("ok", button.text_);
    ASSERT_EQ(styled, button.style_ != nullptr);
    if (styled) {
      auto &style = checked<keyboardButtonStyle>(button.style_);
      ASSERT_TRUE(style.bg_success_);
      ASSERT_EQ(123456789012345LL, style.icon_);
    }
    ASSERT_EQ("https://example.org/", checked<inlineButtonTypeUrl>(button.type_).url_);
  });
}
}  // namespace

namespace compat {
void check_omitted_reply(const td::string &encoded) {
  using namespace td::telegram_api;
  // 普通键盘没有禁用动作，两个文字回复必须仍按原序可用。
  const string keyboard = "d199dd850800000015c4b51c01000000838b607715c4b51c030000008048faa201610000" + encoded +
                          "2fa7672f00000000017a0000e990ddc903656e64";
  check_keyboard_dialog(keyboard, [](const auto &markup_ptr) {
    auto &markup = checked<replyKeyboardMarkup>(markup_ptr);
    ASSERT_EQ(1u, markup.rows_.size());
    auto &buttons = checked<keyboardButtonRow>(markup.rows_[0]).buttons_;
    ASSERT_EQ(2u, buttons.size());
    ASSERT_EQ("a", checked<keyboardButton>(buttons[0]).text_);
    ASSERT_EQ("z", checked<keyboardButton>(buttons[1]).text_);
    for (auto &button : buttons) {
      checked<buttonTypeDefault>(checked<keyboardButton>(button).type_);
    }
    ASSERT_EQ("end", markup.placeholder_);
  });
}
}  // namespace compat

namespace {
TEST(Compat237, Url) {
  const string current = "7057b1b200000000";
  const string legacy = "5402a348";  // 223–228，没有 flags
  const string row = "15c4b51c01000000f60a421915c4b51c01000000";
  const string old_row = "15c4b51c01000000838b607715c4b51c01000000";
  const string plain = "026f6b00";
  const string url = "1468747470733a2f2f6578616d706c652e6f72672f000000";
  const string typed = plain + "d4f8a4ec" + url;
  const string button = "22a3c11100000000" + typed;
  const string early = "05ff8a25" + plain + url;  // Desktop 223
  const string styled = "ec250cd800000000" + plain + url;
  check_omitted_reply(early);
  check_omitted_reply(styled);
  check_url(current + row + button);
  check_url(legacy + old_row + styled);
  check_url(legacy + old_row + early);
  check_url(current + old_row + styled);
  check_url(current + old_row + early);
  check_url(current + row + early);
  check_url(current + row + styled);
  check_url("b6fcf75800000000" + row + button);  // Android 237 过渡键盘
  check_url(current + row + "550c1c9c00000000" + typed);  // Android 237 过渡按钮
  const string style = "000400003034dd4f0c00000079df0d8648700000";
  check_url(legacy + old_row + "ec250cd8" + style + plain + url, true);
  check_url("b6fcf75820000000" + row + "550c1c9c" + style + typed, true, true);
}

TEST(Compat237, SharedRow) {
  // 与旧内联行共用 0x77608b83 的普通键盘，文字按钮只保留回复语义。
  auto data = wire("d199dd850000000015c4b51c01000000838b607715c4b51c010000002fa7672f00000000026f6b00e990ddc9");
  td::TlBufferParser p(&data);
  auto result = ReplyMarkup::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &markup = checked<replyKeyboardMarkup>(result);
  ASSERT_EQ(1u, markup.rows_.size());
  auto &row = checked<keyboardButtonRow>(markup.rows_[0]);
  ASSERT_EQ(1u, row.buttons_.size());
  auto &button = checked<keyboardButton>(row.buttons_[0]);
  ASSERT_EQ("ok", button.text_);
  checked<buttonTypeDefault>(button.type_);
}

TEST(Compat237, UrlRejectsMalformedInput) {
  const string rows = "15c4b51c01000000838b607715c4b51c01000000";
  const string early = "05ff8a25026f6b001468747470733a2f2f6578616d706c652e6f72672f000000";
  const string valid = "5402a348" + rows + early;
  auto reject = [](const string &hex) {
    auto data = wire(hex);
    td::TlBufferParser p(&data);
    ReplyMarkup::fetch(p);
    p.fetch_end();
    ASSERT_TRUE(p.get_error());
  };
  reject("efbeadde" + rows + early);
  reject("7057b1b2" + rows + early);  // 只改成现版编号，缺少 flags
  reject("5402a34815c4b51cffffffff" + rows + early);
  reject("5402a34815c4b51c01000000ec250cd8" + early);  // 按钮占用了行的位置
  reject("5402a348" + rows + "efbeadde" + early);
  reject(valid.substr(0, valid.size() - 8));
  reject(valid + "00000000");
}
}  // namespace
