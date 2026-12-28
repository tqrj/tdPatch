#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 按 history.tl 的 TDLib 8b005a6ec7 (223) 与 6f8eb8e899 (224) 独立排列。
// 两个选项只在最后一个字节不同，选项统计故意按 B、A 排列。
const string poll_id = "4433221104030201";
const string question = "46311f7502513f0015c4b51c00000000";  // Q?
const string answer_a = "46311f750141000015c4b51c000000000300ff01";
const string answer_b = "46311f750142000015c4b51c000000000300ff02";
const string answers223 = "15c4b51c02000000cae216ff" + answer_a + "cae216ff" + answer_b;
const string quiz223 = "31717458" + poll_id + "3b000000" + question + answers223 + "3c00000078563412";
const string solution = "0379657315c4b51c01000000c90b61bd0000000003000000";  // yes，粗体
const string results223 = "2024df7a1e00000015c4b51c02000000"
                          "d2da6d3b000000000300ff0202000000"
                          "d2da6d3b030000000300ff0103000000"
                          "0500000015c4b51c01000000221751596300000000000000" + solution;

string history(const string &media) {
  // 237 messages.messages，投票后面是 views、forwards、下一条消息和三个向量。
  return "eae7731d15c4b51c02000000d3b90076000600000000000015000000"
         "9a01c63621030000000000001c3bb16a00000000" +
         media +
         "530000000700000084caa6900000000014000000"
         "15c4b51c0000000015c4b51c0000000015c4b51c00000000";
}

TEST(Compat237, PollHistory223) {
  auto result = read_result<messages_getHistory>(history("98e7d64b" + quiz223 + results223));
  auto &page = checked<messages_messages>(result);
  ASSERT_EQ(2u, page.messages_.size());
  auto &msg = checked<message>(page.messages_[0]);
  auto &media = checked<messageMediaPoll>(msg.media_);
  ASSERT_TRUE(!media.attached_media_);
  auto &quiz = checked<poll>(media.poll_);
  ASSERT_EQ(0x0102030411223344LL, quiz.id_);
  ASSERT_TRUE(quiz.closed_ && quiz.public_voters_ && quiz.quiz_);
  ASSERT_TRUE(!quiz.open_answers_ && !quiz.revoting_disabled_ && !quiz.shuffle_answers_ &&
              !quiz.hide_results_until_close_);
  ASSERT_EQ("Q?", checked<textWithEntities>(quiz.question_).text_);
  ASSERT_EQ(2u, quiz.answers_.size());
  auto &a = checked<pollAnswer>(quiz.answers_[0]);
  auto &b = checked<pollAnswer>(quiz.answers_[1]);
  ASSERT_EQ("A", checked<textWithEntities>(a.text_).text_);
  ASSERT_EQ("B", checked<textWithEntities>(b.text_).text_);
  ASSERT_EQ("00ff01", td::hex_encode(a.option_.as_slice()));
  ASSERT_EQ("00ff02", td::hex_encode(b.option_.as_slice()));
  ASSERT_TRUE(!a.added_by_ && !a.media_);
  ASSERT_EQ(60, quiz.close_period_);
  ASSERT_EQ(0x12345678, quiz.close_date_);
  ASSERT_EQ(0, quiz.hash_);
  ASSERT_TRUE(!quiz.subscribers_only_ && quiz.countries_iso2_.empty());
  auto &stats = checked<pollResults>(media.results_);
  ASSERT_EQ(2u, stats.results_.size());
  auto &votes_b = checked<pollAnswerVoters>(stats.results_[0]);
  ASSERT_EQ("00ff02", td::hex_encode(votes_b.option_.as_slice()));
  ASSERT_EQ(2, votes_b.voters_);
  ASSERT_TRUE(!votes_b.chosen_ && !votes_b.correct_);
  auto &votes_a = checked<pollAnswerVoters>(stats.results_[1]);
  ASSERT_EQ("00ff01", td::hex_encode(votes_a.option_.as_slice()));
  ASSERT_EQ(3, votes_a.voters_);
  ASSERT_TRUE((votes_a.flags_ & pollAnswerVoters::VOTERS_MASK) != 0);
  ASSERT_TRUE(votes_a.chosen_ && votes_a.correct_);
  ASSERT_TRUE(votes_a.recent_voters_.empty() && votes_b.recent_voters_.empty());
  ASSERT_EQ(5, stats.total_voters_);
  ASSERT_TRUE((stats.flags_ & pollResults::TOTAL_VOTERS_MASK) != 0);
  ASSERT_EQ(1u, stats.recent_voters_.size());
  ASSERT_EQ(99, checked<peerUser>(stats.recent_voters_[0]).user_id_);
  ASSERT_EQ("yes", stats.solution_);
  ASSERT_EQ(1u, stats.solution_entities_.size());
  ASSERT_EQ(3, checked<messageEntityBold>(stats.solution_entities_[0]).length_);
  ASSERT_TRUE(!stats.solution_media_);
  ASSERT_EQ(83, msg.views_);
  ASSERT_EQ(7, msg.forwards_);
  ASSERT_EQ(20, checked<messageEmpty>(page.messages_[1]).id_);

  // Desktop 9f57a82c75 L1229 与 Android TL_poll_layer223 在同号布局增加 4 个 true 位。
  // 不读取 hash，也不把没有声明的第 10 位解释为 creator。
  auto check_flags = [](const string &flags, int expected) {
    auto result = read_result<messages_getHistory>(history("98e7d64b31717458" + poll_id + flags + question + answers223 + results223));
    const auto &messages = checked<messages_messages>(result).messages_;
    ASSERT_EQ(2u, messages.size());
    const auto &media = checked<messageMediaPoll>(checked<message>(messages[0]).media_);
    const auto &poll = *media.poll_;
    ASSERT_EQ(expected, poll.flags_);
    ASSERT_EQ((expected & 64) != 0, poll.open_answers_);
    ASSERT_EQ((expected & 128) != 0, poll.revoting_disabled_);
    ASSERT_EQ((expected & 256) != 0, poll.shuffle_answers_);
    ASSERT_EQ((expected & 512) != 0, poll.hide_results_until_close_);
    ASSERT_TRUE(!poll.creator_);
    ASSERT_EQ(0, poll.hash_);
    ASSERT_EQ(5, checked<pollResults>(media.results_).total_voters_);
    ASSERT_EQ(20, checked<messageEmpty>(messages[1]).id_);
  };
  check_flags("80020000", 0x280);
  check_flags("c0030000", 0x3c0);
  check_flags("40050000", 0x140);
}

const string quiz224 = "e95b42b8" + poll_id + "8a050000" + question +
                       "15c4b51c020000006a787d4b00000000" + answer_a + "cae216ff" + answer_b +
                       "c0ffee0055667788";  // 有 hash，没有关闭时间，也没有 237 的国家向量

TEST(Compat237, PollUpdate) {
  // 两条 223 updateMessagePoll，一条有 224 投票，一条只有增量统计。
  auto data = wire("4042ae7415c4b51c020000007b65a1ac01000000" + poll_id + quiz224 + results223 +
                   "7b65a1ac00000000" + poll_id + "2024df7a0500000009000000"
                   "15c4b51c0000000015c4b51c00000000010203042a000000");
  td::TlBufferParser p(&data);
  auto result = Updates::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &batch = checked<updates>(result);
  ASSERT_EQ(2u, batch.updates_.size());
  auto &first = checked<updateMessagePoll>(batch.updates_[0]);
  ASSERT_TRUE(!first.peer_ && !first.msg_id_ && !first.top_msg_id_);
  ASSERT_EQ(0x0102030411223344LL, first.poll_id_);
  auto &quiz = checked<poll>(first.poll_);
  ASSERT_EQ("Q?", quiz.question_->text_);
  ASSERT_EQ(2u, quiz.answers_.size());
  ASSERT_EQ("00ff01", td::hex_encode(checked<pollAnswer>(quiz.answers_[0]).option_.as_slice()));
  ASSERT_EQ("B", checked<pollAnswer>(quiz.answers_[1]).text_->text_);
  ASSERT_TRUE(quiz.quiz_ && quiz.revoting_disabled_ && quiz.shuffle_answers_ && quiz.creator_);
  ASSERT_TRUE(!quiz.subscribers_only_ && quiz.countries_iso2_.empty());
  ASSERT_EQ(0x8877665500eeffc0ULL, static_cast<td::uint64>(quiz.hash_));
  ASSERT_EQ(5, checked<pollResults>(first.results_).total_voters_);
  auto &second = checked<updateMessagePoll>(batch.updates_[1]);
  ASSERT_TRUE(!second.poll_);
  ASSERT_EQ(0x0102030411223344LL, second.poll_id_);
  auto &partial = checked<pollResults>(second.results_);
  ASSERT_TRUE(partial.min_ && partial.results_.empty() && partial.recent_voters_.empty());
  ASSERT_EQ(9, partial.total_voters_);
  ASSERT_EQ(0, partial.flags_ & (1 << 3));  // 未给出近期投票人
  ASSERT_EQ(0x04030201, batch.date_);
  ASSERT_EQ(42, batch.seq_);
}

void check_draft(const string &media, const array<int32> &expected) {
  // 当前 draftMessage，投票之后紧接 date 和 64 位 effect。
  auto data = wire("fad4b19ca000000000000000" + media + "7856341244332211aabbcc00");
  td::TlBufferParser p(&data);
  auto result = DraftMessage::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &draft = checked<draftMessage>(result);
  auto &input = checked<inputMediaPoll>(draft.media_);
  ASSERT_EQ("Q?", checked<textWithEntities>(checked<poll>(input.poll_).question_).text_);
  ASSERT_EQ(!expected.empty(), (input.flags_ & 1) != 0);
  ASSERT_TRUE((input.flags_ & 2) != 0);
  ASSERT_TRUE(input.correct_answers_ == expected);
  ASSERT_EQ("yes", input.solution_);
  ASSERT_EQ(1u, input.solution_entities_.size());
  ASSERT_EQ(3, checked<messageEntityBold>(input.solution_entities_[0]).length_);
  ASSERT_TRUE(!input.attached_media_ && !input.solution_media_);
  ASSERT_EQ(0x12345678, draft.date_);
  ASSERT_EQ(0x00ccbbaa11223344LL, draft.effect_);
}

TEST(Compat237, PollDraftAnswer) {
  // 223 的答案由原始字节指定。不能把 00ff02 读成下标 2 或 C 字符串。
  check_draft("f1e5940f03000000" + quiz223 + "15c4b51c010000000300ff02" + solution, {1});
}

TEST(Compat237, PollDraftAmbiguousAnswers) {
  const string prefix = "f1e5940f03000000";
  const string duplicate = "31717458" + poll_id + "08000000" + question +
                           "15c4b51c02000000cae216ff" + answer_a +
                           "cae216ff46311f750142000015c4b51c000000000300ff01";
  check_draft(prefix + duplicate + "15c4b51c010000000300ff01" + solution, {});  // A、B 使用相同选项字节
  check_draft(prefix + quiz223 + "15c4b51c0100000001310000" + solution, {});  // 未命中，不把 '1' 当下标
  check_draft("f1e5940f02000000" + quiz223 + solution, {});  // 没有正确答案字段
  check_draft(prefix + quiz224 + "15c4b51c020000000300ff020300ff01" + solution, {1, 0});
  // PollManager 不接受空选项标识，空答案不能据此得到一个有效位置。
  const string empty = "31717458" + poll_id + "08000000" + question +
                       "15c4b51c02000000cae216ff" + answer_a +
                       "cae216ff46311f750142000015c4b51c0000000000000000";
  check_draft(prefix + empty + "15c4b51c0100000000000000" + solution, {});
}

TEST(Compat237, PollDraftPartialAnswers) {
  // 第一个 inputPollAnswer 只有文本，没有选项标识，仍占一个位置。
  const string mixed = "31717458" + poll_id + "0c000000" + question +
                       "15c4b51c0300000096ed9f190000000046311f750143000015c4b51c00000000"
                       "cae216ff" + answer_a + "cae216ff" + answer_b;
  // B 重复出现，'1' 无对应选项，两个已确认的下标只保留一次。
  check_draft("f1e5940f03000000" + mixed +
              "15c4b51c040000000300ff02013100000300ff020300ff01" + solution, {2, 1});
}

const string vote223 = "770ef424" + poll_id + "221751596300000000000000"
                       "15c4b51c020000000300ff020131000011000000";

TEST(Compat237, PollVoteUpdate) {
  // 同一个更新向量，237 给位置，223 只有选项字节，最后一个 updateMessageID 用来检查对齐。
  auto data = wire("4042ae7415c4b51c0300000014f09976" + poll_id + "221751596300000000000000"
                   "15c4b51c010000000300ff0115c4b51c010000000400000010000000" +
                   vote223 + "d6bf904e190000000807060504030201"
                   "15c4b51c0000000015c4b51c00000000010203042a000000");
  td::TlBufferParser p(&data);
  auto result = Updates::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(!p.get_error());
  auto &batch = checked<updates>(result);
  ASSERT_EQ(3u, batch.updates_.size());
  auto &current = checked<updateMessagePollVote>(batch.updates_[0]);
  ASSERT_EQ(1u, current.positions_.size());
  ASSERT_EQ(4, current.positions_[0]);
  ASSERT_EQ(16, current.qts_);
  auto &vote = checked<updateMessagePollVote>(batch.updates_[1]);
  ASSERT_EQ(0x0102030411223344LL, vote.poll_id_);
  ASSERT_EQ(99, checked<peerUser>(vote.peer_).user_id_);
  ASSERT_EQ(2u, vote.options_.size());
  ASSERT_EQ("00ff02", td::hex_encode(vote.options_[0].as_slice()));
  ASSERT_EQ("31", td::hex_encode(vote.options_[1].as_slice()));
  ASSERT_TRUE(vote.positions_.empty());
  ASSERT_EQ(17, vote.qts_);
  ASSERT_EQ(25, checked<updateMessageID>(batch.updates_[2]).id_);
  ASSERT_EQ(42, batch.seq_);
}

TEST(Compat237, PollCurrent) {
  // 完整的 237 结构。国家列表、每个选项的近期投票人和媒体附件都占字节。
  const string quiz = "bf2d6e96" + poll_id + "0a180000" + question +
                      "15c4b51c020000006a787d4b00000000" + answer_a + "6a787d4b00000000" + answer_b +
                      "15c4b51c0100000002555300c0ffee0055667788";
  const string results = "5eb17bba0600000015c4b51c01000000"
                         "0a234536070000000300ff020500000015c4b51c01000000221751596300000000000000"
                         "05000000";
  auto result = read_result<messages_getHistory>(history("664e3f7701000000" + quiz + results + "2063ed3d"));
  auto &page = checked<messages_messages>(result);
  ASSERT_EQ(2u, page.messages_.size());
  auto &msg = checked<message>(page.messages_[0]);
  auto &media = checked<messageMediaPoll>(msg.media_);
  checked<messageMediaEmpty>(media.attached_media_);
  ASSERT_TRUE(media.poll_->subscribers_only_);
  ASSERT_EQ(1u, media.poll_->countries_iso2_.size());
  ASSERT_EQ("US", media.poll_->countries_iso2_[0]);
  ASSERT_EQ(1u, media.results_->results_.size());
  auto &votes = checked<pollAnswerVoters>(media.results_->results_[0]);
  ASSERT_EQ(5, votes.voters_);
  ASSERT_EQ(1u, votes.recent_voters_.size());
  ASSERT_EQ(99, checked<peerUser>(votes.recent_voters_[0]).user_id_);
  ASSERT_EQ(83, msg.views_);
  ASSERT_EQ(20, checked<messageEmpty>(page.messages_[1]).id_);
  check_draft("08413a8803000000" + quiz + "15c4b51c0100000001000000" + solution, {1});
}

template <class T>
void reject(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  T::fetch(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

TEST(Compat237, PollMalformed) {
  const string media = "98e7d64b" + quiz223 + results223;
  const string header = "98e7d64b31717458" + poll_id + "08000000" + question;
  reject<MessageMedia>(header + "15c4b51cffffffff");  // 选项向量长度为负
  reject<MessageMedia>(header + "15c4b51c01000000efbeadde" + answer_a + results223);
  reject<MessageMedia>(header + "15c4b51c01000000d2da6d3b000000000300ff0101000000" + results223);  // 统计充当答案
  reject<MessageMedia>("98e7d64b" + quiz224.substr(0, quiz224.size() - 8));  // 截断 hash
  reject<MessageMedia>(media.substr(0, media.size() - 8));  // 截断说明实体
  reject<MessageMedia>(media + "00000000");
  reject<InputMedia>("f1e5940f01000000" + quiz223 + "15c4b51c020000000300ff02");  // 少一个正确答案
  reject<Update>("7b65a1ac00000000" + poll_id + "2024df7a0200000015c4b51c01000000d2da6d3b000000000300ff01");
  reject<Update>(vote223.substr(0, vote223.size() - 8));  // 缺 qts
  reject<Update>(vote223 + "00000000");
}
}  // namespace
