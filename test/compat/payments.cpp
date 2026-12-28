#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 只读取独立编排的合成结果，不发起 RPC。每个结果都必须精确读到包尾。
template <class Method>
auto read_result(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  auto result = Method::fetch_result(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  return result;
}

template <class Method>
void reject_result(const string &hex) {
  auto data = wire(hex);
  td::TlBufferParser p(&data);
  Method::fetch_result(p);
  p.fetch_end();
  ASSERT_TRUE(p.get_error());
}

TEST(Compat237, NoPaidMessagesToken) {
  auto check = [](const string &hex, const string &url, bool has_expiry, int expires) {
    auto result = read_result<contacts_exportNoPaidMessagesToken>(hex);
    const auto &token = checked<exportedNoPaidMessagesToken>(result);
    ASSERT_EQ("tok", token.token_);
    ASSERT_EQ(url, token.url_);
    ASSERT_EQ(has_expiry ? 1 : 0, token.flags_);
    ASSERT_EQ(expires, token.expires_);
  };
  const string link = "0f68747470733a2f2f742e746573742f";
  const string url = "https://t.test/";
  // 237 必带网址，第 0 位是到期时间。
  check("42d05d690000000003746f6b" + link, url, false, 0);
  check("42d05d690100000003746f6b" + link + "7bf15365", url, true, 1700000123);
  // iOS 232 (d058343559) 只有网址可选，第 0 位不能解作到期时间。
  check("a278819e0000000003746f6b", "", false, 0);
  check("a278819e0100000003746f6b" + link, url, false, 0);
  // iOS 234 (fc9616013a) 第 0、1 位分别表示网址、到期时间。值为零也有存在位。
  check("be0551cf0000000003746f6b", "", false, 0);
  check("be0551cf0100000003746f6b" + link, url, false, 0);
  check("be0551cf0200000003746f6b7bf15365", "", true, 1700000123);
  check("be0551cf0300000003746f6b" + link + "7bf15365", url, true, 1700000123);
  check("be0551cf0300000003746f6b" + link + "00000000", url, true, 0);

  reject_result<contacts_exportNoPaidMessagesToken>("a278819e0100000003746f6b");
  reject_result<contacts_exportNoPaidMessagesToken>("a278819e0000000003746f6b7bf15365");
  reject_result<contacts_exportNoPaidMessagesToken>("be0551cf0300000003746f6b" + link);
  reject_result<contacts_exportNoPaidMessagesToken>("be0551cf0200000003746f6b7bf1536500000000");
}

TEST(Compat237, SentCodePaymentRequired) {
  // TDLib 224 (6f8eb8e899) 在支持邮件主题之后直接读币种，237 在中间多出天数。
  const string product = "03736b7503616263086140622e7465737400000003736d73";
  const string price = "035553440900000001000000";
  auto check = [](const string &hex, int days) {
    auto result = read_result<auth_sendCode>(hex);
    const auto &payment = checked<auth_sentCodePaymentRequired>(result);
    ASSERT_EQ("sku", payment.store_product_);
    ASSERT_EQ("abc", payment.phone_code_hash_);
    ASSERT_EQ("a@b.test", payment.support_email_address_);
    ASSERT_EQ("sms", payment.support_email_subject_);
    ASSERT_EQ(days, payment.premium_days_);
    ASSERT_EQ("USD", payment.currency_);
    ASSERT_EQ(4294967305LL, payment.amount_);
  };
  check("bf7e82f8" + product + "1e000000" + price, 30);
  const string legacy = "3c5a95e0" + product + price;
  check(legacy, 0);
  reject_result<auth_sendCode>(legacy.substr(0, legacy.size() - 8));
  reject_result<auth_sendCode>(legacy + "00000000");
  reject_result<auth_sendCode>("bf7e82f8" + product + price);
}

TEST(Compat237, WalletNftItems) {
  // TDLib 230 (105481a3da) 的藏品以可选的 DataJSON 结束，其后应读到下一项和翻页游标。
  const string page = "6f484d790100000015c4b51c03000000";
  const string first = "f3fa3d1700000000036f6e6503416e6e01310000";
  const string last = "f3fa3d170000000003656e6403426f6201330000036e7874";
  const string web = "c6bcc8f90f68747470733a2f2f742e746573742f";
  const string mime = "09696d6167652f706e67000015c4b51c00000000";
  const string fields = "ff010000037365740374776f0345766501320000036f776c03617069" +
                        web + "0a000000" + mime + web + "0b000000" + mime +
                        web + "0c000000" + mime + web + "0d000000" + mime +
                        "15c4b51c010000000ef11e4c036b657903726564048d747d027b7d00";
  auto check = [&](const string &middle, bool detailed) {
    auto result = read_result<wallet_getNfts>(page + first + middle + last);
    const auto &items = checked<wallet_nftItems>(result);
    ASSERT_EQ(3u, items.items_.size());
    ASSERT_EQ("one", checked<wallet_nftItem>(items.items_[0]).address_);
    const auto &item = checked<wallet_nftItem>(items.items_[1]);
    ASSERT_EQ("two", item.address_);
    ASSERT_EQ("Eve", item.owner_address_);
    ASSERT_EQ("2", item.index_);
    ASSERT_TRUE(!item.gift_);
    if (detailed) {
      ASSERT_EQ(511, item.flags_);
      ASSERT_EQ("set", item.collection_address_);
      ASSERT_EQ("owl", item.name_);
      ASSERT_EQ("api", item.description_);
      ASSERT_EQ(10, checked<webDocumentNoProxy>(item.image_).size_);
      ASSERT_EQ(11, checked<webDocumentNoProxy>(item.image_small_).size_);
      ASSERT_EQ(12, checked<webDocumentNoProxy>(item.content_url_).size_);
      ASSERT_EQ(13, checked<webDocumentNoProxy>(item.lottie_).size_);
      ASSERT_EQ(1u, item.attributes_.size());
      const auto &attribute = checked<wallet_nftAttribute>(item.attributes_[0]);
      ASSERT_EQ("key", attribute.trait_type_);
      ASSERT_EQ("red", attribute.value_);
      ASSERT_EQ("{}", checked<dataJSON>(item.extra_).data_);
    } else {
      ASSERT_EQ(0, item.flags_);
      ASSERT_TRUE(!item.image_ && !item.extra_ && item.attributes_.empty());
    }
    ASSERT_EQ("end", checked<wallet_nftItem>(items.items_[2]).address_);
    ASSERT_EQ("nxt", items.next_offset_);
  };
  check("f3fa3d17" + fields, true);
  check("1cfd4134" + fields, true);
  check("1cfd4134000000000374776f0345766501320000", false);
  reject_result<wallet_getNfts>(page + first + "1cfd4134" + fields.substr(0, fields.size() - 8) + last);
  reject_result<wallet_getNfts>(page + first + "1cfd4134" + fields + last + "00000000");
}

// messageService 的 action 后放 ttl_period，再接一条现版消息和三个空向量。
string service_page(const string &action) {
  return "eae7731d15c4b51c02000000"
         "0a0e807a000100026300000022175159630000000000000022175159630000000000000063f15365" +
         action + "3c000000"
                  "d3b9007600000000000000006200000022175159630000000000000062f15365036f6c64"
                  "15c4b51c0000000015c4b51c0000000015c4b51c00000000";
}

template <class Action, class Check>
void check_service(const string &action, Check check) {
  auto result = read_result<messages_getHistory>(service_page(action));
  const auto &history = checked<messages_messages>(result);
  ASSERT_EQ(2u, history.messages_.size());
  const auto &service = checked<messageService>(history.messages_[0]);
  ASSERT_EQ(99, service.id_);
  ASSERT_EQ(99, checked<peerUser>(service.from_id_).user_id_);
  check(checked<Action>(service.action_));
  ASSERT_EQ(60, service.ttl_period_);
  const auto &next = checked<message>(history.messages_[1]);
  ASSERT_EQ(98, next.id_);
  ASSERT_EQ("old", next.message_);
}

TEST(Compat237, GramTransfer) {
  // TDLib 233 (562a82abf9) 可带加密备注，没有服务商名称。
  const string transfer = "09000000010000000361647203747831";
  auto check = [](const string &hex, bool encrypted, const string &comment, const string &provider) {
    check_service<messageActionGramTransfer>(hex, [&](const auto &action) {
      ASSERT_EQ(4294967305LL, action.amount_);
      ASSERT_EQ("adr", action.peer_address_);
      ASSERT_EQ("tx1", action.transaction_id_);
      ASSERT_EQ(encrypted, action.comment_encrypted_);
      ASSERT_EQ(comment, action.comment_);
      ASSERT_EQ(provider, action.onramp_provider_name_);
    });
  };
  check("6974f83405000000" + transfer + "0370617903617070", false, "pay", "app");
  check("33ea299303000000" + transfer + "03616263", true, "abc", "");
  check("33ea299300000000" + transfer, false, "", "");
  reject_result<messages_getHistory>(service_page("33ea299301000000" + transfer));
  reject_result<messages_getHistory>(service_page("33ea299300000000" + transfer) + "00000000");
}

// TDLib 228 (b768eb2911) 的动作在 can_craft_at 结束，不能推断 name_hidden 或留言。
TEST(Compat237, UniqueGiftAction) {
  const string gift = "924121870000000001000000010000000200000002000000034f776c054f776c2d37000007000000"
                      "15c4b51c000000000800000064000000";
  const string details = "64f153650f00000000000000221751596300000000000000221751596200000000000000"
                         "0400000001000000a3b4b6bb0a000000000000000000000065f1536566f15365"
                         "0c0000000000000067f15365";
  auto check = [](const string &hex, bool has_message) {
    check_service<messageActionStarGiftUnique>(hex, [&](const auto &action) {
      ASSERT_TRUE(action.transferred_ && action.saved_ && !action.refunded_);
      ASSERT_EQ(4294967297LL, checked<starGiftUnique>(action.gift_).id_);
      ASSERT_EQ(1700000100, action.can_export_at_);
      ASSERT_TRUE((action.flags_ & messageActionStarGiftUnique::TRANSFER_STARS_MASK) != 0);
      ASSERT_EQ(15, action.transfer_stars_);
      ASSERT_EQ(99, checked<peerUser>(action.from_id_).user_id_);
      ASSERT_EQ(98, checked<peerUser>(action.peer_).user_id_);
      ASSERT_EQ(4294967300LL, action.saved_id_);
      ASSERT_EQ(10, checked<starsAmount>(action.resale_amount_).amount_);
      ASSERT_EQ(1700000101, action.can_transfer_at_);
      ASSERT_EQ(1700000102, action.can_resell_at_);
      ASSERT_EQ(12, action.drop_original_details_stars_);
      ASSERT_EQ(1700000103, action.can_craft_at_);
      ASSERT_EQ(has_message, action.name_hidden_);
      ASSERT_EQ(has_message, action.message_ != nullptr);
      if (has_message) {
        ASSERT_EQ("hey", action.message_->text_);
      }
    });
  };
  check("87111c7ede970600" + gift + details + "46311f750368657915c4b51c00000000", true);
  check("2215c3e6de970000" + gift + details, false);
  check_service<messageActionStarGiftUnique>("2215c3e600000000" + gift, [](const auto &action) {
    ASSERT_EQ(0, action.flags_);
    ASSERT_TRUE(!action.transferred_ && !action.saved_ && !action.message_);
  });
  reject_result<messages_getHistory>(service_page("2215c3e6de970000" + gift + details.substr(0, details.size() - 8)));
  reject_result<messages_getHistory>(service_page("2215c3e600000000" + gift) + "00000000");
}

TEST(Compat237, UniqueGiftLayouts) {
  const string identity = "01000000010000000200000002000000034f776c054f776c2d37000007000000";
  const string owner = "2217515963000000000000000345766503616472";
  const string backdrop = "15c4b51c01000000e404259f03536b790c000000010000000200000003000000040000006b518df0";
  const string details = identity + owner + backdrop +
                         "0800000064000000036e6674810000000000000003555344820000000000000019000000fa000000";
  const string action = "87111c7e40000000";  // 237 的动作，礼物之后还有 from_id
  const string sender = "221751596200000000000000";
  auto check = [&](const string &gift_hex, bool onchain, bool current) {
    check_service<messageActionStarGiftUnique>(action + gift_hex + sender, [&](const auto &event) {
      const auto &gift = checked<starGiftUnique>(event.gift_);
      ASSERT_EQ(onchain, gift.onchain_sale_);
      ASSERT_EQ(onchain ? 4294967301LL : 0LL, gift.offer_min_amount_);
      ASSERT_EQ(current, gift.fixed_sale_);
      ASSERT_EQ(current, gift.my_sale_);
      ASSERT_EQ(current ? 50 : 0, gift.fee_bps_);
      ASSERT_EQ(4294967297LL, gift.id_);
      ASSERT_EQ(8589934594LL, gift.gift_id_);
      ASSERT_EQ("Owl", gift.title_);
      ASSERT_EQ("Owl-7", gift.slug_);
      ASSERT_EQ(7, gift.num_);
      ASSERT_TRUE(gift.require_premium_ && gift.theme_available_ && !gift.burned_);
      ASSERT_EQ(99, checked<peerUser>(gift.owner_id_).user_id_);
      ASSERT_EQ("Eve", gift.owner_name_);
      ASSERT_EQ("adr", gift.owner_address_);
      ASSERT_EQ(1u, gift.attributes_.size());
      const auto &sky = checked<starGiftAttributeBackdrop>(gift.attributes_[0]);
      ASSERT_EQ("Sky", sky.name_);
      ASSERT_EQ(12, sky.backdrop_id_);
      checked<starGiftAttributeRarityRare>(sky.rarity_);
      ASSERT_EQ(8, gift.availability_issued_);
      ASSERT_EQ(100, gift.availability_total_);
      ASSERT_EQ("nft", gift.gift_address_);
      ASSERT_EQ(129, gift.value_amount_);
      ASSERT_EQ("USD", gift.value_currency_);
      ASSERT_EQ(130, gift.value_usd_amount_);
      ASSERT_EQ(25, gift.offer_min_stars_);
      ASSERT_EQ(250, gift.craft_chance_permille_);
      ASSERT_EQ(98, checked<peerUser>(event.from_id_).user_id_);
    });
  };
  check("924121874f233f00050000000100000032000000" + details, true, true);
  // TDLib 233 (562a82abf9) 没有链上售卖标志或最低金额。
  check("cda9f0854f230100" + details, false, false);
  // iOS 234 (fc9616013a) 的可选最低金额在礼物编号之前。缺省时直接读取编号。
  check("98ef39544f2307000500000001000000" + details, true, false);
  check("98ef39544f230100" + details, false, false);
  for (const string &id : {"cda9f085", "98ef3954"}) {
    const string prefix = action + id + "00000000" + identity;
    const string minimal = prefix + "15c4b51c000000000800000064000000" + sender;
    check_service<messageActionStarGiftUnique>(minimal, [](const auto &event) {
      const auto &gift = checked<starGiftUnique>(event.gift_);
      ASSERT_EQ(0, gift.flags_);
      ASSERT_TRUE(!gift.owner_id_ && !gift.require_premium_ && !gift.onchain_sale_ && !gift.my_sale_);
      ASSERT_EQ(98, checked<peerUser>(event.from_id_).user_id_);
    });
    reject_result<messages_getHistory>(service_page(prefix + "15c4b51cffffffff0800000064000000" + sender));
    reject_result<messages_getHistory>(service_page(minimal) + "00000000");
  }
}
}  // namespace
