#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

template <class Method>
auto read_page(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  auto result = Method::fetch_result(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  return result;
}

template <class Method>
void reject_page(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  Method::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

// 消息向量之后是频道 Orb 和用户 77。频道编号超过 32 位。
const string channels = "15c4b51c010000004052d17a202000000000000021030000010000002b02000000000000"
                        "034f72621c01c13700f15365";
const string users = "15c4b51c0100000083ccb8b103000000000000004d000000000000002c0200000000000003416461";

template <class Page>
void check_peers(const Page &page) {
  ASSERT_EQ(1u, page.chats_.size());
  auto &owner = checked<channel>(page.chats_[0]);
  ASSERT_TRUE(owner.broadcast_);
  ASSERT_EQ(0x100000321LL, owner.id_);
  ASSERT_EQ(555, owner.access_hash_);
  ASSERT_EQ("Orb", owner.title_);
  ASSERT_EQ(1u, page.users_.size());
  auto &author = checked<user>(page.users_[0]);
  ASSERT_EQ(77, author.id_);
  ASSERT_EQ("Ada", author.first_name_);
}

const string settings = "fe5112721700000015c4b51c020000000c00000022000000027a6800";

void check_settings(const object_ptr<feedSettings> &value) {
  auto &saved = checked<feedSettings>(value);
  ASSERT_TRUE(saved.exclude_archive_ && saved.open_added_ && saved.expanded_view_);
  ASSERT_EQ(2u, saved.filter_ids_.size());
  ASSERT_EQ(12, saved.filter_ids_[0]);
  ASSERT_EQ(34, saved.filter_ids_[1]);
  ASSERT_EQ("zh", saved.for_you_translate_to_lang_);
}

void check_position(const object_ptr<feedPosition> &value, int id) {
  auto &position = checked<feedPosition>(value);
  ASSERT_EQ(1700000000 + id, position.date_);
  ASSERT_EQ(0x100000321LL, checked<peerChannel>(position.peer_).channel_id_);
  ASSERT_EQ(id, position.id_);
}

// TDLib 236（c6174a257e，L2464）在 flags 之后直接读取位置，未携带设置。
TEST(Compat237, FeedMessages) {
  const string positions = "73dc595013f153651e37a5a2210300000100000013000000"
                           "73dc595011f153651e37a5a2210300000100000011000000"
                           "73dc595012f153651e37a5a2210300000100000012000000";
  const string posts = "15c4b51c02000000"
                       "d3b90076004100000000000013000000221751594d00000000000000"
                       "1e37a5a2210300000100000013f15365034d6170"
                       "84caa69001000000110000001e37a5a22103000001000000";
  auto check = [](const feed_feedMessages &page, bool with_positions) {
    ASSERT_EQ(with_positions ? 7 : 0, page.flags_);
    if (with_positions) {
      check_position(page.max_position_, 19);
      check_position(page.min_position_, 17);
      check_position(page.read_max_position_, 18);
    } else {
      ASSERT_TRUE(!page.max_position_ && !page.min_position_ && !page.read_max_position_);
    }
    ASSERT_EQ(2u, page.messages_.size());
    auto &post = checked<message>(page.messages_[0]);
    ASSERT_TRUE(post.post_);
    ASSERT_EQ(19, post.id_);
    ASSERT_EQ(77, checked<peerUser>(post.from_id_).user_id_);
    ASSERT_EQ(0x100000321LL, checked<peerChannel>(post.peer_id_).channel_id_);
    ASSERT_EQ(1700000019, post.date_);
    ASSERT_EQ("Map", post.message_);
    auto &next = checked<messageEmpty>(page.messages_[1]);
    ASSERT_EQ(17, next.id_);
    ASSERT_EQ(0x100000321LL, checked<peerChannel>(next.peer_id_).channel_id_);
    check_peers(page);
  };

  auto body = posts + channels + users;
  auto current = read_page<feed_getFeed>("144d70b507000000" + settings + positions + body);
  auto &page = checked<feed_feedMessages>(current);
  check(page, true);
  check_settings(page.settings_);

  const string legacy = "b954f7dc07000000" + positions + body;
  auto old = read_page<feed_getFeed>(legacy);
  auto &previous = checked<feed_feedMessages>(old);
  check(previous, true);
  ASSERT_TRUE(!previous.settings_);
  auto compact = read_page<feed_getFeed>("b954f7dc00000000" + body);
  auto &without_positions = checked<feed_feedMessages>(compact);
  check(without_positions, false);
  ASSERT_TRUE(!without_positions.settings_);
  check_settings(page.settings_);

  reject_page<feed_getFeed>(legacy.substr(0, legacy.size() - 8));
  reject_page<feed_getFeed>(legacy + "00000000");
  reject_page<feed_getFeed>("b954f7dc01000000efbeadde" + body);
  reject_page<feed_getFeed>("b954f7dc0000000015c4b51cffffffff" + channels + users);
  reject_page<feed_getFeed>("144d70b500000000" + body);
}

// TDLib 236（c6174a257e，L2463）的“未修改”仅有 4 字节构造器。
// 当前没有保存 Feed 设置的消费方，在 RPC 返回值上区分缺失、显式空设置与非默认设置。
TEST(Compat237, FeedMessagesNotModified) {
  auto current = read_page<feed_getFeed>("e296a1c7" + settings);
  auto &saved = checked<feed_feedMessagesNotModified>(current).settings_;
  check_settings(saved);
  auto cleared = read_page<feed_getFeed>("e296a1c7fe5112720000000015c4b51c00000000");
  auto &empty = checked<feedSettings>(checked<feed_feedMessagesNotModified>(cleared).settings_);
  ASSERT_EQ(0, empty.flags_);
  ASSERT_TRUE(empty.filter_ids_.empty());

  auto legacy = read_page<feed_getFeed>("03351adb");
  ASSERT_TRUE(!checked<feed_feedMessagesNotModified>(legacy).settings_);
  check_settings(saved);

  reject_page<feed_getFeed>("03351a");
  reject_page<feed_getFeed>("03351adb" + settings);
  reject_page<feed_getFeed>("e296a1c7");
  reject_page<feed_getFeed>("efbeadde");
}

// TDLib 234（5d2c992b04，L1548）没有 first_after_posts，between_delay 之后是消息向量。
TEST(Compat237, SponsoredMessages) {
  const string ads = "15c4b51c02000000"
                     "7386bf7da29100000300ff7a0f68747470733a2f2f742e746573742f034142430753656520416473"
                     "15c4b51c01000000c90b61bd04000000030000000354617003507562034e6f770300000009000000"
                     "7386bf7d00000000030102030f68747470733a2f2f732e746573742f034445460354776f03476574";
  auto check = [](const object_ptr<messages_SponsoredMessages> &result, int flags) {
    auto &page = checked<messages_sponsoredMessages>(result);
    ASSERT_EQ(flags, page.flags_);
    ASSERT_EQ(flags ? 5 : 0, page.posts_between_);
    ASSERT_EQ(flags ? 7 : 0, page.start_delay_);
    ASSERT_EQ(flags ? 11 : 0, page.between_delay_);
    ASSERT_EQ(flags == 15 ? 13 : 0, page.first_after_posts_);
    ASSERT_EQ(2u, page.messages_.size());
    auto &ad = checked<sponsoredMessage>(page.messages_[0]);
    ASSERT_TRUE(ad.recommended_ && ad.can_report_);
    ASSERT_EQ("00ff7a", td::hex_encode(ad.random_id_.as_slice()));
    ASSERT_EQ("https://t.test/", ad.url_);
    ASSERT_EQ("ABC", ad.title_);
    ASSERT_EQ("See Ads", ad.message_);
    ASSERT_EQ(1u, ad.entities_.size());
    auto &bold = checked<messageEntityBold>(ad.entities_[0]);
    ASSERT_EQ(4, bold.offset_);
    ASSERT_EQ(3, bold.length_);
    ASSERT_EQ("Tap", ad.button_text_);
    ASSERT_EQ("Pub", ad.sponsor_info_);
    ASSERT_EQ("Now", ad.additional_info_);
    ASSERT_EQ(3, ad.min_display_duration_);
    ASSERT_EQ(9, ad.max_display_duration_);
    auto &next = checked<sponsoredMessage>(page.messages_[1]);
    ASSERT_EQ("010203", td::hex_encode(next.random_id_.as_slice()));
    ASSERT_EQ("Two", next.message_);
    ASSERT_EQ("Get", next.button_text_);
    check_peers(page);
  };
  auto body = ads + channels + users;
  const string legacy = "6d65daff0700000005000000070000000b000000";
  check(read_page<messages_getSponsoredMessages>("9fcea49a0f00000005000000070000000b0000000d000000" + body), 15);
  check(read_page<messages_getSponsoredMessages>(legacy + body), 7);
  check(read_page<feed_getSponsoredMessages>("6d65daff00000000" + body), 0);
  reject_page<messages_getSponsoredMessages>(legacy + ads + channels);
  reject_page<messages_getSponsoredMessages>(legacy + body + "01000000");
  reject_page<messages_getSponsoredMessages>(legacy + "15c4b51c010000007a4bbcd34d00000000000000" + channels + users);
  reject_page<feed_getFeed>(legacy + body);
}

// TDLib 223（8b005a6ec7，L1697）的 storyItem 以相册向量结束，后面直接是下一条动态。
TEST(Compat237, StoryItems) {
  const string head = "6887e6ca99e9359a010000001e37a5a221030000010000001e00000015c4b51c03000000"
                      "13c9adff000000001e000000fff053657f425565";
  const string caption = "1f00000000f15365221751594d00000000000000804255650753756e20736574"
                         "15c4b51c01000000c90b61bd0400000003000000";
  const string media = "63eb16e201000000657a19fb0000000007000000010000004e61bc00000000000300fe7f00f15365"
                       "15c4b51c01000000608ec77501780000d002000000050000c8af000002000000";
  const string metadata = "d65c598d000000000f00000015c4b51c020000000200000007000000";
  const string tail = "4feee65120000000" + channels + users;
  auto check = [&](const string &middle, bool detailed, bool music) {
    auto result = read_page<stories_getPeerStories>(head + middle + tail);
    auto &page = checked<stories_peerStories>(result);
    auto &list = checked<peerStories>(page.stories_);
    ASSERT_EQ(0x100000321LL, checked<peerChannel>(list.peer_).channel_id_);
    ASSERT_EQ(30, list.max_read_id_);
    ASSERT_EQ(3u, list.stories_.size());
    ASSERT_EQ(30, checked<storyItemSkipped>(list.stories_[0]).id_);
    auto &story = checked<storyItem>(list.stories_[1]);
    ASSERT_EQ(31, story.id_);
    ASSERT_EQ(1700000000, story.date_);
    ASSERT_EQ(1700086400, story.expire_date_);
    ASSERT_EQ((detailed ? 0xc00ab : 0) | (music ? 0x100000 : 0), story.flags_);
    if (detailed) {
      ASSERT_TRUE(story.pinned_ && story.public_);
      ASSERT_EQ(77, checked<peerUser>(story.from_id_).user_id_);
      ASSERT_EQ("Sun set", story.caption_);
      ASSERT_EQ(1u, story.entities_.size());
      auto &bold = checked<messageEntityBold>(story.entities_[0]);
      ASSERT_EQ(4, bold.offset_);
      ASSERT_EQ(3, bold.length_);
      ASSERT_EQ(15, checked<storyViews>(story.views_).views_count_);
      ASSERT_EQ(2u, story.albums_.size());
      ASSERT_EQ(2, story.albums_[0]);
      ASSERT_EQ(7, story.albums_[1]);
    } else {
      ASSERT_TRUE(!story.from_id_ && story.caption_.empty() && story.entities_.empty());
      ASSERT_TRUE(!story.views_ && story.albums_.empty());
    }
    auto &image = checked<photo>(checked<messageMediaPhoto>(story.media_).photo_);
    ASSERT_EQ(0x100000007LL, image.id_);
    ASSERT_EQ("00fe7f", td::hex_encode(image.file_reference_.as_slice()));
    ASSERT_EQ(1u, image.sizes_.size());
    ASSERT_EQ(45000, checked<photoSize>(image.sizes_[0]).size_);
    ASSERT_EQ(2, image.dc_id_);
    if (music) {
      ASSERT_EQ(0x100000020LL, checked<documentEmpty>(story.music_).id_);
    } else {
      ASSERT_TRUE(!story.music_);
    }
    ASSERT_EQ(32, checked<storyItemDeleted>(list.stories_[2]).id_);
    check_peers(page);
  };
  const string legacy = "f164f1edab000c00" + caption + media + metadata;
  check("3cb9a416ab001c00" + caption + media + metadata + "71c8f8362000000001000000", true, true);
  check(legacy, true, false);
  check("f164f1ed000000001f00000000f1536580425565" + media, false, false);
  reject_page<stories_getPeerStories>(head + legacy.substr(0, legacy.size() - 8));
  reject_page<stories_getPeerStories>(head + legacy + tail + "00000000");
  reject_page<stories_getPeerStories>(head + "f164f1edab000c00" + caption + "efbeadde" + metadata + tail);
  reject_page<stories_getPeerStories>(head + "efbeadde" + tail);
}
}  // namespace
