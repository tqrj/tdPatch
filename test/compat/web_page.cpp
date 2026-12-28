#include "wire.h"

namespace {
using namespace td::telegram_api;
using namespace compat;

// 237 messages.webPage 的缓存页。目标块夹在两段正文中，其后还有图片、文档、阅读量、群和用户。
string web_page(const string &block) {
  return "bd125efdb2459ce80004000009000000010000000f68747470733a2f2f742e746573742f06742e74657374002a000000"
         "0d7f65980c0000000f68747470733a2f2f742e746573742f15c4b51c0300000066077a46e094467403707265" +
         block +
         "66077a46e094467403656e6415c4b51c010000002db231234d0100000000000015c4b51c0100000071c8f836bc010000"
         "000000001503000015c4b51c01000000a7a1926521030000000000000367727015c4b51c010000007a4bbcd36300000000000000";
}

const string &paragraph(const object_ptr<PageBlock> &block) {
  return checked<textPlain>(checked<pageBlockParagraph>(block).text_).text_;
}

object_ptr<PageBlock> read_page_block(const string &block) {
  auto bytes = wire(web_page(block));
  td::TlBufferParser p(&bytes);
  auto result = messages_getWebPage::fetch_result(p);
  p.fetch_end();
  LOG_CHECK(!p.get_error()) << p.get_error();
  auto &response = checked<messages_webPage>(result);
  auto &preview = checked<webPage>(response.webpage_);
  ASSERT_EQ(4294967305LL, preview.id_);
  ASSERT_EQ("https://t.test/", preview.url_);
  ASSERT_EQ("t.test", preview.display_url_);
  ASSERT_EQ(42, preview.hash_);
  auto &cached = checked<page>(preview.cached_page_);
  ASSERT_TRUE(cached.v2_);
  ASSERT_EQ("https://t.test/", cached.url_);
  ASSERT_EQ(3u, cached.blocks_.size());
  ASSERT_EQ("pre", paragraph(cached.blocks_[0]));
  ASSERT_EQ("end", paragraph(cached.blocks_[2]));
  ASSERT_EQ(1u, cached.photos_.size());
  ASSERT_EQ(333, checked<photoEmpty>(cached.photos_[0]).id_);
  ASSERT_EQ(1u, cached.documents_.size());
  ASSERT_EQ(444, checked<documentEmpty>(cached.documents_[0]).id_);
  ASSERT_EQ(789, cached.views_);
  ASSERT_EQ(1u, response.chats_.size());
  auto &group = checked<chatForbidden>(response.chats_[0]);
  ASSERT_EQ(801, group.id_);
  ASSERT_EQ("grp", group.title_);
  ASSERT_EQ(1u, response.users_.size());
  ASSERT_EQ(99, checked<userEmpty>(response.users_[0]).id_);
  return std::move(move_object_as<webPage>(result->webpage_)->cached_page_->blocks_[1]);
}

TEST(Compat237, PageBlockquote) {
  auto check = [](const string &header, bool collapsed) {
    auto block = read_page_block(header + "c4ab2467e094467403736179e094467403636170");
    auto &quote = checked<pageBlockBlockquote>(block);
    ASSERT_EQ(collapsed ? 1 : 0, quote.flags_);
    ASSERT_EQ(collapsed, quote.collapsed_);
    ASSERT_EQ("say", checked<textPlain>(checked<textBold>(quote.text_).text_).text_);
    ASSERT_EQ("cap", checked<textPlain>(quote.caption_).text_);
  };
  check("0b67d16601000000", true);
  check("267c3d26", false);  // TDLib 228 (b768eb2911)，正文前没有 flags。
}

TEST(Compat237, PageBlockquoteBlocks) {
  auto check = [](const string &header, bool collapsed) {
    auto block = read_page_block(header + "15c4b51c0200000066077a46e0944674036f6e6566077a46e09446740374776f"
                                          "e094467403627965");
    auto &quote = checked<pageBlockBlockquoteBlocks>(block);
    ASSERT_EQ(collapsed ? 1 : 0, quote.flags_);
    ASSERT_EQ(collapsed, quote.collapsed_);
    ASSERT_EQ(2u, quote.blocks_.size());
    ASSERT_EQ("one", paragraph(quote.blocks_[0]));
    ASSERT_EQ("two", paragraph(quote.blocks_[1]));
    ASSERT_EQ("bye", checked<textPlain>(quote.caption_).text_);
  };
  check("96f8132601000000", true);
  check("c4476e0e", false);  // TDLib 233 (562a82abf9)，直接读块向量再读署名。
}

// TDLib 225 (7e3361e5a4) 的列表直接读元素向量。单独替换外层，内层保留 237 的可选字段。
TEST(Compat237, PageOrderedList) {
  const string items = "15c4b51c02000000891103151b000000e094467403746f700b00000001690000"
                       "f0d5f28f0000000015c4b51c0100000066077a46e094467403737562";
  auto check = [](const string &sample, bool current) {
    auto block = read_page_block(sample);
    auto &list = checked<pageBlockOrderedList>(block);
    ASSERT_EQ(current ? 7 : 0, list.flags_);
    ASSERT_EQ(current, list.reversed_);
    ASSERT_EQ(current ? 12 : 0, list.start_);
    ASSERT_EQ(current ? "A" : "", list.type_);
    ASSERT_EQ(2u, list.items_.size());
    auto &text = checked<pageListOrderedItemText>(list.items_[0]);
    ASSERT_EQ(0x1b, text.flags_);
    ASSERT_TRUE(text.checkbox_ && text.checked_ && text.num_.empty());
    ASSERT_EQ("top", checked<textPlain>(text.text_).text_);
    ASSERT_EQ(11, text.value_);
    ASSERT_EQ("i", text.type_);
    auto &blocks = checked<pageListOrderedItemBlocks>(list.items_[1]);
    ASSERT_EQ(0, blocks.flags_);
    ASSERT_EQ(1u, blocks.blocks_.size());
    ASSERT_EQ("sub", paragraph(blocks.blocks_[0]));
  };
  check("c1f6d61f07000000" + items + "0c00000001410000", true);
  check("e1e18a9a" + items, false);
}

// TDLib 225 (7e3361e5a4) 两类有序列表项都以必填的 num:string 开头，空串也占位。
const string numbered_list = "e1e18a9a15c4b51c03000000"
                             "4780065e03303037e094467403616263"
                             "3689dd9803e794b215c4b51c0200000066077a46e09446740364656666077a46e094467403676869"
                             "4780065e00000000e0944674036a6b6c";

void check_numbers(const object_ptr<PageBlock> &block) {
  auto &list = checked<pageBlockOrderedList>(block);
  ASSERT_EQ(0, list.flags_);
  ASSERT_EQ(3u, list.items_.size());
  auto &first = checked<pageListOrderedItemText>(list.items_[0]);
  ASSERT_EQ(1 << 2, first.flags_);  // 237 的 num 存在位，不设置 value 或 type。
  ASSERT_TRUE(!first.checkbox_ && !first.checked_);
  ASSERT_EQ("007", first.num_);
  ASSERT_TRUE(first.value_ == 0 && first.type_.empty());
  ASSERT_EQ("abc", checked<textPlain>(first.text_).text_);
  auto &second = checked<pageListOrderedItemBlocks>(list.items_[1]);
  ASSERT_EQ(1 << 2, second.flags_);
  ASSERT_TRUE(!second.checkbox_ && !second.checked_);
  ASSERT_EQ("甲", second.num_);
  ASSERT_TRUE(second.value_ == 0 && second.type_.empty());
  ASSERT_EQ(2u, second.blocks_.size());
  ASSERT_EQ("def", paragraph(second.blocks_[0]));
  ASSERT_EQ("ghi", paragraph(second.blocks_[1]));
  auto &last = checked<pageListOrderedItemText>(list.items_[2]);
  ASSERT_EQ(1 << 2, last.flags_);
  ASSERT_TRUE(last.num_.empty());
  ASSERT_EQ("jkl", checked<textPlain>(last.text_).text_);
}

TEST(Compat237, PageListNumbers) {
  check_numbers(read_page_block(numbered_list));
}

TEST(Compat237, PageNestedList) {
  // 225 的无序列表项没有复选框。块列表项里嵌一份有序列表，末项用 237 的已勾选文字。
  auto check = [](const string &text, const string &blocks, const string &inner, bool current) {
    auto block = read_page_block("1180e8e415c4b51c03000000" + text + "e094467403726564" + blocks +
                                 "15c4b51c0200000066077a46e094467403736b79" + inner +
                                 "3c68582f03000000e0944674036f7574");
    auto &list = checked<pageBlockList>(block);
    ASSERT_EQ(3u, list.items_.size());
    auto &first = checked<pageListItemText>(list.items_[0]);
    ASSERT_EQ(current ? 1 : 0, first.flags_);
    ASSERT_EQ(current, first.checkbox_);
    ASSERT_TRUE(!first.checked_);
    ASSERT_EQ("red", checked<textPlain>(first.text_).text_);
    auto &second = checked<pageListItemBlocks>(list.items_[1]);
    ASSERT_EQ(current ? 3 : 0, second.flags_);
    ASSERT_EQ(current, second.checkbox_);
    ASSERT_EQ(current, second.checked_);
    ASSERT_EQ(2u, second.blocks_.size());
    ASSERT_EQ("sky", paragraph(second.blocks_[0]));
    if (current) {
      ASSERT_EQ("sea", paragraph(second.blocks_[1]));
    } else {
      check_numbers(second.blocks_[1]);
    }
    auto &last = checked<pageListItemText>(list.items_[2]);
    ASSERT_TRUE(last.checkbox_ && last.checked_);
    ASSERT_EQ("out", checked<textPlain>(last.text_).text_);
  };
  check("3c68582f01000000", "aa67ca6303000000", "66077a46e094467403736561", true);
  check("cdb62fb9", "fc73e025", numbered_list, false);
}

TEST(Compat237, PageMalformed) {
  auto reject = [](const string &hex) {
    auto bytes = wire(hex);
    td::TlBufferParser p(&bytes);
    messages_getWebPage::fetch_result(p);
    p.fetch_end();
    ASSERT_TRUE(p.get_error());
  };
  reject(web_page("efbeadde"));                                  // 未知 PageBlock
  reject(web_page("267c3d26e094467403736179"));                  // 单段引用缺少署名
  reject(web_page("c4476e0e00000000000000004f823ddc"));          // 多块引用的向量头损坏
  reject(web_page("e1e18a9a15c4b51cffffffff"));                  // 负元素数
  reject(web_page("e1e18a9a15c4b51c01000000cdb62fb94f823ddc"));  // 把无序列表项放入有序列表
  reject(web_page("1180e8e415c4b51c010000004780065e033030374f823ddc"));  // 反向混用
  reject(web_page("e1e18a9a15c4b51c010000003689dd9815c4b51c00000000"));  // 缺少必填编号
  auto valid = web_page(numbered_list);
  reject(valid.substr(0, valid.size() - 8));  // 包尾用户 ID 截断
  reject(valid + "00000000");
}

}  // namespace
