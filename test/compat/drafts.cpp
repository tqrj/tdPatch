#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 独立编排 237 的 updates。目标之后核对 updateUserName 的各字段、向量与包尾。
string draft_batch(const string &target) {
  return "4042ae7415c4b51c0300000006dd29a2" + target +
         "248984a76300000000000000034c6565024c690015c4b51c00000000"
         "15c4b51c010000007a4bbcd3630000000000000015c4b51c0000000064f153652a000000";
}

object_ptr<Update> read_update(const string &target) {
  auto data = wire(draft_batch(target));
  td::TlBufferParser p(&data);
  auto result = Updates::fetch(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  auto &batch = checked<updates>(result);
  ASSERT_EQ(3u, batch.updates_.size());
  checked<updateConfig>(batch.updates_[0]);
  auto &next = checked<updateUserName>(batch.updates_[2]);
  ASSERT_EQ(99, next.user_id_);
  ASSERT_EQ("Lee", next.first_name_);
  ASSERT_EQ("Li", next.last_name_);
  ASSERT_TRUE(next.usernames_.empty());
  ASSERT_EQ(1u, batch.users_.size());
  ASSERT_EQ(99, checked<userEmpty>(batch.users_[0]).id_);
  ASSERT_TRUE(batch.chats_.empty());
  ASSERT_EQ(1700000100, batch.date_);
  ASSERT_EQ(42, batch.seq_);
  return std::move(move_object_as<updates>(result)->updates_[1]);
}

const string draft_update = "1e11fced010000001e37a5a221030000000000004d000000";

const object_ptr<DraftMessage> &draft_for_topic(const object_ptr<Update> &result) {
  auto &update = checked<updateDraftMessage>(result);
  ASSERT_EQ(801, checked<peerChannel>(update.peer_).channel_id_);
  ASSERT_EQ(77, update.top_msg_id_);
  ASSERT_TRUE(!update.saved_peer_id_ && update.draft_);
  return update.draft_;
}

TEST(Compat237, DraftTextAndEmpty) {
  // TDLib 225 (7e3361e5a4) 和 233 (562a82abf9)，不带后来增加的 ai_style。
  for (const string &id : {"fad4b19c", "eba5ea96", "9432fe60"}) {
    auto result = read_update(draft_update + id + "000000000568656c6c6f000063f15365");
    auto &draft = checked<draftMessage>(draft_for_topic(result));
    ASSERT_EQ("hello", draft.message_);
    ASSERT_EQ(1700000099, draft.date_);
    ASSERT_EQ(0, draft.flags_);
    ASSERT_TRUE(!draft.reply_to_ && !draft.media_ && draft.entities_.empty());
    ASSERT_TRUE(!draft.suggested_post_ && !draft.rich_message_ && !draft.ai_style_);
  }
  // 现版样本的 ai_style 紧跟日期，保留该字段与它自己的标志。
  auto current = read_update(draft_update + "fad4b19c00040000036e657763f15365f00121a808000000");
  auto &styled = checked<draftMessage>(draft_for_topic(current));
  ASSERT_EQ("new", styled.message_);
  ASSERT_TRUE(checked<inputAiComposeStyle>(styled.ai_style_).proofread_);

  for (const string &id : {"c84bc422", "1a840c1b"}) {
    for (bool dated : {true, false}) {
      auto result = read_update(draft_update + id + (dated ? "0100000063f15365" : "00000000"));
      auto &empty = checked<draftMessageEmpty>(draft_for_topic(result));
      ASSERT_EQ(dated ? 1 : 0, empty.flags_);
      ASSERT_EQ(dated ? 1700000099 : 0, empty.date_);
      ASSERT_TRUE(!empty.ai_style_);
    }
  }
}

TEST(Compat237, DraftReply) {
  // TDLib 223 (8b005a6ec7) 可带待办项，224～230 (105481a3da) 增加二进制投票选项。
  // 对端是用户 99，引用的斜体和正文的粗体必须分别保留。
  auto check = [](const string &id, bool poll) {
    const string quote = "620000004d0000004ca5e8dd63000000000000004433221104030201"
                         "036f6c6415c4b51c01000000608b6f82010000000200000004000000";
    auto result = read_update(draft_update + "eba5ea961a000000" + id +
                              (poll ? "9f000000" : "5f000000") + quote + (poll ? "0200ff00" : "49000000") +
                              "0568656c6c6f000015c4b51c01000000c90b61bd000000000300000063f15365");
    auto &draft = checked<draftMessage>(draft_for_topic(result));
    ASSERT_TRUE(draft.no_webpage_ && !draft.invert_media_ && !draft.media_);
    auto &reply = checked<inputReplyToMessage>(draft.reply_to_);
    ASSERT_EQ(98, reply.reply_to_msg_id_);
    ASSERT_EQ(77, reply.top_msg_id_);
    auto &peer = checked<inputPeerUser>(reply.reply_to_peer_id_);
    ASSERT_EQ(99, peer.user_id_);
    ASSERT_EQ(0x0102030411223344LL, peer.access_hash_);
    ASSERT_EQ("old", reply.quote_text_);
    ASSERT_EQ(1u, reply.quote_entities_.size());
    auto &italic = checked<messageEntityItalic>(reply.quote_entities_[0]);
    ASSERT_EQ(1, italic.offset_);
    ASSERT_EQ(2, italic.length_);
    ASSERT_EQ(4, reply.quote_offset_);
    ASSERT_EQ(poll ? 0 : 73, reply.todo_item_id_);
    ASSERT_EQ(poll ? "00ff" : "", td::hex_encode(reply.poll_option_.as_slice()));
    ASSERT_TRUE(!reply.monoforum_peer_id_ && reply.quote_rich_.empty());
    ASSERT_EQ(poll ? 0x9f : 0x5f, reply.flags_);
    ASSERT_EQ("hello", draft.message_);
    ASSERT_EQ(1u, draft.entities_.size());
    auto &bold = checked<messageEntityBold>(draft.entities_[0]);
    ASSERT_EQ(0, bold.offset_);
    ASSERT_EQ(3, bold.length_);
    ASSERT_EQ(1700000099, draft.date_);
  };
  check("70adc175", true);  // 237 回复嵌在旧草稿中
  check("10be9f86", false);
  check("c2b7d43b", true);

  // 现版草稿，旧回复仅有消息 ID。不能把外层会话、话题或正文用作缺失的引用。
  for (const string &id : {"10be9f86", "c2b7d43b"}) {
    auto result = read_update(draft_update + "fad4b19c10000000" + id + "0000000062000000036e657763f15365");
    auto &draft = checked<draftMessage>(draft_for_topic(result));
    auto &reply = checked<inputReplyToMessage>(draft.reply_to_);
    ASSERT_EQ(98, reply.reply_to_msg_id_);
    ASSERT_EQ(0, reply.flags_);
    ASSERT_TRUE(!reply.reply_to_peer_id_ && reply.quote_text_.empty() && reply.quote_entities_.empty());
    ASSERT_EQ("new", draft.message_);
    ASSERT_EQ(1700000099, draft.date_);

    auto direct = read_update(draft_update + "9432fe6010000000" + id +
                              "20000000620000004ca5e8dd2c000000000000004433221104030201036e657763f15365");
    auto &target = checked<inputReplyToMessage>(checked<draftMessage>(draft_for_topic(direct)).reply_to_);
    ASSERT_TRUE(!target.reply_to_peer_id_);
    ASSERT_EQ(44, checked<inputPeerUser>(target.monoforum_peer_id_).user_id_);
  }
}

// 223 的照片和上传照片都没有 237 的实况视频。核对紧接附件的日期、特效与建议发布时间。
const string photo = "4ab9b33b7b0000000000000044332211040302010300ff01";
const string document = "75b5bf1ac80100000000000088776655040302010200fe00";

TEST(Compat237, DraftPhotos) {
  auto check = [](const string &media, bool uploaded, bool with_fields) {
    auto result = read_update(draft_update + "eba5ea96e001000003706963" + media +
                              "63f153654433221104030201e5378e0e0100000065f15365");
    auto &draft = checked<draftMessage>(draft_for_topic(result));
    ASSERT_EQ("pic", draft.message_);
    ASSERT_TRUE(draft.invert_media_ && !draft.no_webpage_);
    ASSERT_EQ(1700000099, draft.date_);
    ASSERT_EQ(0x0102030411223344LL, draft.effect_);
    ASSERT_EQ(1700000101, checked<suggestedPost>(draft.suggested_post_).schedule_date_);
    ASSERT_TRUE(!draft.rich_message_ && !draft.ai_style_);
    if (uploaded) {
      auto &upload = checked<inputMediaUploadedPhoto>(draft.media_);
      ASSERT_EQ(with_fields ? 7 : 0, upload.flags_);
      ASSERT_TRUE(!upload.live_photo_ && !upload.video_);
      ASSERT_EQ(with_fields, upload.spoiler_);
      auto &file = checked<inputFileBig>(upload.file_);
      ASSERT_EQ(0x0102030411223344LL, file.id_);
      ASSERT_EQ(15, file.parts_);
      ASSERT_EQ("a.jpg", file.name_);
      ASSERT_EQ(with_fields ? 1u : 0u, upload.stickers_.size());
      if (with_fields) {
        auto &sticker = checked<inputDocument>(upload.stickers_[0]);
        ASSERT_EQ(456, sticker.id_);
        ASSERT_EQ(0x0102030455667788LL, sticker.access_hash_);
        ASSERT_EQ("00fe", td::hex_encode(sticker.file_reference_.as_slice()));
        ASSERT_EQ(60, upload.ttl_seconds_);
      }
    } else {
      auto &media_photo = checked<inputMediaPhoto>(draft.media_);
      ASSERT_EQ(with_fields ? 3 : 0, media_photo.flags_);
      ASSERT_TRUE(!media_photo.live_photo_ && !media_photo.video_);
      ASSERT_EQ(with_fields, media_photo.spoiler_);
      auto &image = checked<inputPhoto>(media_photo.id_);
      ASSERT_EQ(123, image.id_);
      ASSERT_EQ(0x0102030411223344LL, image.access_hash_);
      ASSERT_EQ("00ff01", td::hex_encode(image.file_reference_.as_slice()));
      if (with_fields) {
        ASSERT_EQ(60, media_photo.ttl_seconds_);
      }
    }
  };
  const string upload = "b50b4ffa44332211040302010f00000005612e6a70670000";
  check("3444afe303000000" + photo + "3c000000", false, true);
  check("3506bab303000000" + photo + "3c000000", false, true);
  check("3506bab300000000" + photo, false, false);
  check("da75837d07000000" + upload + "15c4b51c01000000" + document + "3c000000", true, true);
  check("047d281e07000000" + upload + "15c4b51c01000000" + document + "3c000000", true, true);
  check("047d281e00000000" + upload, true, false);
}

const string typing = "5cbf172a0100000063000000000000004d000000";
const string random_id = "4433221104030201";
const string rich_text = "8b9df3ba0300000015c4b51c0100000066077a46e094467403616263"
                         "15c4b51c0000000015c4b51c00000000";

void check_rich_text(const object_ptr<richMessage> &value) {
  auto &rich = checked<richMessage>(value);
  ASSERT_TRUE(rich.rtl_ && rich.part_);
  ASSERT_EQ(1u, rich.blocks_.size());
  auto &paragraph = checked<pageBlockParagraph>(rich.blocks_[0]);
  ASSERT_EQ("abc", checked<textPlain>(paragraph.text_).text_);
  ASSERT_TRUE(rich.photos_.empty() && rich.documents_.empty());
}

template <class Action>
const Action &draft_action(const object_ptr<Update> &result, bool can_stop) {
  auto &update = checked<updateUserTyping>(result);
  ASSERT_EQ(99, update.user_id_);
  ASSERT_EQ(77, update.top_msg_id_);
  auto &action = checked<Action>(update.action_);
  ASSERT_EQ(0x0102030411223344LL, action.random_id_);
  ASSERT_EQ(can_stop, action.can_stop_);
  ASSERT_EQ(can_stop, action.keep_on_stop_);
  return action;
}

TEST(Compat237, DraftActions) {
  // TDLib 228 (b768eb2911) 三种动作都从 random_id 开始。现版新加的两位都不能推断。
  const string text = "46311f750361626315c4b51c01000000c90b61bd0100000002000000";
  const string html = "6a83cbda0000000003616263";
  for (bool current : {true, false}) {
    auto text_result = read_update(typing + (current ? "5ab8303603000000" : "5c976d37") + random_id + text);
    auto &action = draft_action<sendMessageTextDraftAction>(text_result, current);
    auto &body = checked<textWithEntities>(action.text_);
    ASSERT_EQ("abc", body.text_);
    ASSERT_EQ(1u, body.entities_.size());
    auto &bold = checked<messageEntityBold>(body.entities_[0]);
    ASSERT_EQ(1, bold.offset_);
    ASSERT_EQ(2, bold.length_);

    auto rich_result = read_update(typing + (current ? "9348565203000000" : "f924cba2") + random_id + rich_text);
    check_rich_text(draft_action<sendMessageRichMessageDraftAction>(rich_result, current).rich_message_);

    auto input_result = read_update(typing + (current ? "bec737a903000000" : "513bb2e2") + random_id + html);
    auto &input = draft_action<inputSendMessageRichMessageDraftAction>(input_result, current);
    ASSERT_EQ("abc", checked<inputRichMessageHTML>(input.rich_message_).html_);
  }

  // 227～233 的普通草稿在日期后也可携带 RichMessage。
  auto result = read_update(draft_update + "9432fe60000200000000000063f15365" + rich_text);
  auto &draft = checked<draftMessage>(draft_for_topic(result));
  ASSERT_EQ(1700000099, draft.date_);
  ASSERT_TRUE(draft.message_.empty() && !draft.ai_style_);
  check_rich_text(draft.rich_message_);
}

const string input_action = typing + "513bb2e2" + random_id;

TEST(Compat237, DraftRichFiles227) {
  // 同为 Desktop 227。v6.9.3 (3887c78b03) 已显式给出字符串标识，v6.9.2 (f5e93bedbd) 只有
  // photos、documents、users 三个独立向量。用同一动作承载两版原文，不能依据文本中的数字猜附件标识。
  const string named = "15c4b51c020000002b62009b01700000" + photo + "bd1d288301640000" + document;
  const string unnamed = "15c4b51c01000000" + photo + "15c4b51c01000000" + document +
                         "15c4b51c01000000c65811f263000000000000004433221104030201";
  auto check_files = [](const array<object_ptr<InputRichFile>> &files, bool has_files) {
    if (!has_files) {
      ASSERT_TRUE(files.empty());
      return;
    }
    ASSERT_EQ(2u, files.size());
    auto &image = checked<inputRichFilePhoto>(files[0]);
    ASSERT_EQ("p", image.id_);
    ASSERT_EQ(123, checked<inputPhoto>(image.photo_).id_);
    auto &file = checked<inputRichFileDocument>(files[1]);
    ASSERT_EQ("d", file.id_);
    ASSERT_EQ(456, checked<inputDocument>(file.document_).id_);
  };
  auto check_html = [&](const string &input, bool has_files) {
    auto result = read_update(input_action + input);
    auto &action = draft_action<inputSendMessageRichMessageDraftAction>(result, false);
    auto &html = checked<inputRichMessageHTML>(action.rich_message_);
    ASSERT_EQ("<b>123</b>", html.html_);
    ASSERT_TRUE(html.rtl_ && !html.noautolink_);
    ASSERT_EQ(has_files ? 5 : 1, html.flags_);
    check_files(html.files_, has_files);
  };
  auto check_markdown = [&](const string &input, bool has_files) {
    auto result = read_update(input_action + input);
    auto &action = draft_action<inputSendMessageRichMessageDraftAction>(result, false);
    auto &md = checked<inputRichMessageMarkdown>(action.rich_message_);
    ASSERT_EQ("**456**", md.markdown_);
    ASSERT_TRUE(!md.rtl_ && md.noautolink_);
    ASSERT_EQ(has_files ? 6 : 2, md.flags_);
    check_files(md.files_, has_files);
  };
  check_html("6a83cbda050000000a3c623e3132333c2f623e00" + named, true);
  check_markdown("2c574b0006000000072a2a3435362a2a" + named, true);
  check_html("51b5ead41d0000000a3c623e3132333c2f623e00" + unnamed, false);
  check_markdown("8681ac091e000000072a2a3435362a2a" + unnamed, false);
  check_html("51b5ead4010000000a3c623e3132333c2f623e00", false);
  check_markdown("8681ac090a000000072a2a3435362a2a15c4b51c01000000" + document, false);
}

TEST(Compat237, DraftMalformed) {
  auto reject = [](const string &packet) {
    auto data = wire(packet);
    td::TlBufferParser p(&data);
    Updates::fetch(p);
    p.fetch_end();
    ASSERT_TRUE(p.get_error());
  };
  const string html = input_action + "51b5ead4040000000361626315c4b51c01000000";
  const string valid = draft_batch(html + photo);
  read_update(html + photo);
  reject(valid.substr(0, valid.size() - 8));  // 缺少 seq
  reject(valid + "00000000");
  reject("4042ae7415c4b51c01000000" + html + "4ab9b33b7b00000000000000");  // 在 inputPhoto 的 access_hash 前截断
  reject(draft_batch(html + document));  // 旧照片向量不能混入文档
  reject(draft_batch(input_action + "8681ac09100000000361626315c4b51c01000000efbeadde"));  // 未知用户
  reject(draft_batch(input_action + "8681ac09080000000361626315c4b51cffffffff"));          // 文档数为负
  reject(draft_batch(draft_update + "9432fe6010000000efbeadde0361626363f15365"));        // 未知回复
  reject(draft_batch(draft_update + "eba5ea9620000000036162633506bab300000000" + document + "63f15365"));
  reject(draft_batch(typing + "5c976d37" + random_id + rich_text));  // 文本动作不能接 RichMessage
}
}  // namespace
