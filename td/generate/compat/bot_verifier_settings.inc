// 说明的存在位独立于修改权限，显式空字符串依然是一个已提供的说明。
if (old.flags_ & 1) {
  res->flags_ |= 1;
  res->custom_description_ = make_object<textWithEntities>(old.custom_description_, array<object_ptr<MessageEntity>>{});
}
